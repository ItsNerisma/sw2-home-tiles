#include "manager/icons.h"

#include <stdlib.h>
#include <string.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_SUPPORT_ZLIB /* games.c reads compressed names with it. */
#define STBI_NO_STDIO
#define STBI_NO_FAILURE_STRINGS
#define STBI_MAX_DIMENSIONS 1024
#include <stb_image.h>

#include "mounter/default_icon.h"
#include "mounter/nro.h"

static uint32_t* g_icons[CATALOG_MAX_TILES];
static uint32_t* g_default_icon;

/* Averages the source pixels that each target pixel covers. */
static void scaleIcon(const uint8_t* source, uint32_t width, uint32_t height,
                      uint32_t* target) {
    for (uint32_t y = 0; y < ICON_SIZE_PX; y++) {
        const float top = (float)(y * height) / ICON_SIZE_PX;
        const float bottom = (float)((y + 1) * height) / ICON_SIZE_PX;
        for (uint32_t x = 0; x < ICON_SIZE_PX; x++) {
            const float left = (float)(x * width) / ICON_SIZE_PX;
            const float right = (float)((x + 1) * width) / ICON_SIZE_PX;
            float sums[3] = {0};
            float total = 0;
            for (uint32_t sy = (uint32_t)top; sy < height && (float)sy < bottom;
                 sy++) {
                const float rows = (bottom < (float)(sy + 1) ? bottom : (float)(sy + 1)) -
                                   (top > (float)sy ? top : (float)sy);
                for (uint32_t sx = (uint32_t)left;
                     sx < width && (float)sx < right; sx++) {
                    const float columns =
                        (right < (float)(sx + 1) ? right : (float)(sx + 1)) -
                        (left > (float)sx ? left : (float)sx);
                    const uint8_t* pixel = source + (sy * width + sx) * 4;
                    for (int i = 0; i < 3; i++) {
                        sums[i] += (float)pixel[i] * rows * columns;
                    }
                    total += rows * columns;
                }
            }
            uint8_t* out = (uint8_t*)&target[y * ICON_SIZE_PX + x];
            for (int i = 0; i < 3; i++) {
                out[i] = (uint8_t)(sums[i] / total + 0.5f);
            }
            out[3] = 0xFF;
        }
    }
}

static uint32_t* decodeIcon(const uint8_t* jpeg, size_t size) {
    int width = 0, height = 0, channels = 0;
    uint8_t* pixels = stbi_load_from_memory(jpeg, (int)size, &width, &height,
                                            &channels, 4);
    if (!pixels) {
        return NULL;
    }
    uint32_t* icon = malloc(ICON_SIZE_PX * ICON_SIZE_PX * sizeof(*icon));
    if (icon) {
        scaleIcon(pixels, (uint32_t)width, (uint32_t)height, icon);
    }
    stbi_image_free(pixels);
    return icon;
}

static uint32_t* readIcon(const Tile* tile) {
    static uint8_t jpeg[NRO_MAX_ICON_BYTES];
    char path[NRO_TITLE_FS_PATH_MAX];
    NroMeta meta;
    if (!titlePathIsNro(tile->path) ||
        !titlePathToFs(tile->path, path, sizeof(path)) ||
        !nroReadFile(path, &meta, jpeg, sizeof(jpeg)) || !meta.has_icon) {
        return NULL;
    }
    return decodeIcon(jpeg, meta.icon_size);
}

const uint32_t* iconGet(const Catalog* catalog, size_t index) {
    if (!g_icons[index]) {
        g_icons[index] = readIcon(&catalog->tiles[index]);
    }
    if (!g_icons[index]) {
        if (!g_default_icon) {
            g_default_icon = decodeIcon(default_icon_jpeg, default_icon_jpeg_len);
        }
        g_icons[index] = g_default_icon;
    }
    return g_icons[index];
}

void iconSet(size_t index, const uint8_t* jpeg, size_t size) {
    uint32_t* icon = size > 0 ? decodeIcon(jpeg, size) : NULL;
    if (!icon) {
        return;
    }
    if (g_icons[index] != g_default_icon) {
        free(g_icons[index]);
    }
    g_icons[index] = icon;
}

void iconRemove(size_t index) {
    if (g_icons[index] != g_default_icon) {
        free(g_icons[index]);
    }
    memmove(&g_icons[index], &g_icons[index + 1],
            (CATALOG_MAX_TILES - index - 1) * sizeof(g_icons[0]));
    g_icons[CATALOG_MAX_TILES - 1] = NULL;
}
