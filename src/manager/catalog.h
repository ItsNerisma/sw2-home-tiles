#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "shared/tile_order.h"
#include "shared/title_files.h"
#include "shared/title_id.h"

/* The tiles of HOME: the homebrews the plugin installs, whether each one is
 * hidden, and the games, which can only be moved. The plugin applies the
 * changes at its next scan. */

#define CATALOG_MAX_TILES TILE_ORDER_MAX_ITEMS

typedef struct {
    uint64_t title_id;
    /* As in ids.txt, without the device. Empty for a game. */
    char path[NRO_TITLE_PATH_MAX];
    char name[NRO_TITLE_NAME_MAX]; /* Empty for a game until it is read. */
    bool hidden;
    bool is_self; /* The companion's own HOME tile. */
    bool is_game; /* Any title that the plugin did not install. */
    bool on_home; /* When the catalog was loaded. True if not known. */
} Tile;

/* Every title on HOME, first to last. */
typedef struct {
    uint64_t ids[CATALOG_MAX_TILES];
    size_t count;
} HomeListing;

#define CATALOG_NO_TILE ((size_t)-1)

typedef struct {
    /* Stable: homebrews sorted by name, then games in HOME order. */
    Tile tiles[CATALOG_MAX_TILES];
    size_t count;
    /* Display order of the current tiles, including hidden ones. */
    size_t order[CATALOG_MAX_TILES];
    /* Entries of order.txt that no current tile matches, in file order. Each
     * one stays behind the tile it followed, or in front of every tile when
     * that is CATALOG_NO_TILE. */
    char unmatched[TILE_ORDER_MAX_ENTRIES][NRO_TITLE_PATH_MAX];
    size_t unmatched_after[TILE_ORDER_MAX_ENTRIES];
    size_t unmatched_count;
    bool order_enabled;
    /* Always true while the order is off: HOME then does it by itself. */
    bool recent_first;
    bool bypass_user; /* Homebrew tiles start without a user. */
} Catalog;

/* Lists the entries of ids.txt whose file is still on the SD card. own_path is
 * the file of this app; it stays in the catalog for ordering but cannot be
 * hidden through this app. own_path may be NULL. The other titles of home are
 * the games. Without home, no game is listed and their saved places are kept.
 * Returns false when ids.txt, hidden state or order.txt cannot be read. */
bool catalogLoad(Catalog* catalog, const char* own_path,
                 const HomeListing* home);

/* Hides or shows one tile and leaves the others as they are, even those whose
 * file has the same name. Returns false when the SD card could not be read or
 * written, or for a game. `hidden` always matches the SD card afterwards. */
bool catalogSetHidden(Catalog* catalog, size_t index, bool hidden);

/* Deletes the file of one tile and removes the tile from the catalog, which
 * moves the following ones down by one index. Other files in its folder are
 * kept; a subfolder of /switch left empty is removed. A file that is already
 * missing counts as deleted. Returns false, and changes nothing, for a game,
 * the app's own tile, a file outside /switch and its direct subfolders, or a file that
 * cannot be deleted. */
bool catalogDelete(Catalog* catalog, size_t index);

/* Moves one display slot and shifts the tiles between the two positions. */
bool catalogMoveTile(Catalog* catalog, size_t from_slot, size_t to_slot);

/* Writes every current tile and the unmatched order entries to order.txt. */
bool catalogSaveOrder(const Catalog* catalog);

/* Sorts the tiles by last_played, highest first, where last_played[i] belongs
 * to tiles[i] and 0 means never. The plugin then applies this order once and
 * leaves HOME alone. Forgets order.txt, including absent entries. On failure,
 * nothing changes. */
bool catalogResetOrder(Catalog* catalog, const uint32_t* last_played);

/* Keeps the saved list, including absent entries, when toggling either switch.
 * Turning the order off also resets recent_first to true. */
bool catalogSetOrderOptions(Catalog* catalog, bool enabled, bool recent_first);

/* Applies to every homebrew tile. Returns false when the SD card could not be
 * written. `bypass_user` always matches the SD card afterwards. */
bool catalogSetBypassUser(Catalog* catalog, bool bypass_user);
