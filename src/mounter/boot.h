#pragma once

#include <stdbool.h>
#include <switch.h>

#include "child_sm.h"

typedef struct {
    ChildSmAttachResult attach;
    bool fs_ready;
    bool sd_mounted;
} BootContext;

/* Registers ro:1 for the loader handshake, installs the SM proxy and
 * mounts sdmc: for the NRO directory and logs. Requires the loader to have
 * patched this PID's FS policy bit 63 before StartProcess. */
bool bootStart(BootContext* out);
void bootStop(BootContext* context);
