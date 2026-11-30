// M4.2: collects the lighting of the frame from the game state (once per Play_Draw) for the D3D11 backend.
//  - EnvLightSettings (ambient, light1 = key / sun, light2 = fill, fog) of the current time of day;
//  - point lights of the scene LightContext (torches, Navi, fairies, lamps...);
//  - dedicated sources that have no light node in vanilla: Din's Fire, elemental arrows, bomb explosions.
// Positions are world space; the renderer lights scenery and actors per pixel with them (and Lights_BindPoint
// stops binding point lights to actors, see z_lights.c patch, so nothing is lit twice).

#include "gpu/M4Lighting.h"

#include <algorithm>
#include <cmath>
#include <cstring>

extern "C" {
#include "global.h"
#include "overlays/actors/ovl_En_Bom/z_en_bom.h"
}

namespace {

constexpr int32_t kRoomShapeImage = 1; // ROOM_SHAPE_TYPE_IMAGE: pre-rendered BgJpeg room

int16_t g_lastScene = -1;
int16_t g_lastRoom = -1;
uint32_t g_cutCounter = 0;

void Normalize(float v[3]) {
    const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 1e-4f) {
        v[0] /= l;
        v[1] /= l;
        v[2] /= l;
    } else {
        v[0] = 0.0f;
        v[1] = 1.0f;
        v[2] = 0.0f;
    }
}

void Color3(float out[3], const u8 in[3]) {
    out[0] = in[0] / 255.0f;
    out[1] = in[1] / 255.0f;
    out[2] = in[2] / 255.0f;
}

struct Candidate {
    OotM4PointLight light;
    float score; // lower = kept first
};

void AddPoint(Candidate* list, uint32_t& count, uint32_t capacity, const Vec3f& pos, float radius, float r, float g,
              float b, float intensity, uint8_t source, const Vec3f& focus) {
    if (radius <= 1.0f || intensity <= 0.0f || (r + g + b) <= 0.01f) {
        return;
    }
    Candidate c{};
    c.light.pos[0] = pos.x;
    c.light.pos[1] = pos.y;
    c.light.pos[2] = pos.z;
    c.light.radius = radius;
    c.light.color[0] = r;
    c.light.color[1] = g;
    c.light.color[2] = b;
    c.light.intensity = intensity;
    c.light.source = source;
    const float dx = pos.x - focus.x, dy = pos.y - focus.y, dz = pos.z - focus.z;
    // Distance to the player beyond the light's own reach: lights touching the player area come first.
    c.score = std::sqrt(dx * dx + dy * dy + dz * dz) - radius;
    if (count < capacity) {
        list[count++] = c;
    }
}

} // namespace

extern "C" void OotM4_CollectFrameLights(PlayState* play) {
    if (play == nullptr) {
        OotM4_ClearFrameLighting();
        return;
    }
    OotM4FrameLighting f{};
    f.valid = 1;
    f.sceneId = play->sceneNum;
    f.roomId = play->roomCtx.curRoom.num;
    if (f.sceneId != g_lastScene || f.roomId != g_lastRoom) {
        ++g_cutCounter;
        g_lastScene = f.sceneId;
        g_lastRoom = f.roomId;
    }
    f.cutCounter = g_cutCounter;
    f.outdoor = (play->skyboxId != SKYBOX_NONE && !play->envCtx.skyboxDisabled) ? 1 : 0;
    f.prerendered = (play->roomCtx.curRoom.meshHeader != nullptr &&
                     play->roomCtx.curRoom.meshHeader->base.type == kRoomShapeImage)
                        ? 1
                        : 0;

    const EnvLightSettings& ls = play->envCtx.lightSettings;
    f.sunDir[0] = ls.light1Dir[0];
    f.sunDir[1] = ls.light1Dir[1];
    f.sunDir[2] = ls.light1Dir[2];
    Normalize(f.sunDir);
    Color3(f.sunColor, ls.light1Color);
    f.fillDir[0] = ls.light2Dir[0];
    f.fillDir[1] = ls.light2Dir[1];
    f.fillDir[2] = ls.light2Dir[2];
    Normalize(f.fillDir);
    Color3(f.fillColor, ls.light2Color);
    Color3(f.ambient, ls.ambientColor);
    Color3(f.fogColor, ls.fogColor);
    f.fogNear = (float)(ls.fogNear & 0x3FF);
    f.fogFar = (float)ls.fogFar;

    // Hemisphere: the sky side leans to the fog / sky colour (cool), the ground side to a warm bounce of the
    // ambient. Normalised so the average stays at 1 (the baked vertex colours already hold the mean light).
    {
        float sky[3] = { 0.85f + 0.15f * f.fogColor[0], 0.92f + 0.12f * f.fogColor[1], 1.0f + 0.15f * f.fogColor[2] };
        float ground[3] = { 0.98f, 0.90f, 0.80f };
        if (!f.outdoor) {
            sky[0] = 0.96f;
            sky[1] = 0.98f;
            sky[2] = 1.04f;
            ground[0] = 1.0f;
            ground[1] = 0.95f;
            ground[2] = 0.90f;
        }
        for (int i = 0; i < 3; ++i) {
            const float mean = 0.5f * (sky[i] + ground[i]);
            f.skyColor[i] = sky[i] / mean;
            f.groundColor[i] = ground[i] / mean;
        }
    }

    // Day factor from the clock (0x8000 = noon); interiors stay neutral.
    if (f.outdoor) {
        const float t = (float)gSaveContext.dayTime / 65536.0f; // 0 = midnight, 0.5 = noon
        f.dayFactor = std::clamp(0.5f - 0.5f * std::cos(t * 2.0f * 3.14159265f), 0.0f, 1.0f);
    } else {
        f.dayFactor = 0.5f;
    }

    f.eye[0] = play->view.eye.x;
    f.eye[1] = play->view.eye.y;
    f.eye[2] = play->view.eye.z;
    Vec3f focus = play->view.lookAt;
    if (Player* player = GET_PLAYER(play)) {
        focus = player->actor.world.pos;
    }
    f.focus[0] = focus.x;
    f.focus[1] = focus.y;
    f.focus[2] = focus.z;

    // Point lights: every candidate, then the closest OOT_M4_MAX_POINT_LIGHTS to the player (the renderer keeps
    // the first maxPointLights of the profile).
    constexpr uint32_t kMaxCandidates = 96;
    Candidate cands[kMaxCandidates];
    uint32_t n = 0;
    for (LightNode* node = play->lightCtx.listHead; node != nullptr; node = node->next) {
        if (node->info == nullptr) {
            continue;
        }
        const LightInfo* info = node->info;
        if (info->type != LIGHT_POINT_GLOW && info->type != LIGHT_POINT_NOGLOW) {
            continue;
        }
        const LightPoint& p = info->params.point;
        const Vec3f pos = { (f32)p.x, (f32)p.y, (f32)p.z };
        AddPoint(cands, n, kMaxCandidates, pos, (float)p.radius, p.color[0] / 255.0f, p.color[1] / 255.0f,
                 p.color[2] / 255.0f, 1.0f, OOT_M4_LIGHT_LIGHTCTX, focus);
    }

    // Dedicated sources (no light node in vanilla).
    for (Actor* a = play->actorCtx.actorLists[ACTORCAT_ITEMACTION].head; a != nullptr; a = a->next) {
        switch (a->id) {
            case ACTOR_MAGIC_FIRE: // Din's Fire: the dome scales up to ~ 30x
                AddPoint(cands, n, kMaxCandidates, a->world.pos, 150.0f + 900.0f * std::min(a->scale.x, 1.0f), 1.0f,
                         0.55f, 0.18f, 2.2f, OOT_M4_LIGHT_FIRE_MAGIC, focus);
                break;
            case ACTOR_ARROW_FIRE:
                AddPoint(cands, n, kMaxCandidates, a->world.pos, 260.0f, 1.0f, 0.5f, 0.15f, 1.8f, OOT_M4_LIGHT_ARROW,
                         focus);
                break;
            case ACTOR_ARROW_ICE:
                AddPoint(cands, n, kMaxCandidates, a->world.pos, 220.0f, 0.45f, 0.8f, 1.0f, 1.4f, OOT_M4_LIGHT_ARROW,
                         focus);
                break;
            case ACTOR_ARROW_LIGHT:
                AddPoint(cands, n, kMaxCandidates, a->world.pos, 300.0f, 1.0f, 0.95f, 0.65f, 2.0f, OOT_M4_LIGHT_ARROW,
                         focus);
                break;
            default:
                break;
        }
    }
    for (Actor* a = play->actorCtx.actorLists[ACTORCAT_EXPLOSIVE].head; a != nullptr; a = a->next) {
        if (a->id == ACTOR_EN_BOM) {
            const EnBom* bom = reinterpret_cast<const EnBom*>(a);
            const float r = (float)bom->explosionCollider.elements[0].dim.worldSphere.radius;
            if (r > 0.0f) { // the explosion collider only grows while the bomb is exploding
                AddPoint(cands, n, kMaxCandidates, a->world.pos, 250.0f + 4.0f * r, 1.0f, 0.75f, 0.4f, 3.0f,
                         OOT_M4_LIGHT_EXPLOSION, focus);
            }
        }
    }

    std::sort(cands, cands + n, [](const Candidate& x, const Candidate& y) { return x.score < y.score; });
    f.numPointLights = std::min<uint32_t>(n, OOT_M4_MAX_POINT_LIGHTS);
    f.time = (float)(play->gameplayFrames % 72000) / 20.0f;
    for (uint32_t i = 0; i < f.numPointLights; ++i) {
        f.points[i] = cands[i].light;
    }
    OotM4_SetFrameLighting(&f);
}
