#include "streaming/RoomPrefetch.h"

#include <atomic>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include <ship/Context.h>
#include <ship/resource/ResourceManager.h>
#include <ship/resource/archive/ArchiveManager.h>

extern "C" {
#include "global.h"
uint32_t ResourceMgr_IsSceneMasterQuest(s16 sceneNum);
}

namespace {

std::atomic<uint64_t> g_prefetchedRooms{ 0 };
std::atomic<uint64_t> g_prefetchedAssets{ 0 };
std::mutex g_prefetchMutex;
std::unordered_set<std::string> g_prefetchedPaths;

void QueuePathAsync(const std::shared_ptr<Ship::ResourceManager>& resMgr, const std::string& path, bool isRoomMeta) {
    if (path.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_prefetchMutex);
        if (g_prefetchedPaths.size() > 512) {
            g_prefetchedPaths.clear();
        }
        if (!g_prefetchedPaths.emplace(path).second) {
            return;
        }
    }
    resMgr->LoadResourceAsync(path, false, BS::pr::low);
    if (isRoomMeta) {
        g_prefetchedRooms.fetch_add(1, std::memory_order_relaxed);
    } else {
        g_prefetchedAssets.fetch_add(1, std::memory_order_relaxed);
    }
}

} // namespace

extern "C" {

void OotStream_PrefetchAdjacentRooms(void* playStatePtr, int32_t currentRoomNum) {
    auto* play = static_cast<PlayState*>(playStatePtr);
    if (play == nullptr || play->roomList == nullptr || play->numRooms <= 1) {
        return;
    }

    auto ctx = Ship::Context::GetRawInstance();
    if (!ctx) {
        return;
    }
    auto resMgr = ctx->GetResourceManager();
    if (!resMgr) {
        return;
    }

    std::vector<s32> adjacentRooms;
    adjacentRooms.reserve(8);

    if (play->transiActorCtx.list != nullptr && play->transiActorCtx.numActors > 0) {
        for (s32 i = 0; i < play->transiActorCtx.numActors; ++i) {
            const TransitionActorEntry& entry = play->transiActorCtx.list[i];
            const s8 r0 = entry.sides[0].room;
            const s8 r1 = entry.sides[1].room;
            if (r0 == currentRoomNum && r1 >= 0 && r1 < play->numRooms && r1 != currentRoomNum) {
                adjacentRooms.push_back(r1);
            } else if (r1 == currentRoomNum && r0 >= 0 && r0 < play->numRooms && r0 != currentRoomNum) {
                adjacentRooms.push_back(r0);
            }
        }
    }

    if (adjacentRooms.empty()) {
        for (s32 delta = -1; delta <= 1; delta += 2) {
            const s32 candidate = currentRoomNum + delta;
            if (candidate >= 0 && candidate < play->numRooms && candidate != currentRoomNum) {
                adjacentRooms.push_back(candidate);
            }
        }
    }

    const bool isMq = ResourceMgr_IsSceneMasterQuest(play->sceneNum) != 0;
    auto archiveMgr = resMgr->GetArchiveManager();

    for (s32 adjRoom : adjacentRooms) {
        const char* rawName = play->roomList[adjRoom].fileName;
        if (rawName == nullptr || rawName[0] == '\0') {
            continue;
        }
        std::string roomPath(rawName);
        if (isMq) {
            const size_t pos = roomPath.find("nonmq");
            if (pos != std::string::npos) {
                roomPath.replace(pos, 5, "mq");
            }
        }

        QueuePathAsync(resMgr, roomPath, true);

        if (archiveMgr) {
            auto roomAssets = archiveMgr->ListFiles({ roomPath + "*" }, {});
            if (roomAssets) {
                size_t queued = 0;
                constexpr size_t kMaxAssetsPerAdjacentRoom = 48;
                for (const std::string& assetPath : *roomAssets) {
                    if (assetPath == roomPath) {
                        continue;
                    }
                    QueuePathAsync(resMgr, assetPath, false);
                    if (++queued >= kMaxAssetsPerAdjacentRoom) {
                        break;
                    }
                }
            }
        }
    }
}

uint64_t OotStream_GetPrefetchedRoomCount(void) {
    return g_prefetchedRooms.load(std::memory_order_relaxed);
}

uint64_t OotStream_GetPrefetchedAssetCount(void) {
    return g_prefetchedAssets.load(std::memory_order_relaxed);
}

} // extern "C"
