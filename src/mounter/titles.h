#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nso.h"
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
    NsoKind nso_kind;
    /* The user hid this title: it keeps its id but gets no tile. */
    bool hidden;
    TitleEntryState state;
    uint64_t size;
    uint64_t mtime_sec;
    uint64_t mtime_nsec;
    uint64_t title_id;
    bool has_title_id;
    /* False while a new or moved association has not reached ids.txt. */
    bool title_id_persisted;
} TitleEntry;

/* The catalog owns no installation policy. allows_id restricts IDs to
 * the donor's range. Pass NULL for classify_nso to scan only NROs. */
bool titlesInitialize(uint64_t title_base, bool (*allows_id)(uint64_t),
                      NsoKind (*classify_nso)(const char*));

/* False after an incomplete scan or an untrusted association file. */
bool titlesCanReconcile(void);
bool titlesHasNroBinding(uint64_t title_id);
bool titlesHasNsoBinding(uint64_t title_id);

/* Reloads ids.txt if it changed outside the mounter, scans /switch and its
 * direct subfolders for .nro and .nso files, assigns title ids and reads the
 * hidden markers and hidden.txt. A new or changed file is PRESENT once two polls saw the same
 * size and mtime (the first poll applies immediately). adopted_ids marks ids
 * held by installed titles adopted at startup (or listed but unreadable) so
 * they are never reassigned. new_ids_allowed is false when adoption could not
 * list every installed title in the range. */
void titlesPoll(const bool adopted_ids[MOUNTER_TITLE_ID_COUNT],
                bool new_ids_allowed);

/* Writes the hidden marker of title_id. The title stays hidden for this run
 * even if the write fails. */
void titlesHide(uint64_t title_id);

/* True when the last titlesPoll saw a new or changed file it could not yet
 * consider complete; another poll is needed before that file is mounted. */
bool titlesHasUnsettledFiles(void);

/* Changes when the paths in titlesEntries() change, not on visibility or ID edits. */
uint64_t titlesPathRevision(void);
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
