#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace oot::gpu {

// M4.3 PBR material overrides (runtime_assets/hd_overrides/manifest.json, written by tools/hd_asset_pipeline).
// Each entry maps a normalised o2r texture resource path to DDS maps: HD albedo, tangent-space normal
// (DirectX, Y down), ORM (R roughness, G metallic, B cavity / AO) and optionally emissive. Map paths are relative to
// the hd_overrides directory (the "dds/" sub-directory included). The pack is never regenerated at runtime.
struct MaterialEntry {
    std::string category; // stone, wood, grass, metal, water, emissive, character, bgjpeg, generic
    std::string albedo;   // absolute paths ("" = absent)
    std::string normal;
    std::string orm;
    std::string emissive;
};

// Strips the "__OTR__" prefix and leading slashes, turns '\' into '/'.
std::string NormalizeResourcePath(const std::string& path);

// Loads the manifest once (thread-safe, lazy). Search order: OOT_HD_OVERRIDES env var (directory), then
// hd_overrides/ and runtime_assets/hd_overrides/ from the working directory and its parents. False when absent.
bool EnsureMaterialManifest() noexcept;
[[nodiscard]] size_t MaterialCount() noexcept;
[[nodiscard]] const std::string& MaterialRoot() noexcept;

// nullptr when the texture has no override. Exact match first, then case-insensitive.
const MaterialEntry* FindMaterial(const std::string& resourcePath) noexcept;

// Minimal DDS reader: DX10 header (RGBA8 UNORM / UNORM_SRGB, BC1/BC3/BC5/BC7 and their sRGB variants) and the
// legacy DXT1/DXT5/RGBA8 headers. dxgiFormat is returned as written; data holds every mip of the first slice.
struct DdsImage {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t mipCount = 0;
    uint32_t dxgiFormat = 0;
    std::vector<uint8_t> data;
    struct Level {
        size_t offset;
        uint32_t rowPitch;
        uint32_t slicePitch;
    };
    std::vector<Level> levels;
};
bool LoadDds(const std::string& path, DdsImage& out, std::string* error = nullptr) noexcept;
bool ParseDds(const uint8_t* bytes, size_t size, DdsImage& out, std::string* error = nullptr) noexcept;
// Same bits read without the sRGB decode (the Fast3D shaders work on display-encoded values).
uint32_t DdsLinearViewFormat(uint32_t dxgiFormat) noexcept;

struct MaterialStats {
    uint32_t manifestEntries = 0;
    uint32_t texturesMatched = 0;  // uploads that found an entry
    uint32_t albedoReplaced = 0;   // HD albedo actually used
    uint32_t albedoRejected = 0;   // entry found but size / aspect mismatch with the decoded texture
    uint32_t loadFailures = 0;     // missing / unreadable DDS
    uint32_t albedoKeptMod = 0;    // M4.5: loaded texture already >= the HD albedo (mod pack): kept
    uint32_t bgReplaced = 0;       // M4.4 HD pre-rendered backgrounds used
    uint64_t bgDraws = 0;          // M4.4 draws sampled bicubic (BgJpeg / skybox)
    uint64_t pbrDraws = 0;         // draw calls with a PBR material bound (normal / ORM)
    uint64_t draws3d = 0;          // lit 3D draw calls (denominator)
    std::vector<std::string> samples;
};
MaterialStats& GetMaterialStats() noexcept;

} // namespace oot::gpu
