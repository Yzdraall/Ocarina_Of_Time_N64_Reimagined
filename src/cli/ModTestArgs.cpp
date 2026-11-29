#include "cli/ModTestArgs.h"

#include <charconv>
#include <string_view>

namespace oot::cli {

namespace {

bool ParseSuiteValue(std::string_view v, ModTestSuite& out) noexcept {
    if (v == "m0" || v == "M0") {
        out = ModTestSuite::M0;
        return true;
    }
    if (v == "m1" || v == "M1") {
        out = ModTestSuite::M1;
        return true;
    }
    if (v == "m2" || v == "M2") {
        out = ModTestSuite::M2;
        return true;
    }
    if (v == "m3" || v == "M3") {
        out = ModTestSuite::M3;
        return true;
    }
    if (v == "m4" || v == "M4") {
        out = ModTestSuite::M4;
        return true;
    }
    if (v == "m5" || v == "M5") {
        out = ModTestSuite::M5;
        return true;
    }
    if (v == "all" || v == "ALL") {
        out = ModTestSuite::All;
        return true;
    }
    return false;
}

bool ParseProfileValue(std::string_view v, oot::core::HardwareProfileId& out) noexcept {
    if (v == "perf" || v == "Perf" || v == "Profile_Perf") {
        out = oot::core::HardwareProfileId::Perf;
        return true;
    }
    if (v == "ultra" || v == "Ultra" || v == "Profile_Ultra") {
        out = oot::core::HardwareProfileId::Ultra;
        return true;
    }
    return false;
}

} // namespace

ModTestArgs ParseModTestArgs(int argc, const char* const* argv) {
    ModTestArgs args{};
    for (int i = 1; i < argc; ++i) {
        if (!argv[i]) {
            continue;
        }
        const std::string_view arg(argv[i]);

        if (arg == "--help" || arg == "-h") {
            args.showHelp = true;
            continue;
        }
        if (arg == "--headless-bench") {
            args.headlessBench = true;
            continue;
        }
        if (arg.starts_with("--mod-test=")) {
            const std::string_view val = arg.substr(11);
            if (!ParseSuiteValue(val, args.suite)) {
                args.parseError = "Unknown --mod-test suite: " + std::string(val);
                return args;
            }
            continue;
        }
        if (arg == "--mod-test") {
            if (i + 1 >= argc || !argv[i + 1]) {
                args.parseError = "--mod-test requires a suite value (m0..m5|all)";
                return args;
            }
            const std::string_view val(argv[++i]);
            if (!ParseSuiteValue(val, args.suite)) {
                args.parseError = "Unknown --mod-test suite: " + std::string(val);
                return args;
            }
            continue;
        }
        if (arg.starts_with("--capture-dir=")) {
            args.captureDir = std::string(arg.substr(14));
            if (args.captureDir.empty()) {
                args.parseError = "--capture-dir cannot be empty";
                return args;
            }
            continue;
        }
        if (arg == "--capture-dir") {
            if (i + 1 >= argc || !argv[i + 1]) {
                args.parseError = "--capture-dir requires a directory path";
                return args;
            }
            args.captureDir = std::string(argv[++i]);
            continue;
        }
        if (arg.starts_with("--profile=")) {
            oot::core::HardwareProfileId pid{};
            const std::string_view val = arg.substr(10);
            if (!ParseProfileValue(val, pid)) {
                args.parseError = "Unknown --profile value: " + std::string(val);
                return args;
            }
            args.profileOverride = pid;
            continue;
        }
        if (arg.starts_with("--frames=")) {
            const std::string_view val = arg.substr(9);
            uint32_t parsed = 0;
            const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), parsed);
            if (ec != std::errc{} || ptr != val.data() + val.size() || parsed == 0) {
                args.parseError = "Invalid --frames count: " + std::string(val);
                return args;
            }
            args.benchFramesPerScene = parsed;
            continue;
        }
        if (arg.starts_with("--interp-fps=")) {
            const std::string_view val = arg.substr(13);
            uint32_t parsed = 0;
            const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), parsed);
            // Sub-frames are rendered at fps/20 per simulation tick: the rate must be a multiple of 20.
            if (ec != std::errc{} || ptr != val.data() + val.size() || parsed < 20 || parsed % 20 != 0) {
                args.parseError = "Invalid --interp-fps (multiple of 20 expected): " + std::string(val);
                return args;
            }
            args.interpFps = parsed;
            continue;
        }
    }
    return args;
}

const char* ModTestSuiteToString(ModTestSuite suite) noexcept {
    switch (suite) {
    case ModTestSuite::None:
        return "none";
    case ModTestSuite::M0:
        return "m0";
    case ModTestSuite::M1:
        return "m1";
    case ModTestSuite::M2:
        return "m2";
    case ModTestSuite::M3:
        return "m3";
    case ModTestSuite::M4:
        return "m4";
    case ModTestSuite::M5:
        return "m5";
    case ModTestSuite::All:
        return "all";
    }
    return "none";
}

} // namespace oot::cli
