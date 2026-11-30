#include "gpu/M4Emissive.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <mutex>
#include <set>

namespace oot::gpu {

namespace {

std::mutex g_mutex;
std::string g_context; // resource path of the texture being uploaded ("" = unknown)
EmissiveStats g_stats;
std::set<std::string> g_seen;

// Substrings of the lower-cased resource path. Exclusions win: they remove textures whose name contains a
// keyword but that are not light sources (torch stands and guards, fire-themed doors, Keese bodies...).
constexpr const char* kEffectKeywords[] = {
    "flame",        "fireball",      "magma",          "lava",           "spark",        "explosion",
    "lightning",    "glow",          "dropmagic",      "fairywing",      "gflashtex",    "ovl_magic_fire",
    "ovl_magic_wind", "ovl_magic_dark", "ovl_arrow_fire", "ovl_arrow_ice", "ovl_arrow_light", "ovl_oceff",
    "warpportal",   "timewarp",      "enliveninglight",
};
constexpr const char* kExcludeKeywords[] = {
    "firefly", "keese", "guard", "door", "lensflare", "fireproof", "shield", "tunic", "icon", "item_name",
    "circleglow", // sun lens-flare circles: screen-sized additive quads, boosting them veils the whole image
};
// Fire scenes whose lava / magma surfaces are plain scene textures.
constexpr const char* kLavaScenes[] = { "hidan", "spot17", "ddan", "fire_bs" };

std::string Lower(const std::string& s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return out;
}

bool ContainsAny(const std::string& s, const char* const* list, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (s.find(list[i]) != std::string::npos) {
            return true;
        }
    }
    return false;
}

// Lava: most texels saturated orange/yellow and bright.
bool LooksLikeLava(const uint8_t* rgba, uint32_t w, uint32_t h) {
    if (rgba == nullptr || w * h < 64) {
        return false;
    }
    const uint32_t n = w * h;
    const uint32_t step = std::max(1u, n / 4096);
    uint32_t total = 0, hot = 0;
    for (uint32_t i = 0; i < n; i += step) {
        const float r = rgba[i * 4 + 0] / 255.0f, g = rgba[i * 4 + 1] / 255.0f, b = rgba[i * 4 + 2] / 255.0f;
        const float mx = std::max(r, std::max(g, b)), mn = std::min(r, std::min(g, b));
        ++total;
        if (mx < 0.55f || mx <= 0.0f) {
            continue;
        }
        const float sat = (mx - mn) / mx;
        if (sat < 0.5f || mx != r) {
            continue; // red must dominate
        }
        const float hue = 60.0f * (g - b) / std::max(mx - mn, 1e-4f); // degrees, red sector
        if (hue >= 0.0f && hue <= 50.0f) {
            ++hot;
        }
    }
    return total > 0 && hot * 10 >= total * 6;
}

void Record(EmissiveClass cls, const std::string& path) {
    if (cls == EmissiveClass::None || cls == EmissiveClass::BlobShadow || path.empty() ||
        !g_seen.insert(path).second) {
        return;
    }
    if (cls == EmissiveClass::Effect) {
        ++g_stats.effectTextures;
    } else {
        ++g_stats.lavaTextures;
    }
    if (g_stats.samples.size() < 48) {
        g_stats.samples.push_back(std::string(cls == EmissiveClass::Lava ? "lava:" : "fx:") + path);
    }
}

} // namespace

void SetEmissiveUploadContext(const char* resourcePath) noexcept {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_context = resourcePath != nullptr ? resourcePath : "";
}

EmissiveClass ClassifyEmissivePath(const std::string& resourcePath) noexcept {
    if (resourcePath.empty()) {
        return EmissiveClass::None;
    }
    const std::string p = Lower(resourcePath);
    if (ContainsAny(p, kExcludeKeywords, std::size(kExcludeKeywords))) {
        return EmissiveClass::None;
    }
    if (ContainsAny(p, kEffectKeywords, std::size(kEffectKeywords))) {
        return EmissiveClass::Effect;
    }
    // "fire" alone is weak: the Fire Temple's own objects (switches, platforms) carry it in their names.
    if (p.find("fire") != std::string::npos && p.find("firetemple") == std::string::npos) {
        return EmissiveClass::Effect;
    }
    return EmissiveClass::None;
}

const std::string& GetUploadContextPath() noexcept {
    return g_context;
}

EmissiveClass ClassifyEmissiveUpload(const uint8_t* rgba, uint32_t width, uint32_t height) noexcept {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_context.empty()) {
        return EmissiveClass::None;
    }
    {
        const std::string p = Lower(g_context);
        if (p.find("circleshadowtex") != std::string::npos || p.find("footshadowtex") != std::string::npos ||
            p.find("horseshadowtex") != std::string::npos) {
            return EmissiveClass::BlobShadow;
        }
    }
    EmissiveClass cls = ClassifyEmissivePath(g_context);
    if (cls == EmissiveClass::None) {
        const std::string p = Lower(g_context);
        if (p.rfind("scenes/", 0) == 0 && ContainsAny(p, kLavaScenes, std::size(kLavaScenes)) &&
            LooksLikeLava(rgba, width, height)) {
            cls = EmissiveClass::Lava;
        }
    }
    Record(cls, g_context);
    return cls;
}

float EmissiveGainFor(EmissiveClass cls, float effectGain) noexcept {
    switch (cls) {
        case EmissiveClass::Effect:
            return std::max(1.0f, effectGain);
        case EmissiveClass::Lava:
            // Large surfaces: half the boost, so the bloom stays a glow instead of washing the room.
            return std::max(1.0f, 1.0f + 0.5f * (effectGain - 1.0f));
        case EmissiveClass::BlobShadow:
            return -1.0f;
        default:
            return 1.0f;
    }
}

EmissiveStats GetEmissiveStats() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_stats;
}

} // namespace oot::gpu
