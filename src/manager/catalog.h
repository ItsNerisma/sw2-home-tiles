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
} Tile;

typedef struct {
    Tile tiles[MOUNTER_TITLE_ID_COUNT]; /* Sorted by name. */
    size_t count;
} Catalog;

/* Lists the entries of ids.txt whose file is still on the SD card. own_path is
 * the file of this app, left out so that it cannot hide its own tile; it may
 * be NULL. Returns false when ids.txt cannot be read. */
bool catalogLoad(Catalog* catalog, const char* own_path);

/* Hides or shows one tile and leaves the others as they are, even those whose
 * file has the same name. Returns false when the SD card could not be read or
 * written. `hidden` always matches the SD card afterwards. */
bool catalogSetHidden(Catalog* catalog, size_t index, bool hidden);
