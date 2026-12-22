#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "donor.h"

bool syncInitialize(const DonorNpdm* donor);
/* Adopts titles installed by a previous mounter run whose NCM meta matches
 * the mounter's exact layout. Call once after registryInitialize() and
 * before the first syncPoll(). */
void syncAdoptInstalled(void);
/* now_ms is a monotonic time; it only paces retries after a failed mount. */
void syncPoll(uint64_t now_ms);
/* Time to wait before the next syncPoll. It is shorter while a new or changed
 * file is settling, for a bounded number of polls. */
uint32_t syncPollDelayMs(void);
/* Unmounts every registered title and stops further polls. Used for a
 * normal console shutdown, before PSC is allowed to power off. */
void syncUnmountAll(void);
size_t syncMountedCount(void);

/* Copies the title id and storage id of the index-th registered entry. */
bool syncMountedInfo(size_t index, uint64_t* out_title_id,
                     uint8_t* out_storage_id);

/* True when title_id belongs to the mounter's allocated title range for the
 * selected donor; the PM hook patches launches only for these ids. Safe from
 * another thread once syncInitialize has returned. */
bool syncIsMounterTitle(uint64_t title_id);
