/*
 * Child SM handshake protocol between the loader and a child it spawned.
 *
 * Command 0 is kept for an old loader (one copied proxy handle). Command 1 is
 * the extended form: two or three copied handles (proxy client, FS-memory
 * endpoint, optional FS process handle) followed by the 0xb0-byte DanseConfig
 * blob (magic SMF1). The third copy is the FS process handle the loader
 * exported once through the notifier at the adopt (current-process
 * pseudo-handle 0xffff8001 resolved in the FS handle table).
 *
 * The child registers CHILD_SM_SERVICE_NAME ("ro:1") temporarily under the
 * signed RO donor NPDM, which declares ro:1 in Hosts but not in Uses; the
 * loader still runs under migration and looks the name up through the FS sm:
 * master.
 *
 * Mirrors CivSwitchNativeLoader src/loader/shared/child_sm_protocol.h.
 */
#pragma once

#define CHILD_SM_SERVICE_NAME "ro:1"
#define CHILD_SM_SERVICE_SPACE 1u
#define CHILD_SM_COMMAND_ATTACH 0u
#define CHILD_SM_MAGIC 0x31484d53u /* "SMH1" */
#define CHILD_SM_COMMAND_ATTACH_FS 1u
#define CHILD_SM_FS_MAGIC 0x31464d53u /* "SMF1" */
#define CHILD_SM_FS_CONFIG_BYTES 0xb0u
