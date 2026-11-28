#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace oot::gpu {

struct ShaderCacheKey {
    uint64_t shaderId0 = 0;
    uint64_t shaderId1 = 0;
    uint32_t optionsMask = 0;

    bool operator==(const ShaderCacheKey& other) const noexcept {
        return shaderId0 == other.shaderId0 && shaderId1 == other.shaderId1 && optionsMask == other.optionsMask;
    }
};

struct ShaderCacheKeyHash {
    size_t operator()(const ShaderCacheKey& k) const noexcept {
        uint64_t h = k.shaderId0 * 0x9e3779b97f4a7c15ULL;
        h ^= k.shaderId1 + 0xbf58476d1ce4e5b9ULL + (h << 6) + (h >> 2);
        h ^= static_cast<uint64_t>(k.optionsMask) * 0x94d049bb133111ebULL;
        return static_cast<size_t>(h ^ (h >> 30));
    }
};

struct PrewarmShaderJob {
    uint64_t shaderId0 = 0;
    uint64_t shaderId1 = 0;
    uint32_t optionsMask = 0;
    std::string hlslSource;
};

struct CompiledShaderPair {
    std::vector<uint8_t> vsBytecode;
    std::vector<uint8_t> psBytecode;
};

struct ShaderDiskCacheStats {
    size_t cachedEntries = 0;
    uint64_t memoryHits = 0;
    uint64_t prewarmedEntries = 0;
    uint64_t syncCompiles = 0;
    bool loadedFromDisk = false;
    bool prewarmFinished = false;
};

class ShaderDiskCache {
  public:
    static ShaderDiskCache& Instance();

    void Initialize(void* d3dCompileFn, uint32_t compileFlags);
    void StartAsyncPrewarm(std::vector<PrewarmShaderJob> jobs);
    void Shutdown();
    bool FlushToDisk();

    [[nodiscard]] bool Contains(uint64_t shaderId0, uint64_t shaderId1, uint32_t optionsMask) const;

    bool GetOrCompile(uint64_t shaderId0, uint64_t shaderId1, uint32_t optionsMask, const std::string& hlslSource,
                      CompiledShaderPair& outPair, bool& outWasCacheHit, std::string& outError);

    [[nodiscard]] ShaderDiskCacheStats GetStats() const;
    [[nodiscard]] std::filesystem::path GetCacheFilePath() const;

  private:
    ShaderDiskCache() = default;
    ~ShaderDiskCache();

    bool LoadFromDiskLocked();
    bool SaveToDiskLocked();
    void PrewarmWorker(std::vector<PrewarmShaderJob> jobs);

    mutable std::mutex mMutex;
    std::unordered_map<ShaderCacheKey, CompiledShaderPair, ShaderCacheKeyHash> mEntries;
    std::filesystem::path mCachePath;
    void* mCompileFn = nullptr;
    uint32_t mCompileFlags = 0;
    bool mInitialized = false;
    bool mLoadedFromDisk = false;
    bool mDirty = false;
    std::atomic<bool> mNeedsDiskFlush{ false };
    bool mStopRequested = false;
    bool mPrewarmFinished = false;
    uint64_t mMemoryHits = 0;
    uint64_t mPrewarmedEntries = 0;
    uint64_t mSyncCompiles = 0;
    std::thread mPrewarmThread;
};

} // namespace oot::gpu
