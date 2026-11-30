#pragma once

#ifdef __cplusplus
#include <cstdint>
#else
#include <stdint.h>
#endif

// M4.2 lighting state handed from the game (Play_Draw, once per simulated tick) to the D3D11 backend (every
// rendered frame). Plain C layout: the game side is written against the decomp headers, the backend against
// libultraship, and this header is the only thing they share. All positions and directions are in OoT world space
// (the space the RSP modelview matrix maps to: the game multiplies the view into the projection).

#ifdef __cplusplus
extern "C" {
#endif

#define OOT_M4_MAX_POINT_LIGHTS 32

typedef enum OotM4LightSource {
    OOT_M4_LIGHT_LIGHTCTX = 0, // a point light registered in the scene's LightContext (torches, Navi, fairies...)
    OOT_M4_LIGHT_FIRE_MAGIC,   // Din's Fire
    OOT_M4_LIGHT_ARROW,        // fire / ice / light arrow in flight
    OOT_M4_LIGHT_EXPLOSION,    // bomb / bombchu explosion
    OOT_M4_LIGHT_LAVA,         // lava surface key light (fire scenes)
} OotM4LightSource;

typedef struct OotM4PointLight {
    float pos[3];
    float radius;   // world units: contribution reaches 0 at this distance
    float color[3]; // linear 0..1 (gain applied by the renderer)
    float intensity;
    uint8_t source; // OotM4LightSource
    uint8_t pad[3];
} OotM4PointLight;

typedef struct OotM4FrameLighting {
    uint8_t valid;       // a Play_Draw filled this (0 on title / file select: no M4 lighting)
    uint8_t outdoor;     // scene has a sky (hemisphere + sun); otherwise interior key light
    uint8_t prerendered; // BgJpeg room: no lighting / shadows on the backdrop
    uint8_t pad0;
    int16_t sceneId;
    int16_t roomId;
    uint32_t cutCounter;  // bumped on scene / room change (shadow casters of the previous frame are dropped)
    float sunDir[3];      // normalised, pointing from the surface towards the light (EnvLightSettings.light1Dir)
    float sunColor[3];    // 0..1
    float fillDir[3];     // light2Dir
    float fillColor[3];
    float ambient[3];     // EnvLightSettings.ambientColor 0..1
    float skyColor[3];    // hemisphere tint, up
    float groundColor[3]; // hemisphere tint, down
    float fogColor[3];
    float fogNear;        // EnvLightSettings.fogNear (0..1000 N64 units)
    float fogFar;         // zFar
    float eye[3];         // camera eye
    float focus[3];       // shadow map centre (player / camera focus)
    float dayFactor;      // 0 night .. 1 noon
    uint32_t numPointLights;
    float time; // seconds of gameplay (gameplayFrames / 20, deterministic in the harness): water animation
    OotM4PointLight points[OOT_M4_MAX_POINT_LIGHTS];
} OotM4FrameLighting;

// Game side.
void OotM4_SetFrameLighting(const OotM4FrameLighting* lighting);
void OotM4_ClearFrameLighting(void);
// Game side: Lights_BindAll must not also bind the point lights to actors when the renderer lights them per pixel
// (that would light them twice).
int OotM4_DynamicLightsActive(void);

#ifdef __cplusplus
}

namespace oot::gpu {
// Backend side: snapshot of the latest state (returns false when no game frame provided one).
bool GetFrameLighting(OotM4FrameLighting& out) noexcept;
// Backend side: whether point lights are evaluated per pixel this frame (drives OotM4_DynamicLightsActive).
void SetBackendPointLightsActive(bool active) noexcept;
} // namespace oot::gpu
#endif
