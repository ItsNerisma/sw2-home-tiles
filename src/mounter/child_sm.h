/*
 * Child-side SM proxy attachment from CivSwitchNativeLoader
 * src/loader/shared/child_sm.h (MIT): declares the handshake result and entry
 * point.
 */
#pragma once

#include <switch.h>
#include <switch/sf/cmif.h>
#include <switch/sf/hipc.h>

#include <stdio.h>
#include <string.h>

#include "child_sm_protocol.h"

#define CHILD_SM_MESSAGE_BYTES 0x100u
#define CHILD_SM_ATTACH_ATTEMPTS 250u
#define CHILD_SM_ATTACH_WAIT_NS 20000000ull
#define CHILD_SM_CONNECT_TIMEOUT_NS 15000000000ull
#define CHILD_SM_REQUEST_TIMEOUT_NS 10000000000ull
#define CHILD_SM_CLOSE_TIMEOUT_NS 1000000000ull
#define CHILD_SM_ALREADY_REGISTERED 0x815u

typedef struct {
    Result rc;
    u32 stage; /* 1 register, 2 accept, 3 exchange, 4 unregister, 5 reinit */
    Handle proxy;
    Handle fsMemory;
    Handle fsProcess;
    bool hasFs;
    bool hasFsProcess;
    u8 fsConfig[CHILD_SM_FS_CONFIG_BYTES];
} ChildSmAttachResult;

ChildSmAttachResult childSmAttachProxy(void);
