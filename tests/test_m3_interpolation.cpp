#include "anim/InterpolationMath.h"

#include <cmath>
#include <cstdint>
#include <cstdio>

namespace {

int g_failures = 0;

void Check(bool ok, const char* what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        ++g_failures;
    }
}

constexpr float kPi = 3.14159265358979f;

float BinangToRad(int32_t a) {
    return static_cast<float>(a) * (kPi / 32768.0f);
}

void Identity(float m[4][4]) {
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            m[i][j] = (i == j) ? 1.0f : 0.0f;
        }
    }
}

void Mul3(const float a[3][3], const float b[3][3], float out[3][3]) {
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            out[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
        }
    }
}

// R = Rz(z) * Ry(y) * Rx(x), angles in binang units like the game's s16 rotations.
void EulerZYX(int32_t x, int32_t y, int32_t z, float r[3][3]) {
    const float cx = std::cos(BinangToRad(x)), sx = std::sin(BinangToRad(x));
    const float cy = std::cos(BinangToRad(y)), sy = std::sin(BinangToRad(y));
    const float cz = std::cos(BinangToRad(z)), sz = std::sin(BinangToRad(z));
    const float rx[3][3] = { { 1, 0, 0 }, { 0, cx, -sx }, { 0, sx, cx } };
    const float ry[3][3] = { { cy, 0, sy }, { 0, 1, 0 }, { -sy, 0, cy } };
    const float rz[3][3] = { { cz, -sz, 0 }, { sz, cz, 0 }, { 0, 0, 1 } };
    float t[3][3];
    Mul3(ry, rx, t);
    Mul3(rz, t, r);
}

void ToMtx(const float r[3][3], float scale, const float t[3], float m[4][4]) {
    Identity(m);
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            m[i][j] = r[i][j] * scale;
        }
        m[3][i] = t[i];
    }
}

float RowLen(const float m[4][4], int i) {
    return std::sqrt(m[i][0] * m[i][0] + m[i][1] * m[i][1] + m[i][2] * m[i][2]);
}

OotQuat QuatOfMtx(const float m[4][4]) {
    float r[3][3];
    const float s = RowLen(m, 0);
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            r[i][j] = m[i][j] / s;
        }
    }
    return OotQuat_FromRotation3(r);
}

// Largest rotation (radians) the interpolated pose makes away from the straight path between a and b,
// sampled at 120 Hz worth of sub-frames: on a geodesic path angle(a,x) + angle(x,b) == angle(a,b).
float MaxDetour(const float a[4][4], const float b[4][4]) {
    const OotQuat qa = QuatOfMtx(a), qb = QuatOfMtx(b);
    const float direct = OotQuat_AngleBetween(qa, qb);
    float worst = 0.0f;
    for (int k = 1; k < 6; ++k) {
        float m[4][4];
        OotMtx_InterpolateRigid(m, a, b, static_cast<float>(k) / 6.0f);
        const OotQuat qm = QuatOfMtx(m);
        const float detour = OotQuat_AngleBetween(qa, qm) + OotQuat_AngleBetween(qm, qb) - direct;
        worst = detour > worst ? detour : worst;
    }
    return worst;
}

void TestQuatRoundTrip() {
    bool ok = true;
    for (int32_t x = -32768; x < 32768; x += 4093) {
        for (int32_t y = -32768; y < 32768; y += 5003) {
            float r[3][3], back[3][3];
            EulerZYX(x, y, x / 3, r);
            OotQuat_ToRotation3(OotQuat_FromRotation3(r), back);
            for (int i = 0; i < 3; ++i) {
                for (int j = 0; j < 3; ++j) {
                    ok = ok && std::fabs(r[i][j] - back[i][j]) < 1e-4f;
                }
            }
        }
    }
    Check(ok, "quaternion <-> rotation round trip over the binang range");
}

void TestShortestArcAtWrap() {
    const float t0[3] = { 0, 0, 0 };
    float ra[3][3], rb[3][3], a[4][4], b[4][4], m[4][4];
    // +32767 and -32768 are one binang apart: the path must be a 1-unit step, not a full turn.
    EulerZYX(0, 32767, 0, ra);
    EulerZYX(0, -32768, 0, rb);
    ToMtx(ra, 1.0f, t0, a);
    ToMtx(rb, 1.0f, t0, b);
    const OotRigidLerpResult res = OotMtx_InterpolateRigid(m, a, b, 0.5f);
    const float step = OotQuat_AngleBetween(QuatOfMtx(a), QuatOfMtx(m));
    Check(res == OOT_RIGID_SLERP && step < BinangToRad(2), "s16 +32767 -> -32768 interpolates across the wrap");

    // 0 -> -32768 is a 180 degree change inside one tick: an instantaneous turn, shown at the new pose.
    EulerZYX(0, 0, 0, ra);
    EulerZYX(0, -32768, 0, rb);
    ToMtx(ra, 1.0f, t0, a);
    ToMtx(rb, 1.0f, t0, b);
    const OotRigidLerpResult snap = OotMtx_InterpolateRigid(m, a, b, 0.5f);
    Check(snap == OOT_RIGID_SNAPPED && OotQuat_AngleBetween(QuatOfMtx(m), QuatOfMtx(b)) < 1e-3f,
          "s16 0 -> -32768 (180 deg in one tick) snaps instead of spinning");
}

void TestThreeAxisEulerFlip() {
    // (x, y, z) and (x + 0x8000, 0x8000 - y, z + 0x8000) are the same orientation in ZYX order. A per-angle s16
    // lerp between two such representations swings all three axes by ~180 degrees; the quaternion path must stay
    // on the short geodesic.
    const float t0[3] = { 10, 20, 30 };
    float ra[3][3], rb[3][3], a[4][4], b[4][4];
    EulerZYX(1200, 3000, -2500, ra);
    EulerZYX(1200 + 32768 + 900, 32768 - 3000 - 700, -2500 + 32768 + 400, rb);
    ToMtx(ra, 1.0f, t0, a);
    ToMtx(rb, 1.0f, t0, b);
    const float direct = OotQuat_AngleBetween(QuatOfMtx(a), QuatOfMtx(b));
    Check(direct < 0.2f && MaxDetour(a, b) < 1e-3f, "3-axis Euler representation flip follows the shortest arc");
}

void TestPaperEffect() {
    const float t0[3] = { 0, 0, 0 }, t1[3] = { 100, 0, -50 };
    float ra[3][3], rb[3][3], a[4][4], b[4][4], lin[4][4], rig[4][4];
    EulerZYX(0, 0, 0, ra);
    EulerZYX(0, 14000, 0, rb); // ~77 degrees in one tick (below the snap angle)
    ToMtx(ra, 2.0f, t0, a);
    ToMtx(rb, 2.0f, t1, b);
    OotMtx_LerpLinear(lin, a, b, 0.5f);
    const OotRigidLerpResult res = OotMtx_InterpolateRigid(rig, a, b, 0.5f);
    const bool scaleKept = std::fabs(RowLen(rig, 0) - 2.0f) < 1e-3f && std::fabs(RowLen(rig, 2) - 2.0f) < 1e-3f;
    const bool linearShrinks = RowLen(lin, 0) < 1.8f;
    const bool halfway = std::fabs(OotQuat_AngleBetween(QuatOfMtx(a), QuatOfMtx(rig)) - BinangToRad(7000)) < 1e-3f;
    const bool translation = std::fabs(rig[3][0] - 50.0f) < 1e-3f && std::fabs(rig[3][2] + 25.0f) < 1e-3f;
    Check(res == OOT_RIGID_SLERP && scaleKept && linearShrinks && halfway && translation,
          "large rotation keeps limb scale (no paper effect), half angle, lerped translation");
    Check(OotMtx_ScaleDeviation(rig, a, b, 0.5f) < 1e-3f && OotMtx_ScaleDeviation(lin, a, b, 0.5f) > 0.1f,
          "scale deviation metric: ~0 for the rigid blend, > 10% for the element-wise lerp");
    Check(std::fabs(OotMtx_TranslationStep(a, b) - std::sqrt(100.0f * 100.0f + 50.0f * 50.0f)) < 1e-3f,
          "translation step metric");
}

void TestNonRigidFallback() {
    float a[4][4], b[4][4], m[4][4];
    Identity(a);
    Identity(b);
    // Perspective-style matrix: w column is not (0, 0, 0, 1).
    a[2][3] = -1.0f;
    b[2][3] = -1.0f;
    a[3][3] = 0.0f;
    b[3][3] = 0.0f;
    Check(OotMtx_InterpolateRigid(m, a, b, 0.25f) == OOT_RIGID_LINEAR && OotMtx_IsFinite(m),
          "projection matrix falls back to linear interpolation");

    Identity(a);
    Identity(b);
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            a[i][j] = 0.0f; // zero-scale (collapsed) limb
        }
    }
    Check(OotMtx_InterpolateRigid(m, a, b, 0.5f) == OOT_RIGID_LINEAR && OotMtx_IsFinite(m),
          "zero-scale matrix falls back to linear without NaN");
}

bool RunTrajectory(const float* steps, int count) {
    OotMotionTrack track{};
    float pos[3] = { 0, 0, 0 };
    bool anyCut = OotMotionTrack_Update(&track, pos) != 0;
    for (int i = 0; i < count; ++i) {
        pos[0] += steps[i];
        anyCut = anyCut || (OotMotionTrack_Update(&track, pos) != 0);
    }
    return anyCut;
}

void TestMotionCuts() {
    // Hookshot pull: from standstill straight to full pull speed, then stop at the target.
    const float hookshot[] = { 0, 0, 60, 60, 60, 60, 60, 60, 60, 0, 0 };
    // Epona full gallop with a spur boost.
    const float epona[] = { 10, 18, 24, 24, 30, 36, 36, 30, 24, 18, 10, 0 };
    // Fastest physics-driven step allowed without a cut.
    const float burst[] = { 0, 140, 140, 0 };
    // Sustained very fast motion stays continuous once it is under way.
    const float fast[] = { 100, 200, 300, 300, 300 };
    Check(!RunTrajectory(hookshot, 11), "hookshot pull is never a cut");
    Check(!RunTrajectory(epona, 12), "Epona gallop is never a cut");
    Check(!RunTrajectory(burst, 4), "140 units/tick burst from rest is not a cut");
    Check(!RunTrajectory(fast, 5), "accelerating 100 -> 300 units/tick motion is not a cut");

    OotMotionTrack track{};
    float pos[3] = { 0, 0, 0 };
    OotMotionTrack_Update(&track, pos);
    pos[0] = 5;
    OotMotionTrack_Update(&track, pos);
    pos[0] = 900; // teleport / void-out respawn
    const bool teleportCut = OotMotionTrack_Update(&track, pos) != 0;
    pos[0] = 905;
    const bool afterTeleport = OotMotionTrack_Update(&track, pos) != 0;
    Check(teleportCut && !afterTeleport, "teleport is a cut, the following tick interpolates again");

    // Projectile launched at 200 units/tick: at most the launch step is a cut, the flight is interpolated.
    OotMotionTrack arrow{};
    float apos[3] = { 0, 0, 0 };
    OotMotionTrack_Update(&arrow, apos);
    int arrowCuts = 0;
    for (int i = 0; i < 20; ++i) {
        apos[2] += 200.0f;
        arrowCuts += OotMotionTrack_Update(&arrow, apos);
    }
    Check(arrowCuts <= 1, "200 units/tick projectile: only its launch step may cut");

    // Two teleports on consecutive ticks are both cuts.
    OotMotionTrack twice{};
    float tpos[3] = { 0, 0, 0 };
    OotMotionTrack_Update(&twice, tpos);
    tpos[0] = 2000.0f;
    const int first = OotMotionTrack_Update(&twice, tpos);
    tpos[0] = 4000.0f;
    const int second = OotMotionTrack_Update(&twice, tpos);
    Check(first && second, "back-to-back teleports are both cuts");
}

void TestCameraCuts() {
    OotCameraTrack cam{};
    float eye[3] = { 0, 50, -200 }, at[3] = { 0, 40, 0 };
    OotCameraTrack_Update(&cam, eye, at, 1);
    bool anyCut = false;
    // Camera orbiting 25 degrees per tick around the target while following a hookshot pull.
    for (int i = 1; i <= 12; ++i) {
        const float ang = 0.436f * static_cast<float>(i);
        at[2] += 60.0f;
        eye[0] = at[0] + 200.0f * std::sin(ang);
        eye[2] = at[2] - 200.0f * std::cos(ang);
        anyCut = anyCut || OotCameraTrack_Update(&cam, eye, at, 1) != 0;
    }
    Check(!anyCut, "orbiting camera following a fast pull is never a cut");

    float eye2[3] = { at[0] + 300.0f, eye[1] + 200.0f, at[2] + 100.0f };
    Check(OotCameraTrack_Update(&cam, eye2, at, 1) != 0, "cutscene shot change (eye jump) is a cut");

    float at2[3] = { at[0], at[1], at[2] };
    float eye3[3] = { at[0] - 200.0f, eye2[1], at[2] }; // 90+ degree instant swing, same target
    OotCameraTrack_Update(&cam, eye2, at2, 1);
    Check(OotCameraTrack_Update(&cam, eye3, at2, 1) != 0, "instant 90+ degree look swing is a cut");

    Check(OotCameraTrack_Update(&cam, eye3, at2, 2) != 0, "structural change (scene/room/camera) is a cut");
    Check(OotCameraTrack_Update(&cam, eye3, at2, 2) == 0, "static camera after a cut interpolates again");
}

// Gfx_TexScrollEx / Gfx_TwoTexScrollEx draw each tick from x to x + step, unwrapped, after x %= 2048 (10.2 fixed
// point, 512 texels). Continuity across ticks only requires the next tick's start to equal this tick's end modulo
// the texture repeat (width * 4). Cases are the caller patterns found in the game: increasing, decreasing and
// negated-mask scrolls, with the step each call site passes.
struct ScrollPattern {
    const char* what;
    int32_t width;
    int32_t step;
    uint32_t (*x)(uint32_t frame);
};

void TestTexScrollWrap() {
    static const ScrollPattern kPatterns[] = {
        { "(frames * 2) % 256", 64, 2, [](uint32_t f) { return (f * 2) % 256; } },
        { "255 - (frames * 2) % 256", 64, -2, [](uint32_t f) { return 255 - (f * 2) % 256; } },
        { "511 - (frames * 10) % 512", 64, -10, [](uint32_t f) { return 511 - (f * 10) % 512; } },
        { "-frames & 127", 32, -1, [](uint32_t f) { return static_cast<uint32_t>(-static_cast<int32_t>(f)) & 127u; } },
        { "frames * 3 (u32 wrap)", 32, 3, [](uint32_t f) { return f * 3u; } },
    };
    for (const auto& pat : kPatterns) {
        bool ok = true;
        const int32_t period = pat.width * 4;
        // Includes the u32 overflow of the frame counter.
        for (uint32_t frame = 0xFFFFFF00u; frame != 0x00000400u; ++frame) {
            const int32_t start = static_cast<int32_t>(pat.x(frame) % 2048);
            const int32_t end = start + pat.step;
            const int32_t nextStart = static_cast<int32_t>(pat.x(frame + 1) % 2048);
            ok = ok && (((end - nextStart) % period + period) % period == 0);
        }
        char what[128];
        std::snprintf(what, sizeof(what), "texture scroll %s: tick end == next tick start (mod repeat)", pat.what);
        Check(ok, what);
    }
}

} // namespace

int main() {
    TestQuatRoundTrip();
    TestShortestArcAtWrap();
    TestThreeAxisEulerFlip();
    TestPaperEffect();
    TestNonRigidFallback();
    TestMotionCuts();
    TestCameraCuts();
    TestTexScrollWrap();
    std::printf("m3 interpolation unit tests: %s (%d failure(s))\n", g_failures == 0 ? "PASS" : "FAIL", g_failures);
    return g_failures == 0 ? 0 : 1;
}
