#pragma once

#include <stddef.h>
#include <stdint.h>

#include "manager/catalog.h"

#define ICON_SIZE_PX 152

/* Returns the icon of catalog->tiles[index] as ICON_SIZE_PX rows of RGBA8
 * pixels, or the default icon when the file has none. The first call decodes
 * it; the pixels then stay valid until the app exits, so always pass the same
 * catalog. Returns NULL when memory is short. */
const uint32_t* iconGet(const Catalog* catalog, size_t index);

/* Gives a game its icon, which no file on the SD card holds. An image that
 * cannot be decoded leaves the default icon. */
void iconSet(size_t index, const uint8_t* jpeg, size_t size);

/* Call when the tile at index leaves the catalog, so that the following tiles
 * keep their icons. */
void iconRemove(size_t index);
