#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "donor.h"

bool syncInitialize(const DonorNpdm* donor);
/* Adopts titles installed by a previous mounter run whose NCM meta matches
 * the mounter's exact layout. Call once after registryInitialize() and
 * before the first syncPoll(). */
void syncAdoptInstalled(void);
void syncPoll(void);
/* Unmounts every registered title and stops further rescans. Used for a
 * normal console shutdown, before PSC is allowed to power off. */
void syncUnmountAll(void);
size_t syncMountedCount(void);

/* Copies the title id and storage id of the index-th registered entry. */
bool syncMountedInfo(size_t index, uint64_t* out_title_id,
                     uint8_t* out_storage_id);

/* True when title_id belongs to the mounter's allocated title range for the
 * selected donor; the PM hook patches launches only for these ids. */
bool syncIsMounterTitle(uint64_t title_id);
