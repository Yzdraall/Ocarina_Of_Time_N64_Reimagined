#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace oot::gpu {

// Selective emissive gain (M4.1). Only light sources get an HDR boost, which is what feeds the bloom (threshold
// > 1.0): fire and torch flames, lava, magma, sparks, explosions, lightning, Navi / fairies, magic and arrow
// spells. Classification happens once per texture upload, from the texture's resource path and, for lava (scene
// textures without a meaningful name), from its colours inside the fire scenes.
// BlobShadow: the vanilla round / foot shadows, hidden by the renderer where the real-time shadow map covers.
enum class EmissiveClass : uint8_t { None = 0, Effect, Lava, BlobShadow };

// The interpreter sets the resource path of the texture being decoded around its upload (nullptr = unknown).
void SetEmissiveUploadContext(const char* resourcePath) noexcept;
// Resource path of the upload in progress ("" = unknown); also used by the PBR material lookup (M4.3).
const std::string& GetUploadContextPath() noexcept;

// Called by the backend with the decoded texels of the upload in progress.
EmissiveClass ClassifyEmissiveUpload(const uint8_t* rgba, uint32_t width, uint32_t height) noexcept;
EmissiveClass ClassifyEmissivePath(const std::string& resourcePath) noexcept; // name rules only (tests)

// Gain applied to a draw of that class (1 = none). BlobShadow returns -1 (a marker, not a gain).
float EmissiveGainFor(EmissiveClass cls, float effectGain) noexcept;

struct EmissiveStats {
    uint32_t effectTextures = 0;
    uint32_t lavaTextures = 0;
    std::vector<std::string> samples; // first tagged resource paths (diagnostics)
};
EmissiveStats GetEmissiveStats();

} // namespace oot::gpu
