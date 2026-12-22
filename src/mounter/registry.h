#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nca.h"
#include "../shared/title_id.h"

typedef struct {
    bool valid;
    uint8_t storage_id;
    uint8_t content_id[NCA_COUNT][16];
} RegisteredTitleInfo;

typedef struct {
    uint64_t title_id;
    RegisteredTitleInfo info;
} MounterTitleRecord;

bool registryInitialize(void);
void registryExit(void);

typedef struct {
    /* True when listing, pagination or reading failed on an opened meta
     * database. A storage whose meta database cannot be opened does not set
     * this flag. */
    bool incomplete;
    /* True for a listed title id in [id_min, id_max) whose meta could not be
     * read; the index is relative to id_min. */
    bool unreadable[MOUNTER_TITLE_ID_COUNT];
} RegistryListReport;

/* Lists installed Application metas in [id_min, id_max) on SdCard then
 * BuiltInUser whose stored 0x60-byte meta matches the exact layout
 * ncaBuildInstallMeta writes for that title id (version 0, Full install).
 * Only positively identified mounter titles are returned; every other title
 * is logged and left untouched. Listing/read errors are logged, recorded in
 * report and skipped. Returns the number of records written, at most max. */
size_t registryListMounterTitles(uint64_t id_min, uint64_t id_max,
                                 MounterTitleRecord* out, size_t max,
                                 RegistryListReport* report);

/* Writes the three NCAs through the NCM placeholder flow, sets and commits
 * the content meta, then pushes the NS application record. Tries SdCard
 * first and BuiltInUser second. */
bool registryRegisterTitle(uint64_t title_id, const NcaTitleSet* set,
                           RegisteredTitleInfo* out_info, char* err,
                           size_t err_cap);

/* Deletes the NS records, meta and NCAs; failures are reported but each
 * cleanup step is attempted. */
bool registryRemoveTitle(uint64_t title_id,
                         const RegisteredTitleInfo* info, char* err,
                         size_t err_cap);

/* Asks NS to re-read the control data of each listed title. Call once, after
 * a poll's registrations and removals, so the Home Menu refreshes a single
 * time instead of after every title. */
void registryRefreshMenu(const uint64_t* title_ids, size_t count);

/* Retracts a title's Home Menu record while keeping its installed contents
 * (meta and NCAs) on storage. The tile disappears, but the next boot adopts
 * the kept contents and re-registers it without rebuilding the NCAs. Used at
 * a clean shutdown. */
bool registryRetractTile(uint64_t title_id, char* err, size_t err_cap);

typedef enum {
    REGISTRY_TITLE_INSTALLED = 0,
    REGISTRY_TITLE_DELETED, /* meta or a content is gone */
    REGISTRY_TITLE_UNKNOWN, /* the storage cannot be queried */
} RegistryPresence;

/* Checks that what registryRegisterTitle wrote is still installed. */
RegistryPresence registryCheckTitle(uint64_t title_id,
                                    const RegisteredTitleInfo* info);

/* Diagnostic only: logs the NCM content meta, NS application record and
 * application control data (NACP + icon) for one installed title. */
void registryProbeTitle(uint64_t title_id, uint8_t storage_id);
