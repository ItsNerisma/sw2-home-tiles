#pragma once

#include <stdbool.h>

/* Starts the FS patch engine. It acquires the FS process handle through
 * kaiHEN, applies the firmware 23.0.1 patch set through ro:dmnt and makes
 * the new instructions visible to every core. Patches use RetainOnClose so
 * already registered NSO tiles keep working if the plugin is unloaded. */
void fsPatchStart(void);

/* True once every patch is active and the instruction cache was flushed. */
bool fsPatchReady(void);

/* Performs one acquisition/apply attempt. Returns true when ready. Call it
 * from the plugin main loop until it succeeds; retries are paced here. */
bool fsPatchPoll(void);

/* True after a permanent failure (unsupported firmware layout or missing
 * sites); further fsPatchPoll calls keep returning false. */
bool fsPatchFailed(void);

/* Restores the entry branches and cave blocks installed by this session
 * when remove_patches is true and the RO session is still open, then closes
 * the RO/HEN sessions. With remove_patches false, or after a failed restore,
 * retained patches stay active until FS exits. */
void fsPatchStop(bool remove_patches);
