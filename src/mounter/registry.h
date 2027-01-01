#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nca.h"
#include "../shared/tile_order.h"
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

/* NcmStorageId value used in RegistryListReport::opened_mask, spelled out
 * so host tests can build this header without the Switch SDK. */
#define REGISTRY_STORAGE_BUILTIN_USER 4u

typedef struct {
    /* True when listing, pagination or reading failed on an opened meta
     * database. A storage whose meta database cannot be opened does not set
     * this flag. */
    bool incomplete;
    /* True for a listed title id in [id_min, id_max) whose meta could not be
     * read; the index is relative to id_min. */
    bool unreadable[MOUNTER_TITLE_ID_COUNT];
    /* Reserve even unrecognized titles. An empty result with no open
     * database does not establish that any ID is free. */
    bool occupied[MOUNTER_TITLE_ID_COUNT];
    /* Bit n is set when the meta database of NcmStorageId n opened. A Switch 2
     * reports 0x21005 on SdCard unless the card is microSD Express, so only
     * BuiltInUser may be required. */
    uint8_t opened_mask;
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

typedef struct {
    uint64_t title_id;
    uint32_t position;
} RegistryGame;

/* One-based HOME positions double as visibility flags. Zero means absent.
 * Titles outside the catalog range are games: they can be moved on HOME, but
 * nothing here may install, hide or remove them. */
typedef struct {
    uint32_t position[MOUNTER_TITLE_ID_COUNT];
    RegistryGame games[TILE_ORDER_MAX_GAMES]; /* In HOME order. */
    size_t game_count;
    bool games_incomplete; /* More games than the table can hold. */
    bool duplicate;
} RegistryMenu;

/* A failed listing is never evidence that a tile disappeared. */
bool registryListMenu(uint64_t base, RegistryMenu* menu);

/* NS command 904. Returns the raw result code; zero means success. */
uint32_t registryTouchApplication(uint64_t title_id);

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
