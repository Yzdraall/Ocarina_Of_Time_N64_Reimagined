#pragma once

#include <cstdint>

namespace oot::gpu {

// Render settings of the M4 pipeline, resolved from the active hardware profile. The test harness (and later the
// menu) may override any of them; overrides survive profile switches until cleared. The renderer snapshots the
// resolved settings once per frame (at the start of Interpreter::Run) so a change never splits a frame.
struct M4RenderSettings {
    // M4.1
    bool reversedZ = true;          // D32_FLOAT Reversed-Z on every depth buffer (clear 0, GREATER)
    bool hdrScene = true;           // 3D drawn into an RGBA16F target, resolved/tonemapped before the HUD
    uint32_t sceneMsaa = 1;         // samples of the HDR scene target (1, 2, 4, 8)
    bool alphaToCoverage = false;   // texture-edge cutouts use A2C when sceneMsaa > 1
    uint32_t anisotropy = 1;        // hardware anisotropic filtering on 3D draws (1 = off), needs mips
    bool textureMips = false;       // full mip chain generated at texture upload
    bool bloom = false;             // selective bloom of HDR values (> bloomThreshold), pre-HUD
    float bloomThreshold = 1.35f;   // M4.5: only real highlights / emissives bloom
    float bloomIntensity = 0.35f;
    bool tonemap = false;           // identity up to tonemapKnee, AgX-like shoulder above
    float tonemapKnee = 0.8f;
    bool cas = false;               // contrast adaptive sharpening (pre-HUD)
    float casSharpness = 0.25f;
    float emissiveGain = 1.7f;      // HDR boost of emissive draws (flames, Navi, magic): what feeds the bloom
    // Decal (ZMODE_DEC) depth bias under Reversed-Z, in D3D11 units.
    int32_t decalDepthBias = 16;
    float decalSlopeBiasPer240p = 1.0f; // slope-scaled bias = this * renderTargetHeight / 240

    // M4.2 "remake" lighting. Every term is computed per pixel in the Fast3D pixel shader, before the colour
    // combiner, so the N64 2-cycle combiner itself is untouched (it only sees a better SHADE input).
    bool perPixelLighting = false;  // RSP directional lights re-evaluated per pixel on lit (actor) geometry
    bool hemiLight = false;         // sky/ground hemisphere + sun term on scenery (outdoors), from EnvLightSettings
    bool dynamicLights = false;     // per-pixel point lights (lightCtx + dedicated sources) on scenery and actors
    uint32_t maxPointLights = 8;    // 8 (Perf) / 32 (Ultra)
    float pointLightGain = 0.95f;    // HDR strength of point lights (> 1 feeds the bloom on bright surfaces)
    bool shadows = false;           // real-time sun / key-light shadow map
    uint32_t shadowResolution = 1024;
    bool shadowPoisson = false;     // false: PCF 3x3 (9 taps), true: Poisson disc 16 taps
    float shadowStrength = 0.65f;   // fraction of the key light removed in full shadow
    bool shadowDebug = false;       // dev view: lit 3D pixels show the shadow factor (white lit, black shadowed)
    bool exponentialFog = false;    // per-pixel exponential fog replacing the per-vertex linear N64 fog
    float fogDensity = 1.6f;        // exponential shaping of the N64 fog range
    bool filmicTonemap = false;     // mild S-curve + AgX shoulder instead of identity-below-knee

    // M4.3 PBR materials (runtime_assets/hd_overrides): normal / ORM / emissive maps on the 3D world.
    bool pbrMaterials = false;      // normal mapping, GGX specular, AO, emissive maps (needs the lighting path)
    bool hdAlbedo = false;          // HD albedo replaces the decoded N64 texture when sizes are compatible
    float specularGain = 0.6f;      // GGX specular strength (display-referred)

    // M4.5 lookdev
    float normalStrength = 0.45f;   // normal-map perturbation strength (low-res N64 stone reads as noise above)
    float specularMax = 0.45f;      // soft ceiling of the GGX highlight before bloom (no white-hot shields)
    float keyLightMaxElevation = 0.77f; // sin(max key-light elevation ~50 deg): readable cast shadows at noon
    float outdoorTint = 0.12f;      // warm sun / cool shadow split of the outdoor key light
    bool waterRipple = true;        // animated ripples on the water texture UVs, bluish bounce near water

    // M4.4
    bool water = false;             // remake water: ripples, Fresnel sky reflection, sun glints, caustics below
    bool gtao = false;              // ground-truth-style ambient occlusion from the scene depth (pre-HUD)
    float gtaoRadius = 40.0f;       // world units (Link is ~50 tall as a child)
    float gtaoStrength = 0.8f;
    bool bgBicubic = false;         // pre-rendered backgrounds (BgJpeg) and skyboxes sampled bicubic, HD overrides

    // Test hooks: never enabled by a profile.
    bool testHudBackdrop = false;   // at the pre-HUD marker the 3D image is replaced by a constant colour
};

M4RenderSettings GetM4Settings() noexcept;
void SetM4Overrides(const M4RenderSettings& settings) noexcept; // replaces the profile values until cleared
void ClearM4Overrides() noexcept;
bool HasM4Overrides() noexcept;
M4RenderSettings DefaultM4SettingsForActiveProfile() noexcept;
void ApplyM4EnvOverrides(M4RenderSettings& settings) noexcept; // OOT_M4 environment variable

} // namespace oot::gpu
