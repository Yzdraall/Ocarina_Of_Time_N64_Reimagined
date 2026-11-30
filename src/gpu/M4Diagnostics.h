#pragma once

#include <cstdint>

namespace oot::gpu {

// Live renderer objects, sampled by the leak test between the two room cycles: a steady state must not keep
// growing any of them.
struct M4LiveResources {
    bool valid = false;
    uint32_t textures = 0;          // texture slots holding a GPU texture
    uint64_t textureBytes = 0;      // their size, mip chains included
    uint32_t samplers = 0;          // sampler states (vanilla + M4 anisotropic)
    uint32_t shaderPrograms = 0;
    uint32_t framebuffers = 0;
    uint64_t gpuLocalBytes = 0;     // DXGI video memory usage of the process (local segment)
    uint64_t gpuNonLocalBytes = 0;  // (non-local / shared segment)
};

} // namespace oot::gpu
