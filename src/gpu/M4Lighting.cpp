#include "gpu/M4Lighting.h"

#include "gpu/M4Settings.h"

#include <atomic>
#include <cstring>
#include <mutex>

namespace {
std::mutex g_mutex;
OotM4FrameLighting g_lighting{};
std::atomic<int> g_backendPointLights{0};
} // namespace

extern "C" void OotM4_SetFrameLighting(const OotM4FrameLighting* lighting) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (lighting != nullptr) {
        g_lighting = *lighting;
    } else {
        g_lighting = OotM4FrameLighting{};
    }
}

extern "C" void OotM4_ClearFrameLighting(void) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_lighting.valid = 0;
}

extern "C" int OotM4_DynamicLightsActive(void) {
    // Only when the renderer really evaluates point lights per pixel this frame (programs built with M4 lighting,
    // setting on): otherwise actors keep the vanilla RSP binding.
    return g_backendPointLights.load(std::memory_order_relaxed);
}

namespace oot::gpu {
void SetBackendPointLightsActive(bool active) noexcept {
    g_backendPointLights.store(active ? 1 : 0, std::memory_order_relaxed);
}

bool GetFrameLighting(OotM4FrameLighting& out) noexcept {
    std::lock_guard<std::mutex> lock(g_mutex);
    out = g_lighting;
    return g_lighting.valid != 0;
}
} // namespace oot::gpu
