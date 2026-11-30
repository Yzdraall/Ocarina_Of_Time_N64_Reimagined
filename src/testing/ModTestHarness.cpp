#include "testing/ModTestHarness.h"

#include "cli/ModTestArgs.h"
#include "core/HardwareProfiles.h"
#include "gpu/M4Materials.h"
#include "gpu/ShaderDiskCache.h"
#include "gpu/M4PostFx.h"
#include "gpu/M4Settings.h"
#include "gpu/M4Shadows.h"
#include "gpu/M4Emissive.h"
#include "gpu/M4Diagnostics.h"
#include "testing/PerfMetrics.h"
#include "testing/PngCapture.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

#include <ship/Context.h>
#include <ship/config/Config.h>
#include <ship/config/ConsoleVariable.h>
#include <ship/window/Window.h>
#include <fast/Fast3dWindow.h>
#include <fast/interpreter.h>
#include <fast/backends/gfx_direct3d_common.h>
#include "soh/OTRGlobals.h"
#include "soh/frame_interpolation.h"

#include <cmath>
#include <cctype>
#include <cstring>
#include "gpu/M4PostFx.h"

extern "C" {
#include "global.h"
void Sram_InitDebugSave(void);
void Play_Init(GameState* thisx);
float OTRGetAspectRatio(void);
}

namespace {

struct ReferenceSceneSpec {
    const char* slug;
    int32_t entranceIndex;
    uint8_t linkAge; // 0 = Adult, 1 = Child
    uint16_t dayTime;
    uint8_t tunicValue; // EQUIP_VALUE_TUNIC_*
};

constexpr ReferenceSceneSpec kReferenceScenes[] = {
    { "kokiri_forest", ENTR_KOKIRI_FOREST_0, LINK_AGE_CHILD, 0x8000, EQUIP_VALUE_TUNIC_KOKIRI },
    { "hyrule_field", ENTR_HYRULE_FIELD_PAST_BRIDGE_SPAWN, LINK_AGE_CHILD, 0x8000, EQUIP_VALUE_TUNIC_KOKIRI },
    { "market_day", ENTR_MARKET_SOUTH_EXIT, LINK_AGE_CHILD, 0x8000, EQUIP_VALUE_TUNIC_KOKIRI },
    { "fire_temple", ENTR_FIRE_TEMPLE_ENTRANCE, LINK_AGE_ADULT, 0x8000, EQUIP_VALUE_TUNIC_GORON },
    { "water_temple", ENTR_WATER_TEMPLE_ENTRANCE, LINK_AGE_ADULT, 0x8000, EQUIP_VALUE_TUNIC_ZORA },
    { "ganons_castle", ENTR_INSIDE_GANONS_CASTLE_ENTRANCE, LINK_AGE_ADULT, 0x8000, EQUIP_VALUE_TUNIC_KOKIRI },
};

constexpr int32_t kStressTestEntrances[] = {
    ENTR_KOKIRI_FOREST_0,
    ENTR_LINKS_HOUSE_CHILD_SPAWN,
    ENTR_KOKIRI_SHOP_0,
    ENTR_KNOW_IT_ALL_BROS_HOUSE_0,
    ENTR_HYRULE_FIELD_PAST_BRIDGE_SPAWN,
    ENTR_MARKET_SOUTH_EXIT,
    ENTR_BAZAAR_0,
    ENTR_TEMPLE_OF_TIME_EXTERIOR_DAY_OUTSIDE_TEMPLE,
    ENTR_FIRE_TEMPLE_ENTRANCE,
    ENTR_WATER_TEMPLE_ENTRANCE,
};

constexpr uint32_t kHarnessRngSeed = 0x00700764;
constexpr uint32_t kCaptureSceneGameplayFrame = 150;

// M3: every reference scene is measured at each interpolation rate; the cut, culling and leak tests run at
// kM3TestFps. The simulation stays at 20 Hz (R_UPDATE_RATE == 3) throughout.
constexpr uint32_t kM3InterpolationFps[] = { 20, 60, 120, 240 };
constexpr uint32_t kM3TestFps = 120;
constexpr uint32_t kM3SettleTicks = 40;
constexpr uint32_t kM3CutWindowTicks = 10;
constexpr uint32_t kM3CullSampleStart = 30;
constexpr uint32_t kM3CullSampleTicks = 20;
constexpr float kM3TeleportHeight = 1500.0f;
constexpr int32_t kM3TestEntrance = ENTR_KOKIRI_FOREST_0;
constexpr int32_t kM3CutEntrance = ENTR_LINKS_HOUSE_CHILD_SPAWN;
constexpr uint32_t kM3WindowHeight = 720;
constexpr uint32_t kM3WideWidth = 1280;      // 16:9
constexpr uint32_t kM3UltraWideWidth = 1680; // 21:9
constexpr uint8_t kRoomShapePrerendered = 1; // MeshHeader type of rooms drawn on a pre-rendered 4:3 background
// Rooms of the vanilla game drawn on a pre-rendered background: the pillarbox test uses the first one whose loaded
// room really has the pre-rendered shape (and fails if none has).
constexpr int32_t kM3PrerenderedEntrances[] = {
    ENTR_MARKET_DAY_CASTLE_EXIT,
    ENTR_BACK_ALLEY_DAY_0,
    ENTR_BAZAAR_0,
    ENTR_HAPPY_MASK_SHOP_0,
};

// M4: extra deterministic captures (scene frame kCaptureSceneGameplayFrame after Play_Init, like the reference
// scenes) taken with per-task render settings, then compared in-process.
enum class M4Variant : uint8_t {
    Profile,        // active profile settings
    ForwardZ,       // same, but forward depth (decal / ZMODE_DEC check against Reversed-Z)
    BackdropPost,   // 3D replaced by a constant colour at the pre-HUD marker, post-process on
    BackdropNoPost, // same, bloom / tonemap / CAS off: the HUD must be identical
};

struct M4TaskSpec {
    const char* name;
    int32_t entrance;
    uint8_t linkAge;
    uint8_t tunic;
    uint32_t windowWidth;
    M4Variant variant;
};

constexpr uint32_t kM4WindowHeight = 720;
constexpr M4TaskSpec kM4Tasks[] = {
    { "prime_kokiri", ENTR_KOKIRI_FOREST_0, LINK_AGE_CHILD, EQUIP_VALUE_TUNIC_KOKIRI, 1280, M4Variant::Profile },
    { "zdec_kokiri_reversed", ENTR_KOKIRI_FOREST_0, LINK_AGE_CHILD, EQUIP_VALUE_TUNIC_KOKIRI, 1280, M4Variant::Profile },
    { "zdec_kokiri_forward", ENTR_KOKIRI_FOREST_0, LINK_AGE_CHILD, EQUIP_VALUE_TUNIC_KOKIRI, 1280, M4Variant::ForwardZ },
    { "hud_kokiri_post", ENTR_KOKIRI_FOREST_0, LINK_AGE_CHILD, EQUIP_VALUE_TUNIC_KOKIRI, 1280, M4Variant::BackdropPost },
    { "hud_kokiri_nopost", ENTR_KOKIRI_FOREST_0, LINK_AGE_CHILD, EQUIP_VALUE_TUNIC_KOKIRI, 1280,
      M4Variant::BackdropNoPost },
    { "prime_fire", ENTR_FIRE_TEMPLE_ENTRANCE, LINK_AGE_ADULT, EQUIP_VALUE_TUNIC_GORON, 1280, M4Variant::Profile },
    { "zdec_fire_reversed", ENTR_FIRE_TEMPLE_ENTRANCE, LINK_AGE_ADULT, EQUIP_VALUE_TUNIC_GORON, 1280, M4Variant::Profile },
    { "zdec_fire_forward", ENTR_FIRE_TEMPLE_ENTRANCE, LINK_AGE_ADULT, EQUIP_VALUE_TUNIC_GORON, 1280, M4Variant::ForwardZ },
    { "prime_market", ENTR_MARKET_SOUTH_EXIT, LINK_AGE_CHILD, EQUIP_VALUE_TUNIC_KOKIRI, 1280, M4Variant::Profile },
    { "hud_market_post", ENTR_MARKET_SOUTH_EXIT, LINK_AGE_CHILD, EQUIP_VALUE_TUNIC_KOKIRI, 1280, M4Variant::BackdropPost },
    { "hud_market_nopost", ENTR_MARKET_SOUTH_EXIT, LINK_AGE_CHILD, EQUIP_VALUE_TUNIC_KOKIRI, 1280,
      M4Variant::BackdropNoPost },
    { "back_alley", ENTR_BACK_ALLEY_DAY_0, LINK_AGE_CHILD, EQUIP_VALUE_TUNIC_KOKIRI, 1280, M4Variant::Profile },
    { "market_21x9", ENTR_MARKET_SOUTH_EXIT, LINK_AGE_CHILD, EQUIP_VALUE_TUNIC_KOKIRI, 1680, M4Variant::Profile },
};

struct M4TaskResult {
    bool valid = false;
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> rgba;
    float aspect = 0.0f;
    int32_t roomShape = -1;
    bool prerendered = false;
    uint32_t sceneTargetWidth = 0, sceneTargetHeight = 0;
    uint32_t captureFrame = 0;
};

struct ImageDiff {
    bool comparable = false;
    uint64_t pixels = 0;
    uint64_t differing = 0;    // any channel differs
    uint64_t significant = 0;  // max channel delta > 16
    uint32_t maxDelta = 0;
};

// Leak test: a warm-up cycle fills every cache (textures + mips, shaders, render targets), then the steady-state
// cycle must not grow. Both cycles visit the same rooms in the same order.
// Diagnostic split of the private bytes: busy bytes of every process heap (CRT / C++ allocations live there),
// the remainder being VirtualAlloc'd memory (driver pools, D3D upload heaps).
static uint64_t QueryHeapBusyBytes() noexcept {
    HANDLE heaps[64];
    const DWORD n = GetProcessHeaps(64, heaps);
    uint64_t busy = 0;
    for (DWORD i = 0; i < n && i < 64; ++i) {
        if (!HeapLock(heaps[i])) {
            continue;
        }
        PROCESS_HEAP_ENTRY e{};
        while (HeapWalk(heaps[i], &e)) {
            if ((e.wFlags & PROCESS_HEAP_ENTRY_BUSY) != 0) {
                busy += e.cbData;
            }
        }
        HeapUnlock(heaps[i]);
    }
    return busy;
}

constexpr uint32_t kStressRoomsPerCycle = 20;
constexpr int64_t kSteadyStateMaxBytes = 4LL * 1024LL * 1024LL;
constexpr int64_t kTotalMaxBytes = 24LL * 1024LL * 1024LL;

enum class HarnessPhase {
    Inactive = 0,
    M0Verify,
    SceneWarmup,
    SceneMeasure,
    PauseVerify,
    M3Teleport,
    M3SceneCut,
    M3Culling,
    M3Prerendered,
    M4Captures,
    RoomStressTest,
    Done,
    Failed,
};

struct M3SceneInterp {
    uint32_t subframesPerTick = 0;  // sub-frames presented in the last measured tick
    uint32_t subframeMismatchTicks = 0;
    FrameInterpolationStats stats{};
    int32_t roomShape = -1;
    bool prerenderedRoom = false;
    float captureAspect = 0.0f;
    bool captureAspectOk = false;
};

struct M3Pass {
    uint32_t fps = 0;
    std::vector<oot::testing::SceneBenchResult> scenes;
    std::vector<M3SceneInterp> interp;
    std::vector<uint32_t> captureFrames;
};

struct M3CutTest {
    FrameInterpolationStats stats{};
    bool done = false;
};

struct M3PrerenderedTest {
    size_t candidate = 0;
    bool found = false;
    int32_t entrance = -1;
    int32_t sceneNum = -1;
    std::vector<int32_t> candidateShapes; // room shape seen in each visited candidate
    float captureAspect = 0.0f;
    bool captureArmed = false;
    bool captureValid = false;
};

struct M3CullSample {
    uint32_t windowWidth = 0;
    float aspect = 0.0f;
    uint32_t bandActorSamples = 0; // actor-ticks inside the widescreen band (outside the 4:3 frame)
    uint32_t bandActorsDrawn = 0;
    bool captureValid = false;
};

struct HarnessState {
    oot::cli::ModTestArgs args{};
    HarnessPhase phase = HarnessPhase::Inactive;
    std::filesystem::path repoRoot;
    std::filesystem::path runtimeAssetsDir;
    std::filesystem::path captureDir;
    std::filesystem::path benchmarkJsonPath;

    size_t sceneIndex = 0;
    uint32_t phaseFrame = 0;
    uint32_t warmupFrames = 25;
    bool pendingSceneTransition = false;
    bool captureArmed = false;
    bool capturedCurrentScene = false;
    uint32_t sceneInitGameplayFrame = 0; // play->gameplayFrames at the end of the current scene's Play_Init
    uint32_t captureSceneGameplayFrame = 0;
    bool currentSceneCaptureValid = false;
    std::string currentSceneCapturePath;
    uint64_t sceneStartHeapBytes = 0;
    std::vector<oot::testing::FramePerfSample> sceneSamples;
    std::vector<oot::testing::SceneBenchResult> sceneResults;

    std::vector<uint32_t> sceneCaptureFrames; // scene gameplay frame of each reference capture

    // M2: KaleidoScope 1-frame pause validation
    bool pauseTriggered = false;
    bool pauseCaptureDone = false;
    bool pauseCaptureValid = false;
    uint32_t pauseOpenFrames = 0;
    uint32_t pauseWaitFrames = 0;

    // 20-room consecutive load/unload leak test
    uint32_t stressCycle = 0;
    static constexpr uint32_t kTotalStressRooms = 2 * kStressRoomsPerCycle;
    uint64_t stressBaselineBytes = 0; // Measured at room 5 of the warm-up cycle
    uint64_t stressMidBytes = 0;      // End of the warm-up cycle
    uint64_t stressEndBytes = 0;      // End of the steady-state cycle (same room as stressMidBytes)
    int64_t stressDeltaBytes = 0;     // total: end - baseline
    int64_t stressSteadyBytes = 0;    // steady state: end - mid
    double stressSlopeBytesPerRoom = 0.0; // least-squares slope over the steady-state cycle
    std::vector<uint64_t> stressBytes;    // private bytes at each room
    oot::gpu::M4LiveResources stressMidLive{}, stressEndLive{};
    bool stressLiveOk = true;
    uint64_t stressMidHeap = 0, stressEndHeap = 0; // diagnostic: process heaps busy bytes
    bool stressPassed = false;
    bool determinism20HzOk = true;

    // M3
    size_t m3PassIndex = 0;
    std::vector<M3Pass> m3Passes;
    M3SceneInterp m3CurrentScene{};
    M3CutTest m3Teleport{};
    M3CutTest m3SceneCut{};
    std::vector<M3CullSample> m3Cull;
    M3PrerenderedTest m3Prerendered{};
    bool m3CullCaptureArmed = false;
    float m3EulerReplayMaxError = -1.0f; // measured once, at the first Play_Init

    // M4
    size_t m4TaskIndex = 0;
    bool m4CaptureArmed = false;
    std::vector<M4TaskResult> m4Results;
    oot::gpu::M4RenderSettings m4BaseSettings{};

    bool shouldExit = false;
    int exitCode = 0;
};

HarnessState g_harness;

std::filesystem::path FindRepoRootWithRuntimeAssets() {
    std::vector<std::filesystem::path> roots;
    std::error_code ec;
    roots.push_back(std::filesystem::current_path(ec));
#ifdef _WIN32
    wchar_t exePath[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
        roots.push_back(std::filesystem::path(exePath).parent_path());
    }
#endif
    for (const auto& start : roots) {
        std::filesystem::path cur = start;
        for (int depth = 0; depth < 8 && !cur.empty(); ++depth) {
            const auto rt = cur / "runtime_assets";
            if (std::filesystem::exists(rt / "soh.o2r", ec) &&
                (std::filesystem::exists(rt / "oot.o2r", ec) || std::filesystem::exists(rt / "oot-mq.o2r", ec))) {
                return cur;
            }
            if (!cur.has_parent_path() || cur.parent_path() == cur) {
                break;
            }
            cur = cur.parent_path();
        }
    }
    return std::filesystem::current_path(ec);
}

void ApplyDeterministicSaveState(const ReferenceSceneSpec& spec) {
    Sram_InitDebugSave();
    gSaveContext.gameMode = GAMEMODE_NORMAL;
    gSaveContext.cutsceneIndex = 0;
    gSaveContext.nextCutsceneIndex = 0xFFEF;
    gSaveContext.respawnFlag = 0;
    gSaveContext.magicLevel = 1;
    gSaveContext.magic = 0x30;
    gSaveContext.healthCapacity = 0x100;
    gSaveContext.health = 0x100;
    gSaveContext.linkAge = spec.linkAge;
    gSaveContext.entranceIndex = spec.entranceIndex;
    gSaveContext.dayTime = spec.dayTime;
    gSaveContext.skyboxTime = spec.dayTime;
    gSaveContext.nextDayTime = 0xFFFF;
    gSaveContext.equips.equipment = (gSaveContext.equips.equipment & ~0x00F0) | ((spec.tunicValue & 0xF) << 4);
    if (spec.linkAge == LINK_AGE_ADULT) {
        gSaveContext.equips.equipment = (gSaveContext.equips.equipment & ~0x000F) | EQUIP_VALUE_SWORD_MASTER;
        gSaveContext.equips.buttonItems[0] = ITEM_SWORD_MASTER;
    } else {
        gSaveContext.equips.equipment = (gSaveContext.equips.equipment & ~0x000F) | EQUIP_VALUE_SWORD_KOKIRI;
        gSaveContext.equips.buttonItems[0] = ITEM_SWORD_KOKIRI;
    }
    // Suppress opening / Deku / field first-visit cutscenes so scenes settle immediately
    gSaveContext.eventChkInf[0] |= 0xFFFF;
    gSaveContext.eventChkInf[1] |= 0xFFFF;
    gSaveContext.eventChkInf[2] |= 0xFFFF;
    gSaveContext.eventChkInf[3] |= 0xFFFF;
    Rand_Seed(kHarnessRngSeed);
}

bool ArmActiveFramebufferCapture() {
    auto ctx = Ship::Context::GetRawInstance();
    if (!ctx) {
        return false;
    }
    auto wnd = std::dynamic_pointer_cast<Fast::Fast3dWindow>(ctx->GetWindow());
    if (!wnd) {
        return false;
    }
    auto interp = wnd->GetInterpreterWeak().lock();
    if (!interp) {
        return false;
    }
    auto* rapi = dynamic_cast<Fast::GfxRenderingAPIDX11*>(interp->GetCurrentRenderingAPI());
    if (!rapi) {
        return false;
    }
    rapi->RequestFrameCapture();
    return true;
}

// Pixels of the last capture (M4 compares captures in-process).
std::vector<uint8_t> g_lastCaptureRgba;
uint32_t g_lastCaptureW = 0, g_lastCaptureH = 0;

bool CaptureActiveFramebufferToPng(const std::string& path, double& outMean, double& outStdDev,
                                   float* outAspect = nullptr) {
    auto ctx = Ship::Context::GetRawInstance();
    if (!ctx) {
        return false;
    }
    auto wnd = std::dynamic_pointer_cast<Fast::Fast3dWindow>(ctx->GetWindow());
    if (!wnd) {
        return false;
    }
    auto interp = wnd->GetInterpreterWeak().lock();
    if (!interp) {
        return false;
    }
    auto* rapi = dynamic_cast<Fast::GfxRenderingAPIDX11*>(interp->GetCurrentRenderingAPI());
    if (!rapi) {
        return false;
    }

    uint32_t w = 0, h = 0;
    std::vector<uint8_t> rgba;
    if (!rapi->ConsumeFrameCaptureRGBA8(w, h, rgba)) {
        return false;
    }
    if (outAspect != nullptr && h > 0) {
        // Aspect of the picture actually shown: pillarbox bars are columns of exact black at both edges of the
        // window back buffer, so they are excluded from the width.
        auto columnIsBar = [&](uint32_t x) {
            for (uint32_t y = 0; y < h; ++y) {
                const uint8_t* px = &rgba[(static_cast<size_t>(y) * w + x) * 4];
                if (px[0] != 0 || px[1] != 0 || px[2] != 0) {
                    return false;
                }
            }
            return true;
        };
        uint32_t left = 0;
        while (left < w && columnIsBar(left)) {
            ++left;
        }
        uint32_t right = w;
        while (right > left && columnIsBar(right - 1)) {
            --right;
        }
        *outAspect = static_cast<float>(right - left) / static_cast<float>(h);
    }
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    if (!oot::testing::WriteRgba8Png(path, w, h, rgba.data())) {
        return false;
    }
    const bool ok = oot::testing::ValidateCapturedRgba8Image(w, h, rgba.data(), outMean, outStdDev);
    g_lastCaptureRgba = std::move(rgba);
    g_lastCaptureW = w;
    g_lastCaptureH = h;
    return ok;
}

void WriteScenesJson(std::ofstream& out) {
    out << "  \"scenes\": [\n";
    for (size_t i = 0; i < g_harness.sceneResults.size(); ++i) {
        const auto& r = g_harness.sceneResults[i];
        const uint32_t captureFrame = i < g_harness.sceneCaptureFrames.size() ? g_harness.sceneCaptureFrames[i] : 0;
        out << "    {\n";
        out << "      \"slug\": \"" << r.slug << "\",\n";
        out << "      \"entrance_index\": " << r.entranceIndex << ",\n";
        out << "      \"frames\": " << r.frameCount << ",\n";
        out << "      \"avg_frame_ms\": " << r.avgFrameMs << ",\n";
        out << "      \"p99_frame_ms\": " << r.p99FrameMs << ",\n";
        out << "      \"cpu_sim_ms\": " << r.avgCpuSimMs << ",\n";
        out << "      \"gpu_submit_ms\": " << r.avgGpuSubmitMs << ",\n";
        out << "      \"gpu_timeline\": { \"valid_frames\": " << r.gpuValidFrames << ", \"avg_ms\": " << r.avgGpuMs
            << ", \"p99_ms\": " << r.p99GpuMs << ", \"scene3d_ms\": " << r.avgGpuScene3dMs
            << ", \"shadow_ms\": " << r.avgGpuShadowMs << ", \"ao_ms\": " << r.avgGpuAoMs
            << ", \"post_ms\": " << r.avgGpuPostMs << ", \"hud_ms\": " << r.avgGpuHudMs << " },\n";
        out << "      \"draw_calls\": " << r.avgDrawCalls << ",\n";
        out << "      \"rdp_state_changes\": " << r.avgRdpStateChanges << ",\n";
        out << "      \"gpu_state_binds\": " << r.avgGpuStateBinds << ",\n";
        out << "      \"heap_bytes_delta\": " << r.heapBytesDelta << ",\n";
        out << "      \"capture_scene_frame\": " << captureFrame << ",\n";
        out << "      \"capture_valid\": " << (r.captureValid ? "true" : "false") << "\n";
        out << "    }" << (i + 1 < g_harness.sceneResults.size() ? "," : "") << "\n";
    }
    out << "  ],\n";
    const auto& ml = g_harness.stressMidLive;
    const auto& el = g_harness.stressEndLive;
    out << "  \"room_cycle_leak_test\": {\n";
    out << "    \"rooms_tested\": " << HarnessState::kTotalStressRooms << ",\n";
    out << "    \"rooms_per_cycle\": " << kStressRoomsPerCycle << ",\n";
    out << "    \"warmup_private_bytes\": " << g_harness.stressBaselineBytes << ",\n";
    out << "    \"mid_private_bytes\": " << g_harness.stressMidBytes << ",\n";
    out << "    \"end_private_bytes\": " << g_harness.stressEndBytes << ",\n";
    out << "    \"delta_bytes\": " << g_harness.stressDeltaBytes << ",\n";
    out << "    \"steady_state_delta_bytes\": " << g_harness.stressSteadyBytes << ",\n";
    out << "    \"steady_state_slope_bytes_per_room\": " << g_harness.stressSlopeBytesPerRoom << ",\n";
    out << "    \"live_objects_mid\": { \"textures\": " << ml.textures << ", \"texture_bytes\": " << ml.textureBytes
        << ", \"samplers\": " << ml.samplers << ", \"shader_programs\": " << ml.shaderPrograms
        << ", \"framebuffers\": " << ml.framebuffers << ", \"gpu_local_bytes\": " << ml.gpuLocalBytes
        << ", \"gpu_nonlocal_bytes\": " << ml.gpuNonLocalBytes << " },\n";
    out << "    \"live_objects_end\": { \"textures\": " << el.textures << ", \"texture_bytes\": " << el.textureBytes
        << ", \"samplers\": " << el.samplers << ", \"shader_programs\": " << el.shaderPrograms
        << ", \"framebuffers\": " << el.framebuffers << ", \"gpu_local_bytes\": " << el.gpuLocalBytes
        << ", \"gpu_nonlocal_bytes\": " << el.gpuNonLocalBytes << " },\n";
    out << "    \"live_objects_stable\": " << (g_harness.stressLiveOk ? "true" : "false") << ",\n";
    out << "    \"passed\": " << (g_harness.stressPassed ? "true" : "false") << "\n";
    out << "  }\n";
}

void WriteM1BaselineJson() {
    std::error_code ec;
    if (g_harness.benchmarkJsonPath.has_parent_path()) {
        std::filesystem::create_directories(g_harness.benchmarkJsonPath.parent_path(), ec);
    }

    std::ofstream out(g_harness.benchmarkJsonPath, std::ios::trunc);
    if (!out) {
        std::fprintf(stderr, "[MOD-TEST][M1] Failed to write %s\n", g_harness.benchmarkJsonPath.string().c_str());
        return;
    }

    out << "{\n";
    out << "  \"milestone\": \"M1\",\n";
    out << "  \"profile\": \"" << oot::core::GetActiveProfileConfig().name << "\",\n";
    out << "  \"r_update_rate_20hz_invariant\": " << (g_harness.determinism20HzOk ? "true" : "false") << ",\n";
    out << "  \"frames_per_scene\": " << g_harness.args.benchFramesPerScene << ",\n";
    WriteScenesJson(out);
    out << "}\n";
    out.flush();
}

void PrintScenesTable() {
    std::printf("%-15s | %8s | %8s | %8s | %8s | %6s | %7s | %7s | %10s | %5s | %s | %s\n", "Scene", "avg_ms",
                "p99_ms", "cpu_ms", "gpu_ms", "draws", "rdp_chg", "binds", "heap_delta", "frame", "PNG",
                "gpu_timeline avg/p99 (shadow+scene3d+ao+post+hud)");
    std::printf("---------------------------------------------------------------------------------------------------"
                "-----------------------\n");
    for (size_t i = 0; i < g_harness.sceneResults.size(); ++i) {
        const auto& r = g_harness.sceneResults[i];
        const uint32_t captureFrame = i < g_harness.sceneCaptureFrames.size() ? g_harness.sceneCaptureFrames[i] : 0;
        std::printf("%-15s | %8.3f | %8.3f | %8.3f | %8.3f | %6.1f | %7.1f | %7.1f | %10lld | %5u | %s | "
                    "%.3f/%.3f (%.3f+%.3f+%.3f+%.3f+%.3f) n=%u\n",
                    r.slug.c_str(), r.avgFrameMs, r.p99FrameMs, r.avgCpuSimMs, r.avgGpuSubmitMs, r.avgDrawCalls,
                    r.avgRdpStateChanges, r.avgGpuStateBinds, static_cast<long long>(r.heapBytesDelta), captureFrame,
                    r.captureValid ? "PASS" : "FAIL", r.avgGpuMs, r.p99GpuMs, r.avgGpuShadowMs, r.avgGpuScene3dMs,
                    r.avgGpuAoMs, r.avgGpuPostMs, r.avgGpuHudMs, r.gpuValidFrames);
    }
}

void PrintM4PostStats() {
    const oot::gpu::M4PostStats st = oot::gpu::M4PostFx::Instance().Stats();
    const oot::gpu::M4RenderSettings m4 = oot::gpu::GetM4Settings();
    std::printf("M4 Scene: ready=%s rz=%d hdr=%d target=%ux%u msaa=%u bloom_levels=%u bloom=%d tonemap=%d cas=%d "
                "prehud=%llu endframe=%llu copies=%llu creations=%llu\n",
                oot::gpu::M4PostFx::Instance().IsReady() ? "YES" : "NO", m4.reversedZ ? 1 : 0, m4.hdrScene ? 1 : 0,
                st.sceneWidth, st.sceneHeight, st.sceneSamples, st.bloomLevels, m4.bloom ? 1 : 0, m4.tonemap ? 1 : 0,
                m4.cas ? 1 : 0, static_cast<unsigned long long>(st.compositesPreHud),
                static_cast<unsigned long long>(st.compositesEndFrame), static_cast<unsigned long long>(st.sceneCopies),
                static_cast<unsigned long long>(st.targetCreations));
    if (auto ctx = Ship::Context::GetRawInstance()) {
        if (auto wnd = std::dynamic_pointer_cast<Fast::Fast3dWindow>(ctx->GetWindow())) {
            if (auto interp = wnd->GetInterpreterWeak().lock()) {
                if (auto* rapi = dynamic_cast<Fast::GfxRenderingAPIDX11*>(interp->GetCurrentRenderingAPI())) {
                    const Fast::GfxRenderingAPIDX11::M4DepthStats depthStats = rapi->mM4DepthStats;
                    using ull = unsigned long long;
                    std::printf("Pixel depth queries: sync=%llu async exact=%llu nearest=%llu far=%llu ring_waits=%llu\n",
                                static_cast<ull>(depthStats.sync), static_cast<ull>(depthStats.exact),
                                static_cast<ull>(depthStats.nearest), static_cast<ull>(depthStats.farFallback),
                                static_cast<ull>(depthStats.blocked));
                    const Fast::GfxRenderingAPIDX11::M4LightStats& ls = rapi->mM4LightStats;
                    const double lf = ls.frames ? (double)ls.frames : 1.0;
                    const double sf = ls.shadowFrames ? (double)ls.shadowFrames : 1.0;
                    std::printf("M4 Lighting: frames=%llu light_sets=%llu (%.1f/frame) points avg=%.2f max=%u "
                                "shadow_frames=%llu casters avg=%.0f max=%u tris\n",
                                static_cast<ull>(ls.frames), static_cast<ull>(ls.lightSets),
                                (double)ls.lightSets / lf, (double)ls.pointLightsSum / lf, ls.maxPointLights,
                                static_cast<ull>(ls.shadowFrames), (double)ls.casterTriangles / sf,
                                ls.maxCasterTriangles);
                    std::printf("M4 Shadow casters rejected (tris): all3d=%llu accepted=%llu alpha=%llu no_ztest=%llu no_zwrite=%llu decal=%llu no_light_layout=%llu\n",
                                static_cast<ull>(ls.allTris), static_cast<ull>(ls.accTris),
                                static_cast<ull>(ls.rejTris[0]), static_cast<ull>(ls.rejTris[1]),
                                static_cast<ull>(ls.rejTris[2]), static_cast<ull>(ls.rejTris[3]),
                                static_cast<ull>(ls.rejTris[4]));
                    std::printf("M4 Water / background draws: water=%llu bicubic_bg=%llu bg_hd=%u\n",
                                static_cast<ull>(ls.waterDraws),
                                static_cast<ull>(oot::gpu::GetMaterialStats().bgDraws),
                                oot::gpu::GetMaterialStats().bgReplaced);
                    const oot::gpu::MaterialStats& mst = oot::gpu::GetMaterialStats();
                    std::printf("PBR materials: manifest=%u matched_textures=%u hd_albedo=%u albedo_rejected=%u "
                                "albedo_kept_mod=%u load_failures=%u pbr_draws=%llu/%llu (%.1f%%)\n",
                                mst.manifestEntries, mst.texturesMatched, mst.albedoReplaced, mst.albedoRejected,
                                mst.albedoKeptMod,
                                mst.loadFailures, static_cast<ull>(mst.pbrDraws), static_cast<ull>(mst.draws3d),
                                mst.draws3d ? 100.0 * (double)mst.pbrDraws / (double)mst.draws3d : 0.0);
                    for (const std::string& smp : mst.samples) {
                        std::printf("  PBR sample: %s\n", smp.c_str());
                    }
                }
            }
        }
    }
}

void PrintLeakAndDeterminism() {
    PrintM4PostStats();
    const auto& ml = g_harness.stressMidLive;
    const auto& el = g_harness.stressEndLive;
    std::printf("Room-Cycle Leak Test (%u warm-up + %u steady rooms): total=%+.1f MB (<= %.0f), steady=%+.2f MB "
                "(<= %.0f), slope=%+.3f MB/room -> %s\n",
                kStressRoomsPerCycle, kStressRoomsPerCycle, g_harness.stressDeltaBytes / 1048576.0,
                kTotalMaxBytes / 1048576.0, g_harness.stressSteadyBytes / 1048576.0,
                kSteadyStateMaxBytes / 1048576.0, g_harness.stressSlopeBytesPerRoom / 1048576.0,
                g_harness.stressPassed ? "PASS" : "FAIL");
    std::printf("  live objects mid->end: textures %u->%u (%.1f->%.1f MB), samplers %u->%u, programs %u->%u, "
                "framebuffers %u->%u, gpu local %.1f->%.1f MB, non-local %.1f->%.1f MB -> %s\n",
                ml.textures, el.textures, ml.textureBytes / 1048576.0, el.textureBytes / 1048576.0, ml.samplers,
                el.samplers, ml.shaderPrograms, el.shaderPrograms, ml.framebuffers, el.framebuffers,
                ml.gpuLocalBytes / 1048576.0, el.gpuLocalBytes / 1048576.0, ml.gpuNonLocalBytes / 1048576.0,
                el.gpuNonLocalBytes / 1048576.0, g_harness.stressLiveOk ? "STABLE" : "GROWING");
    std::printf("  heap busy mid->end: %.1f->%.1f MB (%+.2f MB; rest of the private bytes: %+.2f MB)\n",
                g_harness.stressMidHeap / 1048576.0, g_harness.stressEndHeap / 1048576.0,
                ((double)g_harness.stressEndHeap - (double)g_harness.stressMidHeap) / 1048576.0,
                ((double)g_harness.stressSteadyBytes - ((double)g_harness.stressEndHeap - (double)g_harness.stressMidHeap)) /
                    1048576.0);
    std::printf("20 Hz Simulation Invariant (R_UPDATE_RATE == 3): %s\n", g_harness.determinism20HzOk ? "PASS" : "FAIL");
}

void PrintM1SummaryTable() {
    std::printf("\n=== M1 BASELINE BENCHMARK SUMMARY (%s) ===\n", oot::core::GetActiveProfileConfig().name);
    PrintScenesTable();
    PrintLeakAndDeterminism();
    std::printf("\n");
    std::fflush(stdout);
}

bool AllCapturesAtDeterministicFrame() {
    if (g_harness.sceneCaptureFrames.size() != g_harness.sceneResults.size() || g_harness.sceneResults.empty()) {
        return false;
    }
    for (const uint32_t f : g_harness.sceneCaptureFrames) {
        if (f != kCaptureSceneGameplayFrame) {
            return false;
        }
    }
    return true;
}

// Warm-cache contract: a run that loaded the cache from disk must not compile anything (the six reference scenes
// and the room cycle only use shaders already seen); a cold run must have persisted what it compiled.
bool ShaderCacheContractHolds(const oot::gpu::ShaderDiskCacheStats& s, bool diskCacheExists) {
    if (!diskCacheExists || s.cachedEntries == 0) {
        return false;
    }
    return s.loadedFromDisk ? (s.syncCompiles == 0) : (s.diskWrites >= 1);
}

void WriteM2Json(const oot::gpu::ShaderDiskCacheStats& shaderStats, bool diskCacheExists, uint64_t diskCacheBytes,
                 bool capturesDeterministic) {
    std::error_code ec;
    if (g_harness.benchmarkJsonPath.has_parent_path()) {
        std::filesystem::create_directories(g_harness.benchmarkJsonPath.parent_path(), ec);
    }

    std::ofstream out(g_harness.benchmarkJsonPath, std::ios::trunc);
    if (!out) {
        std::fprintf(stderr, "[MOD-TEST][M2] Failed to write %s\n", g_harness.benchmarkJsonPath.string().c_str());
        return;
    }

    out << "{\n";
    out << "  \"milestone\": \"M2\",\n";
    out << "  \"profile\": \"" << oot::core::GetActiveProfileConfig().name << "\",\n";
    out << "  \"r_update_rate_20hz_invariant\": " << (g_harness.determinism20HzOk ? "true" : "false") << ",\n";
    out << "  \"frames_per_scene\": " << g_harness.args.benchFramesPerScene << ",\n";
    out << "  \"captures_deterministic_frame\": " << (capturesDeterministic ? "true" : "false") << ",\n";
    out << "  \"shader_cache\": {\n";
    out << "    \"disk_file_exists\": " << (diskCacheExists ? "true" : "false") << ",\n";
    out << "    \"disk_file_bytes\": " << diskCacheBytes << ",\n";
    out << "    \"cached_entries\": " << shaderStats.cachedEntries << ",\n";
    out << "    \"memory_hits\": " << shaderStats.memoryHits << ",\n";
    out << "    \"sync_compiles\": " << shaderStats.syncCompiles << ",\n";
    out << "    \"disk_writes\": " << shaderStats.diskWrites << ",\n";
    out << "    \"loaded_from_disk\": " << (shaderStats.loadedFromDisk ? "true" : "false") << "\n";
    out << "  },\n";
    out << "  \"kaleidoscope_1frame_pause\": {\n";
    out << "    \"open_frames\": " << g_harness.pauseOpenFrames << ",\n";
    out << "    \"capture_valid\": " << (g_harness.pauseCaptureValid ? "true" : "false") << "\n";
    out << "  },\n";
    WriteScenesJson(out);
    out << "}\n";
    out.flush();
}

void PrintM2SummaryTable(const oot::gpu::ShaderDiskCacheStats& shaderStats, uint64_t diskCacheBytes,
                         bool capturesDeterministic, bool shaderContractOk) {
    std::printf("\n=== M2 BENCHMARK SUMMARY (%s) ===\n", oot::core::GetActiveProfileConfig().name);
    PrintScenesTable();
    std::printf("Shader Disk Cache: bytes=%llu, entries=%zu, hits=%llu, sync=%llu, disk_writes=%llu, from_disk=%s -> %s\n",
                static_cast<unsigned long long>(diskCacheBytes), shaderStats.cachedEntries,
                static_cast<unsigned long long>(shaderStats.memoryHits),
                static_cast<unsigned long long>(shaderStats.syncCompiles),
                static_cast<unsigned long long>(shaderStats.diskWrites), shaderStats.loadedFromDisk ? "YES" : "NO",
                shaderContractOk ? "PASS" : "FAIL");
    std::printf("KaleidoScope 1-Frame Pause: frames=%u PNG=%s\n", g_harness.pauseOpenFrames,
                g_harness.pauseCaptureValid ? "PASS" : "FAIL");
    std::printf("Deterministic captures (scene gameplay frame %u): %s\n", kCaptureSceneGameplayFrame,
                capturesDeterministic ? "PASS" : "FAIL");
    PrintLeakAndDeterminism();
    std::printf("Perf non-regression vs M1 is gated out-of-process: scripts/bench_ab.ps1 (interleaved medians).\n\n");
    std::fflush(stdout);
}

void RequestCloseWindow() {
    g_harness.shouldExit = true;
    auto ctx = Ship::Context::GetRawInstance();
    if (ctx && ctx->GetWindow()) {
        ctx->GetWindow()->Close();
    }
}

void TriggerSceneTransition(PlayState* play, int32_t entranceIndex, uint8_t linkAge, uint16_t dayTime, uint8_t tunic) {
    gSaveContext.linkAge = linkAge;
    gSaveContext.dayTime = dayTime;
    gSaveContext.skyboxTime = dayTime;
    gSaveContext.nextDayTime = 0xFFFF;
    gSaveContext.cutsceneIndex = 0;
    gSaveContext.nextCutsceneIndex = 0xFFEF;
    gSaveContext.equips.equipment = (gSaveContext.equips.equipment & ~0x00F0) | ((tunic & 0xF) << 4);
    if (linkAge == LINK_AGE_ADULT) {
        gSaveContext.equips.equipment = (gSaveContext.equips.equipment & ~0x000F) | EQUIP_VALUE_SWORD_MASTER;
        gSaveContext.equips.buttonItems[0] = ITEM_SWORD_MASTER;
    } else {
        gSaveContext.equips.equipment = (gSaveContext.equips.equipment & ~0x000F) | EQUIP_VALUE_SWORD_KOKIRI;
        gSaveContext.equips.buttonItems[0] = ITEM_SWORD_KOKIRI;
    }
    Rand_Seed(kHarnessRngSeed);

    play->nextEntranceIndex = entranceIndex;
    play->transitionTrigger = TRANS_TRIGGER_START;
    play->transitionType = TRANS_TYPE_INSTANT;
}

// ---------------------------------------------------------------------------------------------------------------
// M3: sub-frame interpolation, cut detection, Hor+ culling, pre-rendered room pillarbox

bool IsM3() {
    return g_harness.args.suite == oot::cli::ModTestSuite::M3;
}

void SetInterpolationFps(uint32_t fps) {
    if (auto ctx = Ship::Context::GetRawInstance()) {
        if (auto cvars = ctx->GetConsoleVariables()) {
            cvars->SetInteger(CVAR_SETTING("InterpolationFPS"), static_cast<int32_t>(fps));
        }
    }
}

std::shared_ptr<Fast::Interpreter> ActiveInterpreter() {
    auto ctx = Ship::Context::GetRawInstance();
    auto wnd = ctx ? std::dynamic_pointer_cast<Fast::Fast3dWindow>(ctx->GetWindow()) : nullptr;
    return wnd ? wnd->GetInterpreterWeak().lock() : nullptr;
}

// Frames presented for the tick that just ran (RunCommands draws one per interpolation step).
uint32_t PresentedSubframesLastTick() {
    const auto interp = ActiveInterpreter();
    return interp ? static_cast<uint32_t>(interp->mInterpolationIndex) : 0u;
}

void SetGameWindowWidth(uint32_t width) {
    auto ctx = Ship::Context::GetRawInstance();
    if (auto wnd = ctx ? std::dynamic_pointer_cast<Fast::Fast3dWindow>(ctx->GetWindow()) : nullptr) {
        wnd->SetCurrentDimensions(false, width, kM3WindowHeight);
    }
}

std::string M3CaptureDir() {
    return (g_harness.captureDir / ("hz" + std::to_string(g_harness.m3Passes[g_harness.m3PassIndex].fps))).string();
}

// Frame interpolation replays an Euler op as Matrix_Mult(op evaluated on identity) (or Matrix_Put for the
// SetTranslateRotate variant). Checks that this equals the game's direct application on an arbitrary current
// matrix, with the engine's own matrix code. Returns the largest absolute element error.
float VerifyEulerReplayEquivalence() {
    uint32_t lcg = 0x2545F491u;
    auto next = [&lcg]() {
        lcg = lcg * 1664525u + 1013904223u;
        return static_cast<s16>(lcg >> 16);
    };
    auto maxDiff = [](const MtxF& a, const MtxF& b) {
        float m = 0.0f;
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 4; ++j) {
                m = std::max(m, std::fabs(a.mf[i][j] - b.mf[i][j]));
            }
        }
        return m;
    };
    float worst = 0.0f;
    for (int i = 0; i < 64; ++i) {
        Vec3s rot = { next(), next(), next() };
        Vec3f pos = { next() / 64.0f, next() / 64.0f, next() / 64.0f };
        MtxF base, direct, op, replay;

        Matrix_Push();
        Matrix_Put(&gMtxFClear);
        Matrix_Translate(next() / 32.0f, next() / 32.0f, next() / 32.0f, MTXMODE_APPLY);
        Matrix_RotateZYX(next(), next(), next(), MTXMODE_APPLY);
        Matrix_Scale(1.5f, 0.75f, 2.0f, MTXMODE_APPLY);
        Matrix_Get(&base);

        Matrix_RotateZYX(rot.x, rot.y, rot.z, MTXMODE_APPLY);
        Matrix_Get(&direct);
        Matrix_Put(&gMtxFClear);
        Matrix_RotateZYX(rot.x, rot.y, rot.z, MTXMODE_APPLY);
        Matrix_Get(&op);
        Matrix_Put(&base);
        Matrix_Mult(&op, MTXMODE_APPLY);
        Matrix_Get(&replay);
        worst = std::max(worst, maxDiff(direct, replay));

        Matrix_Put(&base);
        Matrix_TranslateRotateZYX(&pos, &rot);
        Matrix_Get(&direct);
        Matrix_Put(&gMtxFClear);
        Matrix_TranslateRotateZYX(&pos, &rot);
        Matrix_Get(&op);
        Matrix_Put(&base);
        Matrix_Mult(&op, MTXMODE_APPLY);
        Matrix_Get(&replay);
        worst = std::max(worst, maxDiff(direct, replay));
        Matrix_Pop();
    }
    return worst;
}

int32_t CurrentRoomShape(PlayState* play) {
    return play->roomCtx.curRoom.meshHeader != nullptr ? play->roomCtx.curRoom.meshHeader->base.type : -1;
}

bool IsPrerenderedRoom(PlayState* play) {
    return CurrentRoomShape(play) == kRoomShapePrerendered;
}

// An actor sits in the widescreen band when its bounding sphere is inside the vertical and depth limits of the
// N64 culling volume but horizontally outside the original 4:3 frame and inside the wider window. On a Hor+ view
// such an actor is visible, so it must be drawn (popping at the screen edges otherwise).
void SampleEdgeActors(PlayState* play, M3CullSample& sample) {
    const float lateral = OTRGetAspectRatio() / (4.0f / 3.0f);
    for (int32_t cat = 0; cat < ACTORCAT_MAX; ++cat) {
        for (Actor* actor = play->actorCtx.actorLists[cat].head; actor != nullptr; actor = actor->next) {
            if (actor->draw == nullptr || actor->init != nullptr || (actor->flags & ACTOR_FLAG_REACT_TO_LENS) ||
                actor->id == ACTOR_EN_VIEWER) {
                continue;
            }
            const Vec3f& p = actor->projectedPos;
            const float invW = (actor->projectedW < 1.0f) ? 1.0f : 1.0f / actor->projectedW;
            const bool inDepth = p.z > -actor->uncullZoneScale && p.z < actor->uncullZoneForward + actor->uncullZoneScale;
            const bool inHeight = ((p.y + actor->uncullZoneDownward) * invW) > -1.0f &&
                                  ((p.y - actor->uncullZoneScale) * invW) < 1.0f;
            const float x = (std::fabs(p.x) - actor->uncullZoneScale) * invW;
            if (inDepth && inHeight && x >= 1.0f && x < lateral) {
                ++sample.bandActorSamples;
                sample.bandActorsDrawn += actor->isDrawn ? 1u : 0u;
            }
        }
    }
}

void WriteStatsJson(std::ofstream& out, const FrameInterpolationStats& s, const char* indent) {
    out << "{\n";
    out << indent << "  \"interpolated_ops\": " << s.interpolatedOps << ",\n";
    out << indent << "  \"unmatched_children\": " << s.unmatchedChildren << ",\n";
    out << indent << "  \"slerp_matrices\": " << s.slerpMatrices << ",\n";
    out << indent << "  \"rotation_snaps\": " << s.rotationSnaps << ",\n";
    out << indent << "  \"linear_matrices\": " << s.linearMatrices << ",\n";
    out << indent << "  \"non_finite_matrices\": " << s.nonFiniteMatrices << ",\n";
    out << indent << "  \"paper_matrices\": " << s.paperMatrices << ",\n";
    out << indent << "  \"max_scale_deviation\": " << s.maxScaleDeviation << ",\n";
    out << indent << "  \"jump_lerps\": " << s.jumpLerps << ",\n";
    out << indent << "  \"camera_cuts\": " << s.cameraCuts << ",\n";
    out << indent << "  \"actor_cuts\": " << s.actorCuts << "\n";
    out << indent << "}";
}

uint64_t TotalNonFinite() {
    uint64_t n = g_harness.m3Teleport.stats.nonFiniteMatrices + g_harness.m3SceneCut.stats.nonFiniteMatrices;
    for (const auto& pass : g_harness.m3Passes) {
        for (const auto& si : pass.interp) {
            n += si.stats.nonFiniteMatrices;
        }
    }
    return n;
}

constexpr float kM3EulerReplayTolerance = 1e-3f;

struct M3Verdicts {
    bool eulerReplay = false;
    bool subframes = true;
    bool captures = true;
    bool pillarbox = true;
    bool finite = true;
    bool teleport = false;
    bool sceneCut = false;
    bool edgeActors = true;
    bool all = false;
};

M3Verdicts EvaluateM3() {
    M3Verdicts v;
    v.eulerReplay = g_harness.m3EulerReplayMaxError >= 0.0f &&
                    g_harness.m3EulerReplayMaxError < kM3EulerReplayTolerance;
    for (const auto& pass : g_harness.m3Passes) {
        for (size_t i = 0; i < pass.scenes.size(); ++i) {
            v.subframes = v.subframes && pass.interp[i].subframeMismatchTicks == 0;
            v.captures = v.captures && pass.scenes[i].captureValid && pass.captureFrames[i] == kCaptureSceneGameplayFrame;
            v.pillarbox = v.pillarbox && pass.interp[i].captureAspectOk;
        }
        v.captures = v.captures && pass.scenes.size() == std::size(kReferenceScenes);
    }
    v.finite = TotalNonFinite() == 0;
    // A forced teleport must be detected and never drawn as an in-between pose; a scene change must cut the
    // camera and never blend the new scene's actors with the previous scene's.
    v.teleport = g_harness.m3Teleport.done && g_harness.m3Teleport.stats.jumpLerps == 0 &&
                 g_harness.m3Teleport.stats.actorCuts >= 1;
    v.sceneCut = g_harness.m3SceneCut.done && g_harness.m3SceneCut.stats.jumpLerps == 0 &&
                 g_harness.m3SceneCut.stats.cameraCuts >= 1;
    v.edgeActors = g_harness.m3Cull.size() == 2;
    for (const auto& c : g_harness.m3Cull) {
        v.edgeActors = v.edgeActors && c.captureValid && c.bandActorSamples > 0 && c.bandActorsDrawn == c.bandActorSamples;
    }
    const auto& pre = g_harness.m3Prerendered;
    v.pillarbox = v.pillarbox && pre.found && pre.captureValid && std::fabs(pre.captureAspect - 4.0f / 3.0f) < 0.01f;
    v.all = v.eulerReplay && v.subframes && v.captures && v.pillarbox && v.finite && v.teleport && v.sceneCut && v.edgeActors &&
            g_harness.stressPassed && g_harness.determinism20HzOk;
    return v;
}

void WriteM3Json(const M3Verdicts& v) {
    std::error_code ec;
    std::filesystem::create_directories(g_harness.benchmarkJsonPath.parent_path(), ec);
    std::ofstream out(g_harness.benchmarkJsonPath, std::ios::trunc);
    if (!out) {
        std::fprintf(stderr, "[MOD-TEST][M3] Failed to write %s\n", g_harness.benchmarkJsonPath.string().c_str());
        return;
    }
    out << "{\n";
    out << "  \"milestone\": \"M3\",\n";
    out << "  \"profile\": \"" << oot::core::GetActiveProfileConfig().name << "\",\n";
    out << "  \"r_update_rate_20hz_invariant\": " << (g_harness.determinism20HzOk ? "true" : "false") << ",\n";
    out << "  \"frames_per_scene\": " << g_harness.args.benchFramesPerScene << ",\n";
    out << "  \"settings\": { \"widescreen_actor_culling\": "
        << CVarGetInteger(CVAR_ENHANCEMENT("WidescreenActorCulling"), 0)
        << ", \"draw_distance_multiplier\": " << CVarGetInteger(CVAR_ENHANCEMENT("DisableDrawDistance"), 1)
        << ", \"disable_lod\": " << CVarGetInteger(CVAR_ENHANCEMENT("DisableLOD"), 0)
        << ", \"prerendered_pillarbox\": " << CVarGetInteger(CVAR_ENHANCEMENT("PrerenderedPillarbox"), 1) << " },\n";
    out << "  \"passes\": [\n";
    for (size_t p = 0; p < g_harness.m3Passes.size(); ++p) {
        const auto& pass = g_harness.m3Passes[p];
        out << "    {\n";
        out << "      \"interpolation_fps\": " << pass.fps << ",\n";
        out << "      \"subframes_per_tick_expected\": " << pass.fps / 20 << ",\n";
        out << "      \"scenes\": [\n";
        for (size_t i = 0; i < pass.scenes.size(); ++i) {
            const auto& r = pass.scenes[i];
            const auto& si = pass.interp[i];
            const double perPresented = si.subframesPerTick > 0 ? r.avgFrameMs / si.subframesPerTick : 0.0;
            out << "        {\n";
            out << "          \"slug\": \"" << r.slug << "\",\n";
            out << "          \"ticks\": " << r.frameCount << ",\n";
            out << "          \"avg_tick_ms\": " << r.avgFrameMs << ",\n";
            out << "          \"p99_tick_ms\": " << r.p99FrameMs << ",\n";
            out << "          \"avg_presented_frame_ms\": " << perPresented << ",\n";
            out << "          \"cpu_sim_ms\": " << r.avgCpuSimMs << ",\n";
            out << "          \"gpu_submit_ms\": " << r.avgGpuSubmitMs << ",\n";
            out << "          \"draw_calls\": " << r.avgDrawCalls << ",\n";
            out << "          \"heap_bytes_delta\": " << r.heapBytesDelta << ",\n";
            out << "          \"subframes_per_tick\": " << si.subframesPerTick << ",\n";
            out << "          \"subframe_mismatch_ticks\": " << si.subframeMismatchTicks << ",\n";
            out << "          \"room_shape\": " << si.roomShape << ",\n";
            out << "          \"prerendered_room\": " << (si.prerenderedRoom ? "true" : "false") << ",\n";
            out << "          \"capture_aspect\": " << si.captureAspect << ",\n";
            out << "          \"capture_aspect_ok\": " << (si.captureAspectOk ? "true" : "false") << ",\n";
            out << "          \"capture_scene_frame\": " << pass.captureFrames[i] << ",\n";
            out << "          \"capture_valid\": " << (r.captureValid ? "true" : "false") << ",\n";
            out << "          \"interpolation\": ";
            WriteStatsJson(out, si.stats, "          ");
            out << "\n        }" << (i + 1 < pass.scenes.size() ? "," : "") << "\n";
        }
        out << "      ]\n";
        out << "    }" << (p + 1 < g_harness.m3Passes.size() ? "," : "") << "\n";
    }
    out << "  ],\n";
    out << "  \"teleport_test\": { \"interpolation_fps\": " << kM3TestFps << ", \"height\": " << kM3TeleportHeight
        << ", \"window_ticks\": " << kM3CutWindowTicks << ", \"stats\": ";
    WriteStatsJson(out, g_harness.m3Teleport.stats, "  ");
    out << " },\n";
    out << "  \"scene_cut_test\": { \"interpolation_fps\": " << kM3TestFps << ", \"window_ticks\": "
        << kM3CutWindowTicks << ", \"stats\": ";
    WriteStatsJson(out, g_harness.m3SceneCut.stats, "  ");
    out << " },\n";
    out << "  \"edge_culling\": [\n";
    for (size_t i = 0; i < g_harness.m3Cull.size(); ++i) {
        const auto& c = g_harness.m3Cull[i];
        out << "    { \"window_width\": " << c.windowWidth << ", \"window_height\": " << kM3WindowHeight
            << ", \"aspect\": " << c.aspect << ", \"band_actor_samples\": " << c.bandActorSamples
            << ", \"band_actors_drawn\": " << c.bandActorsDrawn
            << ", \"capture_valid\": " << (c.captureValid ? "true" : "false") << " }"
            << (i + 1 < g_harness.m3Cull.size() ? "," : "") << "\n";
    }
    out << "  ],\n";
    {
        const auto& pre = g_harness.m3Prerendered;
        out << "  \"prerendered_room_test\": { \"found\": " << (pre.found ? "true" : "false")
            << ", \"entrance\": " << pre.entrance << ", \"scene\": " << pre.sceneNum << ", \"candidate_room_shapes\": [";
        for (size_t i = 0; i < pre.candidateShapes.size(); ++i) {
            out << (i ? ", " : "") << pre.candidateShapes[i];
        }
        out << "], \"window_aspect\": " << static_cast<float>(kM3WideWidth) / static_cast<float>(kM3WindowHeight)
            << ", \"capture_aspect\": " << pre.captureAspect
            << ", \"capture_valid\": " << (pre.captureValid ? "true" : "false") << " },\n";
    }
    out << "  \"room_cycle_leak_test\": { \"interpolation_fps\": " << kM3TestFps
        << ", \"rooms_tested\": " << HarnessState::kTotalStressRooms
        << ", \"warmup_private_bytes\": " << g_harness.stressBaselineBytes
        << ", \"end_private_bytes\": " << g_harness.stressEndBytes << ", \"delta_bytes\": " << g_harness.stressDeltaBytes
        << ", \"passed\": " << (g_harness.stressPassed ? "true" : "false") << " },\n";
    out << "  \"euler_replay_max_error\": " << g_harness.m3EulerReplayMaxError << ",\n";
    out << "  \"verdicts\": { \"euler_replay\": " << (v.eulerReplay ? "true" : "false")
        << ", \"subframes\": " << (v.subframes ? "true" : "false")
        << ", \"deterministic_captures\": " << (v.captures ? "true" : "false")
        << ", \"prerendered_pillarbox\": " << (v.pillarbox ? "true" : "false")
        << ", \"no_nan\": " << (v.finite ? "true" : "false") << ", \"teleport_cut\": " << (v.teleport ? "true" : "false")
        << ", \"scene_cut\": " << (v.sceneCut ? "true" : "false")
        << ", \"edge_actors_drawn\": " << (v.edgeActors ? "true" : "false")
        << ", \"m3_pass\": " << (v.all ? "true" : "false") << " }\n";
    out << "}\n";
}

void PrintM3Summary(const M3Verdicts& v) {
    std::printf("\n=== M3 INTERPOLATION SUMMARY (%s) ===\n", oot::core::GetActiveProfileConfig().name);
    std::printf("%5s | %-15s | %8s | %8s | %9s | %4s | %8s | %6s | %6s | %5s | %6s | %s\n", "Hz", "Scene", "tick_ms",
                "p99_ms", "frame_ms", "sub", "interp", "snaps", "paper", "jumps", "aspect", "PNG");
    for (const auto& pass : g_harness.m3Passes) {
        for (size_t i = 0; i < pass.scenes.size(); ++i) {
            const auto& r = pass.scenes[i];
            const auto& si = pass.interp[i];
            std::printf("%5u | %-15s | %8.3f | %8.3f | %9.3f | %4u | %8llu | %6llu | %6llu | %5llu | %6.3f | %s\n",
                        pass.fps, r.slug.c_str(), r.avgFrameMs, r.p99FrameMs,
                        si.subframesPerTick > 0 ? r.avgFrameMs / si.subframesPerTick : 0.0, si.subframesPerTick,
                        static_cast<unsigned long long>(si.stats.interpolatedOps),
                        static_cast<unsigned long long>(si.stats.rotationSnaps),
                        static_cast<unsigned long long>(si.stats.paperMatrices),
                        static_cast<unsigned long long>(si.stats.jumpLerps), si.captureAspect,
                        r.captureValid ? "PASS" : "FAIL");
        }
    }
    const auto& tp = g_harness.m3Teleport.stats;
    const auto& sc = g_harness.m3SceneCut.stats;
    std::printf("Euler op replay == direct application (max error %g): %s\n", g_harness.m3EulerReplayMaxError,
                v.eulerReplay ? "PASS" : "FAIL");
    std::printf("Sub-frames per tick == fps/20 on every tick: %s\n", v.subframes ? "PASS" : "FAIL");
    std::printf("Deterministic captures (scene gameplay frame %u): %s\n", kCaptureSceneGameplayFrame,
                v.captures ? "PASS" : "FAIL");
    std::printf("Pre-rendered room (entrance %d, scene %d) capture aspect %.3f: %s\n", g_harness.m3Prerendered.entrance,
                g_harness.m3Prerendered.sceneNum, g_harness.m3Prerendered.captureAspect,
                g_harness.m3Prerendered.found ? "found" : "NOT FOUND");
    std::printf("Pre-rendered rooms pillarboxed 4:3, 3D scenes at window ratio: %s\n", v.pillarbox ? "PASS" : "FAIL");
    std::printf("No NaN/Inf interpolated matrix: %s\n", v.finite ? "PASS" : "FAIL");
    std::printf("Teleport (+%.0f units): actor_cuts=%llu camera_cuts=%llu jump_lerps=%llu -> %s\n", kM3TeleportHeight,
                static_cast<unsigned long long>(tp.actorCuts), static_cast<unsigned long long>(tp.cameraCuts),
                static_cast<unsigned long long>(tp.jumpLerps), v.teleport ? "PASS" : "FAIL");
    std::printf("Scene change: camera_cuts=%llu jump_lerps=%llu unmatched=%llu -> %s\n",
                static_cast<unsigned long long>(sc.cameraCuts), static_cast<unsigned long long>(sc.jumpLerps),
                static_cast<unsigned long long>(sc.unmatchedChildren), v.sceneCut ? "PASS" : "FAIL");
    for (const auto& c : g_harness.m3Cull) {
        std::printf("Edge actors at %ux%u (aspect %.3f): %u/%u drawn\n", c.windowWidth, kM3WindowHeight, c.aspect,
                    c.bandActorsDrawn, c.bandActorSamples);
    }
    std::printf("Edge actors (Hor+ culling): %s\n", v.edgeActors ? "PASS" : "FAIL");
    PrintLeakAndDeterminism();
    std::printf("M3: %s\n\n", v.all ? "PASS" : "FAIL");
    std::fflush(stdout);
}

void M3FinishScenePass(PlayState* play) {
    auto& pass = g_harness.m3Passes[g_harness.m3PassIndex];
    pass.scenes = g_harness.sceneResults;
    pass.captureFrames = g_harness.sceneCaptureFrames;
    g_harness.sceneResults.clear();
    g_harness.sceneCaptureFrames.clear();
    g_harness.sceneIndex = 0;

    ++g_harness.m3PassIndex;
    if (g_harness.m3PassIndex < g_harness.m3Passes.size()) {
        SetInterpolationFps(g_harness.m3Passes[g_harness.m3PassIndex].fps);
        const auto& spec = kReferenceScenes[0];
        TriggerSceneTransition(play, spec.entranceIndex, spec.linkAge, spec.dayTime, spec.tunicValue);
        g_harness.phase = HarnessPhase::SceneWarmup;
    } else {
        SetInterpolationFps(kM3TestFps);
        TriggerSceneTransition(play, kM3TestEntrance, LINK_AGE_CHILD, 0x8000, EQUIP_VALUE_TUNIC_KOKIRI);
        g_harness.phase = HarnessPhase::M3Teleport;
    }
    g_harness.phaseFrame = 0;
    g_harness.pendingSceneTransition = true;
}

void M3Step(PlayState* play) {
    ++g_harness.phaseFrame;
    if (g_harness.phase == HarnessPhase::M3Teleport) {
        if (g_harness.phaseFrame == kM3SettleTicks) {
            FrameInterpolation_ResetStats();
            GET_PLAYER(play)->actor.world.pos.y += kM3TeleportHeight;
        } else if (g_harness.phaseFrame == kM3SettleTicks + kM3CutWindowTicks) {
            FrameInterpolation_GetStats(&g_harness.m3Teleport.stats);
            g_harness.m3Teleport.done = true;
            // The window covers the scene change itself (load ticks included) and the first ticks of the new scene.
            FrameInterpolation_ResetStats();
            TriggerSceneTransition(play, kM3CutEntrance, LINK_AGE_CHILD, 0x8000, EQUIP_VALUE_TUNIC_KOKIRI);
            g_harness.phase = HarnessPhase::M3SceneCut;
            g_harness.phaseFrame = 0;
            g_harness.pendingSceneTransition = true;
        }
        return;
    }

    if (g_harness.phase == HarnessPhase::M3SceneCut) {
        if (g_harness.phaseFrame == kM3CutWindowTicks) {
            FrameInterpolation_GetStats(&g_harness.m3SceneCut.stats);
            g_harness.m3SceneCut.done = true;
            g_harness.m3Cull.clear();
            g_harness.m3Cull.push_back(M3CullSample{ kM3WideWidth });
            SetGameWindowWidth(kM3WideWidth);
            TriggerSceneTransition(play, kM3TestEntrance, LINK_AGE_CHILD, 0x8000, EQUIP_VALUE_TUNIC_KOKIRI);
            g_harness.phase = HarnessPhase::M3Culling;
            g_harness.phaseFrame = 0;
            g_harness.pendingSceneTransition = true;
        }
        return;
    }

    // M3Culling: sample the widescreen band, then capture the frame for the HUD/edge inspection.
    auto& sample = g_harness.m3Cull.back();
    const uint32_t sampleEnd = kM3CullSampleStart + kM3CullSampleTicks;
    if (g_harness.phaseFrame >= kM3CullSampleStart && g_harness.phaseFrame < sampleEnd) {
        sample.aspect = OTRGetAspectRatio();
        SampleEdgeActors(play, sample);
    }
    if (g_harness.phaseFrame + 1 == sampleEnd) {
        g_harness.m3CullCaptureArmed = ArmActiveFramebufferCapture();
    } else if (g_harness.phaseFrame == sampleEnd) {
        double mean = 0.0, stdDev = 0.0;
        const std::string name = "edge_" + std::to_string(sample.windowWidth) + "x" + std::to_string(kM3WindowHeight);
        sample.captureValid = g_harness.m3CullCaptureArmed &&
                              CaptureActiveFramebufferToPng((g_harness.captureDir / (name + ".png")).string(), mean,
                                                            stdDev);
        if (sample.windowWidth == kM3WideWidth) {
            g_harness.m3Cull.push_back(M3CullSample{ kM3UltraWideWidth });
            SetGameWindowWidth(kM3UltraWideWidth);
            g_harness.phaseFrame = 0;
        } else {
            SetGameWindowWidth(kM3WideWidth);
            g_harness.m3Prerendered = M3PrerenderedTest{};
            g_harness.phase = HarnessPhase::M3Prerendered;
            g_harness.phaseFrame = 0;
            TriggerSceneTransition(play, kM3PrerenderedEntrances[0], LINK_AGE_CHILD, 0x8000,
                                   EQUIP_VALUE_TUNIC_KOKIRI);
            g_harness.pendingSceneTransition = true;
        }
    }
}

// Loads the candidate pre-rendered rooms in turn; the first one whose room has the pre-rendered shape is captured
// at the 16:9 window size and must come out pillarboxed to 4:3.
void M3PrerenderedStep(PlayState* play) {
    auto& pre = g_harness.m3Prerendered;
    ++g_harness.phaseFrame;
    if (g_harness.phaseFrame == kM3SettleTicks && !pre.found) {
        pre.candidateShapes.push_back(CurrentRoomShape(play));
        if (IsPrerenderedRoom(play)) {
            pre.found = true;
            pre.entrance = kM3PrerenderedEntrances[pre.candidate];
            pre.sceneNum = play->sceneNum;
            pre.captureArmed = ArmActiveFramebufferCapture();
            return;
        }
        ++pre.candidate;
        if (pre.candidate < std::size(kM3PrerenderedEntrances)) {
            g_harness.phaseFrame = 0;
            TriggerSceneTransition(play, kM3PrerenderedEntrances[pre.candidate], LINK_AGE_CHILD, 0x8000,
                                   EQUIP_VALUE_TUNIC_KOKIRI);
            g_harness.pendingSceneTransition = true;
            return;
        }
    } else if (g_harness.phaseFrame == kM3SettleTicks + 1 && pre.found) {
        double mean = 0.0, stdDev = 0.0;
        pre.captureValid = pre.captureArmed &&
                           CaptureActiveFramebufferToPng((g_harness.captureDir / "prerendered_room.png").string(),
                                                         mean, stdDev, &pre.captureAspect);
    } else if (g_harness.phaseFrame < kM3SettleTicks) {
        return;
    }
    g_harness.phase = HarnessPhase::RoomStressTest;
    g_harness.stressCycle = 0;
    g_harness.phaseFrame = 0;
    TriggerSceneTransition(play, kStressTestEntrances[0], LINK_AGE_CHILD, 0x8000, EQUIP_VALUE_TUNIC_KOKIRI);
    g_harness.pendingSceneTransition = true;
}

Fast::GfxRenderingAPIDX11* ActiveDx11() {
    const auto interp = ActiveInterpreter();
    return interp ? dynamic_cast<Fast::GfxRenderingAPIDX11*>(interp->GetCurrentRenderingAPI()) : nullptr;
}

void TrimDriverMemory() {
    if (auto* rapi = ActiveDx11()) {
        rapi->M4TrimDriverMemory();
    }
}

oot::gpu::M4LiveResources QueryLive() {
    auto* rapi = ActiveDx11();
    return rapi ? rapi->M4QueryLiveResources() : oot::gpu::M4LiveResources{};
}

bool IsM4() {
    return g_harness.args.suite == oot::cli::ModTestSuite::M4;
}

ImageDiff CompareImages(const M4TaskResult& a, const M4TaskResult& b) {
    ImageDiff d{};
    if (!a.valid || !b.valid || a.width != b.width || a.height != b.height || a.rgba.size() != b.rgba.size()) {
        return d;
    }
    d.comparable = true;
    d.pixels = static_cast<uint64_t>(a.width) * a.height;
    for (size_t i = 0; i + 3 < a.rgba.size(); i += 4) {
        uint32_t m = 0;
        for (int c = 0; c < 3; ++c) {
            m = std::max<uint32_t>(m, static_cast<uint32_t>(std::abs(int(a.rgba[i + c]) - int(b.rgba[i + c]))));
        }
        if (m > 0) {
            ++d.differing;
        }
        if (m > 16) {
            ++d.significant;
        }
        d.maxDelta = std::max(d.maxDelta, m);
    }
    return d;
}

const M4TaskResult* FindM4Result(const char* name) {
    for (size_t i = 0; i < std::size(kM4Tasks) && i < g_harness.m4Results.size(); ++i) {
        if (std::strcmp(kM4Tasks[i].name, name) == 0) {
            return &g_harness.m4Results[i];
        }
    }
    return nullptr;
}

void StartM4Task(PlayState* play, size_t index) {
    const M4TaskSpec& t = kM4Tasks[index];
    oot::gpu::M4RenderSettings s = g_harness.m4BaseSettings;
    switch (t.variant) {
        case M4Variant::ForwardZ:
            s.reversedZ = false;
            break;
        case M4Variant::BackdropPost:
            s.testHudBackdrop = true;
            break;
        case M4Variant::BackdropNoPost:
            s.testHudBackdrop = true;
            s.bloom = false;
            s.tonemap = false;
            s.cas = false;
            break;
        default:
            break;
    }
    oot::gpu::SetM4Overrides(s);
    SetGameWindowWidth(t.windowWidth);
    g_harness.m4TaskIndex = index;
    g_harness.m4CaptureArmed = false;
    g_harness.phase = HarnessPhase::M4Captures;
    g_harness.phaseFrame = 0;
    TriggerSceneTransition(play, t.entrance, t.linkAge, 0x8000, t.tunic);
    g_harness.pendingSceneTransition = true;
}

void StartRoomStressTest(PlayState* play) {
    g_harness.phase = HarnessPhase::RoomStressTest;
    g_harness.stressCycle = 0;
    g_harness.phaseFrame = 0;
    g_harness.stressBytes.clear();
    TriggerSceneTransition(play, kStressTestEntrances[0], LINK_AGE_CHILD, 0x8000, EQUIP_VALUE_TUNIC_KOKIRI);
    g_harness.pendingSceneTransition = true;
}

void M4CaptureStep(PlayState* play) {
    ++g_harness.phaseFrame;
    const uint32_t sceneFrame = static_cast<uint32_t>(play->gameplayFrames) - g_harness.sceneInitGameplayFrame;
    if (!g_harness.m4CaptureArmed) {
        if (sceneFrame + 1 >= kCaptureSceneGameplayFrame) {
            g_harness.m4CaptureArmed = ArmActiveFramebufferCapture();
        }
        return;
    }
    const M4TaskSpec& t = kM4Tasks[g_harness.m4TaskIndex];
    M4TaskResult r{};
    double mean = 0.0, stdDev = 0.0;
    r.valid = CaptureActiveFramebufferToPng((g_harness.captureDir / (std::string(t.name) + ".png")).string(), mean,
                                            stdDev, &r.aspect);
    if (r.valid) {
        r.rgba = g_lastCaptureRgba;
        r.width = g_lastCaptureW;
        r.height = g_lastCaptureH;
    }
    r.captureFrame = sceneFrame;
    r.roomShape = CurrentRoomShape(play);
    r.prerendered = IsPrerenderedRoom(play);
    const auto st = oot::gpu::M4PostFx::Instance().Stats();
    r.sceneTargetWidth = st.sceneWidth;
    r.sceneTargetHeight = st.sceneHeight;
    std::printf("[MOD-TEST][M4] Captured %s at scene frame %u (aspect %.3f, room shape %d, scene target %ux%u, "
                "valid=%s, shadow casters %u tris)\n",
                t.name, sceneFrame, r.aspect, r.roomShape, r.sceneTargetWidth, r.sceneTargetHeight,
                r.valid ? "YES" : "NO", oot::gpu::M4ShadowMap::Instance().LastCasterTriangles());
    g_harness.m4Results.push_back(std::move(r));

    if (g_harness.m4TaskIndex + 1 < std::size(kM4Tasks)) {
        StartM4Task(play, g_harness.m4TaskIndex + 1);
    } else {
        oot::gpu::ClearM4Overrides();
        SetGameWindowWidth(1280);
        StartRoomStressTest(play);
    }
}

const char* D3D11DebugLayerStatus() {
#ifdef _WIN32
    HMODULE layer = LoadLibraryExW(L"d3d11sdklayers.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (layer == nullptr) {
        return "SKIPPED_NO_SDK_LAYER";
    }
    FreeLibrary(layer);
    return "AVAILABLE_NOT_ENABLED";
#else
    return "SKIPPED_NO_SDK_LAYER";
#endif
}

struct M4Verdicts {
    ImageDiff zdecKokiri, zdecFire, hudKokiri, hudMarket;
    bool zdecKokiriOk = false, zdecFireOk = false, hudKokiriOk = false, hudMarketOk = false, hudApplicable = true;
    bool zdec = false, hud = false, backAlley = false, market21x9 = false, emissive = false, captures = false;
    bool postReady = false, all = false;
};

M4Verdicts EvaluateM4(bool allCapturesValid, bool capturesDeterministic) {
    M4Verdicts v{};
    auto diff = [](const char* a, const char* b) {
        const M4TaskResult* ra = FindM4Result(a);
        const M4TaskResult* rb = FindM4Result(b);
        return (ra && rb) ? CompareImages(*ra, *rb) : ImageDiff{};
    };
    v.zdecKokiri = diff("zdec_kokiri_reversed", "zdec_kokiri_forward");
    v.zdecFire = diff("zdec_fire_reversed", "zdec_fire_forward");
    v.hudKokiri = diff("hud_kokiri_post", "hud_kokiri_nopost");
    v.hudMarket = diff("hud_market_post", "hud_market_nopost");
    // Reversed-Z must draw the same image as forward depth: a decal losing its bias (z-fighting, vanished blob
    // shadows) costs hundreds of pixels; float rounding only flips isolated edge pixels.
    auto zOk = [](const ImageDiff& d) { return d.comparable && d.significant * 5000 <= d.pixels; };
    v.zdecKokiriOk = zOk(v.zdecKokiri);
    v.zdecFireOk = zOk(v.zdecFire);
    v.zdec = v.zdecKokiriOk && v.zdecFireOk;
    v.hudApplicable = g_harness.m4BaseSettings.hdrScene;
    auto hOk = [&](const ImageDiff& d) { return !v.hudApplicable || (d.comparable && d.differing == 0); };
    v.hudKokiriOk = hOk(v.hudKokiri);
    v.hudMarketOk = hOk(v.hudMarket);
    v.hud = v.hudKokiriOk && v.hudMarketOk;
    const M4TaskResult* alley = FindM4Result("back_alley");
    v.backAlley = alley && alley->valid && alley->prerendered && std::fabs(alley->aspect - 4.0f / 3.0f) < 0.01f;
    const M4TaskResult* m21 = FindM4Result("market_21x9");
    v.market21x9 = m21 && m21->valid && std::fabs(m21->aspect - 1680.0f / kM4WindowHeight) < 0.01f &&
                   (!g_harness.m4BaseSettings.hdrScene || m21->sceneTargetWidth == 1680);
    const auto em = oot::gpu::GetEmissiveStats();
    v.emissive = !g_harness.m4BaseSettings.hdrScene || em.effectTextures > 0;
    v.postReady = !g_harness.m4BaseSettings.hdrScene || oot::gpu::M4PostFx::Instance().IsReady();
    bool tasksValid = g_harness.m4Results.size() == std::size(kM4Tasks);
    for (const auto& r : g_harness.m4Results) {
        tasksValid = tasksValid && r.valid && r.captureFrame == kCaptureSceneGameplayFrame;
    }
    v.captures = allCapturesValid && capturesDeterministic && tasksValid;
    v.all = v.zdec && v.hud && v.backAlley && v.market21x9 && v.emissive && v.captures && v.postReady &&
            g_harness.stressPassed && g_harness.determinism20HzOk;
    return v;
}

void WriteM4Json(const M4Verdicts& v) {
    std::error_code ec;
    std::filesystem::create_directories(g_harness.benchmarkJsonPath.parent_path(), ec);
    std::ofstream out(g_harness.benchmarkJsonPath, std::ios::trunc);
    if (!out) {
        return;
    }
    const auto& m4 = g_harness.m4BaseSettings;
    const auto em = oot::gpu::GetEmissiveStats();
    auto diffJson = [&](const char* key, const ImageDiff& d) {
        out << "    \"" << key << "\": { \"comparable\": " << (d.comparable ? "true" : "false")
            << ", \"differing_pixels\": " << d.differing << ", \"significant_pixels\": " << d.significant
            << ", \"max_delta\": " << d.maxDelta << " },\n";
    };
    const char* tag = std::getenv("OOT_M4_TAG");
    out << "{\n";
    out << "  \"milestone\": \"M4.1\",\n";
    out << "  \"profile\": \"" << oot::core::GetActiveProfileConfig().name << "\",\n";
    out << "  \"variant\": \"" << (tag ? tag : "profile") << "\",\n";
    out << "  \"settings\": { \"reversed_z\": " << m4.reversedZ << ", \"hdr_scene\": " << m4.hdrScene
        << ", \"msaa\": " << m4.sceneMsaa << ", \"a2c\": " << m4.alphaToCoverage << ", \"aniso\": " << m4.anisotropy
        << ", \"mips\": " << m4.textureMips << ", \"bloom\": " << m4.bloom << ", \"tonemap\": " << m4.tonemap
        << ", \"cas\": " << m4.cas << ", \"emissive_gain\": " << m4.emissiveGain << " },\n";
    out << "  \"d3d11_debug_layer\": \"" << D3D11DebugLayerStatus() << "\",\n";
    out << "  \"r_update_rate_20hz_invariant\": " << (g_harness.determinism20HzOk ? "true" : "false") << ",\n";
    out << "  \"checks\": {\n";
    diffJson("zmode_dec_kokiri", v.zdecKokiri);
    diffJson("zmode_dec_fire_temple", v.zdecFire);
    diffJson("hud_identical_kokiri", v.hudKokiri);
    diffJson("hud_identical_market", v.hudMarket);
    out << "    \"zmode_dec\": " << (v.zdec ? "true" : "false") << ",\n";
    out << "    \"hud_identical\": " << (v.hudApplicable ? (v.hud ? "true" : "false") : "\"n/a\"") << ",\n";
    out << "    \"back_alley_pillarbox\": " << (v.backAlley ? "true" : "false") << ",\n";
    out << "    \"market_21x9\": " << (v.market21x9 ? "true" : "false") << ",\n";
    out << "    \"emissive_textures\": { \"effects\": " << em.effectTextures << ", \"lava\": " << em.lavaTextures
        << " },\n";
    out << "    \"passed\": " << (v.all ? "true" : "false") << "\n";
    out << "  },\n";
    WriteScenesJson(out);
    out << "}\n";
}

void PrintM4Summary(const M4Verdicts& v) {
    const auto& m4 = g_harness.m4BaseSettings;
    std::printf("\n=== M4.1 RENDER SUMMARY (%s%s%s) ===\n", oot::core::GetActiveProfileConfig().name,
                std::getenv("OOT_M4_TAG") ? " / " : "", std::getenv("OOT_M4_TAG") ? std::getenv("OOT_M4_TAG") : "");
    std::printf("Settings: rz=%d hdr=%d msaa=%u a2c=%d aniso=%u mips=%d bloom=%d tonemap=%d cas=%d emissive=%.2f\n",
                m4.reversedZ, m4.hdrScene, m4.sceneMsaa, m4.alphaToCoverage, m4.anisotropy, m4.textureMips, m4.bloom,
                m4.tonemap, m4.cas, m4.emissiveGain);
    PrintScenesTable();
    auto pd = [](const char* label, const ImageDiff& d, const char* verdict) {
        std::printf("%s: differing=%llu significant(>16)=%llu max_delta=%u -> %s\n", label,
                    static_cast<unsigned long long>(d.differing), static_cast<unsigned long long>(d.significant),
                    d.maxDelta, verdict);
    };
    auto pf = [](bool ok) { return ok ? "PASS" : "FAIL"; };
    const char* hudNa = "N/A (no HDR scene)";
    pd("ZMODE_DEC kokiri_forest (Reversed-Z vs forward)", v.zdecKokiri, pf(v.zdecKokiriOk));
    pd("ZMODE_DEC fire_temple   (Reversed-Z vs forward)", v.zdecFire, pf(v.zdecFireOk));
    pd("HUD identical kokiri (backdrop, post ON vs OFF)", v.hudKokiri, v.hudApplicable ? pf(v.hudKokiriOk) : hudNa);
    pd("HUD identical market (backdrop, post ON vs OFF)", v.hudMarket, v.hudApplicable ? pf(v.hudMarketOk) : hudNa);
    const M4TaskResult* alley = FindM4Result("back_alley");
    const M4TaskResult* m21 = FindM4Result("market_21x9");
    std::printf("Back Alley pre-rendered pillarbox: aspect=%.3f room_shape=%d -> %s\n", alley ? alley->aspect : 0.0f,
                alley ? alley->roomShape : -1, v.backAlley ? "PASS" : "FAIL");
    std::printf("Market 21:9 (1680x720): aspect=%.3f scene_target=%ux%u -> %s\n", m21 ? m21->aspect : 0.0f,
                m21 ? m21->sceneTargetWidth : 0, m21 ? m21->sceneTargetHeight : 0, v.market21x9 ? "PASS" : "FAIL");
    const auto em = oot::gpu::GetEmissiveStats();
    std::printf("Emissive textures tagged: effects=%u lava=%u -> %s\n", em.effectTextures, em.lavaTextures,
                v.emissive ? "PASS" : "FAIL");
    for (size_t i = 0; i < em.samples.size() && i < 24; ++i) {
        std::printf("  %s\n", em.samples[i].c_str());
    }
    std::printf("D3D11 Debug Layer: %s\n", D3D11DebugLayerStatus());
    std::printf("Captures valid & deterministic (frame %u): %s\n", kCaptureSceneGameplayFrame,
                v.captures ? "PASS" : "FAIL");
    PrintLeakAndDeterminism();
    std::printf("M4.1: %s\n\n", v.all ? "PASS" : "FAIL");
    std::fflush(stdout);
}

} // namespace

extern "C" {

void OotModTest_InitFromArgs(int argc, char* argv[]) {
    g_harness.args = oot::cli::ParseModTestArgs(argc, argv);
    if (!g_harness.args.IsOk()) {
        std::fprintf(stderr, "[MOD-TEST] CLI error: %s\n", g_harness.args.parseError.c_str());
        g_harness.phase = HarnessPhase::Failed;
        g_harness.exitCode = 1;
        g_harness.shouldExit = true;
        return;
    }

    if (g_harness.args.suite == oot::cli::ModTestSuite::None) {
        g_harness.phase = HarnessPhase::Inactive;
        return;
    }

    OotPerf_SetHeadlessMode(g_harness.args.headlessBench ? 1 : 0);

    if (g_harness.args.profileOverride.has_value()) {
        oot::core::SetActiveProfile(*g_harness.args.profileOverride);
    }

    g_harness.repoRoot = FindRepoRootWithRuntimeAssets();
    g_harness.runtimeAssetsDir = g_harness.repoRoot / "runtime_assets";

    const bool isM2 = (g_harness.args.suite == oot::cli::ModTestSuite::M2);
    const char* captureName = IsM4() ? "m4" : (IsM3() ? "m3" : (isM2 ? "m2" : "m1"));
    std::string m4Json;
    if (IsM4()) {
        // One report per profile / variant: benchmarks/m4_<profile>[_<OOT_M4_TAG>].json
        std::string prof = oot::core::GetActiveProfileConfig().name;
        std::transform(prof.begin(), prof.end(), prof.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        for (char& c : prof) {
            if (c == ' ' || c == '_') {
                c = '-';
            }
        }
        const char* tag = std::getenv("OOT_M4_TAG");
        m4Json = "m4_" + prof + (tag ? std::string("_") + tag : std::string()) + ".json";
    }
    const char* jsonName = IsM4() ? m4Json.c_str()
                                  : (IsM3() ? "m3_interpolated.json" : (isM2 ? "m2_optimized.json" : "m1_baseline.json"));
    if (!g_harness.args.captureDir.empty()) {
        const std::filesystem::path cap(g_harness.args.captureDir);
        g_harness.captureDir = cap.is_absolute() ? cap : (g_harness.repoRoot / cap);
    } else {
        g_harness.captureDir = g_harness.repoRoot / "captures" / captureName;
    }
    g_harness.benchmarkJsonPath = g_harness.repoRoot / "benchmarks" / jsonName;
    g_harness.m3Passes.clear();
    if (IsM3() && g_harness.args.interpFps != 0) {
        g_harness.m3Passes.push_back(M3Pass{ g_harness.args.interpFps });
    } else if (IsM3()) {
        for (const uint32_t fps : kM3InterpolationFps) {
            g_harness.m3Passes.push_back(M3Pass{ fps });
        }
    }

#ifdef _WIN32
    // Point SHIP_HOME & CWD to runtime_assets so Shipwright locates soh.o2r, oot.o2r, and assets/
    if (std::filesystem::exists(g_harness.runtimeAssetsDir)) {
        _putenv_s("SHIP_HOME", g_harness.runtimeAssetsDir.string().c_str());
        SetCurrentDirectoryW(g_harness.runtimeAssetsDir.c_str());
    }
#endif

    if (g_harness.args.suite == oot::cli::ModTestSuite::M0) {
        g_harness.phase = HarnessPhase::M0Verify;
    } else {
        g_harness.phase = HarnessPhase::SceneWarmup;
    }

    std::printf("[MOD-TEST] Suite=%s Headless=%s CaptureDir=%s\n",
                oot::cli::ModTestSuiteToString(g_harness.args.suite),
                g_harness.args.headlessBench ? "ON" : "OFF", g_harness.captureDir.string().c_str());
}

int OotModTest_IsActive(void) {
    return g_harness.phase != HarnessPhase::Inactive ? 1 : 0;
}

int OotModTest_IsHeadlessBench(void) {
    return (g_harness.phase != HarnessPhase::Inactive && g_harness.args.headlessBench) ? 1 : 0;
}

void OotModTest_OnEngineInitialized(void) {
    if (g_harness.phase == HarnessPhase::Inactive) {
        return;
    }

    auto ctx = Ship::Context::GetRawInstance();
    if (ctx) {
        if (auto conf = ctx->GetConfig()) {
            conf->SetInt("Window.Width", 1280);
            conf->SetInt("Window.Height", 720);
            conf->SetBool("Window.Fullscreen.Enabled", false);
            conf->SetInt("Window.Backend.Id", 0);
            conf->SetString("Window.Backend.Name", "DirectX 11");
        }
        if (auto cvars = ctx->GetConsoleVariables()) {
            cvars->SetInteger(CVAR_VSYNC_ENABLED, g_harness.args.headlessBench ? 0 : 1);
            cvars->SetInteger(CVAR_SETTING("MatchRefreshRate"), 0);
            cvars->SetInteger(CVAR_SETTING("InterpolationFPS"),
                              IsM3() ? static_cast<int32_t>(g_harness.m3Passes.front().fps) : 20);
            cvars->SetInteger(CVAR_AUDIO("Mute"), 1);
        }
        if (auto wnd = std::dynamic_pointer_cast<Fast::Fast3dWindow>(ctx->GetWindow())) {
            if (wnd->IsFullscreen() || wnd->GetWidth() != 1280 || wnd->GetHeight() != 720) {
                wnd->SetCurrentDimensions(false, 1280, 720);
            }
        }
    }

    if (g_harness.phase == HarnessPhase::M0Verify) {
        const bool hasOrig = OTRGlobals::Instance && OTRGlobals::Instance->HasOriginal();
        oot::core::SetActiveProfile(oot::core::HardwareProfileId::Perf);
        const bool perfOk = oot::core::GetActiveProfileId() == oot::core::HardwareProfileId::Perf;
        oot::core::ToggleActiveProfile();
        const bool ultraOk = oot::core::GetActiveProfileId() == oot::core::HardwareProfileId::Ultra;
        oot::core::SetActiveProfile(oot::core::HardwareProfileId::Perf);

        std::printf("[MOD-TEST][M0] HasOriginal=%s ProfilePerf=%s ProfileUltra=%s\n",
                    hasOrig ? "YES" : "NO", perfOk ? "OK" : "FAIL", ultraOk ? "OK" : "FAIL");
        if (!hasOrig || !perfOk || !ultraOk) {
            g_harness.phase = HarnessPhase::Failed;
            g_harness.exitCode = 1;
        } else {
            g_harness.phase = HarnessPhase::Done;
            g_harness.exitCode = 0;
        }
        RequestCloseWindow();
    }
}

int OotModTest_ShouldBypassTitleSetup(void) {
    return (g_harness.phase != HarnessPhase::Inactive && g_harness.phase != HarnessPhase::M0Verify) ? 1 : 0;
}

void OotModTest_SetupDirectBootState(void* playGameStatePtr) {
    GameState* gs = static_cast<GameState*>(playGameStatePtr);
    g_harness.sceneIndex = 0;
    g_harness.phaseFrame = 0;
    g_harness.pendingSceneTransition = false;
    g_harness.capturedCurrentScene = false;
    g_harness.sceneResults.clear();
    g_harness.sceneCaptureFrames.clear();
    g_harness.sceneSamples.clear();
    g_harness.sceneSamples.reserve(g_harness.args.benchFramesPerScene);

    ApplyDeterministicSaveState(kReferenceScenes[0]);
    gs->running = false;
    SET_NEXT_GAMESTATE(gs, Play_Init, PlayState);
}

void OotModTest_OnPlayInit(void* playStatePtr) {
    if (g_harness.phase == HarnessPhase::Inactive || playStatePtr == nullptr) {
        return;
    }
    if (IsM3() && g_harness.m3EulerReplayMaxError < 0.0f) {
        g_harness.m3EulerReplayMaxError = VerifyEulerReplayEquivalence();
    }
    Rand_Seed(kHarnessRngSeed);
    if (g_harness.phase == HarnessPhase::M4Captures) {
        // M4 compares pairs of captures of the same scene (Reversed-Z vs forward, post on vs off): scrolling
        // textures and rotating props animate from gameplayFrames, which is cumulative across scenes. Restart it
        // so both captures of a pair see the same animation phase.
        static_cast<PlayState*>(playStatePtr)->gameplayFrames = 0;
    }
    g_harness.sceneInitGameplayFrame = static_cast<uint32_t>(static_cast<PlayState*>(playStatePtr)->gameplayFrames);
}

void OotModTest_OnPlayUpdate(void* playStatePtr) {
    (void)playStatePtr;
    if (g_harness.phase == HarnessPhase::Inactive) {
        return;
    }
    if (R_UPDATE_RATE != 3) {
        g_harness.determinism20HzOk = false;
    }
}

void OotModTest_OnFrameComplete(void* playStatePtr, double totalFrameMs, double cpuSimMs, double gpuSubmitMs) {
    if (g_harness.phase == HarnessPhase::Inactive || g_harness.phase == HarnessPhase::Done ||
        g_harness.phase == HarnessPhase::Failed) {
        return;
    }

    PlayState* play = static_cast<PlayState*>(playStatePtr);
    if (!play) {
        return;
    }

    if (g_harness.pendingSceneTransition) {
        if (play->transitionTrigger == TRANS_TRIGGER_OFF && play->transitionMode == TRANS_MODE_OFF) {
            g_harness.pendingSceneTransition = false;
            g_harness.phaseFrame = 0;
        }
        return;
    }

    if (g_harness.phase == HarnessPhase::SceneWarmup) {
        ++g_harness.phaseFrame;
        if (g_harness.phaseFrame >= g_harness.warmupFrames) {
            g_harness.phase = HarnessPhase::SceneMeasure;
            g_harness.phaseFrame = 0;
            g_harness.capturedCurrentScene = false;
            g_harness.currentSceneCaptureValid = false;
            g_harness.sceneSamples.clear();
            g_harness.sceneSamples.reserve(g_harness.args.benchFramesPerScene);
            g_harness.captureArmed = false;
            g_harness.sceneStartHeapBytes = oot::testing::PerfMetricsCollector::QueryProcessPrivateBytes();
            g_harness.m3CurrentScene = M3SceneInterp{};
            FrameInterpolation_ResetStats();
        }
        return;
    }

    if (g_harness.phase == HarnessPhase::SceneMeasure) {
        oot::testing::PerfMetricsCollector::Instance().EndFrame(totalFrameMs, cpuSimMs, gpuSubmitMs);
        g_harness.sceneSamples.push_back(oot::testing::PerfMetricsCollector::Instance().LastFrame());
        ++g_harness.phaseFrame;
        if (IsM3()) {
            const uint32_t expected = g_harness.m3Passes[g_harness.m3PassIndex].fps / 20;
            g_harness.m3CurrentScene.subframesPerTick = PresentedSubframesLastTick();
            if (g_harness.m3CurrentScene.subframesPerTick != expected) {
                ++g_harness.m3CurrentScene.subframeMismatchTicks;
            }
        }

        // Capture the frame whose simulation step is exactly kCaptureSceneGameplayFrame after Play_Init (RNG reseeded
        // there), so captures are pixel-reproducible run to run. Runs shorter than that capture their last frame.
        const uint32_t sceneFrame = static_cast<uint32_t>(play->gameplayFrames) - g_harness.sceneInitGameplayFrame;
        if (!g_harness.capturedCurrentScene && !g_harness.captureArmed &&
            (sceneFrame + 1 >= kCaptureSceneGameplayFrame ||
             g_harness.phaseFrame + 1 >= g_harness.args.benchFramesPerScene)) {
            g_harness.captureArmed = ArmActiveFramebufferCapture();
        } else if (!g_harness.capturedCurrentScene && g_harness.captureArmed) {
            g_harness.captureSceneGameplayFrame = sceneFrame;
            const auto& spec = kReferenceScenes[g_harness.sceneIndex];
            const std::filesystem::path capDir = IsM3() ? std::filesystem::path(M3CaptureDir()) : g_harness.captureDir;
            const std::filesystem::path capFile = capDir / (std::string(spec.slug) + ".png");
            g_harness.currentSceneCapturePath = capFile.string();
            double meanLuma = 0.0, stdLuma = 0.0;
            g_harness.currentSceneCaptureValid = CaptureActiveFramebufferToPng(
                g_harness.currentSceneCapturePath, meanLuma, stdLuma, &g_harness.m3CurrentScene.captureAspect);
            if (IsM3()) {
                // Pre-rendered rooms must be pillarboxed to 4:3; every 3D scene keeps the 16:9 window ratio.
                g_harness.m3CurrentScene.roomShape = CurrentRoomShape(play);
                g_harness.m3CurrentScene.prerenderedRoom = IsPrerenderedRoom(play);
                const float expected = g_harness.m3CurrentScene.prerenderedRoom
                                           ? 4.0f / 3.0f
                                           : static_cast<float>(kM3WideWidth) / static_cast<float>(kM3WindowHeight);
                g_harness.m3CurrentScene.captureAspectOk =
                    std::fabs(g_harness.m3CurrentScene.captureAspect - expected) < 0.01f;
            }
            g_harness.capturedCurrentScene = true;
            std::printf("[MOD-TEST][%s] Captured %s at scene gameplay frame %u (mean=%.2f, std=%.2f, valid=%s)\n",
                        oot::cli::ModTestSuiteToString(g_harness.args.suite), spec.slug,
                        g_harness.captureSceneGameplayFrame, meanLuma, stdLuma,
                        g_harness.currentSceneCaptureValid ? "YES" : "NO");
        }

        if (g_harness.phaseFrame >= g_harness.args.benchFramesPerScene) {
            const auto& spec = kReferenceScenes[g_harness.sceneIndex];
            const uint64_t endHeap = oot::testing::PerfMetricsCollector::QueryProcessPrivateBytes();
            const int64_t delta = static_cast<int64_t>(endHeap) - static_cast<int64_t>(g_harness.sceneStartHeapBytes);
            g_harness.sceneResults.push_back(oot::testing::PerfMetricsCollector::Summarize(
                spec.slug, spec.entranceIndex, g_harness.sceneSamples, delta, g_harness.currentSceneCapturePath,
                g_harness.currentSceneCaptureValid));
            g_harness.sceneCaptureFrames.push_back(g_harness.capturedCurrentScene ? g_harness.captureSceneGameplayFrame
                                                                                  : 0u);
            if (IsM3()) {
                FrameInterpolation_GetStats(&g_harness.m3CurrentScene.stats);
                g_harness.m3Passes[g_harness.m3PassIndex].interp.push_back(g_harness.m3CurrentScene);
            }

            ++g_harness.sceneIndex;
            if (g_harness.sceneIndex >= std::size(kReferenceScenes) && IsM3()) {
                M3FinishScenePass(play);
            } else if (g_harness.sceneIndex < std::size(kReferenceScenes)) {
                const auto& nextSpec = kReferenceScenes[g_harness.sceneIndex];
                TriggerSceneTransition(play, nextSpec.entranceIndex, nextSpec.linkAge, nextSpec.dayTime,
                                       nextSpec.tunicValue);
                g_harness.phase = HarnessPhase::SceneWarmup;
                g_harness.phaseFrame = 0;
                g_harness.pendingSceneTransition = true;
            } else if (IsM4()) {
                oot::gpu::ClearM4Overrides();
                g_harness.m4BaseSettings = oot::gpu::GetM4Settings();
                g_harness.m4Results.clear();
                StartM4Task(play, 0);
            } else if (g_harness.args.suite == oot::cli::ModTestSuite::M2) {
                g_harness.phase = HarnessPhase::PauseVerify;
                g_harness.phaseFrame = 0;
                g_harness.pauseTriggered = false;
                g_harness.pauseCaptureDone = false;
                g_harness.pauseCaptureValid = false;
                g_harness.pauseOpenFrames = 0;
                g_harness.pauseWaitFrames = 0;
            } else {
                // Begin 20-room consecutive load/unload leak test
                g_harness.phase = HarnessPhase::RoomStressTest;
                g_harness.stressCycle = 0;
                g_harness.phaseFrame = 0;
                TriggerSceneTransition(play, kStressTestEntrances[0], LINK_AGE_CHILD, 0x8000,
                                       EQUIP_VALUE_TUNIC_KOKIRI);
                g_harness.pendingSceneTransition = true;
            }
        }
        return;
    }

    if (g_harness.phase == HarnessPhase::PauseVerify) {
        if (!g_harness.pauseTriggered) {
            ++g_harness.phaseFrame;
            if (ShrinkWindow_GetCurrentVal() == 0 && play->pauseCtx.state == 0) {
                play->pauseCtx.state = 1;
                ArmActiveFramebufferCapture();
                g_harness.pauseTriggered = true;
                g_harness.pauseWaitFrames = 0;
            } else if (g_harness.phaseFrame > 15) {
                std::fprintf(stderr, "[MOD-TEST][M2] PauseVerify pre-condition timeout (pauseState=%d, shrink=%d)\n",
                             play->pauseCtx.state, ShrinkWindow_GetCurrentVal());
                g_harness.pauseTriggered = true;
                play->pauseCtx.state = 1;
                ArmActiveFramebufferCapture();
                g_harness.pauseWaitFrames = 0;
            }
            return;
        }

        if (!g_harness.pauseCaptureDone) {
            ++g_harness.pauseWaitFrames;
            if ((play->pauseCtx.state == 6 && play->pauseCtx.alpha == 255 && R_PAUSE_MENU_MODE == 3) ||
                g_harness.pauseWaitFrames >= 5) {
                g_harness.pauseOpenFrames = (play->pauseCtx.state == 6 && R_PAUSE_MENU_MODE == 3)
                                                ? g_harness.pauseWaitFrames
                                                : 999u;
                const std::filesystem::path pauseCap = g_harness.captureDir / "kaleidoscope_1frame.png";
                double meanLuma = 0.0, stdLuma = 0.0;
                g_harness.pauseCaptureValid = CaptureActiveFramebufferToPng(pauseCap.string(), meanLuma, stdLuma);
                std::printf(
                    "[MOD-TEST][M2] KaleidoScope 1-frame pause: state=%d alpha=%d mode=%d openFrames=%u "
                    "mean=%.2f std=%.2f valid=%s\n",
                    play->pauseCtx.state, play->pauseCtx.alpha, R_PAUSE_MENU_MODE, g_harness.pauseOpenFrames, meanLuma,
                    stdLuma, g_harness.pauseCaptureValid ? "YES" : "NO");
                play->pauseCtx.state = 0x13;
                g_harness.pauseCaptureDone = true;
                g_harness.phaseFrame = 0;
            } else {
                ArmActiveFramebufferCapture();
            }
            return;
        }

        ++g_harness.phaseFrame;
        if (play->pauseCtx.state == 0 || g_harness.phaseFrame >= 4) {
            g_harness.phase = HarnessPhase::RoomStressTest;
            g_harness.stressCycle = 0;
            g_harness.phaseFrame = 0;
            TriggerSceneTransition(play, kStressTestEntrances[0], LINK_AGE_CHILD, 0x8000, EQUIP_VALUE_TUNIC_KOKIRI);
            g_harness.pendingSceneTransition = true;
        }
        return;
    }

    if (g_harness.phase == HarnessPhase::M3Teleport || g_harness.phase == HarnessPhase::M3SceneCut ||
        g_harness.phase == HarnessPhase::M3Culling) {
        M3Step(play);
        return;
    }
    if (g_harness.phase == HarnessPhase::M3Prerendered) {
        M3PrerenderedStep(play);
        return;
    }
    if (g_harness.phase == HarnessPhase::M4Captures) {
        M4CaptureStep(play);
        return;
    }

    if (g_harness.phase == HarnessPhase::RoomStressTest) {
        ++g_harness.phaseFrame;
        if (g_harness.phaseFrame < 5) {
            return;
        }

        TrimDriverMemory(); // driver pools are not the process's allocations (see QueryHeapBusyBytes)
        const uint64_t roomBytes = oot::testing::PerfMetricsCollector::QueryProcessPrivateBytes();
        g_harness.stressBytes.push_back(roomBytes);
        if (g_harness.stressCycle == 5) {
            g_harness.stressBaselineBytes = roomBytes;
        }
        if (g_harness.stressCycle + 1 == kStressRoomsPerCycle) {
            g_harness.stressMidBytes = roomBytes;
            g_harness.stressMidLive = QueryLive();
            g_harness.stressMidHeap = QueryHeapBusyBytes();
        }

        ++g_harness.stressCycle;
        if (g_harness.stressCycle >= HarnessState::kTotalStressRooms) {
            g_harness.stressEndBytes = roomBytes;
            g_harness.stressEndLive = QueryLive();
            g_harness.stressEndHeap = QueryHeapBusyBytes();
            g_harness.stressDeltaBytes =
                static_cast<int64_t>(g_harness.stressEndBytes) - static_cast<int64_t>(g_harness.stressBaselineBytes);
            g_harness.stressSteadyBytes =
                static_cast<int64_t>(g_harness.stressEndBytes) - static_cast<int64_t>(g_harness.stressMidBytes);
            // Least-squares slope over the steady-state cycle (rooms kStressRoomsPerCycle .. end).
            {
                const size_t first = kStressRoomsPerCycle;
                const size_t n = g_harness.stressBytes.size() > first ? g_harness.stressBytes.size() - first : 0;
                double sx = 0, sy = 0, sxx = 0, sxy = 0;
                for (size_t k = 0; k < n; ++k) {
                    const double x = static_cast<double>(k);
                    const double y = static_cast<double>(g_harness.stressBytes[first + k]);
                    sx += x;
                    sy += y;
                    sxx += x * x;
                    sxy += x * y;
                }
                const double den = n * sxx - sx * sx;
                g_harness.stressSlopeBytesPerRoom = (n > 1 && den != 0.0) ? (n * sxy - sx * sy) / den : 0.0;
            }
            const auto& ml = g_harness.stressMidLive;
            const auto& el = g_harness.stressEndLive;
            // Same room at both samples: every live renderer object count must be back to (or below) its level.
            g_harness.stressLiveOk = !ml.valid || (el.textures <= ml.textures && el.samplers <= ml.samplers &&
                                                   el.shaderPrograms <= ml.shaderPrograms &&
                                                   el.framebuffers <= ml.framebuffers);
            g_harness.stressPassed = g_harness.stressSteadyBytes <= kSteadyStateMaxBytes &&
                                     g_harness.stressDeltaBytes <= kTotalMaxBytes && g_harness.stressLiveOk;

            bool allCapturesValid = true;
            for (const auto& r : g_harness.sceneResults) {
                if (!r.captureValid) {
                    allCapturesValid = false;
                }
            }

            if (IsM4()) {
                const M4Verdicts verdicts = EvaluateM4(allCapturesValid, AllCapturesAtDeterministicFrame());
                WriteM4Json(verdicts);
                PrintM4Summary(verdicts);
                g_harness.phase = verdicts.all ? HarnessPhase::Done : HarnessPhase::Failed;
                g_harness.exitCode = verdicts.all ? 0 : 1;
            } else if (IsM3()) {
                const M3Verdicts verdicts = EvaluateM3();
                WriteM3Json(verdicts);
                PrintM3Summary(verdicts);
                g_harness.phase = verdicts.all ? HarnessPhase::Done : HarnessPhase::Failed;
                g_harness.exitCode = verdicts.all ? 0 : 1;
            } else if (g_harness.args.suite == oot::cli::ModTestSuite::M2) {
                auto& shaderCache = oot::gpu::ShaderDiskCache::Instance();
                shaderCache.FlushToDisk();
                const auto shaderStats = shaderCache.GetStats();
                const std::filesystem::path cachePath = shaderCache.GetCacheFilePath();
                std::error_code ec;
                const bool diskCacheExists = std::filesystem::exists(cachePath, ec);
                const uint64_t diskCacheBytes = diskCacheExists ? std::filesystem::file_size(cachePath, ec) : 0;

                const bool capturesDeterministic = AllCapturesAtDeterministicFrame();
                const bool shaderContractOk = ShaderCacheContractHolds(shaderStats, diskCacheExists);

                WriteM2Json(shaderStats, diskCacheExists, diskCacheBytes, capturesDeterministic);
                PrintM2SummaryTable(shaderStats, diskCacheBytes, capturesDeterministic, shaderContractOk);

                const bool m2Pass = allCapturesValid && capturesDeterministic && g_harness.stressPassed &&
                                    g_harness.determinism20HzOk && shaderContractOk &&
                                    (g_harness.pauseOpenFrames == 1) && g_harness.pauseCaptureValid;
                if (m2Pass) {
                    g_harness.phase = HarnessPhase::Done;
                    g_harness.exitCode = 0;
                } else {
                    g_harness.phase = HarnessPhase::Failed;
                    g_harness.exitCode = 1;
                }
            } else {
                WriteM1BaselineJson();
                PrintM1SummaryTable();

                if (allCapturesValid && AllCapturesAtDeterministicFrame() && g_harness.stressPassed &&
                    g_harness.determinism20HzOk) {
                    g_harness.phase = HarnessPhase::Done;
                    g_harness.exitCode = 0;
                } else {
                    g_harness.phase = HarnessPhase::Failed;
                    g_harness.exitCode = 1;
                }
            }
            RequestCloseWindow();
            return;
        }

        const size_t idx = g_harness.stressCycle % std::size(kStressTestEntrances);
        TriggerSceneTransition(play, kStressTestEntrances[idx], LINK_AGE_CHILD, 0x8000, EQUIP_VALUE_TUNIC_KOKIRI);
        g_harness.phaseFrame = 0;
        g_harness.pendingSceneTransition = true;
    }
}

int OotModTest_ShouldRequestExit(void) {
    return g_harness.shouldExit ? 1 : 0;
}

int OotModTest_GetExitCode(void) {
    return g_harness.exitCode;
}

} // extern "C"
