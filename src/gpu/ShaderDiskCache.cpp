#include "gpu/ShaderDiskCache.h"

#ifdef _WIN32

#include <windows.h>
#include <d3dcommon.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cstring>
#include <fstream>
#include <system_error>

using Microsoft::WRL::ComPtr;

namespace oot::gpu {

namespace {

constexpr char kCacheMagic[8] = { 'O', 'O', 'T', 'S', 'H', 'D', 'R', '1' };
constexpr uint32_t kCacheFormatVersion = 1;

bool CompileEntryPoint(pD3DCompile compileFn, const std::string& hlsl, const char* entry, const char* target,
                       uint32_t compileFlags, std::vector<uint8_t>& outBytes, std::string& outError) {
    ComPtr<ID3DBlob> blob;
    ComPtr<ID3DBlob> errBlob;
    const HRESULT hr = compileFn(hlsl.data(), hlsl.size(), nullptr, nullptr, nullptr, entry, target, compileFlags, 0,
                                 blob.GetAddressOf(), errBlob.GetAddressOf());
    if (FAILED(hr) || !blob) {
        if (errBlob && errBlob->GetBufferPointer()) {
            outError.assign(static_cast<const char*>(errBlob->GetBufferPointer()), errBlob->GetBufferSize());
        } else {
            outError = "D3DCompile failed";
        }
        return false;
    }
    const auto* ptr = static_cast<const uint8_t*>(blob->GetBufferPointer());
    outBytes.assign(ptr, ptr + blob->GetBufferSize());
    return true;
}

} // namespace

ShaderDiskCache& ShaderDiskCache::Instance() {
    // Heap-allocated singleton avoids CRT atexit reverse-destruction races against Ship::Context::~Context()
    // calling GfxRenderingAPIDX11::~GfxRenderingAPIDX11() -> Shutdown() after static destructors.
    static auto* instance = new ShaderDiskCache();
    return *instance;
}

ShaderDiskCache::~ShaderDiskCache() {
    Shutdown();
}

void ShaderDiskCache::Initialize(void* d3dCompileFn, uint32_t compileFlags) {
    std::lock_guard<std::mutex> lock(mMutex);
    mCompileFn = d3dCompileFn;
    mCompileFlags = compileFlags;

    if (mCachePath.empty()) {
        std::error_code ec;
        std::filesystem::path baseDir = std::filesystem::current_path(ec);
        if (baseDir.filename() == "runtime_assets" && baseDir.has_parent_path()) {
            baseDir = baseDir.parent_path();
        }
        mCachePath = baseDir / "shader_cache" / "d3d11_cc_v1.bin";
    }

    if (!mInitialized) {
        mLoadedFromDisk = LoadFromDiskLocked();
        mInitialized = true;
    }
}

void ShaderDiskCache::StartAsyncPrewarm(std::vector<PrewarmShaderJob> jobs) {
    std::lock_guard<std::mutex> lock(mMutex);
    if (!mInitialized || mCompileFn == nullptr) {
        return;
    }
    if (mPrewarmThread.joinable()) {
        return;
    }
    if (jobs.empty()) {
        mPrewarmFinished = true;
        return;
    }
    mStopRequested = false;
    mPrewarmFinished = false;
    mPrewarmThread = std::thread(&ShaderDiskCache::PrewarmWorker, this, std::move(jobs));
}

void ShaderDiskCache::Shutdown() {
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mStopRequested = true;
    }
    if (mPrewarmThread.joinable()) {
        mPrewarmThread.join();
    }
    FlushToDisk();
}

bool ShaderDiskCache::FlushToDisk() {
    if (!mNeedsDiskFlush.load(std::memory_order_relaxed)) {
        return true;
    }
    std::lock_guard<std::mutex> lock(mMutex);
    if (!mDirty || mCachePath.empty()) {
        mNeedsDiskFlush.store(false, std::memory_order_relaxed);
        return true;
    }
    return SaveToDiskLocked();
}

bool ShaderDiskCache::Contains(uint64_t shaderId0, uint64_t shaderId1, uint32_t optionsMask) const {
    std::lock_guard<std::mutex> lock(mMutex);
    return mEntries.find(ShaderCacheKey{ shaderId0, shaderId1, optionsMask }) != mEntries.end();
}

bool ShaderDiskCache::GetOrCompile(uint64_t shaderId0, uint64_t shaderId1, uint32_t optionsMask,
                                   const std::string& hlslSource, CompiledShaderPair& outPair, bool& outWasCacheHit,
                                   std::string& outError) {
    const ShaderCacheKey key{ shaderId0, shaderId1, optionsMask };
    pD3DCompile compileFn = nullptr;
    uint32_t compileFlags = 0;

    {
        std::lock_guard<std::mutex> lock(mMutex);
        auto it = mEntries.find(key);
        if (it != mEntries.end()) {
            outPair = it->second;
            outWasCacheHit = true;
            ++mMemoryHits;
            return true;
        }
        compileFn = reinterpret_cast<pD3DCompile>(mCompileFn);
        compileFlags = mCompileFlags;
    }

    outWasCacheHit = false;
    if (compileFn == nullptr) {
        outError = "D3DCompile function pointer is null";
        return false;
    }

    CompiledShaderPair compiled{};
    if (!CompileEntryPoint(compileFn, hlslSource, "VSMain", "vs_4_0", compileFlags, compiled.vsBytecode, outError)) {
        return false;
    }
    if (!CompileEntryPoint(compileFn, hlslSource, "PSMain", "ps_4_0", compileFlags, compiled.psBytecode, outError)) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mMutex);
        auto [it, inserted] = mEntries.emplace(key, std::move(compiled));
        if (inserted) {
            mDirty = true;
            mNeedsDiskFlush.store(true, std::memory_order_relaxed);
            ++mSyncCompiles;
        }
        outPair = it->second;
    }
    return true;
}

ShaderDiskCacheStats ShaderDiskCache::GetStats() const {
    std::lock_guard<std::mutex> lock(mMutex);
    ShaderDiskCacheStats s{};
    s.cachedEntries = mEntries.size();
    s.memoryHits = mMemoryHits;
    s.prewarmedEntries = mPrewarmedEntries;
    s.syncCompiles = mSyncCompiles;
    s.loadedFromDisk = mLoadedFromDisk;
    s.prewarmFinished = mPrewarmFinished;
    return s;
}

std::filesystem::path ShaderDiskCache::GetCacheFilePath() const {
    std::lock_guard<std::mutex> lock(mMutex);
    return mCachePath;
}

bool ShaderDiskCache::LoadFromDiskLocked() {
    std::ifstream in(mCachePath, std::ios::binary);
    if (!in.is_open()) {
        return false;
    }

    char magic[8]{};
    uint32_t version = 0;
    uint32_t count = 0;
    in.read(magic, sizeof(magic));
    in.read(reinterpret_cast<char*>(&version), sizeof(version));
    in.read(reinterpret_cast<char*>(&count), sizeof(count));
    if (!in || std::memcmp(magic, kCacheMagic, sizeof(kCacheMagic)) != 0 || version != kCacheFormatVersion ||
        count > 65536u) {
        return false;
    }

    std::unordered_map<ShaderCacheKey, CompiledShaderPair, ShaderCacheKeyHash> loaded;
    loaded.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        ShaderCacheKey key{};
        uint32_t vsSize = 0;
        uint32_t psSize = 0;
        in.read(reinterpret_cast<char*>(&key.shaderId0), sizeof(key.shaderId0));
        in.read(reinterpret_cast<char*>(&key.shaderId1), sizeof(key.shaderId1));
        in.read(reinterpret_cast<char*>(&key.optionsMask), sizeof(key.optionsMask));
        in.read(reinterpret_cast<char*>(&vsSize), sizeof(vsSize));
        in.read(reinterpret_cast<char*>(&psSize), sizeof(psSize));
        if (!in || vsSize == 0 || psSize == 0 || vsSize > (4u * 1024u * 1024u) || psSize > (4u * 1024u * 1024u)) {
            return false;
        }
        CompiledShaderPair pair{};
        pair.vsBytecode.resize(vsSize);
        pair.psBytecode.resize(psSize);
        in.read(reinterpret_cast<char*>(pair.vsBytecode.data()), vsSize);
        in.read(reinterpret_cast<char*>(pair.psBytecode.data()), psSize);
        if (!in) {
            return false;
        }
        loaded.emplace(key, std::move(pair));
    }

    mEntries.merge(loaded);
    return !mEntries.empty();
}

bool ShaderDiskCache::SaveToDiskLocked() {
    std::error_code ec;
    std::filesystem::create_directories(mCachePath.parent_path(), ec);
    const std::filesystem::path tmpPath = mCachePath.string() + ".tmp";

    std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }

    const uint32_t version = kCacheFormatVersion;
    const uint32_t count = static_cast<uint32_t>(mEntries.size());
    out.write(kCacheMagic, sizeof(kCacheMagic));
    out.write(reinterpret_cast<const char*>(&version), sizeof(version));
    out.write(reinterpret_cast<const char*>(&count), sizeof(count));

    for (const auto& [key, pair] : mEntries) {
        const uint32_t vsSize = static_cast<uint32_t>(pair.vsBytecode.size());
        const uint32_t psSize = static_cast<uint32_t>(pair.psBytecode.size());
        out.write(reinterpret_cast<const char*>(&key.shaderId0), sizeof(key.shaderId0));
        out.write(reinterpret_cast<const char*>(&key.shaderId1), sizeof(key.shaderId1));
        out.write(reinterpret_cast<const char*>(&key.optionsMask), sizeof(key.optionsMask));
        out.write(reinterpret_cast<const char*>(&vsSize), sizeof(vsSize));
        out.write(reinterpret_cast<const char*>(&psSize), sizeof(psSize));
        out.write(reinterpret_cast<const char*>(pair.vsBytecode.data()), vsSize);
        out.write(reinterpret_cast<const char*>(pair.psBytecode.data()), psSize);
    }

    out.flush();
    if (!out) {
        out.close();
        std::filesystem::remove(tmpPath, ec);
        return false;
    }
    out.close();
    std::filesystem::rename(tmpPath, mCachePath, ec);
    if (ec) {
        std::filesystem::remove(mCachePath, ec);
        ec.clear();
        std::filesystem::rename(tmpPath, mCachePath, ec);
        if (ec) {
            return false;
        }
    }
    mDirty = false;
    mNeedsDiskFlush.store(false, std::memory_order_relaxed);
    return true;
}

void ShaderDiskCache::PrewarmWorker(std::vector<PrewarmShaderJob> jobs) {
    pD3DCompile compileFn = nullptr;
    uint32_t compileFlags = 0;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        compileFn = reinterpret_cast<pD3DCompile>(mCompileFn);
        compileFlags = mCompileFlags;
    }

    for (const auto& job : jobs) {
        {
            std::lock_guard<std::mutex> lock(mMutex);
            if (mStopRequested) {
                break;
            }
            if (mEntries.find(ShaderCacheKey{ job.shaderId0, job.shaderId1, job.optionsMask }) != mEntries.end()) {
                continue;
            }
        }

        CompiledShaderPair pair{};
        std::string err;
        if (compileFn != nullptr &&
            CompileEntryPoint(compileFn, job.hlslSource, "VSMain", "vs_4_0", compileFlags, pair.vsBytecode, err) &&
            CompileEntryPoint(compileFn, job.hlslSource, "PSMain", "ps_4_0", compileFlags, pair.psBytecode, err)) {
            std::lock_guard<std::mutex> lock(mMutex);
            if (mEntries.emplace(ShaderCacheKey{ job.shaderId0, job.shaderId1, job.optionsMask }, std::move(pair))
                    .second) {
                ++mPrewarmedEntries;
                mDirty = true;
                mNeedsDiskFlush.store(true, std::memory_order_relaxed);
            }
        }
    }

    std::lock_guard<std::mutex> lock(mMutex);
    mPrewarmFinished = true;
    if (mDirty && !mCachePath.empty()) {
        SaveToDiskLocked();
    }
}

} // namespace oot::gpu

#endif
