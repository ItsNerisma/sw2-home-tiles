#pragma once

#include <stdbool.h>
#include <switch.h>

#define FS_PATCH_PROGRAM_ID 0x0400000000000000ull

/* Applies the firmware 23.0.1 FS patch set to the FS process: Home Tiles
 * only header XTS/check bypass, the global mode-1/mode-0 NCA reader
 * fallback, the IWasHere CodeVerificationData hook, external-key gate and
 * mount-registry patches. Every site and expected word is verified before
 * any write; a partial failure on a fresh apply restores what this call
 * changed. Returns true only when every site is active. */
bool fsPatchApply(Handle fs_process);

/* Diagnostic helpers for the probe child. */
bool fsPatchReadText(Handle fs_process, uint64_t* base, uint64_t* size);
bool fsPatchWriteWord(Handle fs_process, uint64_t address, uint32_t expected,
                      uint32_t replacement);
void fsPatchSyncIcache(void);
