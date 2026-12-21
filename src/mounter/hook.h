#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <switch.h>

#include "fs_endpoint.h"

typedef struct {
    bool pm_ready;
    bool endpoint_ready;
    bool hook_active;
    bool register_error_logged;
    Event event;
    FsEndpoint endpoint;
} HookState;

bool hookInitialize(HookState* state, Handle fs_memory,
                    const u8 config[DANSE_CONFIG_BYTES]);
/* Waits up to timeout_ns for an application launch. When one arrives it
 * patches our forwarder's FS policy entry and always resumes the process. */
void hookPoll(HookState* state, u64 timeout_ns);
void hookShutdown(HookState* state);
