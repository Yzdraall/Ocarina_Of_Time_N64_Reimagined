#include "core/HardwareProfiles.h"

#include <atomic>
#include <mutex>

namespace oot::core {

namespace {

constexpr HardwareProfileConfig kPerfPreset{
    /*id=*/HardwareProfileId::Perf,
    /*name=*/"Profile_Perf",
    /*targetFps=*/60,
    /*maxDynamicPointLights=*/8,
    /*shadowMapResolution=*/1024,
    /*shadowCascadeCount=*/1,
    /*anisotropicMaxSamples=*/16,
    /*aaMode=*/AntiAliasingMode::MSAA4x,
    /*tonemap=*/TonemapOperator::AgX,
    // M4.4: half-resolution GTAO measured at 7.9-9.0 ms avg frame in Perf (< 14 ms budget) -> enabled.
    /*enableGtao=*/true,
    /*enableAlphaToCoverage=*/true,
    /*enableShadowPcf=*/false,
    /*enableHdrSceneTarget=*/true,
    /*enableReversedZ=*/true,
    /*forceHighLodModels=*/true,
};

constexpr HardwareProfileConfig kUltraPreset{
    /*id=*/HardwareProfileId::Ultra,
    /*name=*/"Profile_Ultra",
    /*targetFps=*/120,
    /*maxDynamicPointLights=*/32,
    /*shadowMapResolution=*/2048,
    /*shadowCascadeCount=*/2,
    /*anisotropicMaxSamples=*/16,
    /*aaMode=*/AntiAliasingMode::MSAA8x,
    /*tonemap=*/TonemapOperator::AgX,
    /*enableGtao=*/true,
    /*enableAlphaToCoverage=*/true,
    /*enableShadowPcf=*/true,
    /*enableHdrSceneTarget=*/true,
    /*enableReversedZ=*/true,
    /*forceHighLodModels=*/true,
};

std::atomic<uint8_t> g_activeProfileId{static_cast<uint8_t>(HardwareProfileId::Perf)};
std::mutex g_togglesMutex;
RenderPassToggles g_passToggles{};

RenderPassToggles DefaultTogglesForProfile(HardwareProfileId id) noexcept {
    const HardwareProfileConfig& cfg = GetProfilePreset(id);
    RenderPassToggles t{};
    t.hdrRgba16fReversedZ = cfg.enableHdrSceneTarget && cfg.enableReversedZ;
    t.perPixelLighting = true;
    t.dynamicPointLights = cfg.maxDynamicPointLights > 0;
    t.shadowMapping = cfg.shadowMapResolution > 0;
    t.atmosphericFog = true;
    t.gtao = cfg.enableGtao;
    t.tonemapping = cfg.tonemap != TonemapOperator::None;
    t.msaaAlphaToCoverage = (cfg.aaMode != AntiAliasingMode::Off) && cfg.enableAlphaToCoverage;
    t.anisotropicAnd3Point = cfg.anisotropicMaxSamples > 1;
    t.bgJpegBicubic = true;
    return t;
}

} // namespace

const HardwareProfileConfig& GetProfilePreset(HardwareProfileId id) noexcept {
    return (id == HardwareProfileId::Ultra) ? kUltraPreset : kPerfPreset;
}

HardwareProfileId GetActiveProfileId() noexcept {
    return static_cast<HardwareProfileId>(g_activeProfileId.load(std::memory_order_acquire));
}

void SetActiveProfile(HardwareProfileId id) noexcept {
    g_activeProfileId.store(static_cast<uint8_t>(id), std::memory_order_release);
    std::lock_guard<std::mutex> lock(g_togglesMutex);
    g_passToggles = DefaultTogglesForProfile(id);
}

HardwareProfileId ToggleActiveProfile() noexcept {
    const HardwareProfileId current = GetActiveProfileId();
    const HardwareProfileId next =
        (current == HardwareProfileId::Perf) ? HardwareProfileId::Ultra : HardwareProfileId::Perf;
    SetActiveProfile(next);
    return next;
}

HardwareProfileConfig GetActiveProfileConfig() noexcept {
    return GetProfilePreset(GetActiveProfileId());
}

RenderPassToggles GetRenderPassToggles() noexcept {
    std::lock_guard<std::mutex> lock(g_togglesMutex);
    return g_passToggles;
}

void SetRenderPassToggles(const RenderPassToggles& toggles) noexcept {
    std::lock_guard<std::mutex> lock(g_togglesMutex);
    g_passToggles = toggles;
}

void ResetRenderPassTogglesToProfileDefaults() noexcept {
    const HardwareProfileId id = GetActiveProfileId();
    std::lock_guard<std::mutex> lock(g_togglesMutex);
    g_passToggles = DefaultTogglesForProfile(id);
}

} // namespace oot::core
