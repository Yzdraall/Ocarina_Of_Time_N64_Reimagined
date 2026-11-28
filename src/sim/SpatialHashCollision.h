#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OOT_SPATIAL_HASH_CELLS 256
#define OOT_SPATIAL_MAX_ENTRIES 64

typedef struct {
    float minX;
    float maxX;
    float minY;
    float maxY;
    float minZ;
    float maxZ;
    int32_t cellMinX;
    int32_t cellMaxX;
    int32_t cellMinZ;
    int32_t cellMaxZ;
    uint8_t valid;
    uint8_t large;
} OotColliderBounds;

typedef struct {
    uint64_t cellMasks[OOT_SPATIAL_HASH_CELLS];
    uint64_t largeMask;
    uint64_t activeMask;
    OotColliderBounds bounds[OOT_SPATIAL_MAX_ENTRIES];
    int32_t count;
} OotSpatialGrid;

void OotCollision_ResetGrid(OotSpatialGrid* grid);
int OotCollision_ComputeColliderBounds(const void* colliderPtr, OotColliderBounds* outBounds);
void OotCollision_InsertCollider(OotSpatialGrid* grid, int32_t index, const void* colliderPtr);
void OotCollision_RefreshCollider(OotSpatialGrid* grid, int32_t index, const void* colliderPtr);

// Returns ascending bitmask of active indices (j > index) in matching spatial cells or largeMask.
uint64_t OotCollision_QueryAfterIndex(const OotSpatialGrid* grid, int32_t index);

// Returns ascending bitmask of active grid indices whose spatial cells overlap queryBounds.
uint64_t OotCollision_QueryBounds(const OotSpatialGrid* grid, const OotColliderBounds* queryBounds);

int OotCollision_BoundsOverlap(const OotColliderBounds* a, const OotColliderBounds* b);
int32_t OotCollision_NextSetBit(uint64_t* mask);

// Runs synthetic + live bit-exact parity validation (vanilla quadratic vs flat spatial hash). Returns 1 on pass.
int OotCollision_VerifyBitExactSyntheticAndLive(void* playStatePtr);

#ifdef __cplusplus
}
#endif
