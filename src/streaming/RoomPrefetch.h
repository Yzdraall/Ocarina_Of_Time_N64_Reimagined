#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void OotStream_PrefetchAdjacentRooms(void* playStatePtr, int32_t currentRoomNum);
uint64_t OotStream_GetPrefetchedRoomCount(void);
uint64_t OotStream_GetPrefetchedAssetCount(void);

#ifdef __cplusplus
}
#endif
