#pragma once

#include <stdint.h>

#ifdef __cplusplus
#include <string>
#include <vector>

namespace oot::testing {

struct FramePerfSample {
    double totalFrameMs = 0.0;
    double cpuSimMs = 0.0;
    double gpuSubmitMs = 0.0;
    uint64_t drawCalls = 0;
    uint64_t rdpStateChanges = 0;
    uint64_t rdpStateDeduped = 0;
    uint64_t gpuStateBinds = 0;
    uint64_t ringBufferNoOverwriteDraws = 0;
    uint64_t ringBufferDiscardWraps = 0;
};

struct SceneBenchResult {
    std::string slug;
    int32_t entranceIndex = 0;
    uint32_t frameCount = 0;
    double avgFrameMs = 0.0;
    double p99FrameMs = 0.0;
    double avgCpuSimMs = 0.0;
    double avgGpuSubmitMs = 0.0;
    double avgDrawCalls = 0.0;
    double avgRdpStateChanges = 0.0;
    double avgRdpStateDeduped = 0.0;
    double avgGpuStateBinds = 0.0;
    double avgRingNoOverwriteDraws = 0.0;
    double avgRingDiscardWraps = 0.0;
    int64_t heapBytesDelta = 0;
    std::string capturePath;
    bool captureValid = false;
};

class PerfMetricsCollector {
  public:
    static PerfMetricsCollector& Instance() noexcept;

    void BeginFrame() noexcept;
    void EndFrame(double totalFrameMs, double cpuSimMs, double gpuSubmitMs) noexcept;

    void RecordDrawCall() noexcept;
    void RecordRdpStateChange() noexcept;
    void RecordRdpStateDeduped() noexcept;
    void RecordGpuStateBind() noexcept;
    void RecordShaderCacheHit() noexcept;
    void RecordShaderSyncCompile() noexcept;
    void RecordRingBufferDraw(bool didDiscardWrap) noexcept;

    [[nodiscard]] FramePerfSample LastFrame() const noexcept;
    [[nodiscard]] uint64_t TotalShaderCacheHits() const noexcept;
    [[nodiscard]] uint64_t TotalShaderSyncCompiles() const noexcept;
    [[nodiscard]] uint64_t TotalRdpStateDeduped() const noexcept;
    [[nodiscard]] uint64_t TotalRingNoOverwriteDraws() const noexcept;
    [[nodiscard]] uint64_t TotalRingDiscardWraps() const noexcept;

    static uint64_t QueryProcessPrivateBytes() noexcept;
    static SceneBenchResult Summarize(const std::string& slug, int32_t entranceIndex,
                                      const std::vector<FramePerfSample>& samples, int64_t heapBytesDelta,
                                      const std::string& capturePath, bool captureValid);

  private:
    PerfMetricsCollector() = default;

    uint64_t mCurrDrawCalls = 0;
    uint64_t mCurrRdpStateChanges = 0;
    uint64_t mCurrRdpStateDeduped = 0;
    uint64_t mCurrGpuStateBinds = 0;
    uint64_t mCurrRingNoOverwriteDraws = 0;
    uint64_t mCurrRingDiscardWraps = 0;
    uint64_t mTotalShaderCacheHits = 0;
    uint64_t mTotalShaderSyncCompiles = 0;
    uint64_t mTotalRdpStateDeduped = 0;
    uint64_t mTotalRingNoOverwriteDraws = 0;
    uint64_t mTotalRingDiscardWraps = 0;
    FramePerfSample mLastFrame{};
};

} // namespace oot::testing

extern "C" {
#endif
void OotPerf_SetHeadlessMode(int enabled);
int OotPerf_IsHeadlessMode(void);
void OotPerf_BeginFrame(void);
void OotPerf_EndFrame(double totalFrameMs, double cpuSimMs, double gpuSubmitMs);
void OotPerf_RecordDrawCall(void);
void OotPerf_RecordRdpStateChange(void);
void OotPerf_RecordRdpStateDeduped(void);
void OotPerf_RecordGpuStateBind(void);
void OotPerf_RecordShaderCacheHit(void);
void OotPerf_RecordShaderSyncCompile(void);
void OotPerf_RecordRingBufferDraw(int didDiscardWrap);
#ifdef __cplusplus
}
#endif
