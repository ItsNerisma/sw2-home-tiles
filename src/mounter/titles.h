#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "donor.h"
#include "../shared/title_files.h"
#include "../shared/title_id.h"

typedef enum {
    TITLE_ENTRY_ABSENT = 0,
    TITLE_ENTRY_PRESENT,
    TITLE_ENTRY_UNKNOWN,
} TitleEntryState;

typedef struct {
    char path[NRO_TITLE_PATH_MAX];
    bool is_nso;
    TitleEntryState state;
    uint64_t size;
    uint64_t mtime_sec;
    uint64_t mtime_nsec;
    uint64_t title_id;
    bool has_title_id;
    /* False while a new or moved association has not reached ids.txt. */
    bool title_id_persisted;
} TitleEntry;

/* Loads ids.txt for the selected donor and resets the titles list. Call once
 * during sync initialization. */
bool titlesInitialize(const DonorNpdm* donor, uint64_t title_base);

/* Reloads ids.txt if it changed outside the mounter, rereads titles.txt when
 * its stat is stable, assigns title ids, and records file stats. adopted_ids
 * marks ids held by installed titles adopted at startup (or listed but
 * unreadable) so they are never reassigned. new_ids_allowed is false when
 * adoption could not list every installed title in the range. */
void titlesPoll(const bool adopted_ids[NRO_MOUNTER_TITLE_ID_COUNT],
                bool new_ids_allowed);

size_t titlesCount(void);
const TitleEntry* titlesEntries(void);

/* Updates the identity stored for title_id after reading NRO/NACP metadata
 * or deriving an NSO filename stem. Ignored while ids.txt is untrusted or a
 * recovery rename is pending. */
void titlesSetIdentity(uint64_t title_id, const char* name,
                       const char* author);

/* Writes ids.txt atomically when an association changed. Returns false when
 * the write was refused (untrusted or frozen ids.txt) or failed; in-memory
 * associations stay dirty for the next poll. */
bool titlesFlush(void);
