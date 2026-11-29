#pragma once

#include <cstdint>

namespace oot::core {

enum class HardwareProfileId : uint8_t {
    Perf = 0,
    Ultra = 1,
};

enum class AntiAliasingMode : uint8_t {
    Off = 0,
    MSAA2x = 2,
    MSAA4x = 4,
    MSAA8x = 8,
};

enum class TonemapOperator : uint8_t {
    None = 0,
    ACES = 1,
    AgX = 2,
};

struct RenderPassToggles {
    bool hdrRgba16fReversedZ = true;
    bool perPixelLighting = true;
    bool dynamicPointLights = true;
    bool shadowMapping = true;
    bool atmosphericFog = true;
    bool gtao = true;
    bool tonemapping = true;
    bool msaaAlphaToCoverage = true;
    bool anisotropicAnd3Point = true;
    bool bgJpegBicubic = true;
};

struct HardwareProfileConfig {
    HardwareProfileId id = HardwareProfileId::Perf;
    const char* name = "Profile_Perf";
    uint32_t targetFps = 60;
    uint32_t maxDynamicPointLights = 8;
    uint32_t shadowMapResolution = 1024;
    uint32_t shadowCascadeCount = 1;
    uint32_t anisotropicMaxSamples = 16;
    AntiAliasingMode aaMode = AntiAliasingMode::MSAA4x;
    TonemapOperator tonemap = TonemapOperator::AgX;
    bool enableGtao = false;
    bool enableAlphaToCoverage = true;
    bool enableShadowPcf = false;
    bool enableHdrSceneTarget = true;
    bool enableReversedZ = true;
    bool forceHighLodModels = true;
};

const HardwareProfileConfig& GetProfilePreset(HardwareProfileId id) noexcept;

HardwareProfileId GetActiveProfileId() noexcept;
void SetActiveProfile(HardwareProfileId id) noexcept;
HardwareProfileId ToggleActiveProfile() noexcept;

HardwareProfileConfig GetActiveProfileConfig() noexcept;

RenderPassToggles GetRenderPassToggles() noexcept;
void SetRenderPassToggles(const RenderPassToggles& toggles) noexcept;
void ResetRenderPassTogglesToProfileDefaults() noexcept;

} // namespace oot::core
