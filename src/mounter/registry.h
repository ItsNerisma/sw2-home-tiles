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

bool registryInitialize(void);
void registryExit(void);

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
