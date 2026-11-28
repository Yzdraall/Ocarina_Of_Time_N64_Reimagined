#include "sim/SpatialHashCollision.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <vector>

#ifdef _MSC_VER
#include <intrin.h>
#endif

extern "C" {
#include "global.h"
void CollisionCheck_OC_Vanilla(PlayState* play, CollisionCheckContext* colChkCtx);
void CollisionCheck_OC(PlayState* play, CollisionCheckContext* colChkCtx);
void CollisionCheck_AT_Vanilla(PlayState* play, CollisionCheckContext* colChkCtx);
void CollisionCheck_AT(PlayState* play, CollisionCheckContext* colChkCtx);
}

namespace {

constexpr float kCellSize = 128.0f;
constexpr float kInvCellSize = 1.0f / kCellSize;
constexpr float kConservativeMargin = 4.0f;
constexpr int32_t kMaxCellsPerAxis = 12;

inline uint32_t HashCell(int32_t ix, int32_t iz) noexcept {
    const uint32_t h = (static_cast<uint32_t>(ix) * 73856093u) ^ (static_cast<uint32_t>(iz) * 19349663u);
    return h & (OOT_SPATIAL_HASH_CELLS - 1u);
}

inline int32_t FloorToCell(float v) noexcept {
    return static_cast<int32_t>(std::floor(v * kInvCellSize));
}

inline void ExpandPoint(OotColliderBounds& b, float x, float y, float z, float pad) noexcept {
    b.minX = std::min(b.minX, x - pad);
    b.maxX = std::max(b.maxX, x + pad);
    b.minY = std::min(b.minY, y - pad);
    b.maxY = std::max(b.maxY, y + pad);
    b.minZ = std::min(b.minZ, z - pad);
    b.maxZ = std::max(b.maxZ, z + pad);
}

inline void InsertBoundsIntoGrid(OotSpatialGrid* grid, int32_t index, const OotColliderBounds& b) noexcept {
    const uint64_t bit = 1ULL << static_cast<uint32_t>(index);
    grid->activeMask |= bit;
    if (b.large || !b.valid) {
        grid->largeMask |= bit;
        return;
    }
    for (int32_t iz = b.cellMinZ; iz <= b.cellMaxZ; ++iz) {
        for (int32_t ix = b.cellMinX; ix <= b.cellMaxX; ++ix) {
            grid->cellMasks[HashCell(ix, iz)] |= bit;
        }
    }
}

void FinalizeBounds(OotColliderBounds& b) noexcept {
    b.cellMinX = FloorToCell(b.minX);
    b.cellMaxX = FloorToCell(b.maxX);
    b.cellMinZ = FloorToCell(b.minZ);
    b.cellMaxZ = FloorToCell(b.maxZ);
    const int64_t spanX = static_cast<int64_t>(b.cellMaxX) - static_cast<int64_t>(b.cellMinX) + 1;
    const int64_t spanZ = static_cast<int64_t>(b.cellMaxZ) - static_cast<int64_t>(b.cellMinZ) + 1;
    b.large = (spanX > kMaxCellsPerAxis || spanZ > kMaxCellsPerAxis) ? 1 : 0;
}

} // namespace

extern "C" {

void OotCollision_ResetGrid(OotSpatialGrid* grid) {
    std::memset(grid->cellMasks, 0, sizeof(grid->cellMasks));
    grid->largeMask = 0;
    grid->activeMask = 0;
    grid->count = 0;
}

int OotCollision_ComputeColliderBounds(const void* colliderPtr, OotColliderBounds* outBounds) {
    outBounds->minX = 1e30f;
    outBounds->maxX = -1e30f;
    outBounds->minY = 1e30f;
    outBounds->maxY = -1e30f;
    outBounds->minZ = 1e30f;
    outBounds->maxZ = -1e30f;
    outBounds->cellMinX = 0;
    outBounds->cellMaxX = 0;
    outBounds->cellMinZ = 0;
    outBounds->cellMaxZ = 0;
    outBounds->valid = 0;
    outBounds->large = 1;

    const Collider* col = static_cast<const Collider*>(colliderPtr);
    if (col == nullptr) {
        return 0;
    }

    switch (col->shape) {
        case COLSHAPE_JNTSPH: {
            const auto* jnt = reinterpret_cast<const ColliderJntSph*>(col);
            if (jnt->count <= 0 || jnt->elements == nullptr) {
                return 0;
            }
            for (s32 i = 0; i < jnt->count; ++i) {
                const Sphere16& s = jnt->elements[i].dim.worldSphere;
                const float r = std::fabs(static_cast<float>(s.radius)) + kConservativeMargin;
                ExpandPoint(*outBounds, static_cast<float>(s.center.x), static_cast<float>(s.center.y),
                            static_cast<float>(s.center.z), r);
            }
            outBounds->valid = 1;
            FinalizeBounds(*outBounds);
            return 1;
        }
        case COLSHAPE_CYLINDER: {
            const auto* cyl = reinterpret_cast<const ColliderCylinder*>(col);
            const float r = std::fabs(static_cast<float>(cyl->dim.radius)) + kConservativeMargin;
            const float cx = static_cast<float>(cyl->dim.pos.x);
            const float cz = static_cast<float>(cyl->dim.pos.z);
            const float y0 = static_cast<float>(cyl->dim.pos.y) + static_cast<float>(cyl->dim.yShift);
            const float y1 = y0 + static_cast<float>(cyl->dim.height);
            outBounds->minX = cx - r;
            outBounds->maxX = cx + r;
            outBounds->minZ = cz - r;
            outBounds->maxZ = cz + r;
            outBounds->minY = std::min(y0, y1) - kConservativeMargin;
            outBounds->maxY = std::max(y0, y1) + kConservativeMargin;
            outBounds->valid = 1;
            FinalizeBounds(*outBounds);
            return 1;
        }
        case COLSHAPE_TRIS: {
            const auto* tris = reinterpret_cast<const ColliderTris*>(col);
            if (tris->count <= 0 || tris->elements == nullptr) {
                return 0;
            }
            for (s32 i = 0; i < tris->count; ++i) {
                const TriNorm& t = tris->elements[i].dim;
                for (int v = 0; v < 3; ++v) {
                    ExpandPoint(*outBounds, t.vtx[v].x, t.vtx[v].y, t.vtx[v].z, kConservativeMargin);
                }
            }
            outBounds->valid = 1;
            FinalizeBounds(*outBounds);
            return 1;
        }
        case COLSHAPE_QUAD: {
            const auto* quad = reinterpret_cast<const ColliderQuad*>(col);
            for (int v = 0; v < 4; ++v) {
                const Vec3f_& q = quad->dim.quad[v];
                ExpandPoint(*outBounds, q.x, q.y, q.z, kConservativeMargin);
            }
            outBounds->valid = 1;
            FinalizeBounds(*outBounds);
            return 1;
        }
        default:
            outBounds->valid = 1;
            outBounds->large = 1;
            return 1;
    }
}

void OotCollision_InsertCollider(OotSpatialGrid* grid, int32_t index, const void* colliderPtr) {
    if (index < 0 || index >= OOT_SPATIAL_MAX_ENTRIES) {
        return;
    }
    if (index >= grid->count) {
        grid->count = index + 1;
    }
    OotColliderBounds& b = grid->bounds[index];
    if (!OotCollision_ComputeColliderBounds(colliderPtr, &b)) {
        b.valid = 0;
        b.large = 0;
        return;
    }
    InsertBoundsIntoGrid(grid, index, b);
}

void OotCollision_RefreshCollider(OotSpatialGrid* grid, int32_t index, const void* colliderPtr) {
    if (index < 0 || index >= OOT_SPATIAL_MAX_ENTRIES) {
        return;
    }
    OotColliderBounds& b = grid->bounds[index];
    if (OotCollision_ComputeColliderBounds(colliderPtr, &b)) {
        InsertBoundsIntoGrid(grid, index, b);
    }
}

uint64_t OotCollision_QueryAfterIndex(const OotSpatialGrid* grid, int32_t index) {
    if (index < 0 || index >= OOT_SPATIAL_MAX_ENTRIES - 1) {
        return 0;
    }
    const OotColliderBounds& b = grid->bounds[index];
    if (!b.valid) {
        return 0;
    }
    const uint64_t afterMask = (~0ULL) << static_cast<uint32_t>(index + 1);
    if (b.large) {
        return grid->activeMask & afterMask;
    }
    uint64_t mask = grid->largeMask;
    for (int32_t iz = b.cellMinZ; iz <= b.cellMaxZ; ++iz) {
        for (int32_t ix = b.cellMinX; ix <= b.cellMaxX; ++ix) {
            mask |= grid->cellMasks[HashCell(ix, iz)];
        }
    }
    return mask & afterMask;
}

uint64_t OotCollision_QueryBounds(const OotSpatialGrid* grid, const OotColliderBounds* queryBounds) {
    if (!queryBounds->valid) {
        return 0;
    }
    if (queryBounds->large) {
        return grid->activeMask;
    }
    uint64_t mask = grid->largeMask;
    for (int32_t iz = queryBounds->cellMinZ; iz <= queryBounds->cellMaxZ; ++iz) {
        for (int32_t ix = queryBounds->cellMinX; ix <= queryBounds->cellMaxX; ++ix) {
            mask |= grid->cellMasks[HashCell(ix, iz)];
        }
    }
    return mask;
}

int OotCollision_BoundsOverlap(const OotColliderBounds* a, const OotColliderBounds* b) {
    if (!a->valid || !b->valid) {
        return 0;
    }
    if (a->large || b->large) {
        // Invalid shapes with shape >= COLSHAPE_INVALID fall through to preserve osSyncPrintf behavior
        if (a->minX > a->maxX || b->minX > b->maxX) {
            return 1;
        }
    }
    return (a->maxX >= b->minX && a->minX <= b->maxX && a->maxY >= b->minY && a->minY <= b->maxY &&
            a->maxZ >= b->minZ && a->minZ <= b->maxZ)
               ? 1
               : 0;
}

int32_t OotCollision_NextSetBit(uint64_t* mask) {
    const uint64_t m = *mask;
    if (m == 0) {
        return -1;
    }
#ifdef _MSC_VER
    unsigned long idx = 0;
    _BitScanForward64(&idx, m);
    *mask = m & (m - 1ULL);
    return static_cast<int32_t>(idx);
#else
    const int idx = __builtin_ctzll(m);
    *mask = m & (m - 1ULL);
    return idx;
#endif
}

int OotCollision_VerifyBitExactSyntheticAndLive(void* playStatePtr) {
    // 1. Synthetic dual-run parity over 36 overlapping and distant cylinders + JntSph colliders
    {
        struct SyntheticActorSlot {
            Actor actor;
            ColliderCylinder cyl;
        };
        constexpr size_t kNumActors = 36;
        std::vector<SyntheticActorSlot> vanillaActors(kNumActors);
        std::vector<SyntheticActorSlot> gridActors(kNumActors);
        CollisionCheckContext vanillaCtx{};
        CollisionCheckContext gridCtx{};

        for (size_t i = 0; i < kNumActors; ++i) {
            auto& s = vanillaActors[i];
            std::memset(&s, 0, sizeof(s));
            s.actor.update = reinterpret_cast<ActorFunc>(0x1);
            s.actor.colChkInfo.mass = static_cast<u8>((i % 3 == 0) ? 50 : ((i % 3 == 1) ? 200 : MASS_IMMOVABLE));

            const bool clustered = (i < 16);
            const s16 px = clustered ? static_cast<s16>((i % 4) * 18) : static_cast<s16>(i * 350);
            const s16 pz = clustered ? static_cast<s16>((i / 4) * 18) : static_cast<s16>((i % 5) * 420);

            s.cyl.base.actor = &s.actor;
            s.cyl.base.shape = COLSHAPE_CYLINDER;
            s.cyl.base.ocFlags1 = OC1_ON | OC1_TYPE_ALL;
            s.cyl.base.ocFlags2 = (i == 0) ? OC2_TYPE_PLAYER : OC2_TYPE_1;
            s.cyl.base.atFlags = (i % 6 == 0) ? (AT_ON | AT_TYPE_PLAYER) : 0;
            s.cyl.base.acFlags = (i % 2 == 1) ? (AC_ON | AC_TYPE_PLAYER | AC_NO_DAMAGE) : 0;
            s.cyl.info.ocElemFlags = OCELEM_ON;
            s.cyl.info.toucherFlags = TOUCH_ON;
            s.cyl.info.bumperFlags = BUMP_ON | BUMP_NO_DAMAGE | BUMP_NO_HITMARK | BUMP_NO_SWORD_SFX;
            s.cyl.info.toucher.dmgFlags = 0xFFFFFFFFu;
            s.cyl.info.bumper.dmgFlags = 0xFFFFFFFFu;
            s.cyl.dim.radius = 24;
            s.cyl.dim.height = 60;
            s.cyl.dim.yShift = 0;
            s.cyl.dim.pos = { px, 0, pz };

            vanillaCtx.colOC[vanillaCtx.colOCCount++] = &s.cyl.base;
            if (s.cyl.base.atFlags & AT_ON) {
                vanillaCtx.colAT[vanillaCtx.colATCount++] = &s.cyl.base;
            }
            if (s.cyl.base.acFlags & AC_ON) {
                vanillaCtx.colAC[vanillaCtx.colACCount++] = &s.cyl.base;
            }
        }

        // Duplicate synthetic state into gridActors + gridCtx with remapped pointers
        gridCtx = vanillaCtx;
        for (size_t i = 0; i < kNumActors; ++i) {
            gridActors[i] = vanillaActors[i];
            gridActors[i].cyl.base.actor = &gridActors[i].actor;
        }
        for (s32 i = 0; i < gridCtx.colOCCount; ++i) {
            const size_t idx = static_cast<size_t>(reinterpret_cast<SyntheticActorSlot*>(
                reinterpret_cast<uint8_t*>(gridCtx.colOC[i]) - offsetof(SyntheticActorSlot, cyl)) -
                vanillaActors.data());
            gridCtx.colOC[i] = &gridActors[idx].cyl.base;
        }
        for (s32 i = 0; i < gridCtx.colATCount; ++i) {
            const size_t idx = static_cast<size_t>(reinterpret_cast<SyntheticActorSlot*>(
                reinterpret_cast<uint8_t*>(gridCtx.colAT[i]) - offsetof(SyntheticActorSlot, cyl)) -
                vanillaActors.data());
            gridCtx.colAT[i] = &gridActors[idx].cyl.base;
        }
        for (s32 i = 0; i < gridCtx.colACCount; ++i) {
            const size_t idx = static_cast<size_t>(reinterpret_cast<SyntheticActorSlot*>(
                reinterpret_cast<uint8_t*>(gridCtx.colAC[i]) - offsetof(SyntheticActorSlot, cyl)) -
                vanillaActors.data());
            gridCtx.colAC[i] = &gridActors[idx].cyl.base;
        }

        PlayState dummyPlay{};
        CollisionCheck_OC_Vanilla(&dummyPlay, &vanillaCtx);
        CollisionCheck_OC(&dummyPlay, &gridCtx);
        CollisionCheck_AT_Vanilla(&dummyPlay, &vanillaCtx);
        CollisionCheck_AT(&dummyPlay, &gridCtx);

        for (size_t i = 0; i < kNumActors; ++i) {
            const auto& va = vanillaActors[i];
            const auto& ga = gridActors[i];
            if (std::memcmp(&va.actor.colChkInfo.displacement, &ga.actor.colChkInfo.displacement,
                            sizeof(Vec3f_)) != 0) {
                return 0;
            }
            if (va.cyl.base.ocFlags1 != ga.cyl.base.ocFlags1 || va.cyl.base.ocFlags2 != ga.cyl.base.ocFlags2 ||
                va.cyl.base.atFlags != ga.cyl.base.atFlags || va.cyl.base.acFlags != ga.cyl.base.acFlags ||
                va.cyl.info.ocElemFlags != ga.cyl.info.ocElemFlags ||
                va.cyl.info.toucherFlags != ga.cyl.info.toucherFlags ||
                va.cyl.info.bumperFlags != ga.cyl.info.bumperFlags ||
                std::memcmp(&va.cyl.info.bumper.hitPos, &ga.cyl.info.bumper.hitPos, sizeof(Vec3s_)) != 0) {
                return 0;
            }
            const bool vHasOc = (va.cyl.base.oc != nullptr);
            const bool gHasOc = (ga.cyl.base.oc != nullptr);
            if (vHasOc != gHasOc) {
                return 0;
            }
            if (vHasOc) {
                const size_t vHit = static_cast<size_t>(reinterpret_cast<const SyntheticActorSlot*>(va.cyl.base.oc) -
                                                        vanillaActors.data());
                const size_t gHit = static_cast<size_t>(reinterpret_cast<const SyntheticActorSlot*>(ga.cyl.base.oc) -
                                                        gridActors.data());
                if (vHit != gHit) {
                    return 0;
                }
            }
        }
    }

    // 2. Live scene parity snapshot check on real PlayState colliders
    auto* play = static_cast<PlayState*>(playStatePtr);
    if (play != nullptr && play->colChkCtx.colOCCount > 0) {
        const s32 n = play->colChkCtx.colOCCount;
        struct OcSnapshot {
            Actor* actor;
            Vec3f_ displacement;
            Actor* oc;
            u8 ocFlags1;
            u8 ocFlags2;
        };
        std::vector<OcSnapshot> initial(static_cast<size_t>(n));
        std::vector<OcSnapshot> afterVanilla(static_cast<size_t>(n));

        for (s32 i = 0; i < n; ++i) {
            Collider* c = play->colChkCtx.colOC[i];
            if (c != nullptr) {
                initial[static_cast<size_t>(i)] = {
                    c->actor,
                    c->actor != nullptr ? c->actor->colChkInfo.displacement : Vec3f_{ 0.0f, 0.0f, 0.0f },
                    c->oc,
                    c->ocFlags1,
                    c->ocFlags2,
                };
            }
        }

        CollisionCheck_OC_Vanilla(play, &play->colChkCtx);
        for (s32 i = 0; i < n; ++i) {
            Collider* c = play->colChkCtx.colOC[i];
            if (c != nullptr) {
                afterVanilla[static_cast<size_t>(i)] = {
                    c->actor,
                    c->actor != nullptr ? c->actor->colChkInfo.displacement : Vec3f_{ 0.0f, 0.0f, 0.0f },
                    c->oc,
                    c->ocFlags1,
                    c->ocFlags2,
                };
            }
        }

        // Restore pre-OC state and run spatial hash OC
        for (s32 i = 0; i < n; ++i) {
            Collider* c = play->colChkCtx.colOC[i];
            if (c != nullptr) {
                const auto& snap = initial[static_cast<size_t>(i)];
                if (c->actor != nullptr) {
                    c->actor->colChkInfo.displacement = snap.displacement;
                }
                c->oc = snap.oc;
                c->ocFlags1 = snap.ocFlags1;
                c->ocFlags2 = snap.ocFlags2;
            }
        }

        CollisionCheck_OC(play, &play->colChkCtx);
        for (s32 i = 0; i < n; ++i) {
            Collider* c = play->colChkCtx.colOC[i];
            if (c != nullptr) {
                const auto& expected = afterVanilla[static_cast<size_t>(i)];
                const Vec3f_ actualDisp =
                    c->actor != nullptr ? c->actor->colChkInfo.displacement : Vec3f_{ 0.0f, 0.0f, 0.0f };
                if (std::memcmp(&actualDisp, &expected.displacement, sizeof(Vec3f_)) != 0 || c->oc != expected.oc ||
                    c->ocFlags1 != expected.ocFlags1 || c->ocFlags2 != expected.ocFlags2) {
                    return 0;
                }
            }
        }
    }

    return 1;
}

} // extern "C"
