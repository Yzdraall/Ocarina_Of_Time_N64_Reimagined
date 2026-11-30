#include "testing/PerfMetrics.h"

#include "gpu/GpuTimers.h"

#include <algorithm>
#include <atomic>
#include <cmath>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

namespace {
std::atomic<int> g_headlessMode{ 0 };
} // namespace

namespace oot::testing {

PerfMetricsCollector& PerfMetricsCollector::Instance() noexcept {
    static PerfMetricsCollector instance;
    return instance;
}

void PerfMetricsCollector::BeginFrame() noexcept {
    mCurrDrawCalls = 0;
    mCurrRdpStateChanges = 0;
    mCurrGpuStateBinds = 0;
}

void PerfMetricsCollector::EndFrame(double totalFrameMs, double cpuSimMs, double gpuSubmitMs) noexcept {
    mLastFrame.totalFrameMs = totalFrameMs;
    mLastFrame.cpuSimMs = cpuSimMs;
    mLastFrame.gpuSubmitMs = gpuSubmitMs;
    mLastFrame.drawCalls = mCurrDrawCalls;
    mLastFrame.rdpStateChanges = mCurrRdpStateChanges;
    mLastFrame.gpuStateBinds = mCurrGpuStateBinds;
    const oot::gpu::GpuFrameTimings gpu = oot::gpu::GpuTimers::Instance().Latest();
    mLastFrame.gpuValid = gpu.valid;
    mLastFrame.gpuMs = gpu.totalMs;
    mLastFrame.gpuScene3dMs = gpu.scene3dMs;
    mLastFrame.gpuPostMs = gpu.postMs;
    mLastFrame.gpuHudMs = gpu.hudMs;
    mLastFrame.gpuShadowMs = gpu.shadowMs;
    mLastFrame.gpuAoMs = gpu.aoMs;
}

void PerfMetricsCollector::RecordDrawCall() noexcept {
    ++mCurrDrawCalls;
}

void PerfMetricsCollector::RecordRdpStateChange() noexcept {
    ++mCurrRdpStateChanges;
}

void PerfMetricsCollector::RecordGpuStateBind() noexcept {
    ++mCurrGpuStateBinds;
}

FramePerfSample PerfMetricsCollector::LastFrame() const noexcept {
    return mLastFrame;
}

uint64_t PerfMetricsCollector::QueryProcessPrivateBytes() noexcept {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        return static_cast<uint64_t>(pmc.PrivateUsage);
    }
#endif
    return 0;
}

SceneBenchResult PerfMetricsCollector::Summarize(const std::string& slug, int32_t entranceIndex,
                                                 const std::vector<FramePerfSample>& samples, int64_t heapBytesDelta,
                                                 const std::string& capturePath, bool captureValid) {
    SceneBenchResult res{};
    res.slug = slug;
    res.entranceIndex = entranceIndex;
    res.frameCount = static_cast<uint32_t>(samples.size());
    res.heapBytesDelta = heapBytesDelta;
    res.capturePath = capturePath;
    res.captureValid = captureValid;

    if (samples.empty()) {
        return res;
    }

    std::vector<double> sortedFrameMs;
    sortedFrameMs.reserve(samples.size());

    double sumFrame = 0.0;
    double sumCpu = 0.0;
    double sumGpu = 0.0;
    double sumDraws = 0.0;
    double sumRdp = 0.0;
    double sumBinds = 0.0;
    double sumGpuMs = 0.0, sumGpuScene = 0.0, sumGpuPost = 0.0, sumGpuHud = 0.0, sumGpuShadow = 0.0, sumGpuAo = 0.0;
    std::vector<double> sortedGpuMs;

    for (const auto& s : samples) {
        sortedFrameMs.push_back(s.totalFrameMs);
        sumFrame += s.totalFrameMs;
        sumCpu += s.cpuSimMs;
        sumGpu += s.gpuSubmitMs;
        sumDraws += static_cast<double>(s.drawCalls);
        sumRdp += static_cast<double>(s.rdpStateChanges);
        sumBinds += static_cast<double>(s.gpuStateBinds);
        if (s.gpuValid) {
            sortedGpuMs.push_back(s.gpuMs);
            sumGpuMs += s.gpuMs;
            sumGpuScene += s.gpuScene3dMs;
            sumGpuPost += s.gpuPostMs;
            sumGpuHud += s.gpuHudMs;
            sumGpuShadow += s.gpuShadowMs;
            sumGpuAo += s.gpuAoMs;
        }
    }

    std::sort(sortedFrameMs.begin(), sortedFrameMs.end());
    const size_t n = sortedFrameMs.size();
    const size_t p99Idx = std::min(n - 1, static_cast<size_t>(std::ceil(0.99 * static_cast<double>(n))) - 1);

    const double invN = 1.0 / static_cast<double>(n);
    res.avgFrameMs = sumFrame * invN;
    res.p99FrameMs = sortedFrameMs[p99Idx];
    res.avgCpuSimMs = sumCpu * invN;
    res.avgGpuSubmitMs = sumGpu * invN;
    res.avgDrawCalls = sumDraws * invN;
    res.avgRdpStateChanges = sumRdp * invN;
    res.avgGpuStateBinds = sumBinds * invN;
    if (!sortedGpuMs.empty()) {
        std::sort(sortedGpuMs.begin(), sortedGpuMs.end());
        const size_t g = sortedGpuMs.size();
        const double invG = 1.0 / static_cast<double>(g);
        res.gpuValidFrames = static_cast<uint32_t>(g);
        res.avgGpuMs = sumGpuMs * invG;
        res.p99GpuMs =
            sortedGpuMs[std::min(g - 1, static_cast<size_t>(std::ceil(0.99 * static_cast<double>(g))) - 1)];
        res.avgGpuScene3dMs = sumGpuScene * invG;
        res.avgGpuPostMs = sumGpuPost * invG;
        res.avgGpuHudMs = sumGpuHud * invG;
        res.avgGpuShadowMs = sumGpuShadow * invG;
        res.avgGpuAoMs = sumGpuAo * invG;
    }
    return res;
}

} // namespace oot::testing

extern "C" {

void OotPerf_SetHeadlessMode(int enabled) {
    g_headlessMode.store(enabled ? 1 : 0, std::memory_order_relaxed);
}

int OotPerf_IsHeadlessMode(void) {
    return g_headlessMode.load(std::memory_order_relaxed);
}

void OotPerf_BeginFrame(void) {
    oot::testing::PerfMetricsCollector::Instance().BeginFrame();
}

void OotPerf_EndFrame(double totalFrameMs, double cpuSimMs, double gpuSubmitMs) {
    oot::testing::PerfMetricsCollector::Instance().EndFrame(totalFrameMs, cpuSimMs, gpuSubmitMs);
}

void OotPerf_RecordDrawCall(void) {
    oot::testing::PerfMetricsCollector::Instance().RecordDrawCall();
}

void OotPerf_RecordRdpStateChange(void) {
    oot::testing::PerfMetricsCollector::Instance().RecordRdpStateChange();
}

void OotPerf_RecordGpuStateBind(void) {
    oot::testing::PerfMetricsCollector::Instance().RecordGpuStateBind();
}

} // extern "C"
