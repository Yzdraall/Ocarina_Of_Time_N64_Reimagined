#include "gpu/M4PostFx.h"
#include "gpu/GpuTimers.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace oot::gpu {

namespace {

// Scene values are in the N64 display encoding (what the combiner writes). Bloom is accumulated in linear light
// (gamma 2.2), the shoulder is applied on the display value so everything below the knee is left untouched.
constexpr const char* kPostHlsl = R"(
cbuffer PostCB : register(b0) {
    float4 srcRect;   // xy: uv origin, zw: uv size (copy pass)
    float2 srcTexel;  // 1 / size of the texture sampled by this pass
    float threshold;  // bloom threshold, linear light
    float intensity;  // bloom strength
    float knee;       // tonemap: identity below, shoulder above (display value)
    float casSharp;   // 0..1
    uint flags;       // 1 bloom, 2 tonemap, 4 cas, 8 backdrop, 16 filmic S-curve, 32 ambient occlusion
    float pad0;
    float4 backdrop;
    float4 proj;      // P00, P11, P22, P32 (view -> clip, row vectors)
    float4 proj2;     // P23, P33, AO radius (world units), AO strength
    float4 aoTexel;   // full-resolution scene: 1 / width, 1 / height, width, height
    float4 aoInfo;    // AO target texel (x, y), reversed-Z (1) / forward depth (0), unused
};
Texture2D<float> gDepth : register(t2);
Texture2DMS<float> gDepthMS : register(t3);
Texture2D<float> gAo : register(t4);
Texture2D gSrc : register(t0);
Texture2D gBloom : register(t1);
SamplerState gLinear : register(s0);
SamplerState gPoint : register(s1);

struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

VSOut VSFull(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    o.uv = uv;
    return o;
}

// Scene values are clamped (NaN -> 0 through max, overflow to 32) before linearisation: one Inf texel in the
// 16-bit float scene would otherwise spread over the whole bloom chain and turn the frame black.
float3 Sanitize(float3 c) { return min(max(c, 0.0), 32.0); }
float3 ToLin(float3 c) { return pow(Sanitize(c), 2.2); }
float3 ToDisp(float3 c) { return pow(max(c, 0.0), 1.0 / 2.2); }
float Max3(float3 c) { return max(c.r, max(c.g, c.b)); }

// Full res scene -> half res: 4 bilinear taps (4x4 box), keeps only light above the threshold. Vanilla content
// never exceeds 1.0, so with threshold >= 1 only HDR (emissive) pixels bloom.
float4 PSPrefilter(VSOut i) : SV_Target {
    float2 d = srcTexel;
    float3 c = ToLin(gSrc.SampleLevel(gLinear, i.uv + float2(-d.x, -d.y), 0).rgb);
    c += ToLin(gSrc.SampleLevel(gLinear, i.uv + float2( d.x, -d.y), 0).rgb);
    c += ToLin(gSrc.SampleLevel(gLinear, i.uv + float2(-d.x,  d.y), 0).rgb);
    c += ToLin(gSrc.SampleLevel(gLinear, i.uv + float2( d.x,  d.y), 0).rgb);
    c *= 0.25;
    float m = Max3(c);
    float contribution = max(m - threshold, 0.0) / max(m, 1e-4);
    return float4(min(c * contribution, 64.0), 1.0);
}

// Dual-filter (Kawase) down/up sampling: 5 and 8 bilinear taps, cheap on integrated GPUs.
float4 PSDown(VSOut i) : SV_Target {
    float2 h = srcTexel * 0.5;
    float3 s = gSrc.SampleLevel(gLinear, i.uv, 0).rgb * 4.0;
    s += gSrc.SampleLevel(gLinear, i.uv - h, 0).rgb;
    s += gSrc.SampleLevel(gLinear, i.uv + h, 0).rgb;
    s += gSrc.SampleLevel(gLinear, i.uv + float2(h.x, -h.y), 0).rgb;
    s += gSrc.SampleLevel(gLinear, i.uv - float2(h.x, -h.y), 0).rgb;
    return float4(s * 0.125, 1.0);
}

float4 PSUp(VSOut i) : SV_Target {
    float2 h = srcTexel * 0.5;
    float3 s = gSrc.SampleLevel(gLinear, i.uv + float2(-2.0 * h.x, 0.0), 0).rgb;
    s += gSrc.SampleLevel(gLinear, i.uv + float2(-h.x, h.y), 0).rgb * 2.0;
    s += gSrc.SampleLevel(gLinear, i.uv + float2(0.0, 2.0 * h.y), 0).rgb;
    s += gSrc.SampleLevel(gLinear, i.uv + float2(h.x, h.y), 0).rgb * 2.0;
    s += gSrc.SampleLevel(gLinear, i.uv + float2(2.0 * h.x, 0.0), 0).rgb;
    s += gSrc.SampleLevel(gLinear, i.uv + float2(h.x, -h.y), 0).rgb * 2.0;
    s += gSrc.SampleLevel(gLinear, i.uv + float2(0.0, -2.0 * h.y), 0).rgb;
    s += gSrc.SampleLevel(gLinear, i.uv + float2(-h.x, -h.y), 0).rgb * 2.0;
    return float4(s / 12.0, 1.0);
}

float3 LoadClamped(int2 p, int2 size) {
    return gSrc.Load(int3(clamp(p, int2(0, 0), size - 1), 0)).rgb;
}

float4 PSComposite(VSOut i) : SV_Target {
    if (flags & 8u) {
        return float4(backdrop.rgb, 1.0);
    }
    int2 p = int2(i.pos.xy);
    uint w, h;
    gSrc.GetDimensions(w, h);
    int2 size = int2(w, h);
    float3 c = Sanitize(LoadClamped(p, size));
    if (flags & 32u) {
        // 4x4 box from four bilinear taps: removes the per-pixel rotation noise of the AO pass.
        float2 t = aoInfo.xy;
        float ao = 0.25 * (gAo.SampleLevel(gLinear, i.uv + float2(-t.x, -t.y), 0) +
                           gAo.SampleLevel(gLinear, i.uv + float2(t.x, -t.y), 0) +
                           gAo.SampleLevel(gLinear, i.uv + float2(-t.x, t.y), 0) +
                           gAo.SampleLevel(gLinear, i.uv + float2(t.x, t.y), 0));
        c *= ao;
    }

    if (flags & 4u) {
        // Contrast adaptive sharpening (cross), skipped on HDR values (amp -> 0 above 1.0).
        float3 n = LoadClamped(p + int2(0, -1), size);
        float3 s = LoadClamped(p + int2(0, 1), size);
        float3 e = LoadClamped(p + int2(1, 0), size);
        float3 wv = LoadClamped(p + int2(-1, 0), size);
        float3 mn = min(c, min(min(n, s), min(e, wv)));
        float3 mx = max(c, max(max(n, s), max(e, wv)));
        float3 amp = sqrt(saturate(min(mn, 1.0 - mx) / max(mx, 1e-4)));
        float3 wgt = -amp * lerp(0.125, 0.2, casSharp);
        c = (c + wgt * (n + s + e + wv)) / (1.0 + 4.0 * wgt);
    }

    if (flags & 1u) {
        float3 lin = ToLin(c) + gBloom.SampleLevel(gLinear, i.uv, 0).rgb * intensity;
        c = ToDisp(lin);
    }

    if (flags & 16u) {
        // M4.2 filmic "remake" curve: gentle S-curve on the display value, pinned at 0, 0.5 and 1 (slightly deeper
        // shadows, slightly brighter upper mids, same white point); values above 1 go to the AgX shoulder below.
        float3 x = saturate(c);
        float3 sc = x + 0.22 * (x - 0.5) * x * (1.0 - x) * 2.0;
        c = c + (sc - x);
    }

    if (flags & 2u) {
        // Identity below the knee; above it an exponential shoulder on the brightest channel (hue preserving),
        // C1-continuous at the knee and asymptotic to 1. Strong overshoot drifts towards white (AgX-like).
        float m = Max3(c);
        if (m > knee) {
            float k = knee;
            float mm = k + (1.0 - k) * (1.0 - exp(-(m - k) / (1.0 - k)));
            c *= mm / m;
            float over = saturate((m - 1.0) / 3.0);
            c = lerp(c, mm.xxx, over * 0.5);
        }
    }
    return float4(saturate(c), 1.0);
}

// --- M4.4 ground-truth-style ambient occlusion (horizon based, cosine weighted). ---
// Pass 1 (PSLinZ / PSLinZMS): half-resolution linear view distance (R32F, 0 = far plane) from the scene depth.
// Pass 2 (PSAo): AO from that small texture only (cache friendly; MSAA depth reads are expensive).
Texture2D<float> gLinZ : register(t5);

float LinearFromDepth(float d) {
    bool far = aoInfo.z > 0.5 ? d <= 1e-6 : d >= 1.0 - 1e-7;
    if (far) {
        return 0.0;
    }
    float t = aoInfo.z > 0.5 ? 1.0 - 2.0 * d : 2.0 * d - 1.0;
    float vz = (proj.w - t * proj2.y) / (t * proj2.x - proj.z);
    return max(vz * proj2.x + proj2.y, 1e-3); // w = distance along the view axis
}

float4 PSLinZ(VSOut i) : SV_Target {
    int2 p = min(int2(i.uv * aoTexel.zw), int2(aoTexel.zw) - 1);
    return LinearFromDepth(gDepth.Load(int3(p, 0))).xxxx;
}

float4 PSLinZMS(VSOut i) : SV_Target {
    int2 p = min(int2(i.uv * aoTexel.zw), int2(aoTexel.zw) - 1);
    return LinearFromDepth(gDepthMS.Load(p, 0)).xxxx;
}

float3 ViewPosLin(float2 uv, float w) {
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    return float3(ndc.x * w / proj.x, ndc.y * w / proj.y, -w);
}

float LinAt(int2 q) {
    q = clamp(q, int2(0, 0), int2(1.0 / aoInfo.xy) - 1);
    return gLinZ.Load(int3(q, 0));
}

float4 PSAo(VSOut i) : SV_Target {
    int2 p = int2(i.pos.xy);
    float w0 = LinAt(p);
    if (w0 <= 0.0) {
        return 1.0.xxxx; // far plane: sky, pre-rendered backgrounds
    }
    float2 tx = aoInfo.xy;
    float2 uv = (float2(p) + 0.5) * tx;
    float3 P = ViewPosLin(uv, w0);
    float3 px0 = ViewPosLin(uv - float2(tx.x, 0), LinAt(p - int2(1, 0)));
    float3 px1 = ViewPosLin(uv + float2(tx.x, 0), LinAt(p + int2(1, 0)));
    float3 py0 = ViewPosLin(uv - float2(0, tx.y), LinAt(p - int2(0, 1)));
    float3 py1 = ViewPosLin(uv + float2(0, tx.y), LinAt(p + int2(0, 1)));
    float3 dx = abs(px1.z - P.z) < abs(P.z - px0.z) ? px1 - P : P - px0;
    float3 dy = abs(py1.z - P.z) < abs(P.z - py0.z) ? py1 - P : P - py0;
    float3 N = normalize(cross(dy, dx));
    if (dot(N, -P) < 0.0) {
        N = -N;
    }
    float R = proj2.z;
    // Radius in AO texels (the AO target is half the scene height).
    float rPix = clamp(R * proj.y * 0.5 / (w0 * tx.y), 2.0, 48.0);
    float noise = frac(52.9829189 * frac(dot(float2(p), float2(0.06711056, 0.00583715))));
    float occ = 0.0;
    float wsum = 0.0;
    [unroll] for (int k = 0; k < 3; ++k) {
        float a = (noise + k) * (3.14159265 / 3.0);
        float2 dir = float2(cos(a), sin(a));
        [unroll] for (int j = 1; j <= 3; ++j) {
            float r = rPix * ((j - 0.5 + noise * 0.5) / 3.0);
            [unroll] for (int sgn = -1; sgn <= 1; sgn += 2) {
                int2 q = p + int2(round(dir * (r * sgn)));
                float wq = LinAt(q);
                float3 S = ViewPosLin((float2(q) + 0.5) * tx, wq);
                float3 v = S - P;
                float dist2 = dot(v, v);
                float falloff = saturate(1.0 - dist2 / (R * R));
                float h = saturate(dot(N, v) * rsqrt(max(dist2, 1e-4)) - 0.08);
                occ += (wq <= 0.0 ? 0.0 : h * falloff);
                wsum += 1.0;
            }
        }
    }
    float ao = 1.0 - saturate(2.0 * occ / wsum) * proj2.w;
    return saturate(ao).xxxx;
}

// Exact copy (point sampling at texel centres) of a source rect: passthrough and CopyFramebuffer.
float4 PSCopy(VSOut i) : SV_Target {
    float2 uv = srcRect.xy + i.uv * srcRect.zw;
    return float4(saturate(gSrc.SampleLevel(gPoint, uv, 0).rgb), 1.0);
}
)";

struct PostCB {
    float srcRect[4];
    float srcTexel[2];
    float threshold;
    float intensity;
    float knee;
    float casSharp;
    uint32_t flags;
    float pad0;
    float backdrop[4];
    float proj[4];
    float proj2[4];
    float aoTexel[4];
    float aoInfo[4];
};
static_assert(sizeof(PostCB) % 16 == 0, "cbuffer size must be a multiple of 16");

constexpr uint32_t kFlagBloom = 1;
constexpr uint32_t kFlagTonemap = 2;
constexpr uint32_t kFlagCas = 4;
constexpr uint32_t kFlagBackdrop = 8;
constexpr uint32_t kFlagFilmic = 16;
constexpr uint32_t kFlagAo = 32;

struct BloomLevel {
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
    uint32_t w = 0, h = 0;
};

} // namespace

struct M4PostFx::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    pD3DCompile compile = nullptr;

    ComPtr<ID3D11VertexShader> vsFull;
    ComPtr<ID3D11PixelShader> psPrefilter, psDown, psUp, psComposite, psCopy, psAo, psLinZ, psLinZMS;
    // M4.4 AO target (R8, scene size) and the projection of the frame
    ComPtr<ID3D11Texture2D> aoTex;
    ComPtr<ID3D11RenderTargetView> aoRtv;
    ComPtr<ID3D11ShaderResourceView> aoSrv;
    ComPtr<ID3D11Texture2D> linTex;
    ComPtr<ID3D11RenderTargetView> linRtv;
    ComPtr<ID3D11ShaderResourceView> linSrv;
    uint32_t aoW = 0, aoH = 0;
    float projection[6] = {};
    bool hasProjection = false;
    bool aoReady = false;

    bool EnsureAo(uint32_t w, uint32_t h) {
        if (aoTex && aoW == w && aoH == h) {
            return true;
        }
        aoTex.Reset();
        aoRtv.Reset();
        aoSrv.Reset();
        linTex.Reset();
        linRtv.Reset();
        linSrv.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&td, nullptr, aoTex.GetAddressOf())) ||
            FAILED(device->CreateRenderTargetView(aoTex.Get(), nullptr, aoRtv.GetAddressOf())) ||
            FAILED(device->CreateShaderResourceView(aoTex.Get(), nullptr, aoSrv.GetAddressOf()))) {
            aoTex.Reset();
            aoRtv.Reset();
            aoSrv.Reset();
            return false;
        }
        td.Format = DXGI_FORMAT_R32_FLOAT;
        if (FAILED(device->CreateTexture2D(&td, nullptr, linTex.GetAddressOf())) ||
            FAILED(device->CreateRenderTargetView(linTex.Get(), nullptr, linRtv.GetAddressOf())) ||
            FAILED(device->CreateShaderResourceView(linTex.Get(), nullptr, linSrv.GetAddressOf()))) {
            aoTex.Reset();
            aoRtv.Reset();
            aoSrv.Reset();
            return false;
        }
        aoW = w;
        aoH = h;
        return true;
    }
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11SamplerState> linearClamp, pointClamp;
    ComPtr<ID3D11BlendState> blendOpaque, blendAdd;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11DepthStencilState> depthOff;
    bool ready = false;

    // Scene target
    uint32_t width = 0, height = 0, samples = 0;
    ComPtr<ID3D11Texture2D> sceneTex;
    ComPtr<ID3D11RenderTargetView> sceneRtv;
    ComPtr<ID3D11ShaderResourceView> sceneSrv; // single-sample scene only
    ComPtr<ID3D11Texture2D> depthTex;
    ComPtr<ID3D11DepthStencilView> depthDsv;
    ComPtr<ID3D11ShaderResourceView> depthSrv;
    ComPtr<ID3D11Texture2D> resolvedTex; // MSAA scene resolved
    ComPtr<ID3D11ShaderResourceView> resolvedSrv;
    std::vector<BloomLevel> bloom;
    uint32_t requestedSamples = 0;

    // Second target set: the game alternates between two sizes (full window and the 4:3 pillarbox of the
    // pre-rendered rooms); keeping both avoids re-allocating ~45 MB of MSAA targets at every such room change.
    struct Spare {
        uint32_t width = 0, height = 0, samples = 0, requestedSamples = 0;
        ComPtr<ID3D11Texture2D> sceneTex, depthTex, resolvedTex;
        ComPtr<ID3D11RenderTargetView> sceneRtv;
        ComPtr<ID3D11ShaderResourceView> sceneSrv, depthSrv, resolvedSrv;
        ComPtr<ID3D11DepthStencilView> depthDsv;
        std::vector<BloomLevel> bloom;
    } spare;

    void SwapWithSpare() {
        std::swap(width, spare.width);
        std::swap(height, spare.height);
        std::swap(samples, spare.samples);
        std::swap(requestedSamples, spare.requestedSamples);
        sceneTex.Swap(spare.sceneTex);
        depthTex.Swap(spare.depthTex);
        resolvedTex.Swap(spare.resolvedTex);
        sceneRtv.Swap(spare.sceneRtv);
        sceneSrv.Swap(spare.sceneSrv);
        depthSrv.Swap(spare.depthSrv);
        resolvedSrv.Swap(spare.resolvedSrv);
        depthDsv.Swap(spare.depthDsv);
        bloom.swap(spare.bloom);
        stats.sceneWidth = width;
        stats.sceneHeight = height;
        stats.sceneSamples = samples;
        stats.bloomLevels = static_cast<uint32_t>(bloom.size());
    }

    bool sceneActive = false;
    bool hasSceneDepth = false;
    M4RenderSettings settings{};
    M4PostStats stats{};

    bool CompileVS(const char* entry, ComPtr<ID3D11VertexShader>& out) {
        ComPtr<ID3DBlob> blob, err;
        if (FAILED(compile(kPostHlsl, std::strlen(kPostHlsl), "M4PostFx", nullptr, nullptr, entry, "vs_4_0",
                           D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, blob.GetAddressOf(), err.GetAddressOf()))) {
            std::fprintf(stderr, "[M4PostFx] %s: %s\n", entry, err ? (const char*)err->GetBufferPointer() : "?");
            return false;
        }
        return SUCCEEDED(device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr,
                                                    out.GetAddressOf()));
    }

    bool CompilePS(const char* entry, ComPtr<ID3D11PixelShader>& out, const char* target = "ps_4_0") {
        ComPtr<ID3DBlob> blob, err;
        if (FAILED(compile(kPostHlsl, std::strlen(kPostHlsl), "M4PostFx", nullptr, nullptr, entry, target,
                           D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, blob.GetAddressOf(), err.GetAddressOf()))) {
            std::fprintf(stderr, "[M4PostFx] %s: %s\n", entry, err ? (const char*)err->GetBufferPointer() : "?");
            return false;
        }
        return SUCCEEDED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr,
                                                   out.GetAddressOf()));
    }

    void ReleaseTargets() {
        sceneTex.Reset();
        sceneRtv.Reset();
        sceneSrv.Reset();
        depthTex.Reset();
        depthDsv.Reset();
        depthSrv.Reset();
        resolvedTex.Reset();
        resolvedSrv.Reset();
        bloom.clear();
        width = height = samples = 0;
        hasSceneDepth = false;
    }

    bool CreateTargets(uint32_t w, uint32_t h, uint32_t s) {
        ReleaseTargets();
        UINT quality = 0;
        while (s > 1 && (FAILED(device->CheckMultisampleQualityLevels(DXGI_FORMAT_R16G16B16A16_FLOAT, s, &quality)) ||
                         quality == 0)) {
            s >>= 1;
        }

        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        td.SampleDesc.Count = s;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | (s == 1 ? D3D11_BIND_SHADER_RESOURCE : 0);
        if (FAILED(device->CreateTexture2D(&td, nullptr, sceneTex.GetAddressOf())) ||
            FAILED(device->CreateRenderTargetView(sceneTex.Get(), nullptr, sceneRtv.GetAddressOf()))) {
            ReleaseTargets();
            return false;
        }
        if (s == 1) {
            device->CreateShaderResourceView(sceneTex.Get(), nullptr, sceneSrv.GetAddressOf());
        } else {
            D3D11_TEXTURE2D_DESC rd = td;
            rd.SampleDesc.Count = 1;
            rd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device->CreateTexture2D(&rd, nullptr, resolvedTex.GetAddressOf())) ||
                FAILED(device->CreateShaderResourceView(resolvedTex.Get(), nullptr, resolvedSrv.GetAddressOf()))) {
                ReleaseTargets();
                return false;
            }
        }

        D3D11_TEXTURE2D_DESC dd = td;
        dd.Format = DXGI_FORMAT_R32_TYPELESS;
        dd.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        D3D11_DEPTH_STENCIL_VIEW_DESC dsvd{};
        dsvd.Format = DXGI_FORMAT_D32_FLOAT;
        dsvd.ViewDimension = s > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
        D3D11_SHADER_RESOURCE_VIEW_DESC dsrv{};
        dsrv.Format = DXGI_FORMAT_R32_FLOAT;
        dsrv.ViewDimension = s > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
        dsrv.Texture2D.MipLevels = 1;
        if (FAILED(device->CreateTexture2D(&dd, nullptr, depthTex.GetAddressOf())) ||
            FAILED(device->CreateDepthStencilView(depthTex.Get(), &dsvd, depthDsv.GetAddressOf())) ||
            FAILED(device->CreateShaderResourceView(depthTex.Get(), &dsrv, depthSrv.GetAddressOf()))) {
            ReleaseTargets();
            return false;
        }

        // Bloom chain: half resolution down to ~1/64, R11G11B10 (half the bandwidth of RGBA16F, no alpha needed).
        uint32_t bw = std::max(1u, w / 2), bh = std::max(1u, h / 2);
        for (int i = 0; i < 6 && bw >= 8 && bh >= 8; ++i) {
            BloomLevel lvl;
            lvl.w = bw;
            lvl.h = bh;
            D3D11_TEXTURE2D_DESC bd{};
            bd.Width = bw;
            bd.Height = bh;
            bd.MipLevels = 1;
            bd.ArraySize = 1;
            bd.Format = DXGI_FORMAT_R11G11B10_FLOAT;
            bd.SampleDesc.Count = 1;
            bd.Usage = D3D11_USAGE_DEFAULT;
            bd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device->CreateTexture2D(&bd, nullptr, lvl.tex.GetAddressOf())) ||
                FAILED(device->CreateRenderTargetView(lvl.tex.Get(), nullptr, lvl.rtv.GetAddressOf())) ||
                FAILED(device->CreateShaderResourceView(lvl.tex.Get(), nullptr, lvl.srv.GetAddressOf()))) {
                break;
            }
            bloom.push_back(lvl);
            bw = std::max(1u, bw / 2);
            bh = std::max(1u, bh / 2);
        }

        width = w;
        height = h;
        samples = s;
        stats.sceneWidth = w;
        stats.sceneHeight = h;
        stats.sceneSamples = s;
        stats.bloomLevels = static_cast<uint32_t>(bloom.size());
        ++stats.targetCreations;
        return true;
    }

    ID3D11ShaderResourceView* SceneColorSrv() {
        if (samples > 1) {
            ctx->ResolveSubresource(resolvedTex.Get(), 0, sceneTex.Get(), 0, DXGI_FORMAT_R16G16B16A16_FLOAT);
            return resolvedSrv.Get();
        }
        return sceneSrv.Get();
    }

    void SetPass(ID3D11RenderTargetView* rtv, uint32_t w, uint32_t h, ID3D11PixelShader* ps, ID3D11BlendState* blend,
                 ID3D11ShaderResourceView* src, ID3D11ShaderResourceView* bloomSrv, const PostCB& data) {
        ID3D11ShaderResourceView* none[2] = { nullptr, nullptr };
        ctx->PSSetShaderResources(0, 2, none); // a texture may be an output of the previous pass
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        D3D11_VIEWPORT vp{ 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vp);
        D3D11_RECT sc{ 0, 0, (LONG)w, (LONG)h };
        ctx->RSSetScissorRects(1, &sc);
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (SUCCEEDED(ctx->Map(cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            std::memcpy(ms.pData, &data, sizeof(PostCB));
            ctx->Unmap(cb.Get(), 0);
        }
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->OMSetBlendState(blend, nullptr, 0xFFFFFFFF);
        ID3D11ShaderResourceView* srvs[2] = { src, bloomSrv };
        ctx->PSSetShaderResources(0, 2, srvs);
        ctx->Draw(3, 0);
    }

    void BindCommonState() {
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vsFull.Get(), nullptr, 0);
        ctx->RSSetState(raster.Get());
        ctx->OMSetDepthStencilState(depthOff.Get(), 0);
        ID3D11Buffer* cbs[1] = { cb.Get() };
        ctx->PSSetConstantBuffers(0, 1, cbs);
        ID3D11SamplerState* samplers[2] = { linearClamp.Get(), pointClamp.Get() };
        ctx->PSSetSamplers(0, 2, samplers);
    }

    void UnbindInputs() {
        ID3D11ShaderResourceView* none[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };
        ctx->PSSetShaderResources(0, 5, none);
    }
};

M4PostFx& M4PostFx::Instance() noexcept {
    static M4PostFx instance;
    return instance;
}

bool M4PostFx::Init(ID3D11Device* device, ID3D11DeviceContext* context, void* d3dCompile) noexcept {
    Shutdown();
    if (device == nullptr || context == nullptr || d3dCompile == nullptr) {
        return false;
    }
    mImpl = new Impl();
    Impl& s = *mImpl;
    s.device = device;
    s.ctx = context;
    s.compile = reinterpret_cast<pD3DCompile>(d3dCompile);

    bool ok = s.CompileVS("VSFull", s.vsFull) && s.CompilePS("PSPrefilter", s.psPrefilter) &&
              s.CompilePS("PSDown", s.psDown) && s.CompilePS("PSUp", s.psUp) &&
              s.CompilePS("PSComposite", s.psComposite) && s.CompilePS("PSCopy", s.psCopy);
    // GTAO is optional: a failure only disables the AO pass (unsized MSAA depth needs ps_4_1).
    s.aoReady = s.CompilePS("PSAo", s.psAo, "ps_4_1") && s.CompilePS("PSLinZ", s.psLinZ, "ps_4_1") &&
                 s.CompilePS("PSLinZMS", s.psLinZMS, "ps_4_1");

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(PostCB);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ok = ok && SUCCEEDED(device->CreateBuffer(&bd, nullptr, s.cb.GetAddressOf()));

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    ok = ok && SUCCEEDED(device->CreateSamplerState(&sd, s.linearClamp.GetAddressOf()));
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    ok = ok && SUCCEEDED(device->CreateSamplerState(&sd, s.pointClamp.GetAddressOf()));

    D3D11_BLEND_DESC bl{};
    bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ok = ok && SUCCEEDED(device->CreateBlendState(&bl, s.blendOpaque.GetAddressOf()));
    bl.RenderTarget[0].BlendEnable = TRUE;
    bl.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bl.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    ok = ok && SUCCEEDED(device->CreateBlendState(&bl, s.blendAdd.GetAddressOf()));

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = FALSE;
    rd.ScissorEnable = TRUE;
    ok = ok && SUCCEEDED(device->CreateRasterizerState(&rd, s.raster.GetAddressOf()));

    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthEnable = FALSE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
    ok = ok && SUCCEEDED(device->CreateDepthStencilState(&dd, s.depthOff.GetAddressOf()));

    s.ready = ok;
    if (!ok) {
        std::fprintf(stderr, "[M4PostFx] initialisation failed: HDR scene pipeline disabled\n");
    }
    return ok;
}

void M4PostFx::Shutdown() noexcept {
    delete mImpl;
    mImpl = nullptr;
}

bool M4PostFx::IsReady() const noexcept {
    return mImpl != nullptr && mImpl->ready;
}

void M4PostFx::BeginFrame(const M4RenderSettings& settings, uint32_t width, uint32_t height) noexcept {
    if (!IsReady()) {
        return;
    }
    Impl& s = *mImpl;
    s.settings = settings;
    s.sceneActive = false;
    s.hasProjection = false; // set again by the frame's first depth-writing 3D draws
    if (!settings.hdrScene || width == 0 || height == 0) {
        return;
    }
    const uint32_t wantSamples = std::clamp<uint32_t>(settings.sceneMsaa, 1u, 8u);
    auto matches = [&](uint32_t w, uint32_t h, uint32_t req, bool exists) {
        return exists && w == width && h == height && req == wantSamples;
    };
    if (!matches(s.width, s.height, s.requestedSamples, s.sceneTex != nullptr)) {
        // The current set goes to the spare slot (replacing the older one) unless the spare is the wanted size.
        s.SwapWithSpare();
        if (!matches(s.width, s.height, s.requestedSamples, s.sceneTex != nullptr)) {
            if (!s.CreateTargets(width, height, wantSamples)) {
                return;
            }
            s.requestedSamples = wantSamples; // requested count: avoids re-creating every frame when clamped down
        }
    }
    s.sceneActive = true;
    s.hasSceneDepth = false; // the depth buffer is about to be cleared and redrawn
}

bool M4PostFx::SceneActive() const noexcept {
    return mImpl != nullptr && mImpl->sceneActive;
}

ID3D11RenderTargetView* M4PostFx::SceneRtv() const noexcept {
    return mImpl != nullptr ? mImpl->sceneRtv.Get() : nullptr;
}

ID3D11DepthStencilView* M4PostFx::SceneDsv() const noexcept {
    return mImpl != nullptr ? mImpl->depthDsv.Get() : nullptr;
}

void M4PostFx::ClearScene(bool color, bool depth, float depthClearValue) noexcept {
    if (!SceneActive()) {
        return;
    }
    Impl& s = *mImpl;
    if (color) {
        const float clear[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        s.ctx->ClearRenderTargetView(s.sceneRtv.Get(), clear);
    }
    if (depth) {
        s.ctx->ClearDepthStencilView(s.depthDsv.Get(), D3D11_CLEAR_DEPTH, depthClearValue, 0);
    }
}

bool M4PostFx::HasSceneDepth() const noexcept {
    return mImpl != nullptr && mImpl->hasSceneDepth && mImpl->depthSrv != nullptr;
}

ID3D11ShaderResourceView* M4PostFx::SceneDepthSrv() const noexcept {
    return mImpl != nullptr ? mImpl->depthSrv.Get() : nullptr;
}

uint32_t M4PostFx::SceneSamples() const noexcept {
    return mImpl != nullptr ? mImpl->samples : 0;
}

void M4PostFx::FinishScene(ID3D11RenderTargetView* dst, uint32_t dstW, uint32_t dstH, bool preHud) noexcept {
    if (!SceneActive()) {
        return;
    }
    Impl& s = *mImpl;
    s.sceneActive = false;
    s.hasSceneDepth = true;
    if (preHud) {
        ++s.stats.compositesPreHud;
    } else {
        ++s.stats.compositesEndFrame;
    }

    s.ctx->OMSetRenderTargets(0, nullptr, nullptr); // the scene target becomes a shader input
    s.BindCommonState();

    PostCB cb{};
    cb.srcRect[0] = 0.0f;
    cb.srcRect[1] = 0.0f;
    cb.srcRect[2] = 1.0f;
    cb.srcRect[3] = 1.0f;
    cb.threshold = s.settings.bloomThreshold;
    cb.intensity = s.settings.bloomIntensity;
    cb.knee = std::clamp(s.settings.tonemapKnee, 0.05f, 0.99f);
    cb.casSharp = std::clamp(s.settings.casSharpness, 0.0f, 1.0f);

    // M4.4 GTAO from the scene depth (the 3D world only: the HUD is drawn after this marker).
    bool doAo = false;
    if (preHud && s.aoReady && s.settings.gtao && s.hasProjection && s.depthSrv &&
        s.EnsureAo(std::max(1u, s.width / 2), std::max(1u, s.height / 2))) {
        GpuTimers::Instance().Mark(GpuMark::PostBegin);
        for (int k = 0; k < 4; ++k) {
            cb.proj[k] = s.projection[k];
        }
        cb.proj2[0] = s.projection[4];
        cb.proj2[1] = s.projection[5];
        cb.proj2[2] = s.settings.gtaoRadius;
        cb.proj2[3] = std::clamp(s.settings.gtaoStrength, 0.0f, 1.0f);
        cb.aoTexel[0] = 1.0f / (float)s.width;
        cb.aoTexel[1] = 1.0f / (float)s.height;
        cb.aoTexel[2] = (float)s.width;
        cb.aoTexel[3] = (float)s.height;
        cb.aoInfo[0] = 1.0f / (float)s.aoW;
        cb.aoInfo[1] = 1.0f / (float)s.aoH;
        cb.aoInfo[2] = s.settings.reversedZ ? 1.0f : 0.0f;
        ID3D11ShaderResourceView* depthSlots[2] = { s.samples > 1 ? nullptr : s.depthSrv.Get(),
                                                    s.samples > 1 ? s.depthSrv.Get() : nullptr };
        s.ctx->PSSetShaderResources(2, 2, depthSlots);
        s.SetPass(s.linRtv.Get(), s.aoW, s.aoH, s.samples > 1 ? s.psLinZMS.Get() : s.psLinZ.Get(),
                  s.blendOpaque.Get(), nullptr, nullptr, cb);
        ID3D11ShaderResourceView* noDepth[2] = { nullptr, nullptr };
        s.ctx->PSSetShaderResources(2, 2, noDepth);
        s.SetPass(s.aoRtv.Get(), s.aoW, s.aoH, s.psAo.Get(), s.blendOpaque.Get(), nullptr, nullptr, cb);
        doAo = true;
        ++s.stats.aoPasses;
    }
    if (preHud) {
        GpuTimers::Instance().Mark(GpuMark::AoEnd);
    }

    ID3D11ShaderResourceView* scene = s.SceneColorSrv(); // MSAA resolve (timed in the post span)

    if (!preHud) {
        s.SetPass(dst, dstW, dstH, s.psCopy.Get(), s.blendOpaque.Get(), scene, nullptr, cb);
        s.UnbindInputs();
        return;
    }


    const bool doBloom = s.settings.bloom && !s.bloom.empty();
    if (doBloom) {
        cb.srcTexel[0] = 1.0f / (float)s.width;
        cb.srcTexel[1] = 1.0f / (float)s.height;
        s.SetPass(s.bloom[0].rtv.Get(), s.bloom[0].w, s.bloom[0].h, s.psPrefilter.Get(), s.blendOpaque.Get(), scene,
                  nullptr, cb);
        for (size_t i = 1; i < s.bloom.size(); ++i) {
            cb.srcTexel[0] = 1.0f / (float)s.bloom[i - 1].w;
            cb.srcTexel[1] = 1.0f / (float)s.bloom[i - 1].h;
            s.SetPass(s.bloom[i].rtv.Get(), s.bloom[i].w, s.bloom[i].h, s.psDown.Get(), s.blendOpaque.Get(),
                      s.bloom[i - 1].srv.Get(), nullptr, cb);
        }
        for (size_t i = s.bloom.size() - 1; i > 0; --i) {
            cb.srcTexel[0] = 1.0f / (float)s.bloom[i].w;
            cb.srcTexel[1] = 1.0f / (float)s.bloom[i].h;
            s.SetPass(s.bloom[i - 1].rtv.Get(), s.bloom[i - 1].w, s.bloom[i - 1].h, s.psUp.Get(), s.blendAdd.Get(),
                      s.bloom[i].srv.Get(), nullptr, cb);
        }
    }

    cb.flags = (doBloom ? kFlagBloom : 0u) | (s.settings.tonemap ? kFlagTonemap : 0u) |
               (s.settings.cas ? kFlagCas : 0u) | (s.settings.testHudBackdrop ? kFlagBackdrop : 0u) |
               (s.settings.tonemap && s.settings.filmicTonemap ? kFlagFilmic : 0u) | (doAo ? kFlagAo : 0u);
    cb.backdrop[0] = 0.25f;
    cb.backdrop[1] = 0.5f;
    cb.backdrop[2] = 0.75f;
    cb.backdrop[3] = 1.0f;
    if (doAo) {
        ID3D11ShaderResourceView* aoSlot = s.aoSrv.Get();
        s.ctx->PSSetShaderResources(4, 1, &aoSlot);
    }
    s.SetPass(dst, dstW, dstH, s.psComposite.Get(), s.blendOpaque.Get(), scene,
              doBloom ? s.bloom[0].srv.Get() : nullptr, cb);
    s.UnbindInputs();
}

void M4PostFx::CopySceneRegion(ID3D11RenderTargetView* dst, uint32_t dstW, uint32_t dstH, int srcX0, int srcY0,
                               int srcX1, int srcY1, int dstX0, int dstY0, int dstX1, int dstY1) noexcept {
    if (!SceneActive() || dst == nullptr || dstX1 <= dstX0 || dstY1 <= dstY0) {
        return;
    }
    Impl& s = *mImpl;
    ++s.stats.sceneCopies;
    s.ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ID3D11ShaderResourceView* scene = s.SceneColorSrv();
    s.BindCommonState();
    PostCB cb{};
    cb.srcRect[0] = (float)srcX0 / (float)s.width;
    cb.srcRect[1] = (float)srcY0 / (float)s.height;
    cb.srcRect[2] = (float)(srcX1 - srcX0) / (float)s.width;
    cb.srcRect[3] = (float)(srcY1 - srcY0) / (float)s.height;
    ID3D11ShaderResourceView* none[2] = { nullptr, nullptr };
    s.ctx->PSSetShaderResources(0, 2, none);
    s.ctx->OMSetRenderTargets(1, &dst, nullptr);
    D3D11_VIEWPORT vp{ (float)dstX0, (float)dstY0, (float)(dstX1 - dstX0), (float)(dstY1 - dstY0), 0.0f, 1.0f };
    s.ctx->RSSetViewports(1, &vp);
    D3D11_RECT sc{ 0, 0, (LONG)dstW, (LONG)dstH };
    s.ctx->RSSetScissorRects(1, &sc);
    D3D11_MAPPED_SUBRESOURCE ms{};
    if (SUCCEEDED(s.ctx->Map(s.cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        std::memcpy(ms.pData, &cb, sizeof(PostCB));
        s.ctx->Unmap(s.cb.Get(), 0);
    }
    s.ctx->PSSetShader(s.psCopy.Get(), nullptr, 0);
    s.ctx->OMSetBlendState(s.blendOpaque.Get(), nullptr, 0xFFFFFFFF);
    s.ctx->PSSetShaderResources(0, 1, &scene);
    s.ctx->Draw(3, 0);
    s.UnbindInputs();
}

void M4PostFx::SetProjection(const float p[6]) noexcept {
    if (mImpl == nullptr) {
        return;
    }
    std::memcpy(mImpl->projection, p, sizeof(mImpl->projection));
    mImpl->hasProjection = true;
}

M4PostStats M4PostFx::Stats() const noexcept {
    return mImpl != nullptr ? mImpl->stats : M4PostStats{};
}

} // namespace oot::gpu
