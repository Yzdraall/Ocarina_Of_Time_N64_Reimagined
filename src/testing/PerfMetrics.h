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
    uint64_t gpuStateBinds = 0;
    // GPU timeline (D3D11 timestamp queries, resolved a few frames late; gpuValid=false while none is available)
    bool gpuValid = false;
    double gpuMs = 0.0;
    double gpuScene3dMs = 0.0;
    double gpuPostMs = 0.0;
    double gpuHudMs = 0.0;
    double gpuShadowMs = 0.0;
    double gpuAoMs = 0.0;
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
    double avgGpuStateBinds = 0.0;
    uint32_t gpuValidFrames = 0;
    double avgGpuMs = 0.0;
    double p99GpuMs = 0.0;
    double avgGpuScene3dMs = 0.0;
    double avgGpuPostMs = 0.0;
    double avgGpuHudMs = 0.0;
    double avgGpuShadowMs = 0.0;
    double avgGpuAoMs = 0.0;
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
    void RecordGpuStateBind() noexcept;

    [[nodiscard]] FramePerfSample LastFrame() const noexcept;

    static uint64_t QueryProcessPrivateBytes() noexcept;
    static SceneBenchResult Summarize(const std::string& slug, int32_t entranceIndex,
                                      const std::vector<FramePerfSample>& samples, int64_t heapBytesDelta,
                                      const std::string& capturePath, bool captureValid);

  private:
    PerfMetricsCollector() = default;

    uint64_t mCurrDrawCalls = 0;
    uint64_t mCurrRdpStateChanges = 0;
    uint64_t mCurrGpuStateBinds = 0;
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
void OotPerf_RecordGpuStateBind(void);
#ifdef __cplusplus
}
#endif
