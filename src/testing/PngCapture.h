#pragma once

#include <cstdint>
#include <string>

namespace oot::testing {

bool WriteRgba8Png(const std::string& filePath, uint32_t width, uint32_t height, const uint8_t* rgbaPixels);

bool ValidateCapturedRgba8Image(uint32_t width, uint32_t height, const uint8_t* rgbaPixels, double& outMeanLuma,
                                double& outStdDevLuma);

} // namespace oot::testing
