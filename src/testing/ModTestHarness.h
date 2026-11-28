#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void OotModTest_InitFromArgs(int argc, char* argv[]);
int OotModTest_IsActive(void);
int OotModTest_IsHeadlessBench(void);
void OotModTest_OnEngineInitialized(void);
int OotModTest_ShouldBypassTitleSetup(void);
void OotModTest_SetupDirectBootState(void* playGameStatePtr);
// End of Play_Init: reseeds the RNG and anchors the scene's gameplay-frame origin so captures are reproducible.
void OotModTest_OnPlayInit(void* playStatePtr);
void OotModTest_OnPlayUpdate(void* playStatePtr);
void OotModTest_OnFrameComplete(void* playStatePtr, double totalFrameMs, double cpuSimMs, double gpuSubmitMs);
int OotModTest_ShouldRequestExit(void);
int OotModTest_GetExitCode(void);

#ifdef __cplusplus
}
#endif
