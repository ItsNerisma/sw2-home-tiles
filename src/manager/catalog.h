#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "shared/title_files.h"
#include "shared/title_id.h"

/* The homebrew the plugin can show on HOME, and whether each one is hidden.
 * The plugin applies the changes at its next scan. */

typedef struct {
    uint64_t title_id;
    char path[NRO_TITLE_PATH_MAX]; /* As in ids.txt, without the device. */
    char name[NRO_TITLE_NAME_MAX];
    bool hidden;
    bool is_self; /* The companion's own HOME tile. */
} Tile;

#define CATALOG_NO_TILE ((size_t)-1)

typedef struct {
    Tile tiles[MOUNTER_TITLE_ID_COUNT]; /* Stable, sorted by name. */
    size_t count;
    /* Display order: current tiles (including hidden ones), then the entries
     * of order.txt that no current tile matches. */
    size_t order[MOUNTER_TITLE_ID_COUNT];
    char unmatched[2u * MOUNTER_TITLE_ID_COUNT][NRO_TITLE_PATH_MAX];
    size_t unmatched_count;
    bool order_enabled;
    bool recent_first;
} Catalog;

/* Lists the entries of ids.txt whose file is still on the SD card. own_path is
 * the file of this app; it stays in the catalog for ordering but cannot be
 * hidden through this app. own_path may be NULL. Returns false when ids.txt,
 * hidden state or order.txt cannot be read. */
bool catalogLoad(Catalog* catalog, const char* own_path);

/* Hides or shows one tile and leaves the others as they are, even those whose
 * file has the same name. Returns false when the SD card could not be read or
 * written. `hidden` always matches the SD card afterwards. */
bool catalogSetHidden(Catalog* catalog, size_t index, bool hidden);

/* Deletes the file of one tile and removes the tile from the catalog, which
 * moves the following ones down by one index. Other files in its folder are
 * kept; a subfolder of /switch left empty is removed. A file that is already
 * missing counts as deleted. Returns false, and changes nothing, for the app's
 * own tile, a file outside /switch and its direct subfolders, or a file that
 * cannot be deleted. */
bool catalogDelete(Catalog* catalog, size_t index);

/* Moves one display slot and shifts the tiles between the two positions. */
bool catalogMoveTile(Catalog* catalog, size_t from_slot, size_t to_slot);

/* Writes every current tile and the unmatched order entries to order.txt. */
bool catalogSaveOrder(const Catalog* catalog);

/* Keeps the saved list, including absent entries, when toggling either switch. */
bool catalogSetOrderOptions(Catalog* catalog, bool enabled, bool recent_first);
