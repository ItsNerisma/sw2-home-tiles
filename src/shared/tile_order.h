#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "shared/title_files.h"
#include "shared/title_id.h"

/* The homebrew order shared by the companion (writer) and the plugin (reader).
 * Entries are file names or paths relative to /switch, compared without case. */
#define TILE_ORDER_PATH MOUNTER_DIR "/order.txt"
#define TILE_ORDER_TMP_PATH MOUNTER_DIR "/order.txt.tmp"
/* Up to every current tile plus every saved entry that is currently absent. */
#define TILE_ORDER_MAX_ENTRIES (2u * MOUNTER_TITLE_ID_COUNT)

typedef struct {
    char entry[NRO_TITLE_PATH_MAX];
} TileOrderEntry;

typedef struct {
    TileOrderEntry entries[TILE_ORDER_MAX_ENTRIES];
    size_t count;
    bool disabled;
    bool recent_first;
} TileOrder;

typedef enum {
    TILE_ORDER_LOAD_OK = 0,
    TILE_ORDER_LOAD_MISSING,
    TILE_ORDER_LOAD_INVALID,
} TileOrderLoadResult;

/* Reads the file. A missing file is a valid "do not reorder" state; a corrupt
 * or unsupported file is rejected as a whole so no partial order is applied. */
TileOrderLoadResult tileOrderLoad(TileOrder* order, const char* path);
/* Parses from the current position. The caller owns the stream. */
bool tileOrderRead(TileOrder* order, FILE* file);

/* Appends an entry, keeping the first of duplicates. Returns false when the
 * entry is empty, too long or the table is full. */
bool tileOrderAdd(TileOrder* order, const char* entry);

bool tileOrderMatchesPath(const char* entry, const char* tile_path);

/* Index of the first entry matching tile_path, or -1. */
int tileOrderFindEntry(const TileOrder* order, const char* tile_path);

/* Writes through tmp_path and replaces path. On the console the SD card is
 * committed before and after the rename. */
bool tileOrderSave(const TileOrder* order, const char* path,
                   const char* tmp_path);

typedef struct {
    uint64_t title_id;
    const char* path;
} TileOrderItem;

/* Builds the desired order of the visible homebrews: entries absent from the
 * file (new homebrews) come first, then listed entries in file order. Ties
 * within one group follow the path, so both programs choose the same order. */
bool tileOrderBuildDesired(const TileOrder* order,
                           const TileOrderItem* items, size_t item_count,
                           uint64_t* out_ids, size_t out_cap, size_t* out_count);

/* Given unique one-based HOME positions in desired order, finds the shortest
 * prefix to move to the front, last to first. A zero position means a tile
 * is still missing, so no moves can be planned. */
bool tileOrderPlanTouches(const uint32_t* positions, size_t count,
                          size_t* out_count);
