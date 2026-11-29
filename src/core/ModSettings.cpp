#include "core/ModSettings.h"

#include "core/HardwareProfiles.h"

#include <libultraship/bridge/consolevariablebridge.h>
#include "soh/cvar_prefixes.h"

extern "C" void OotMod_ApplyDefaultSettings(void) {
    // Hor+: actors inside the extra width of a widescreen view update and draw like on-screen N64 actors.
    CVarRegisterInteger(CVAR_ENHANCEMENT("WidescreenActorCulling"), 1);
    // Scenery (backgrounds, props, doors, chests) is drawn up to twice the N64 distance; it is never updated
    // there, so AI, proximity triggers and scripts keep the original range.
    CVarRegisterInteger(CVAR_ENHANCEMENT("DisableDrawDistance"), 2);
    // Skeletons always use their high-detail model instead of the N64 distance LOD.
    CVarRegisterInteger(CVAR_ENHANCEMENT("DisableLOD"), oot::core::GetActiveProfileConfig().forceHighLodModels ? 1 : 0);
}
