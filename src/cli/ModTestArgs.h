#pragma once

#include "core/HardwareProfiles.h"

#include <cstdint>
#include <optional>
#include <string>

namespace oot::cli {

enum class ModTestSuite : uint8_t {
    None = 0,
    M0,
    M1,
    M2,
    M3,
    M4,
    M5,
    All,
};

struct ModTestArgs {
    ModTestSuite suite = ModTestSuite::None;
    bool headlessBench = false;
    uint32_t benchFramesPerScene = 300;
    // --interp-fps=N (m3): measure the reference scenes at this single interpolation rate instead of 20/60/120/240.
    // 0 = all rates.
    uint32_t interpFps = 0;
    std::string captureDir;
    std::optional<oot::core::HardwareProfileId> profileOverride;
    bool showHelp = false;
    std::string parseError;

    [[nodiscard]] bool IsOk() const noexcept {
        return parseError.empty();
    }
};

ModTestArgs ParseModTestArgs(int argc, const char* const* argv);
const char* ModTestSuiteToString(ModTestSuite suite) noexcept;

} // namespace oot::cli
