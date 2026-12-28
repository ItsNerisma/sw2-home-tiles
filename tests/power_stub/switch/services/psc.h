#pragma once

#include <switch.h>

/* Values from libounce's switch/services/psc.h. */
typedef enum {
    PscPmState_Awake = 0,
    PscPmState_ReadyAwaken = 1,
    PscPmState_ReadySleep = 2,
    PscPmState_ReadySleepCritical = 3,
    PscPmState_ReadyAwakenCritical = 4,
    PscPmState_ReadyShutdown = 5,
} PscPmState;

typedef enum {
    PscPmModuleId_Fs = 27,
    PscPmModuleId_Ns = 61,
} PscPmModuleId;

typedef struct {
    Event event;
} PscPmModule;

Result pscmInitialize(void);
void pscmExit(void);
Result pscmGetPmModule(PscPmModule* out, PscPmModuleId module_id,
                       const u32* dependencies, size_t dependency_count,
                       bool autoclear);
Result pscPmModuleGetRequest(PscPmModule* module, PscPmState* out_state,
                             u32* out_flags);
Result pscPmModuleAcknowledge(PscPmModule* module, PscPmState state);
Result pscPmModuleFinalize(PscPmModule* module);
void pscPmModuleClose(PscPmModule* module);
