#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Defaults of the Reimagined mod for Ship of Harkinian settings, applied once after the user's configuration is
// loaded. A setting the user has already chosen (present in the configuration) is never overwritten.
void OotMod_ApplyDefaultSettings(void);

#ifdef __cplusplus
}
#endif
