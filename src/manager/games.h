#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "manager/catalog.h"

/* Reads the titles of HOME from the console. Nothing here changes a title. */

bool gamesInitialize(void);
void gamesExit(void);

/* Returns false when the list cannot be read or does not fit in out. */
bool gamesListHome(HomeListing* out);

/* Tells when each tile last ran: a higher number is more recent, and 0 means
 * never or unknown. Returns false when the console gives no play history. */
bool gamesReadLastPlayed(const Catalog* catalog,
                         uint32_t out[CATALOG_MAX_TILES]);

typedef struct {
    char name[NRO_TITLE_NAME_MAX];
    const uint8_t* jpeg; /* Valid until the next call. */
    size_t jpeg_size;
} GameDetails;

/* Reads the name and the icon of one game. Takes a few milliseconds, so call
 * it only for the games on screen. Either field can be empty on success. */
bool gamesReadDetails(uint64_t title_id, GameDetails* out);
