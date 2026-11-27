#include "testing/PngCapture.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <vector>

#include <zlib.h>

namespace oot::testing {

namespace {

void WriteBe32(uint8_t* dst, uint32_t v) noexcept {
    dst[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    dst[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    dst[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    dst[3] = static_cast<uint8_t>(v & 0xFF);
}

bool WritePngChunk(FILE* f, const char type[4], const uint8_t* data, uint32_t len) {
    uint8_t lenBe[4];
    WriteBe32(lenBe, len);
    if (std::fwrite(lenBe, 1, 4, f) != 4) {
        return false;
    }
    if (std::fwrite(type, 1, 4, f) != 4) {
        return false;
    }
    if (len > 0 && std::fwrite(data, 1, len, f) != len) {
        return false;
    }

    uLong crc = crc32(0L, Z_NULL, 0);
    crc = crc32(crc, reinterpret_cast<const Bytef*>(type), 4);
    if (len > 0) {
        crc = crc32(crc, reinterpret_cast<const Bytef*>(data), len);
    }
    uint8_t crcBe[4];
    WriteBe32(crcBe, static_cast<uint32_t>(crc));
    return std::fwrite(crcBe, 1, 4, f) == 4;
}

} // namespace

bool WriteRgba8Png(const std::string& filePath, uint32_t width, uint32_t height, const uint8_t* rgbaPixels) {
    if (width == 0 || height == 0 || rgbaPixels == nullptr) {
        return false;
    }

    std::error_code ec;
    const std::filesystem::path p(filePath);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path(), ec);
    }

    const size_t rowBytes = static_cast<size_t>(width) * 4;
    std::vector<uint8_t> raw((rowBytes + 1) * height);
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t* rowDst = raw.data() + static_cast<size_t>(y) * (rowBytes + 1);
        rowDst[0] = 0; // Filter type 0 (None)
        const uint8_t* rowSrc = rgbaPixels + static_cast<size_t>(y) * rowBytes;
        std::memcpy(rowDst + 1, rowSrc, rowBytes);
    }

    uLongf compressedCap = compressBound(static_cast<uLong>(raw.size()));
    std::vector<uint8_t> compressed(compressedCap);
    if (compress2(compressed.data(), &compressedCap, raw.data(), static_cast<uLong>(raw.size()), 6) != Z_OK) {
        return false;
    }

    FILE* f = std::fopen(filePath.c_str(), "wb");
    if (!f) {
        return false;
    }

    static constexpr uint8_t kPngSig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    bool ok = (std::fwrite(kPngSig, 1, 8, f) == 8);

    uint8_t ihdr[13]{};
    WriteBe32(ihdr + 0, width);
    WriteBe32(ihdr + 4, height);
    ihdr[8] = 8;  // bit depth
    ihdr[9] = 6;  // RGBA
    ihdr[10] = 0; // compression
    ihdr[11] = 0; // filter
    ihdr[12] = 0; // interlace
    ok = ok && WritePngChunk(f, "IHDR", ihdr, sizeof(ihdr));
    ok = ok && WritePngChunk(f, "IDAT", compressed.data(), static_cast<uint32_t>(compressedCap));
    ok = ok && WritePngChunk(f, "IEND", nullptr, 0);

    std::fclose(f);
    return ok;
}

bool ValidateCapturedRgba8Image(uint32_t width, uint32_t height, const uint8_t* rgbaPixels, double& outMeanLuma,
                                double& outStdDevLuma) {
    outMeanLuma = 0.0;
    outStdDevLuma = 0.0;
    if (width == 0 || height == 0 || rgbaPixels == nullptr) {
        return false;
    }

    const size_t pixelCount = static_cast<size_t>(width) * height;
    double sum = 0.0;
    double sumSq = 0.0;
    for (size_t i = 0; i < pixelCount; ++i) {
        const double r = static_cast<double>(rgbaPixels[i * 4 + 0]);
        const double g = static_cast<double>(rgbaPixels[i * 4 + 1]);
        const double b = static_cast<double>(rgbaPixels[i * 4 + 2]);
        const double luma = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        sum += luma;
        sumSq += luma * luma;
    }

    const double mean = sum / static_cast<double>(pixelCount);
    const double var = std::max(0.0, (sumSq / static_cast<double>(pixelCount)) - (mean * mean));
    const double stdDev = std::sqrt(var);

    outMeanLuma = mean;
    outStdDevLuma = stdDev;

    // Require non-black and non-uniform frame
    return mean > 2.0 && stdDev > 1.5;
}

} // namespace oot::testing
