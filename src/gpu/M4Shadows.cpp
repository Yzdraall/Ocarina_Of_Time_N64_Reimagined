#include "gpu/M4Shadows.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace oot::gpu {

namespace {

constexpr const char* kShadowHlsl = R"(
cbuffer ShadowCB : register(b0) {
    row_major float4x4 lightViewProj;
};
float4 VSShadow(float3 pos : POSITION) : SV_Position {
    return mul(float4(pos, 1.0), lightViewProj);
}
)";

// Hard cap on recorded caster vertices per frame (~2.4 MB): OoT frames draw 10k - 60k opaque vertices.
constexpr uint32_t kMaxCasterVertices = 200000;

} // namespace

struct M4ShadowMap::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11Buffer> vb;
    uint32_t vbCapacity = 0;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11DepthStencilState> depthLess;
    ComPtr<ID3D11SamplerState> cmpSampler;
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11ShaderResourceView> srv;
    uint32_t resolution = 0;
    std::vector<float> recording; // xyz per vertex, frame being drawn
    std::vector<float> casters;   // xyz per vertex, previous frame
    uint32_t lastTriangles = 0;
    bool ready = false;

    bool EnsureTarget(uint32_t res) {
        if (tex && resolution == res) {
            return true;
        }
        tex.Reset();
        dsv.Reset();
        srv.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = td.Height = res;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R32_TYPELESS;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&td, nullptr, tex.GetAddressOf()))) {
            return false;
        }
        D3D11_DEPTH_STENCIL_VIEW_DESC dd{};
        dd.Format = DXGI_FORMAT_D32_FLOAT;
        dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = DXGI_FORMAT_R32_FLOAT;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MipLevels = 1;
        if (FAILED(device->CreateDepthStencilView(tex.Get(), &dd, dsv.GetAddressOf())) ||
            FAILED(device->CreateShaderResourceView(tex.Get(), &sd, srv.GetAddressOf()))) {
            return false;
        }
        resolution = res;
        return true;
    }
};

M4ShadowMap& M4ShadowMap::Instance() noexcept {
    static M4ShadowMap s;
    return s;
}

bool M4ShadowMap::Init(ID3D11Device* device, ID3D11DeviceContext* context, void* d3dCompile) noexcept {
    if (mImpl == nullptr) {
        mImpl = new Impl();
    }
    Impl& s = *mImpl;
    s.device = device;
    s.ctx = context;
    auto compile = reinterpret_cast<pD3DCompile>(d3dCompile);
    if (compile == nullptr) {
        return false;
    }
    ComPtr<ID3DBlob> blob, err;
    if (FAILED(compile(kShadowHlsl, std::strlen(kShadowHlsl), "m4_shadow", nullptr, nullptr, "VSShadow", "vs_4_0",
                       D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, blob.GetAddressOf(), err.GetAddressOf()))) {
        return false;
    }
    if (FAILED(device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr,
                                          s.vs.GetAddressOf()))) {
        return false;
    }
    const D3D11_INPUT_ELEMENT_DESC ied[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    if (FAILED(device->CreateInputLayout(ied, 1, blob->GetBufferPointer(), blob->GetBufferSize(),
                                         s.layout.GetAddressOf()))) {
        return false;
    }
    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = 64;
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateBuffer(&cbd, nullptr, s.cb.GetAddressOf()))) {
        return false;
    }
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE; // N64 geometry has no consistent winding
    rd.DepthBias = 64;
    rd.SlopeScaledDepthBias = 2.0f;
    rd.DepthClipEnable = FALSE;    // casters behind the near plane of the light box still cast (pancaking)
    if (FAILED(device->CreateRasterizerState(&rd, s.raster.GetAddressOf()))) {
        return false;
    }
    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = TRUE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dsd.DepthFunc = D3D11_COMPARISON_LESS;
    if (FAILED(device->CreateDepthStencilState(&dsd, s.depthLess.GetAddressOf()))) {
        return false;
    }
    D3D11_SAMPLER_DESC smp{};
    smp.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT; // hardware 2x2 PCF per tap
    smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
    smp.BorderColor[0] = smp.BorderColor[1] = smp.BorderColor[2] = smp.BorderColor[3] = 1.0f;
    smp.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
    smp.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device->CreateSamplerState(&smp, s.cmpSampler.GetAddressOf()))) {
        return false;
    }
    s.recording.reserve(60000 * 3);
    s.casters.reserve(60000 * 3);
    s.ready = true;
    return true;
}

void M4ShadowMap::Shutdown() noexcept {
    delete mImpl;
    mImpl = nullptr;
}

void M4ShadowMap::BeginRecording() noexcept {
    if (mImpl == nullptr) {
        return;
    }
    mImpl->casters.swap(mImpl->recording);
    mImpl->recording.clear();
}

void M4ShadowMap::DropCasters() noexcept {
    if (mImpl != nullptr) {
        mImpl->casters.clear();
        mImpl->recording.clear();
    }
}

void M4ShadowMap::RecordTriangles(const float* vbo, uint32_t floatsPerVertex, uint32_t posOffset, uint32_t setOffset,
                                  uint32_t vertexCount) noexcept {
    if (mImpl == nullptr || !mImpl->ready) {
        return;
    }
    auto& r = mImpl->recording;
    for (uint32_t t = 0; t + 2 < vertexCount; t += 3) {
        if (r.size() / 3 + 3 > kMaxCasterVertices) {
            return;
        }
        if (vbo[(size_t)t * floatsPerVertex + setOffset] < -1.5f) {
            continue;
        }
        for (uint32_t k = 0; k < 3; ++k) {
            const float* p = vbo + (size_t)(t + k) * floatsPerVertex + posOffset;
            r.push_back(p[0]);
            r.push_back(p[1]);
            r.push_back(p[2]);
        }
    }
}

bool M4ShadowMap::Render(const float lightViewProj[16], uint32_t resolution) noexcept {
    if (mImpl == nullptr || !mImpl->ready || !mImpl->EnsureTarget(resolution)) {
        return false;
    }
    Impl& s = *mImpl;
    auto* ctx = s.ctx.Get();
    ID3D11ShaderResourceView* nullSrv[1] = { nullptr };
    ctx->PSSetShaderResources(9, 1, nullSrv); // the map is about to be written
    ctx->OMSetRenderTargets(0, nullptr, s.dsv.Get());
    ctx->ClearDepthStencilView(s.dsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    const uint32_t verts = (uint32_t)(s.casters.size() / 3);
    s.lastTriangles = verts / 3;
    if (verts == 0) {
        return true;
    }
    const uint32_t bytes = verts * 12;
    if (s.vbCapacity < bytes) {
        s.vb.Reset();
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = std::max<uint32_t>(bytes, 512 * 1024);
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(s.device->CreateBuffer(&bd, nullptr, s.vb.GetAddressOf()))) {
            s.vbCapacity = 0;
            return false;
        }
        s.vbCapacity = bd.ByteWidth;
    }
    D3D11_MAPPED_SUBRESOURCE ms{};
    if (FAILED(ctx->Map(s.vb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        return false;
    }
    std::memcpy(ms.pData, s.casters.data(), bytes);
    ctx->Unmap(s.vb.Get(), 0);
    if (SUCCEEDED(ctx->Map(s.cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        std::memcpy(ms.pData, lightViewProj, 64);
        ctx->Unmap(s.cb.Get(), 0);
    }
    D3D11_VIEWPORT vp{ 0.0f, 0.0f, (float)resolution, (float)resolution, 0.0f, 1.0f };
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(s.raster.Get());
    ctx->OMSetDepthStencilState(s.depthLess.Get(), 0);
    ctx->IASetInputLayout(s.layout.Get());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const UINT stride = 12, offset = 0;
    ctx->IASetVertexBuffers(0, 1, s.vb.GetAddressOf(), &stride, &offset);
    ctx->VSSetShader(s.vs.Get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, s.cb.GetAddressOf());
    ctx->PSSetShader(nullptr, nullptr, 0);
    ctx->Draw(verts, 0);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    return true;
}

ID3D11ShaderResourceView* M4ShadowMap::Srv() const noexcept {
    return mImpl ? mImpl->srv.Get() : nullptr;
}
ID3D11SamplerState* M4ShadowMap::CompareSampler() const noexcept {
    return mImpl ? mImpl->cmpSampler.Get() : nullptr;
}
uint32_t M4ShadowMap::LastCasterTriangles() const noexcept {
    return mImpl ? mImpl->lastTriangles : 0;
}
uint32_t M4ShadowMap::Resolution() const noexcept {
    return mImpl ? mImpl->resolution : 0;
}

} // namespace oot::gpu
