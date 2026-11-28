#include "testing/ModTestHarness.h"

#include "cli/ModTestArgs.h"
#include "core/HardwareProfiles.h"
#include "gpu/ShaderDiskCache.h"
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
#include <fast/backends/gfx_direct3d_common.h>
#include "soh/OTRGlobals.h"

extern "C" {
#include "global.h"
void Sram_InitDebugSave(void);
void Play_Init(GameState* thisx);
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

enum class HarnessPhase {
    Inactive = 0,
    M0Verify,
    SceneWarmup,
    SceneMeasure,
    PauseVerify,
    RoomStressTest,
    Done,
    Failed,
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
    static constexpr uint32_t kTotalStressRooms = 20;
    uint64_t stressBaselineBytes = 0; // Measured after warm-up room 5
    uint64_t stressEndBytes = 0;
    int64_t stressDeltaBytes = 0;
    bool stressPassed = false;
    bool determinism20HzOk = true;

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

bool CaptureActiveFramebufferToPng(const std::string& path, double& outMean, double& outStdDev) {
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
    if (!oot::testing::WriteRgba8Png(path, w, h, rgba.data())) {
        return false;
    }
    return oot::testing::ValidateCapturedRgba8Image(w, h, rgba.data(), outMean, outStdDev);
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
        out << "      \"draw_calls\": " << r.avgDrawCalls << ",\n";
        out << "      \"rdp_state_changes\": " << r.avgRdpStateChanges << ",\n";
        out << "      \"gpu_state_binds\": " << r.avgGpuStateBinds << ",\n";
        out << "      \"heap_bytes_delta\": " << r.heapBytesDelta << ",\n";
        out << "      \"capture_scene_frame\": " << captureFrame << ",\n";
        out << "      \"capture_valid\": " << (r.captureValid ? "true" : "false") << "\n";
        out << "    }" << (i + 1 < g_harness.sceneResults.size() ? "," : "") << "\n";
    }
    out << "  ],\n";
    out << "  \"room_cycle_leak_test\": {\n";
    out << "    \"rooms_tested\": " << HarnessState::kTotalStressRooms << ",\n";
    out << "    \"warmup_private_bytes\": " << g_harness.stressBaselineBytes << ",\n";
    out << "    \"end_private_bytes\": " << g_harness.stressEndBytes << ",\n";
    out << "    \"delta_bytes\": " << g_harness.stressDeltaBytes << ",\n";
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
    std::printf("%-15s | %8s | %8s | %8s | %8s | %6s | %7s | %7s | %10s | %5s | %s\n", "Scene", "avg_ms", "p99_ms",
                "cpu_ms", "gpu_ms", "draws", "rdp_chg", "binds", "heap_delta", "frame", "PNG");
    std::printf("---------------------------------------------------------------------------------------------------"
                "-----------------------\n");
    for (size_t i = 0; i < g_harness.sceneResults.size(); ++i) {
        const auto& r = g_harness.sceneResults[i];
        const uint32_t captureFrame = i < g_harness.sceneCaptureFrames.size() ? g_harness.sceneCaptureFrames[i] : 0;
        std::printf("%-15s | %8.3f | %8.3f | %8.3f | %8.3f | %6.1f | %7.1f | %7.1f | %10lld | %5u | %s\n",
                    r.slug.c_str(), r.avgFrameMs, r.p99FrameMs, r.avgCpuSimMs, r.avgGpuSubmitMs, r.avgDrawCalls,
                    r.avgRdpStateChanges, r.avgGpuStateBinds, static_cast<long long>(r.heapBytesDelta), captureFrame,
                    r.captureValid ? "PASS" : "FAIL");
    }
}

void PrintLeakAndDeterminism() {
    std::printf("20-Room Leak Test: warmup=%llu B, end=%llu B, delta=%lld B -> %s\n",
                static_cast<unsigned long long>(g_harness.stressBaselineBytes),
                static_cast<unsigned long long>(g_harness.stressEndBytes),
                static_cast<long long>(g_harness.stressDeltaBytes), g_harness.stressPassed ? "PASS" : "FAIL");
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
    if (!g_harness.args.captureDir.empty()) {
        const std::filesystem::path cap(g_harness.args.captureDir);
        g_harness.captureDir = cap.is_absolute() ? cap : (g_harness.repoRoot / cap);
    } else {
        g_harness.captureDir = g_harness.repoRoot / "captures" / (isM2 ? "m2" : "m1");
    }
    g_harness.benchmarkJsonPath = g_harness.repoRoot / "benchmarks" / (isM2 ? "m2_optimized.json" : "m1_baseline.json");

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
            cvars->SetInteger(CVAR_SETTING("InterpolationFPS"), 20);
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
    Rand_Seed(kHarnessRngSeed);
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
        }
        return;
    }

    if (g_harness.phase == HarnessPhase::SceneMeasure) {
        oot::testing::PerfMetricsCollector::Instance().EndFrame(totalFrameMs, cpuSimMs, gpuSubmitMs);
        g_harness.sceneSamples.push_back(oot::testing::PerfMetricsCollector::Instance().LastFrame());
        ++g_harness.phaseFrame;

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
            const std::filesystem::path capFile = g_harness.captureDir / (std::string(spec.slug) + ".png");
            g_harness.currentSceneCapturePath = capFile.string();
            double meanLuma = 0.0, stdLuma = 0.0;
            g_harness.currentSceneCaptureValid =
                CaptureActiveFramebufferToPng(g_harness.currentSceneCapturePath, meanLuma, stdLuma);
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

            ++g_harness.sceneIndex;
            if (g_harness.sceneIndex < std::size(kReferenceScenes)) {
                const auto& nextSpec = kReferenceScenes[g_harness.sceneIndex];
                TriggerSceneTransition(play, nextSpec.entranceIndex, nextSpec.linkAge, nextSpec.dayTime,
                                       nextSpec.tunicValue);
                g_harness.phase = HarnessPhase::SceneWarmup;
                g_harness.phaseFrame = 0;
                g_harness.pendingSceneTransition = true;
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

    if (g_harness.phase == HarnessPhase::RoomStressTest) {
        ++g_harness.phaseFrame;
        if (g_harness.phaseFrame < 5) {
            return;
        }

        if (g_harness.stressCycle == 5) {
            g_harness.stressBaselineBytes = oot::testing::PerfMetricsCollector::QueryProcessPrivateBytes();
        }

        ++g_harness.stressCycle;
        if (g_harness.stressCycle >= HarnessState::kTotalStressRooms) {
            g_harness.stressEndBytes = oot::testing::PerfMetricsCollector::QueryProcessPrivateBytes();
            g_harness.stressDeltaBytes =
                static_cast<int64_t>(g_harness.stressEndBytes) - static_cast<int64_t>(g_harness.stressBaselineBytes);
            // Allow small bounded allocator fragmentation (< 16 MB across 15 full scene reloads)
            constexpr int64_t kMaxBoundedDeltaBytes = 16LL * 1024LL * 1024LL;
            g_harness.stressPassed = (g_harness.stressDeltaBytes <= kMaxBoundedDeltaBytes);

            bool allCapturesValid = true;
            for (const auto& r : g_harness.sceneResults) {
                if (!r.captureValid) {
                    allCapturesValid = false;
                }
            }

            if (g_harness.args.suite == oot::cli::ModTestSuite::M2) {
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
