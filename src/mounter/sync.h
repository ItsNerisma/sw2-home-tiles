#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "donor.h"

bool syncInitialize(const DonorNpdm* donor);
void syncPoll(void);
size_t syncMountedCount(void);

/* Copies the title id and storage id of the index-th registered entry. */
bool syncMountedInfo(size_t index, uint64_t* out_title_id,
                     uint8_t* out_storage_id);

/* True when title_id belongs to the mounter's allocated title range for the
 * selected donor; the PM hook patches launches only for these ids. */
bool syncIsMounterTitle(uint64_t title_id);
