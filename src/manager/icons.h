#pragma once

#include <stddef.h>
#include <stdint.h>

#include "manager/catalog.h"

#define ICON_SIZE_PX 168

/* Returns the icon of catalog->tiles[index] as ICON_SIZE_PX rows of RGBA8
 * pixels, or the default icon when the file has none. The first call decodes
 * it; the pixels then stay valid until the app exits, so always pass the same
 * catalog. Returns NULL when memory is short. */
const uint32_t* iconGet(const Catalog* catalog, size_t index);

/* Call when the tile at index leaves the catalog, so that the following tiles
 * keep their icons. */
void iconRemove(size_t index);
