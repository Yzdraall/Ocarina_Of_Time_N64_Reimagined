#include "anim/InterpolationMath.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr float kAffineEps = 1e-5f;
constexpr float kOrthoEps = 2e-3f;
constexpr float kMinScale = 1e-8f;

struct RigidParts {
    float t[3];
    float s[3];
    float r[3][3];
    bool rowScaled; // M3x3 = diag(s) * R (rows scaled) when true, R * diag(s) (columns scaled) otherwise
};

float Dot3(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

float Det3(const float r[3][3]) {
    return r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) - r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
           r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
}

bool IsOrthonormal(const float r[3][3]) {
    for (int i = 0; i < 3; ++i) {
        if (std::fabs(Dot3(r[i], r[i]) - 1.0f) > kOrthoEps) {
            return false;
        }
        for (int j = i + 1; j < 3; ++j) {
            if (std::fabs(Dot3(r[i], r[j])) > kOrthoEps) {
                return false;
            }
        }
    }
    return true;
}

bool IsAffine(const float m[4][4]) {
    return std::fabs(m[0][3]) <= kAffineEps && std::fabs(m[1][3]) <= kAffineEps && std::fabs(m[2][3]) <= kAffineEps &&
           std::fabs(m[3][3] - 1.0f) <= kAffineEps;
}

bool Decompose(const float m[4][4], bool rowScaled, RigidParts& out) {
    if (!IsAffine(m)) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        float sq = 0.0f;
        for (int k = 0; k < 3; ++k) {
            const float v = rowScaled ? m[i][k] : m[k][i];
            sq += v * v;
        }
        const float len = std::sqrt(sq);
        if (!(len > kMinScale)) {
            return false;
        }
        out.s[i] = len;
    }
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            out.r[i][j] = rowScaled ? m[i][j] / out.s[i] : m[i][j] / out.s[j];
        }
    }
    // The orthogonality test is transpose-invariant, so it is run on rows of R in both modes.
    if (!IsOrthonormal(out.r)) {
        return false;
    }
    if (Det3(out.r) < 0.0f) {
        // Mirror: fold the reflection into the first scale axis so R stays a proper rotation.
        out.s[0] = -out.s[0];
        for (int k = 0; k < 3; ++k) {
            if (rowScaled) {
                out.r[0][k] = -out.r[0][k];
            } else {
                out.r[k][0] = -out.r[k][0];
            }
        }
    }
    out.t[0] = m[3][0];
    out.t[1] = m[3][1];
    out.t[2] = m[3][2];
    out.rowScaled = rowScaled;
    return true;
}

bool DecomposePair(const float a[4][4], const float b[4][4], RigidParts& pa, RigidParts& pb) {
    for (const bool rowScaled : { true, false }) {
        if (Decompose(a, rowScaled, pa) && Decompose(b, rowScaled, pb) && ((pa.s[0] < 0.0f) == (pb.s[0] < 0.0f))) {
            return true;
        }
    }
    return false;
}

} // namespace

extern "C" {

OotQuat OotQuat_FromRotation3(const float r[3][3]) {
    OotQuat q{};
    const float trace = r[0][0] + r[1][1] + r[2][2];
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (r[2][1] - r[1][2]) / s;
        q.y = (r[0][2] - r[2][0]) / s;
        q.z = (r[1][0] - r[0][1]) / s;
    } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
        const float s = std::sqrt(1.0f + r[0][0] - r[1][1] - r[2][2]) * 2.0f;
        q.w = (r[2][1] - r[1][2]) / s;
        q.x = 0.25f * s;
        q.y = (r[0][1] + r[1][0]) / s;
        q.z = (r[0][2] + r[2][0]) / s;
    } else if (r[1][1] > r[2][2]) {
        const float s = std::sqrt(1.0f + r[1][1] - r[0][0] - r[2][2]) * 2.0f;
        q.w = (r[0][2] - r[2][0]) / s;
        q.x = (r[0][1] + r[1][0]) / s;
        q.y = 0.25f * s;
        q.z = (r[1][2] + r[2][1]) / s;
    } else {
        const float s = std::sqrt(1.0f + r[2][2] - r[0][0] - r[1][1]) * 2.0f;
        q.w = (r[1][0] - r[0][1]) / s;
        q.x = (r[0][2] + r[2][0]) / s;
        q.y = (r[1][2] + r[2][1]) / s;
        q.z = 0.25f * s;
    }
    const float n = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
    q.w /= n;
    q.x /= n;
    q.y /= n;
    q.z /= n;
    return q;
}

void OotQuat_ToRotation3(OotQuat q, float r[3][3]) {
    const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    r[0][0] = 1.0f - 2.0f * (yy + zz);
    r[0][1] = 2.0f * (xy - wz);
    r[0][2] = 2.0f * (xz + wy);
    r[1][0] = 2.0f * (xy + wz);
    r[1][1] = 1.0f - 2.0f * (xx + zz);
    r[1][2] = 2.0f * (yz - wx);
    r[2][0] = 2.0f * (xz - wy);
    r[2][1] = 2.0f * (yz + wx);
    r[2][2] = 1.0f - 2.0f * (xx + yy);
}

OotQuat OotQuat_Slerp(OotQuat q0, OotQuat q1, float t) {
    float d = q0.w * q1.w + q0.x * q1.x + q0.y * q1.y + q0.z * q1.z;
    if (d < 0.0f) {
        q1 = { -q1.w, -q1.x, -q1.y, -q1.z };
        d = -d;
    }
    float k0, k1;
    if (d > 0.9995f) {
        k0 = 1.0f - t;
        k1 = t;
    } else {
        const float theta = std::acos(std::min(d, 1.0f));
        const float sinTheta = std::sin(theta);
        k0 = std::sin((1.0f - t) * theta) / sinTheta;
        k1 = std::sin(t * theta) / sinTheta;
    }
    OotQuat r{ k0 * q0.w + k1 * q1.w, k0 * q0.x + k1 * q1.x, k0 * q0.y + k1 * q1.y, k0 * q0.z + k1 * q1.z };
    const float n = std::sqrt(r.w * r.w + r.x * r.x + r.y * r.y + r.z * r.z);
    r.w /= n;
    r.x /= n;
    r.y /= n;
    r.z /= n;
    return r;
}

float OotQuat_AngleBetween(OotQuat q0, OotQuat q1) {
    const float d = std::fabs(q0.w * q1.w + q0.x * q1.x + q0.y * q1.y + q0.z * q1.z);
    return 2.0f * std::acos(std::min(d, 1.0f));
}

void OotMtx_LerpLinear(float res[4][4], const float a[4][4], const float b[4][4], float t) {
    const float w = 1.0f - t;
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            res[i][j] = w * a[i][j] + t * b[i][j];
        }
    }
}

OotRigidLerpResult OotMtx_InterpolateRigid(float res[4][4], const float a[4][4], const float b[4][4], float t) {
    RigidParts pa{}, pb{};
    if (!DecomposePair(a, b, pa, pb)) {
        OotMtx_LerpLinear(res, a, b, t);
        return OOT_RIGID_LINEAR;
    }
    const OotQuat qa = OotQuat_FromRotation3(pa.r);
    const OotQuat qb = OotQuat_FromRotation3(pb.r);
    const bool snapped = OotQuat_AngleBetween(qa, qb) > OOT_INTERP_SNAP_ANGLE_RAD;
    float r[3][3];
    OotQuat_ToRotation3(snapped ? qb : OotQuat_Slerp(qa, qb, t), r);

    const float w = 1.0f - t;
    float s[3];
    for (int i = 0; i < 3; ++i) {
        s[i] = w * pa.s[i] + t * pb.s[i];
    }
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            res[i][j] = pa.rowScaled ? s[i] * r[i][j] : r[i][j] * s[j];
        }
        res[i][3] = 0.0f;
        res[3][i] = w * pa.t[i] + t * pb.t[i];
    }
    res[3][3] = 1.0f;
    return snapped ? OOT_RIGID_SNAPPED : OOT_RIGID_SLERP;
}

int OotMtx_IsFinite(const float m[4][4]) {
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            if (!std::isfinite(m[i][j])) {
                return 0;
            }
        }
    }
    return 1;
}

float OotMtx_ScaleDeviation(const float res[4][4], const float a[4][4], const float b[4][4], float t) {
    if (!IsAffine(a) || !IsAffine(b)) {
        return 0.0f;
    }
    float worst = 0.0f;
    for (int i = 0; i < 3; ++i) {
        const float expected = (1.0f - t) * std::sqrt(Dot3(a[i], a[i])) + t * std::sqrt(Dot3(b[i], b[i]));
        if (expected > kMinScale) {
            worst = std::max(worst, std::fabs(std::sqrt(Dot3(res[i], res[i])) - expected) / expected);
        }
    }
    return worst;
}

float OotMtx_TranslationStep(const float a[4][4], const float b[4][4]) {
    const float d[3] = { b[3][0] - a[3][0], b[3][1] - a[3][1], b[3][2] - a[3][2] };
    return std::sqrt(Dot3(d, d));
}

void OotMotionTrack_Reset(OotMotionTrack* track) {
    *track = OotMotionTrack{};
}

int OotMotionTrack_Update(OotMotionTrack* track, const float pos[3]) {
    if (!track->valid) {
        track->last[0] = pos[0];
        track->last[1] = pos[1];
        track->last[2] = pos[2];
        track->lastStep = 0.0f;
        track->valid = 1;
        return 0;
    }
    const float d[3] = { pos[0] - track->last[0], pos[1] - track->last[1], pos[2] - track->last[2] };
    const float step = std::sqrt(Dot3(d, d));
    const bool cut = step > OOT_CUT_MIN_JUMP && step > OOT_CUT_STEP_RATIO * track->lastStep + OOT_CUT_STEP_MARGIN;
    // A jump is not a velocity: after a cut the remembered step is capped at the cut threshold, so a fast mover
    // keeps being interpolated after its first step (no cut on every tick) while a second jump still cuts.
    track->lastStep = cut ? std::min(step, OOT_CUT_MIN_JUMP) : step;
    track->last[0] = pos[0];
    track->last[1] = pos[1];
    track->last[2] = pos[2];
    return cut ? 1 : 0;
}

int OotCameraTrack_Update(OotCameraTrack* track, const float eye[3], const float at[3], uint32_t structuralKey) {
    float dir[3] = { at[0] - eye[0], at[1] - eye[1], at[2] - eye[2] };
    const float len = std::sqrt(Dot3(dir, dir));
    const bool hasDir = len > 1e-4f;
    if (hasDir) {
        dir[0] /= len;
        dir[1] /= len;
        dir[2] /= len;
    }

    if (!track->valid || track->lastStructuralKey != structuralKey) {
        const int cut = track->valid ? 1 : 0;
        OotMotionTrack_Reset(&track->eye);
        OotMotionTrack_Reset(&track->at);
        OotMotionTrack_Update(&track->eye, eye);
        OotMotionTrack_Update(&track->at, at);
        if (hasDir) {
            track->lastDir[0] = dir[0];
            track->lastDir[1] = dir[1];
            track->lastDir[2] = dir[2];
        }
        track->lastTurnRad = 0.0f;
        track->lastStructuralKey = structuralKey;
        track->valid = 1;
        return cut;
    }

    const int eyeCut = OotMotionTrack_Update(&track->eye, eye);
    const int atCut = OotMotionTrack_Update(&track->at, at);
    int turnCut = 0;
    if (hasDir) {
        const float turn = std::acos(std::clamp(Dot3(dir, track->lastDir), -1.0f, 1.0f));
        turnCut = (turn > OOT_CUT_MIN_TURN_RAD && turn > OOT_CUT_TURN_RATIO * track->lastTurnRad + OOT_CUT_TURN_MARGIN_RAD)
                      ? 1
                      : 0;
        track->lastTurnRad = turnCut ? std::min(turn, OOT_CUT_MIN_TURN_RAD) : turn;
        track->lastDir[0] = dir[0];
        track->lastDir[1] = dir[1];
        track->lastDir[2] = dir[2];
    }
    return (eyeCut || atCut || turnCut) ? 1 : 0;
}

} // extern "C"
