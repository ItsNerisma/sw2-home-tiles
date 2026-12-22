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
    Thread thread;
    FsEndpoint endpoint;
} HookState;

bool hookInitialize(HookState* state, Handle fs_memory,
                    const u8 config[DANSE_CONFIG_BYTES]);
/* Waits up to timeout_ns for an application launch. When one arrives it
 * patches our forwarder's FS policy entry and always resumes the process. */
void hookPoll(HookState* state, u64 timeout_ns);
/* Arms the hook, then serves launches from a dedicated thread, so mounting
 * titles never delays an application. state must outlive the process's use of
 * the hook, and only that thread may call hookPoll afterwards. On failure the
 * caller must keep calling hookPoll itself. */
bool hookStartThread(HookState* state);
void hookShutdown(HookState* state);
