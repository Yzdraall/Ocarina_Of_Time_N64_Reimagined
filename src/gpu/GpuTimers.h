#pragma once

#include <cstdint>

struct ID3D11Device;
struct ID3D11DeviceContext;

namespace oot::gpu {

// Points of a frame timed on the GPU timeline. A frame is split into three consecutive spans:
//   scene3d = FrameBegin -> PostBegin   (everything drawn before the pre-HUD marker)
//   post    = PostBegin  -> HudBegin    (MSAA resolve, bloom, tonemap)
//   hud     = HudBegin   -> FrameEnd    (Interface_Draw, KaleidoScope, ImGui-free game overlay)
// When a frame has no pre-HUD marker (title screen, file select), PostBegin/HudBegin are stamped at the end of
// the frame together with FrameEnd, so scene3d carries the whole frame and post/hud are ~0.
enum class GpuMark : uint8_t {
    FrameBegin = 0,
    PostBegin = 1,
    HudBegin = 2,
    FrameEnd = 3,
    Count = 4,
};

struct GpuFrameTimings {
    bool valid = false;
    double totalMs = 0.0;
    double scene3dMs = 0.0;
    double postMs = 0.0;
    double hudMs = 0.0;
};

// D3D11 timestamp queries in a ring of kLatency frames: results are read kLatency-1 frames later without ever
// stalling the CPU (GetData with DONOTFLUSH). The last resolved frame is exposed to PerfMetrics.
class GpuTimers {
  public:
    static GpuTimers& Instance() noexcept;

    void Init(ID3D11Device* device, ID3D11DeviceContext* context) noexcept;
    void Shutdown() noexcept;

    void BeginFrame() noexcept;
    void Mark(GpuMark mark) noexcept;
    void EndFrame() noexcept;

    [[nodiscard]] GpuFrameTimings Latest() const noexcept;
    [[nodiscard]] bool IsAvailable() const noexcept;

  private:
    GpuTimers() = default;
    void CollectReady() noexcept;

    struct Impl;
    Impl* mImpl = nullptr;
};

} // namespace oot::gpu
