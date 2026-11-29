#pragma once

#include <stdint.h>

// Sub-frame interpolation math shared by the frame interpolation recorder (soh) and the unit tests.
// Matrices use the game's MtxF layout: float m[4][4], row-vector convention, translation in m[3][0..2].

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OotQuat {
    float w, x, y, z;
} OotQuat;

typedef enum OotRigidLerpResult {
    OOT_RIGID_SLERP = 0,     // translation/scale lerped, rotation slerped on the shortest arc
    OOT_RIGID_SNAPPED = 1,   // rotation changed by more than the snap angle in one tick: new rotation kept
    OOT_RIGID_LINEAR = 2,    // not a rigid transform (projection, shear, degenerate): element-wise lerp
} OotRigidLerpResult;

// Rotation steps larger than this within a single 20 Hz tick are instantaneous turns (e.g. a 180 degree snap);
// interpolating them would show a spin that never happened in the simulation. Same threshold (0x4000) the
// original Euler interpolation used.
#define OOT_INTERP_SNAP_ANGLE_RAD 1.57079632679f

OotQuat OotQuat_FromRotation3(const float r[3][3]);
void OotQuat_ToRotation3(OotQuat q, float r[3][3]);
// Shortest-arc spherical interpolation (q1 negated when dot(q0, q1) < 0), nlerp when nearly parallel.
OotQuat OotQuat_Slerp(OotQuat q0, OotQuat q1, float t);
// Angle in radians of the rotation taking q0 to q1 (shortest arc), in [0, pi].
float OotQuat_AngleBetween(OotQuat q0, OotQuat q1);

// Interpolates two affine transforms res = lerp(a, b, t) by decomposing each into translation, per-axis scale
// and rotation. Falls back to the element-wise lerp when either input is not rigid-with-scale.
OotRigidLerpResult OotMtx_InterpolateRigid(float res[4][4], const float a[4][4], const float b[4][4], float t);
void OotMtx_LerpLinear(float res[4][4], const float a[4][4], const float b[4][4], float t);
int OotMtx_IsFinite(const float m[4][4]);

// Quality metrics of an interpolated affine matrix res = interp(a, b, t), independent of the method used:
// relative error of each axis length against the lerp of the endpoint lengths (0 for a rigid blend; an
// element-wise lerp of two rotated frames shrinks them: the "paper" effect). 0 for non-affine matrices.
float OotMtx_ScaleDeviation(const float res[4][4], const float a[4][4], const float b[4][4], float t);
// Distance between the translations of a and b (world units for model matrices).
float OotMtx_TranslationStep(const float a[4][4], const float b[4][4]);

// Discontinuity ("cut") detection on a per-tick trajectory. A step is a cut only when it is both large in
// absolute terms and inconsistent with the previous step, so sustained fast motion (hookshot pulls, Epona at
// full gallop) never triggers it while a teleport or a camera shot change does.
typedef struct OotMotionTrack {
    float last[3];
    float lastStep;
    uint8_t valid;
} OotMotionTrack;

#define OOT_CUT_MIN_JUMP 150.0f      // world units per 20 Hz tick (3000 u/s): above any physics-driven speed
#define OOT_CUT_STEP_RATIO 4.0f      // a cut must exceed this multiple of the previous tick's step...
#define OOT_CUT_STEP_MARGIN 50.0f    // ...plus this margin

// Feeds the position of the new tick; returns 1 when the step from the previous tick is a discontinuity.
int OotMotionTrack_Update(OotMotionTrack* track, const float pos[3]);
void OotMotionTrack_Reset(OotMotionTrack* track);

// Camera shot detector: eye/at continuity plus a look-direction discontinuity test.
typedef struct OotCameraTrack {
    OotMotionTrack eye;
    OotMotionTrack at;
    float lastDir[3];
    float lastTurnRad;
    uint32_t lastStructuralKey;
    uint8_t valid;
} OotCameraTrack;

#define OOT_CUT_MIN_TURN_RAD 1.22173048f  // 70 degrees of look direction in one tick...
#define OOT_CUT_TURN_RATIO 3.0f           // ...and more than 3x the previous tick's turn
#define OOT_CUT_TURN_MARGIN_RAD 0.34906585f // plus 20 degrees

// structuralKey changes (scene, room, active camera, cutscene shot) always cut.
int OotCameraTrack_Update(OotCameraTrack* track, const float eye[3], const float at[3], uint32_t structuralKey);

#ifdef __cplusplus
}
#endif
