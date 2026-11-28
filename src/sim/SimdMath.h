#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Bit-exact SSE4.1 / AVX2 implementations of Ocarina of Time's hot matrix transforms.
// All functions avoid FMA contraction and preserve the exact vanilla evaluation order.
void OotSimd_MtxFMtxFMult(const float mfA[16], const float mfB[16], float dest[16]);
void OotSimd_Vec3fMtxFMultXYZW(const float mf[16], const float src[3], float xyzDest[3], float* wDest);
void OotSimd_Vec3fMtxFMultXYZ(const float mf[16], const float src[3], float dest[3]);
void OotSimd_InterpreterMatrixMul(float res[4][4], const float a[4][4], const float b[4][4]);
void OotSimd_TransformPosVec4(const float mp[4][4], float ox, float oy, float oz, float outXyzw[4]);

// Returns 1 if CPU/build supports AVX2, else 0 (SSE4.1 path active).
int OotSimd_IsAvx2Enabled(void);

// Verifies exact bit-for-bit IEEE-754 parity against vanilla scalar reference; returns 1 on pass.
int OotSimd_RunSelfTest(void);

#ifdef __cplusplus
}
#endif

#if defined(__cplusplus) && (defined(_M_X64) || defined(__SSE__) || defined(__AVX2__))
#include <immintrin.h>
inline void OotSimd_TransformPosVec4Inline(const float mp[4][4], float ox, float oy, float oz,
                                           float outXyzw[4]) noexcept {
    const __m128 r0 = _mm_loadu_ps(mp[0]);
    const __m128 r1 = _mm_loadu_ps(mp[1]);
    const __m128 r2 = _mm_loadu_ps(mp[2]);
    const __m128 r3 = _mm_loadu_ps(mp[3]);
    const __m128 p0 = _mm_mul_ps(_mm_set1_ps(ox), r0);
    const __m128 p1 = _mm_mul_ps(_mm_set1_ps(oy), r1);
    const __m128 p2 = _mm_mul_ps(_mm_set1_ps(oz), r2);
    _mm_storeu_ps(outXyzw, _mm_add_ps(_mm_add_ps(_mm_add_ps(p0, p1), p2), r3));
}
#endif
