#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "shared/title_files.h"
#include "shared/title_id.h"

/* The HOME order shared by the companion (writer) and the plugin (reader).
 * A homebrew is listed by file name or path relative to /switch, compared
 * without case. Any other title, called a game here, is listed by its
 * 16-digit title id. */
#define TILE_ORDER_PATH MOUNTER_DIR "/order.txt"
#define TILE_ORDER_TMP_PATH MOUNTER_DIR "/order.txt.tmp"
/* An order that the plugin applies once and deletes, when order.txt does not
 * decide the order: 16-digit title ids, first to last. The plugin writes it
 * when it stops, and the companion to reset the order. */
#define TILE_ORDER_ONCE_PATH MOUNTER_DIR "/last-order.txt"
#define TILE_ORDER_MAX_GAMES 512u
/* Homebrews and games that can be on HOME at the same time. */
#define TILE_ORDER_MAX_ITEMS (MOUNTER_TITLE_ID_COUNT + TILE_ORDER_MAX_GAMES)
/* Leaves room for saved homebrews that are currently absent. */
#define TILE_ORDER_MAX_ENTRIES (MOUNTER_TITLE_ID_COUNT + TILE_ORDER_MAX_ITEMS)

typedef struct {
    char entry[NRO_TITLE_PATH_MAX];
} TileOrderEntry;

typedef struct {
    TileOrderEntry entries[TILE_ORDER_MAX_ENTRIES];
    size_t count;
    /* At least one entry is a game. Without any, the file only orders the
     * homebrews, which then stay in front of the games. */
    bool has_games;
    bool disabled;
    bool recent_first;
} TileOrder;

typedef enum {
    TILE_ORDER_LOAD_OK = 0,
    TILE_ORDER_LOAD_MISSING,
    TILE_ORDER_LOAD_INVALID,
} TileOrderLoadResult;

/* Empties the list and restores the default options. */
void tileOrderClear(TileOrder* order);

/* Reads the file. A missing file is a valid "do not reorder" state; a corrupt
 * or unsupported file is rejected as a whole so no partial order is applied. */
TileOrderLoadResult tileOrderLoad(TileOrder* order, const char* path);
/* Parses from the current position. The caller owns the stream. */
bool tileOrderRead(TileOrder* order, FILE* file);

/* Appends an entry, keeping the first of duplicates. Returns false when the
 * entry is empty, too long or the table is full. */
bool tileOrderAdd(TileOrder* order, const char* entry);

typedef struct {
    uint64_t title_id;
    const char* path; /* NULL for a game. */
} TileOrderItem;

bool tileOrderMatches(const char* entry, const TileOrderItem* item);

/* Index of the first entry matching the item, or -1. */
int tileOrderFindEntry(const TileOrder* order, const TileOrderItem* item);

/* Makes the last file changes survive a power cut. */
bool tileOrderCommit(void);

/* Writes TILE_ORDER_ONCE_PATH. A failure leaves no file. */
bool tileOrderSaveOnce(const uint64_t* title_ids, size_t count);

/* Writes through tmp_path and replaces path. On the console the SD card is
 * committed before and after the rename. */
bool tileOrderSave(const TileOrder* order, const char* path,
                   const char* tmp_path);

/* Writes the indices of the items to out_indices in the desired order: items
 * absent from the file (new tiles) come first, then the others in file order.
 * New homebrews precede new games and follow their path, new games follow
 * their title id, so both programs choose the same order. The functions below
 * use static buffers: call them from one thread only. */
bool tileOrderSort(const TileOrder* order, const TileOrderItem* items,
                   size_t count, size_t* out_indices);

/* Given unique one-based HOME positions in desired order, finds the shortest
 * prefix to move to the front, last to first. A zero position means a tile
 * is still missing, so no moves can be planned. */
bool tileOrderPlanTouches(const uint32_t* positions, size_t count,
                          size_t* out_count);
