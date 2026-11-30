#pragma once

#include <cstdint>
#include <vector>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11ShaderResourceView;
struct ID3D11SamplerState;

namespace oot::gpu {

// M4.2 real-time key-light shadow map (Direct3D 11).
// Fast3D draws in immediate mode, so the opaque 3D triangles of a frame are only known once they have been drawn.
// The world-space positions of every opaque, depth-writing 3D draw of frame N are recorded (casters) and rendered
// from the key light at the start of frame N + 1, before any scene draw: the forward shaders then sample a complete
// map. One frame of latency on moving casters (16 ms at 60 Hz); casters are dropped across scene / room cuts.
class M4ShadowMap {
  public:
    static M4ShadowMap& Instance() noexcept;

    bool Init(ID3D11Device* device, ID3D11DeviceContext* context, void* d3dCompile) noexcept;
    void Shutdown() noexcept;

    // Recording (during the frame).
    void BeginRecording() noexcept; // swaps: what was recorded becomes the casters of the next Render
    // Triangles whose first vertex has a light-set marker < -1.5 (no M4 lighting: skybox...) are skipped.
    void RecordTriangles(const float* vbo, uint32_t floatsPerVertex, uint32_t posOffset, uint32_t setOffset,
                         uint32_t vertexCount) noexcept;
    void DropCasters() noexcept;    // scene / room cut

    // Renders the recorded casters with lightViewProj (row-vector, row-major 4x4) into a resolution^2 depth map.
    // Leaves render targets / viewport / shaders unbound or changed: the caller restores its state.
    bool Render(const float lightViewProj[16], uint32_t resolution) noexcept;

    ID3D11ShaderResourceView* Srv() const noexcept;
    ID3D11SamplerState* CompareSampler() const noexcept;
    [[nodiscard]] uint32_t LastCasterTriangles() const noexcept;
    [[nodiscard]] uint32_t Resolution() const noexcept;

  private:
    M4ShadowMap() = default;
    struct Impl;
    Impl* mImpl = nullptr;
};

} // namespace oot::gpu
