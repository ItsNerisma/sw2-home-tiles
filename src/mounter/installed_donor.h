#pragma once

#include <stdbool.h>
#include <switch.h>

#include "child_sm.h"
#include "donor.h"

/* Reads the signed /main.npdm of an installed Application through fsp-ldr
 * OpenCodeFileSystem and keeps the first usable donor in RAM. Requires the
 * FS-memory endpoint and DanseConfig from the extended loader handshake.
 * Returns false when no installed application qualifies or the endpoint is
 * unavailable; `out` is cleared in that case. */
bool donorFindInstalled(Handle fs_memory, Handle fs_process,
                        const u8 fs_config[CHILD_SM_FS_CONFIG_BYTES],
                        DonorNpdm* out);
