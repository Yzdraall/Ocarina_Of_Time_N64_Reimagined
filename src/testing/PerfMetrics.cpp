#include "testing/PerfMetrics.h"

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
    mCurrRdpStateDeduped = 0;
    mCurrGpuStateBinds = 0;
    mCurrRingNoOverwriteDraws = 0;
    mCurrRingDiscardWraps = 0;
}

void PerfMetricsCollector::EndFrame(double totalFrameMs, double cpuSimMs, double gpuSubmitMs) noexcept {
    mLastFrame.totalFrameMs = totalFrameMs;
    mLastFrame.cpuSimMs = cpuSimMs;
    mLastFrame.gpuSubmitMs = gpuSubmitMs;
    mLastFrame.drawCalls = mCurrDrawCalls;
    mLastFrame.rdpStateChanges = mCurrRdpStateChanges;
    mLastFrame.rdpStateDeduped = mCurrRdpStateDeduped;
    mLastFrame.gpuStateBinds = mCurrGpuStateBinds;
    mLastFrame.ringBufferNoOverwriteDraws = mCurrRingNoOverwriteDraws;
    mLastFrame.ringBufferDiscardWraps = mCurrRingDiscardWraps;
}

void PerfMetricsCollector::RecordDrawCall() noexcept {
    ++mCurrDrawCalls;
}

void PerfMetricsCollector::RecordRdpStateChange() noexcept {
    ++mCurrRdpStateChanges;
}

void PerfMetricsCollector::RecordRdpStateDeduped() noexcept {
    ++mCurrRdpStateDeduped;
    ++mTotalRdpStateDeduped;
}

void PerfMetricsCollector::RecordGpuStateBind() noexcept {
    ++mCurrGpuStateBinds;
}

void PerfMetricsCollector::RecordShaderCacheHit() noexcept {
    ++mTotalShaderCacheHits;
}

void PerfMetricsCollector::RecordShaderSyncCompile() noexcept {
    ++mTotalShaderSyncCompiles;
}

void PerfMetricsCollector::RecordRingBufferDraw(bool didDiscardWrap) noexcept {
    if (didDiscardWrap) {
        ++mCurrRingDiscardWraps;
        ++mTotalRingDiscardWraps;
    } else {
        ++mCurrRingNoOverwriteDraws;
        ++mTotalRingNoOverwriteDraws;
    }
}

FramePerfSample PerfMetricsCollector::LastFrame() const noexcept {
    return mLastFrame;
}

uint64_t PerfMetricsCollector::TotalShaderCacheHits() const noexcept {
    return mTotalShaderCacheHits;
}

uint64_t PerfMetricsCollector::TotalShaderSyncCompiles() const noexcept {
    return mTotalShaderSyncCompiles;
}

uint64_t PerfMetricsCollector::TotalRdpStateDeduped() const noexcept {
    return mTotalRdpStateDeduped;
}

uint64_t PerfMetricsCollector::TotalRingNoOverwriteDraws() const noexcept {
    return mTotalRingNoOverwriteDraws;
}

uint64_t PerfMetricsCollector::TotalRingDiscardWraps() const noexcept {
    return mTotalRingDiscardWraps;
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
    double sumRdpDeduped = 0.0;
    double sumBinds = 0.0;
    double sumRingNoOverwrite = 0.0;
    double sumRingDiscard = 0.0;

    for (const auto& s : samples) {
        sortedFrameMs.push_back(s.totalFrameMs);
        sumFrame += s.totalFrameMs;
        sumCpu += s.cpuSimMs;
        sumGpu += s.gpuSubmitMs;
        sumDraws += static_cast<double>(s.drawCalls);
        sumRdp += static_cast<double>(s.rdpStateChanges);
        sumRdpDeduped += static_cast<double>(s.rdpStateDeduped);
        sumBinds += static_cast<double>(s.gpuStateBinds);
        sumRingNoOverwrite += static_cast<double>(s.ringBufferNoOverwriteDraws);
        sumRingDiscard += static_cast<double>(s.ringBufferDiscardWraps);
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
    res.avgRdpStateDeduped = sumRdpDeduped * invN;
    res.avgGpuStateBinds = sumBinds * invN;
    res.avgRingNoOverwriteDraws = sumRingNoOverwrite * invN;
    res.avgRingDiscardWraps = sumRingDiscard * invN;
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

void OotPerf_RecordRdpStateDeduped(void) {
    oot::testing::PerfMetricsCollector::Instance().RecordRdpStateDeduped();
}

void OotPerf_RecordGpuStateBind(void) {
    oot::testing::PerfMetricsCollector::Instance().RecordGpuStateBind();
}

void OotPerf_RecordShaderCacheHit(void) {
    oot::testing::PerfMetricsCollector::Instance().RecordShaderCacheHit();
}

void OotPerf_RecordShaderSyncCompile(void) {
    oot::testing::PerfMetricsCollector::Instance().RecordShaderSyncCompile();
}

void OotPerf_RecordRingBufferDraw(int didDiscardWrap) {
    oot::testing::PerfMetricsCollector::Instance().RecordRingBufferDraw(didDiscardWrap != 0);
}

} // extern "C"
