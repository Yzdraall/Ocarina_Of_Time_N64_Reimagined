#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace oot::gpu {

// Key = Fast3D color-combiner ids + backend options + FNV-1a 64 hash of the generated HLSL source.
// Hashing the source makes any change to the shader generator (or to its inputs) a cache miss instead of
// silently reusing stale bytecode.
struct ShaderCacheKey {
    uint64_t shaderId0 = 0;
    uint64_t shaderId1 = 0;
    uint64_t sourceHash = 0;
    uint32_t optionsMask = 0;

    bool operator==(const ShaderCacheKey& other) const noexcept {
        return shaderId0 == other.shaderId0 && shaderId1 == other.shaderId1 && sourceHash == other.sourceHash &&
               optionsMask == other.optionsMask;
    }
};

struct ShaderCacheKeyHash {
    size_t operator()(const ShaderCacheKey& k) const noexcept {
        uint64_t h = k.shaderId0 * 0x9e3779b97f4a7c15ULL;
        h ^= k.shaderId1 + 0xbf58476d1ce4e5b9ULL + (h << 6) + (h >> 2);
        h ^= k.sourceHash + 0x632be59bd9b4e019ULL + (h << 6) + (h >> 2);
        h ^= static_cast<uint64_t>(k.optionsMask) * 0x94d049bb133111ebULL;
        return static_cast<size_t>(h ^ (h >> 30));
    }
};

struct CompiledShaderPair {
    std::vector<uint8_t> vsBytecode;
    std::vector<uint8_t> psBytecode;
};

struct ShaderDiskCacheStats {
    size_t cachedEntries = 0;
    uint64_t memoryHits = 0;
    uint64_t syncCompiles = 0;
    uint64_t diskWrites = 0;
    bool loadedFromDisk = false;
};

uint64_t HashShaderSource(const std::string& source) noexcept;

class ShaderDiskCache {
  public:
    static ShaderDiskCache& Instance();

    void Initialize(void* d3dCompileFn, uint32_t compileFlags);
    void Shutdown();
    // Writes the cache if dirty, unconditionally.
    bool FlushToDisk();
    // Per-frame hook: writes the cache only once no new shader has been compiled for kFlushDebounceMs,
    // so a burst of first-time compiles produces a single disk write instead of one per frame.
    void FlushToDiskIfIdle();

    bool GetOrCompile(uint64_t shaderId0, uint64_t shaderId1, uint32_t optionsMask, const std::string& hlslSource,
                      CompiledShaderPair& outPair, bool& outWasCacheHit, std::string& outError);

    [[nodiscard]] ShaderDiskCacheStats GetStats() const;
    [[nodiscard]] std::filesystem::path GetCacheFilePath() const;

    static constexpr int64_t kFlushDebounceMs = 2000;

  private:
    ShaderDiskCache() = default;
    ~ShaderDiskCache();

    bool LoadFromDiskLocked();
    bool SaveToDiskLocked();

    mutable std::mutex mMutex;
    std::unordered_map<ShaderCacheKey, CompiledShaderPair, ShaderCacheKeyHash> mEntries;
    std::filesystem::path mCachePath;
    void* mCompileFn = nullptr;
    uint32_t mCompileFlags = 0;
    bool mInitialized = false;
    bool mLoadedFromDisk = false;
    bool mDirty = false;
    std::atomic<bool> mNeedsDiskFlush{ false };
    std::atomic<int64_t> mLastInsertMs{ 0 };
    uint64_t mMemoryHits = 0;
    uint64_t mSyncCompiles = 0;
    uint64_t mDiskWrites = 0;
};

} // namespace oot::gpu
