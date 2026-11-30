#include "cli/ModTestArgs.h"
#include "core/HardwareProfiles.h"

#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace {

bool TestHardwareProfiles() {
    using namespace oot::core;

    SetActiveProfile(HardwareProfileId::Perf);
    if (GetActiveProfileId() != HardwareProfileId::Perf) {
        std::fprintf(stderr, "[M0] Failed to set Profile_Perf\n");
        return false;
    }

    const HardwareProfileConfig perf = GetActiveProfileConfig();
    if (std::strcmp(perf.name, "Profile_Perf") != 0 || !perf.enableGtao || perf.aaMode != AntiAliasingMode::MSAA4x ||
        !perf.enableAlphaToCoverage || perf.anisotropicMaxSamples != 16 || perf.shadowMapResolution != 1024 ||
        perf.targetFps != 60) {
        std::fprintf(stderr, "[M0] Profile_Perf invariants failed\n");
        return false;
    }

    const HardwareProfileId toggled = ToggleActiveProfile();
    if (toggled != HardwareProfileId::Ultra || GetActiveProfileId() != HardwareProfileId::Ultra) {
        std::fprintf(stderr, "[M0] Failed to hot-toggle to Profile_Ultra\n");
        return false;
    }

    const HardwareProfileConfig ultra = GetActiveProfileConfig();
    if (std::strcmp(ultra.name, "Profile_Ultra") != 0 || !ultra.enableGtao ||
        ultra.aaMode != AntiAliasingMode::MSAA8x || !ultra.enableAlphaToCoverage ||
        ultra.anisotropicMaxSamples != 16) {
        std::fprintf(stderr, "[M0] Profile_Ultra invariants failed\n");
        return false;
    }

    SetActiveProfile(HardwareProfileId::Perf);
    std::printf("[M0] HardwareProfiles check PASSED (Perf <-> Ultra hot-toggle verified)\n");
    return true;
}

bool TestCliParser() {
    using namespace oot::cli;

    const char* argvSample[] = {
        "soh.exe",
        "--mod-test=m1",
        "--headless-bench",
        "--capture-dir=captures/m1",
        "--profile=ultra",
        "--frames=300",
    };
    const ModTestArgs parsed = ParseModTestArgs(6, argvSample);
    if (!parsed.IsOk() || parsed.suite != ModTestSuite::M1 || !parsed.headlessBench ||
        parsed.captureDir != "captures/m1" ||
        parsed.profileOverride != oot::core::HardwareProfileId::Ultra ||
        parsed.benchFramesPerScene != 300) {
        std::fprintf(stderr, "[M0] CLI parser validation failed\n");
        return false;
    }

    const char* argvInterp[] = { "soh.exe", "--mod-test=m3", "--interp-fps=120" };
    const ModTestArgs interp = ParseModTestArgs(3, argvInterp);
    const char* argvBadInterp[] = { "soh.exe", "--mod-test=m3", "--interp-fps=75" };
    if (!interp.IsOk() || interp.suite != ModTestSuite::M3 || interp.interpFps != 120 || parsed.interpFps != 0 ||
        ParseModTestArgs(3, argvBadInterp).IsOk()) {
        std::fprintf(stderr, "[M0] CLI parser --interp-fps validation failed\n");
        return false;
    }
    std::printf("[M0] CLI parser check PASSED\n");
    return true;
}

bool TestD3D11HardwareCapabilities() {
    ComPtr<IDXGIFactory6> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        std::fprintf(stderr, "[M0] CreateDXGIFactory1 failed: 0x%08lX\n", static_cast<unsigned long>(hr));
        return false;
    }

    ComPtr<IDXGIAdapter1> adapter;
    if (factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)) != S_OK) {
        std::fprintf(stderr, "[M0] No hardware DXGI adapter found\n");
        return false;
    }

    DXGI_ADAPTER_DESC1 desc{};
    adapter->GetDesc1(&desc);

    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &device,
                           &fl, &ctx);
    if (FAILED(hr)) {
        std::fprintf(stderr, "[M0] D3D11CreateDevice failed: 0x%08lX\n", static_cast<unsigned long>(hr));
        return false;
    }

    UINT hdrSupport = 0;
    device->CheckFormatSupport(DXGI_FORMAT_R16G16B16A16_FLOAT, &hdrSupport);
    UINT d32Support = 0;
    device->CheckFormatSupport(DXGI_FORMAT_D32_FLOAT, &d32Support);
    UINT msaa8xQuality = 0;
    device->CheckMultisampleQualityLevels(DXGI_FORMAT_R16G16B16A16_FLOAT, 8, &msaa8xQuality);

    if (!(hdrSupport & D3D11_FORMAT_SUPPORT_RENDER_TARGET) || !(d32Support & D3D11_FORMAT_SUPPORT_DEPTH_STENCIL)) {
        std::fprintf(stderr, "[M0] Required RGBA16F/D32_FLOAT format support missing\n");
        return false;
    }

    std::printf("[M0] D3D11 hardware device PASSED: %ls (FL=0x%X, RGBA16F=OK, D32_FLOAT=OK, MSAA8x=%s)\n",
                desc.Description, static_cast<unsigned>(fl), msaa8xQuality > 0 ? "YES" : "NO");
    return true;
}

} // namespace

int main(int argc, char** argv) {
    const oot::cli::ModTestArgs cli = oot::cli::ParseModTestArgs(argc, argv);
    if (!cli.IsOk()) {
        std::fprintf(stderr, "[M0] CLI error: %s\n", cli.parseError.c_str());
        return 1;
    }
    if (cli.profileOverride.has_value()) {
        oot::core::SetActiveProfile(*cli.profileOverride);
    }

    if (!TestHardwareProfiles() || !TestCliParser() || !TestD3D11HardwareCapabilities()) {
        return 1;
    }

    std::printf("[M0] All M0 foundation smoke tests PASSED.\n");
    return 0;
}
