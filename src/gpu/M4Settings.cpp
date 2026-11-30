#include "gpu/M4Settings.h"

#include "core/HardwareProfiles.h"

#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

namespace oot::gpu {

namespace {
std::mutex g_mutex;
bool g_hasOverrides = false;
M4RenderSettings g_overrides{};
} // namespace

M4RenderSettings DefaultM4SettingsForActiveProfile() noexcept {
    using namespace oot::core;
    const HardwareProfileConfig cfg = GetActiveProfileConfig();
    const RenderPassToggles toggles = GetRenderPassToggles();

    M4RenderSettings s{};
    s.reversedZ = toggles.hdrRgba16fReversedZ && cfg.enableReversedZ;
    s.hdrScene = toggles.hdrRgba16fReversedZ && cfg.enableHdrSceneTarget;
    s.sceneMsaa = (s.hdrScene && cfg.aaMode != AntiAliasingMode::Off) ? static_cast<uint32_t>(cfg.aaMode) : 1u;
    s.alphaToCoverage = s.sceneMsaa > 1 && cfg.enableAlphaToCoverage && toggles.msaaAlphaToCoverage;
    s.anisotropy = toggles.anisotropicAnd3Point ? cfg.anisotropicMaxSamples : 1u;
    s.textureMips = s.anisotropy > 1;
    s.tonemap = s.hdrScene && toggles.tonemapping && cfg.tonemap != TonemapOperator::None;
    s.bloom = s.tonemap;
    s.cas = s.hdrScene && cfg.id == HardwareProfileId::Ultra;
    // M4.2: the remake lighting needs the HDR scene (point lights and the sun go above 1.0).
    s.perPixelLighting = s.hdrScene && toggles.perPixelLighting;
    s.hemiLight = s.perPixelLighting;
    s.dynamicLights = s.hdrScene && toggles.dynamicPointLights && cfg.maxDynamicPointLights > 0;
    s.maxPointLights = cfg.maxDynamicPointLights;
    s.shadows = s.hdrScene && toggles.shadowMapping && cfg.shadowMapResolution > 0;
    s.shadowResolution = cfg.shadowMapResolution;
    s.shadowPoisson = cfg.enableShadowPcf;
    s.exponentialFog = s.hdrScene && toggles.atmosphericFog;
    s.filmicTonemap = s.tonemap;
    s.pbrMaterials = s.perPixelLighting;
    s.hdAlbedo = s.pbrMaterials;
    s.water = s.perPixelLighting;
    s.gtao = s.hdrScene && s.reversedZ && toggles.gtao;
    s.bgBicubic = s.hdrScene && toggles.bgJpegBicubic;
    return s;
}

// OOT_M4="key=value,..." adjusts the profile values (testing and A/B captures without a rebuild).
// Keys: rz, hdr, msaa, a2c, aniso, mips, bloom, tonemap, cas, knee, threshold, intensity, emissive, backdrop,
// light, hemi, dyn, points, pointgain, shadows, shadowres, poisson, shadowk, shadowdbg, fog, fogk, filmic,
// pbr, hdalbedo, spec, water, gtao, gtaor, gtaok, bicubic.
void ApplyM4EnvOverrides(M4RenderSettings& s) noexcept {
    static const std::string env = [] {
        const char* v = std::getenv("OOT_M4");
        return std::string(v != nullptr ? v : "");
    }();
    size_t pos = 0;
    while (pos < env.size()) {
        size_t end = env.find(',', pos);
        if (end == std::string::npos) {
            end = env.size();
        }
        const std::string item = env.substr(pos, end - pos);
        pos = end + 1;
        const size_t eq = item.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string k = item.substr(0, eq);
        const double v = std::atof(item.c_str() + eq + 1);
        const bool b = v != 0.0;
        if (k == "rz") s.reversedZ = b;
        else if (k == "hdr") s.hdrScene = b;
        else if (k == "msaa") s.sceneMsaa = static_cast<uint32_t>(v < 1.0 ? 1.0 : v);
        else if (k == "a2c") s.alphaToCoverage = b;
        else if (k == "aniso") s.anisotropy = static_cast<uint32_t>(v < 1.0 ? 1.0 : v);
        else if (k == "mips") s.textureMips = b;
        else if (k == "bloom") s.bloom = b;
        else if (k == "tonemap") s.tonemap = b;
        else if (k == "cas") s.cas = b;
        else if (k == "knee") s.tonemapKnee = static_cast<float>(v);
        else if (k == "threshold") s.bloomThreshold = static_cast<float>(v);
        else if (k == "intensity") s.bloomIntensity = static_cast<float>(v);
        else if (k == "emissive") s.emissiveGain = static_cast<float>(v);
        else if (k == "backdrop") s.testHudBackdrop = b;
        else if (k == "light") s.perPixelLighting = b;
        else if (k == "hemi") s.hemiLight = b;
        else if (k == "dyn") s.dynamicLights = b;
        else if (k == "points") s.maxPointLights = static_cast<uint32_t>(v < 0.0 ? 0.0 : (v > 32.0 ? 32.0 : v));
        else if (k == "pointgain") s.pointLightGain = static_cast<float>(v);
        else if (k == "shadows") s.shadows = b;
        else if (k == "shadowres") s.shadowResolution = static_cast<uint32_t>(v < 256.0 ? 256.0 : v);
        else if (k == "poisson") s.shadowPoisson = b;
        else if (k == "shadowk") s.shadowStrength = static_cast<float>(v);
        else if (k == "shadowdbg") s.shadowDebug = v != 0.0;
        else if (k == "fog") s.exponentialFog = b;
        else if (k == "fogk") s.fogDensity = static_cast<float>(v);
        else if (k == "filmic") s.filmicTonemap = b;
        else if (k == "pbr") s.pbrMaterials = b;
        else if (k == "hdalbedo") s.hdAlbedo = b;
        else if (k == "spec") s.specularGain = static_cast<float>(v);
        else if (k == "water") s.water = b;
        else if (k == "nstr") s.normalStrength = static_cast<float>(v);
        else if (k == "specmax") s.specularMax = static_cast<float>(v);
        else if (k == "keyelev") s.keyLightMaxElevation = static_cast<float>(v);
        else if (k == "tint") s.outdoorTint = static_cast<float>(v);
        else if (k == "ripple") s.waterRipple = b;
        else if (k == "gtao") s.gtao = b;
        else if (k == "gtaor") s.gtaoRadius = static_cast<float>(v);
        else if (k == "gtaok") s.gtaoStrength = static_cast<float>(v);
        else if (k == "bicubic") s.bgBicubic = b;
    }
}

M4RenderSettings GetM4Settings() noexcept {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_hasOverrides) {
            return g_overrides;
        }
    }
    M4RenderSettings s = DefaultM4SettingsForActiveProfile();
    ApplyM4EnvOverrides(s);
    return s;
}

void SetM4Overrides(const M4RenderSettings& settings) noexcept {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_overrides = settings;
    g_hasOverrides = true;
}

void ClearM4Overrides() noexcept {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_hasOverrides = false;
}

bool HasM4Overrides() noexcept {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_hasOverrides;
}

} // namespace oot::gpu
