#include "sim/SimdMath.h"

#include <array>
#include <cmath>
#include <cstring>
#include <immintrin.h>

#ifdef _MSC_VER
#include <intrin.h>
#endif

namespace {

bool DetectAvx2Runtime() noexcept {
#if defined(__AVX2__)
#ifdef _MSC_VER
    int cpuInfo[4]{};
    __cpuid(cpuInfo, 0);
    if (cpuInfo[0] >= 7) {
        int ext[4]{};
        __cpuidex(ext, 7, 0);
        return (ext[1] & (1 << 5)) != 0;
    }
    return false;
#else
    return __builtin_cpu_supports("avx2") != 0;
#endif
#else
    return false;
#endif
}

// Scalar references with the exact IEEE-754 operation ordering of z_skin_matrix.c and Fast::Interpreter.
void ScalarMtxFMtxFMult(const float a[16], const float b[16], float dest[16]) noexcept {
    // MtxF column-major layout: mf[col * 4 + row]
    float tmp[16];
    for (int row = 0; row < 4; ++row) {
        const float rx = a[0 * 4 + row];
        const float ry = a[1 * 4 + row];
        const float rz = a[2 * 4 + row];
        const float rw = a[3 * 4 + row];
        for (int col = 0; col < 4; ++col) {
            const float cx = b[col * 4 + 0];
            const float cy = b[col * 4 + 1];
            const float cz = b[col * 4 + 2];
            const float cw = b[col * 4 + 3];
            tmp[col * 4 + row] = (rx * cx) + (ry * cy) + (rz * cz) + (rw * cw);
        }
    }
    std::memcpy(dest, tmp, sizeof(tmp));
}

void ScalarVec3fMtxFMultXYZW(const float mf[16], const float src[3], float xyzDest[3], float* wDest) noexcept {
    xyzDest[0] = mf[12] + ((src[0] * mf[0]) + (src[1] * mf[4]) + (src[2] * mf[8]));
    xyzDest[1] = mf[13] + ((src[0] * mf[1]) + (src[1] * mf[5]) + (src[2] * mf[9]));
    xyzDest[2] = mf[14] + ((src[0] * mf[2]) + (src[1] * mf[6]) + (src[2] * mf[10]));
    *wDest = mf[15] + ((src[0] * mf[3]) + (src[1] * mf[7]) + (src[2] * mf[11]));
}

void ScalarVec3fMtxFMultXYZ(const float mf[16], const float src[3], float dest[3]) noexcept {
    dest[0] = mf[12] + ((src[0] * mf[0]) + (src[1] * mf[4]) + (src[2] * mf[8]));
    dest[1] = mf[13] + ((src[0] * mf[1]) + (src[1] * mf[5]) + (src[2] * mf[9]));
    dest[2] = mf[14] + ((src[0] * mf[2]) + (src[1] * mf[6]) + (src[2] * mf[10]));
}

void ScalarInterpreterMatrixMul(float res[4][4], const float a[4][4], const float b[4][4]) noexcept {
    float tmp[4][4];
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            tmp[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j] + a[i][3] * b[3][j];
        }
    }
    std::memcpy(res, tmp, sizeof(tmp));
}

void ScalarTransformPosVec4(const float mp[4][4], float ox, float oy, float oz, float outXyzw[4]) noexcept {
    outXyzw[0] = ox * mp[0][0] + oy * mp[1][0] + oz * mp[2][0] + mp[3][0];
    outXyzw[1] = ox * mp[0][1] + oy * mp[1][1] + oz * mp[2][1] + mp[3][1];
    outXyzw[2] = ox * mp[0][2] + oy * mp[1][2] + oz * mp[2][2] + mp[3][2];
    outXyzw[3] = ox * mp[0][3] + oy * mp[1][3] + oz * mp[2][3] + mp[3][3];
}

void SseMtxFMtxFMult(const float a[16], const float b[16], float dest[16]) noexcept {
    const __m128 a0 = _mm_loadu_ps(a + 0);
    const __m128 a1 = _mm_loadu_ps(a + 4);
    const __m128 a2 = _mm_loadu_ps(a + 8);
    const __m128 a3 = _mm_loadu_ps(a + 12);

    __m128 cols[4];
    for (int col = 0; col < 4; ++col) {
        const float* bc = b + col * 4;
        const __m128 p0 = _mm_mul_ps(a0, _mm_set1_ps(bc[0]));
        const __m128 p1 = _mm_mul_ps(a1, _mm_set1_ps(bc[1]));
        const __m128 p2 = _mm_mul_ps(a2, _mm_set1_ps(bc[2]));
        const __m128 p3 = _mm_mul_ps(a3, _mm_set1_ps(bc[3]));
        cols[col] = _mm_add_ps(_mm_add_ps(_mm_add_ps(p0, p1), p2), p3);
    }
    for (int col = 0; col < 4; ++col) {
        _mm_storeu_ps(dest + col * 4, cols[col]);
    }
}

#if defined(__AVX2__)
void Avx2MtxFMtxFMult(const float a[16], const float b[16], float dest[16]) noexcept {
    const __m128 a0_128 = _mm_loadu_ps(a + 0);
    const __m128 a1_128 = _mm_loadu_ps(a + 4);
    const __m128 a2_128 = _mm_loadu_ps(a + 8);
    const __m128 a3_128 = _mm_loadu_ps(a + 12);

    const __m256 a0 = _mm256_set_m128(a0_128, a0_128);
    const __m256 a1 = _mm256_set_m128(a1_128, a1_128);
    const __m256 a2 = _mm256_set_m128(a2_128, a2_128);
    const __m256 a3 = _mm256_set_m128(a3_128, a3_128);

    const __m256 b01_x = _mm256_set_m128(_mm_set1_ps(b[4]), _mm_set1_ps(b[0]));
    const __m256 b01_y = _mm256_set_m128(_mm_set1_ps(b[5]), _mm_set1_ps(b[1]));
    const __m256 b01_z = _mm256_set_m128(_mm_set1_ps(b[6]), _mm_set1_ps(b[2]));
    const __m256 b01_w = _mm256_set_m128(_mm_set1_ps(b[7]), _mm_set1_ps(b[3]));

    const __m256 b23_x = _mm256_set_m128(_mm_set1_ps(b[12]), _mm_set1_ps(b[8]));
    const __m256 b23_y = _mm256_set_m128(_mm_set1_ps(b[13]), _mm_set1_ps(b[9]));
    const __m256 b23_z = _mm256_set_m128(_mm_set1_ps(b[14]), _mm_set1_ps(b[10]));
    const __m256 b23_w = _mm256_set_m128(_mm_set1_ps(b[15]), _mm_set1_ps(b[11]));

    const __m256 r01 = _mm256_add_ps(
        _mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(a0, b01_x), _mm256_mul_ps(a1, b01_y)), _mm256_mul_ps(a2, b01_z)),
        _mm256_mul_ps(a3, b01_w));
    const __m256 r23 = _mm256_add_ps(
        _mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(a0, b23_x), _mm256_mul_ps(a1, b23_y)), _mm256_mul_ps(a2, b23_z)),
        _mm256_mul_ps(a3, b23_w));

    _mm256_storeu_ps(dest + 0, r01);
    _mm256_storeu_ps(dest + 8, r23);
}

void Avx2InterpreterMatrixMul(float res[4][4], const float a[4][4], const float b[4][4]) noexcept {
    const __m128 b0_128 = _mm_loadu_ps(b[0]);
    const __m128 b1_128 = _mm_loadu_ps(b[1]);
    const __m128 b2_128 = _mm_loadu_ps(b[2]);
    const __m128 b3_128 = _mm_loadu_ps(b[3]);

    const __m256 b0 = _mm256_set_m128(b0_128, b0_128);
    const __m256 b1 = _mm256_set_m128(b1_128, b1_128);
    const __m256 b2 = _mm256_set_m128(b2_128, b2_128);
    const __m256 b3 = _mm256_set_m128(b3_128, b3_128);

    const __m256 a01_0 = _mm256_set_m128(_mm_set1_ps(a[1][0]), _mm_set1_ps(a[0][0]));
    const __m256 a01_1 = _mm256_set_m128(_mm_set1_ps(a[1][1]), _mm_set1_ps(a[0][1]));
    const __m256 a01_2 = _mm256_set_m128(_mm_set1_ps(a[1][2]), _mm_set1_ps(a[0][2]));
    const __m256 a01_3 = _mm256_set_m128(_mm_set1_ps(a[1][3]), _mm_set1_ps(a[0][3]));

    const __m256 a23_0 = _mm256_set_m128(_mm_set1_ps(a[3][0]), _mm_set1_ps(a[2][0]));
    const __m256 a23_1 = _mm256_set_m128(_mm_set1_ps(a[3][1]), _mm_set1_ps(a[2][1]));
    const __m256 a23_2 = _mm256_set_m128(_mm_set1_ps(a[3][2]), _mm_set1_ps(a[2][2]));
    const __m256 a23_3 = _mm256_set_m128(_mm_set1_ps(a[3][3]), _mm_set1_ps(a[2][3]));

    const __m256 r01 = _mm256_add_ps(
        _mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(a01_0, b0), _mm256_mul_ps(a01_1, b1)), _mm256_mul_ps(a01_2, b2)),
        _mm256_mul_ps(a01_3, b3));
    const __m256 r23 = _mm256_add_ps(
        _mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(a23_0, b0), _mm256_mul_ps(a23_1, b1)), _mm256_mul_ps(a23_2, b2)),
        _mm256_mul_ps(a23_3, b3));

    _mm256_storeu_ps(&res[0][0], r01);
    _mm256_storeu_ps(&res[2][0], r23);
}
#endif

void SseInterpreterMatrixMul(float res[4][4], const float a[4][4], const float b[4][4]) noexcept {
    const __m128 b0 = _mm_loadu_ps(b[0]);
    const __m128 b1 = _mm_loadu_ps(b[1]);
    const __m128 b2 = _mm_loadu_ps(b[2]);
    const __m128 b3 = _mm_loadu_ps(b[3]);

    __m128 rows[4];
    for (int i = 0; i < 4; ++i) {
        const __m128 p0 = _mm_mul_ps(_mm_set1_ps(a[i][0]), b0);
        const __m128 p1 = _mm_mul_ps(_mm_set1_ps(a[i][1]), b1);
        const __m128 p2 = _mm_mul_ps(_mm_set1_ps(a[i][2]), b2);
        const __m128 p3 = _mm_mul_ps(_mm_set1_ps(a[i][3]), b3);
        rows[i] = _mm_add_ps(_mm_add_ps(_mm_add_ps(p0, p1), p2), p3);
    }
    for (int i = 0; i < 4; ++i) {
        _mm_storeu_ps(res[i], rows[i]);
    }
}

const bool g_avx2Supported = DetectAvx2Runtime();

} // namespace

extern "C" {

void OotSimd_MtxFMtxFMult(const float mfA[16], const float mfB[16], float dest[16]) {
#if defined(__AVX2__)
    if (g_avx2Supported) {
        Avx2MtxFMtxFMult(mfA, mfB, dest);
        return;
    }
#endif
    SseMtxFMtxFMult(mfA, mfB, dest);
}

void OotSimd_Vec3fMtxFMultXYZW(const float mf[16], const float src[3], float xyzDest[3], float* wDest) {
    const __m128 c0 = _mm_loadu_ps(mf + 0);
    const __m128 c1 = _mm_loadu_ps(mf + 4);
    const __m128 c2 = _mm_loadu_ps(mf + 8);
    const __m128 c3 = _mm_loadu_ps(mf + 12);

    const __m128 p0 = _mm_mul_ps(_mm_set1_ps(src[0]), c0);
    const __m128 p1 = _mm_mul_ps(_mm_set1_ps(src[1]), c1);
    const __m128 p2 = _mm_mul_ps(_mm_set1_ps(src[2]), c2);
    const __m128 res = _mm_add_ps(c3, _mm_add_ps(_mm_add_ps(p0, p1), p2));

    alignas(16) float tmp[4];
    _mm_store_ps(tmp, res);
    xyzDest[0] = tmp[0];
    xyzDest[1] = tmp[1];
    xyzDest[2] = tmp[2];
    *wDest = tmp[3];
}

void OotSimd_Vec3fMtxFMultXYZ(const float mf[16], const float src[3], float dest[3]) {
    const __m128 c0 = _mm_loadu_ps(mf + 0);
    const __m128 c1 = _mm_loadu_ps(mf + 4);
    const __m128 c2 = _mm_loadu_ps(mf + 8);
    const __m128 c3 = _mm_loadu_ps(mf + 12);

    const __m128 p0 = _mm_mul_ps(_mm_set1_ps(src[0]), c0);
    const __m128 p1 = _mm_mul_ps(_mm_set1_ps(src[1]), c1);
    const __m128 p2 = _mm_mul_ps(_mm_set1_ps(src[2]), c2);
    const __m128 res = _mm_add_ps(c3, _mm_add_ps(_mm_add_ps(p0, p1), p2));

    alignas(16) float tmp[4];
    _mm_store_ps(tmp, res);
    dest[0] = tmp[0];
    dest[1] = tmp[1];
    dest[2] = tmp[2];
}

void OotSimd_InterpreterMatrixMul(float res[4][4], const float a[4][4], const float b[4][4]) {
#if defined(__AVX2__)
    if (g_avx2Supported) {
        Avx2InterpreterMatrixMul(res, a, b);
        return;
    }
#endif
    SseInterpreterMatrixMul(res, a, b);
}

void OotSimd_TransformPosVec4(const float mp[4][4], float ox, float oy, float oz, float outXyzw[4]) {
    const __m128 r0 = _mm_loadu_ps(mp[0]);
    const __m128 r1 = _mm_loadu_ps(mp[1]);
    const __m128 r2 = _mm_loadu_ps(mp[2]);
    const __m128 r3 = _mm_loadu_ps(mp[3]);

    const __m128 p0 = _mm_mul_ps(_mm_set1_ps(ox), r0);
    const __m128 p1 = _mm_mul_ps(_mm_set1_ps(oy), r1);
    const __m128 p2 = _mm_mul_ps(_mm_set1_ps(oz), r2);
    const __m128 res = _mm_add_ps(_mm_add_ps(_mm_add_ps(p0, p1), p2), r3);
    _mm_storeu_ps(outXyzw, res);
}

int OotSimd_IsAvx2Enabled(void) {
    return g_avx2Supported ? 1 : 0;
}

int OotSimd_RunSelfTest(void) {
    const float a[16] = {
        0.866f, 0.25f, -0.433f, 0.0f,  -0.5f,  0.866f, 0.125f, 0.0f,
        0.375f, -0.15f, 0.914f, 0.0f,  124.5f, -38.25f, 712.75f, 1.0f,
    };
    const float b[16] = {
        1.125f, -0.35f, 0.22f,  0.0f,  0.41f,  0.95f,  -0.18f, 0.0f,
        -0.19f, 0.27f,  1.05f,  0.0f, -64.0f,  92.125f, 15.5f,  1.0f,
    };
    const float src[3] = { -42.5f, 118.25f, 307.75f };

    float simdMtx[16]{};
    float scalarMtx[16]{};
    OotSimd_MtxFMtxFMult(a, b, simdMtx);
    ScalarMtxFMtxFMult(a, b, scalarMtx);
    if (std::memcmp(simdMtx, scalarMtx, sizeof(simdMtx)) != 0) {
        return 0;
    }

    float sseMtx[16]{};
    SseMtxFMtxFMult(a, b, sseMtx);
    if (std::memcmp(sseMtx, scalarMtx, sizeof(sseMtx)) != 0) {
        return 0;
    }

    float simdXyz[3]{};
    float scalarXyz[3]{};
    float simdW = 0.0f;
    float scalarW = 0.0f;
    OotSimd_Vec3fMtxFMultXYZW(a, src, simdXyz, &simdW);
    ScalarVec3fMtxFMultXYZW(a, src, scalarXyz, &scalarW);
    if (std::memcmp(simdXyz, scalarXyz, sizeof(simdXyz)) != 0 ||
        std::memcmp(&simdW, &scalarW, sizeof(float)) != 0) {
        return 0;
    }

    float simdXyz3[3]{};
    float scalarXyz3[3]{};
    OotSimd_Vec3fMtxFMultXYZ(b, src, simdXyz3);
    ScalarVec3fMtxFMultXYZ(b, src, scalarXyz3);
    if (std::memcmp(simdXyz3, scalarXyz3, sizeof(simdXyz3)) != 0) {
        return 0;
    }

    float matA[4][4]{};
    float matB[4][4]{};
    std::memcpy(matA, a, sizeof(matA));
    std::memcpy(matB, b, sizeof(matB));
    float simdMatMul[4][4]{};
    float scalarMatMul[4][4]{};
    OotSimd_InterpreterMatrixMul(simdMatMul, matA, matB);
    ScalarInterpreterMatrixMul(scalarMatMul, matA, matB);
    if (std::memcmp(simdMatMul, scalarMatMul, sizeof(simdMatMul)) != 0) {
        return 0;
    }

    float simdVec4[4]{};
    float scalarVec4[4]{};
    OotSimd_TransformPosVec4(matA, src[0], src[1], src[2], simdVec4);
    ScalarTransformPosVec4(matA, src[0], src[1], src[2], scalarVec4);
    if (std::memcmp(simdVec4, scalarVec4, sizeof(simdVec4)) != 0) {
        return 0;
    }

    return 1;
}

} // extern "C"
