#pragma once

#include <cstdint>

#include "gpu/M4Settings.h"

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;
struct ID3D11DepthStencilView;
struct ID3D11ShaderResourceView;

namespace oot::gpu {

struct M4PostStats {
    uint32_t sceneWidth = 0;
    uint32_t sceneHeight = 0;
    uint32_t sceneSamples = 0;
    uint32_t bloomLevels = 0;
    uint64_t compositesPreHud = 0;   // frames finished by the pre-HUD marker
    uint64_t compositesEndFrame = 0; // frames without marker (title, file select): exact passthrough
    uint64_t sceneCopies = 0;        // CopyFramebuffer reads of the scene while it was still HDR
    uint64_t targetCreations = 0;    // scene target (re)allocations (size or sample count changes)
    uint64_t aoPasses = 0;           // M4.4 GTAO passes run
};

// M4.1 scene pipeline (Direct3D 11). The game's 3D is drawn into an RGBA16F (+ D32 Reversed-Z) target owned here
// instead of the game framebuffer; at the pre-HUD marker it is MSAA-resolved, bloomed and tonemapped into the game
// framebuffer (RGBA8), where the HUD is then drawn untouched. The HDR values are stored in the N64's own display
// encoding (what the combiner outputs), so blending is identical to vanilla and a passthrough is exact.
class M4PostFx {
  public:
    static M4PostFx& Instance() noexcept;

    // d3dCompile: the D3DCompile entry point already loaded by the backend (pD3DCompile).
    bool Init(ID3D11Device* device, ID3D11DeviceContext* context, void* d3dCompile) noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] bool IsReady() const noexcept;

    // Start of frame: (re)creates the scene target for this size/sample count when settings.hdrScene.
    void BeginFrame(const M4RenderSettings& settings, uint32_t width, uint32_t height) noexcept;
    [[nodiscard]] bool SceneActive() const noexcept;

    ID3D11RenderTargetView* SceneRtv() const noexcept;
    ID3D11DepthStencilView* SceneDsv() const noexcept;
    void ClearScene(bool color, bool depth, float depthClearValue) noexcept;

    // Depth of the last 3D image (valid after the scene ended, until the next one starts drawing): used by the
    // game's pixel-depth queries (lens flares, Navi), which must not see the HUD's depth buffer.
    [[nodiscard]] bool HasSceneDepth() const noexcept;
    ID3D11ShaderResourceView* SceneDepthSrv() const noexcept;
    [[nodiscard]] uint32_t SceneSamples() const noexcept;

    // Ends the 3D scene and writes it into dst (RGBA8 game framebuffer, dstW x dstH):
    //   preHud = true : resolve -> bloom -> tonemap/CAS (as enabled) -> dst
    //   preHud = false: exact copy (no marker this frame)
    // The caller restores its own pipeline state afterwards.
    void FinishScene(ID3D11RenderTargetView* dst, uint32_t dstW, uint32_t dstH, bool preHud) noexcept;

    // CopyFramebuffer from the scene while it is still being drawn: copies src rect of the (resolved) scene into
    // the dst rect of dst (top-left origin pixel rects). Caller restores state.
    void CopySceneRegion(ID3D11RenderTargetView* dst, uint32_t dstW, uint32_t dstH, int srcX0, int srcY0, int srcX1,
                         int srcY1, int dstX0, int dstY0, int dstX1, int dstY1) noexcept;

    [[nodiscard]] M4PostStats Stats() const noexcept;

    // M4.4 GTAO: projection of the frame's 3D view (row-vector clip = view * P): P00 (aspect adjusted), P11,
    // P22, P32, P23, P33. Without it (no depth-writing 3D this frame) the AO pass is skipped.
    void SetProjection(const float p[6]) noexcept;

  private:
    M4PostFx() = default;
    struct Impl;
    Impl* mImpl = nullptr;
};

} // namespace oot::gpu
