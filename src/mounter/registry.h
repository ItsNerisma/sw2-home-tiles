#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nca.h"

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

/* Lists installed Application metas in [id_min, id_max) on SdCard then
 * BuiltInUser whose stored 0x60-byte meta matches the exact layout
 * ncaBuildInstallMeta writes for that title id (version 0, Full install).
 * Only positively identified mounter titles are returned; every other title
 * is logged and left untouched. Listing/read errors are logged and skipped.
 * Returns the number of records written, at most max. */
size_t registryListMounterTitles(uint64_t id_min, uint64_t id_max,
                                 MounterTitleRecord* out, size_t max);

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

/* Diagnostic only: logs the NCM content meta, NS application record and
 * application control data (NACP + icon) for one installed title. */
void registryProbeTitle(uint64_t title_id, uint8_t storage_id);
