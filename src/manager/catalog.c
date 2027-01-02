#define _DEFAULT_SOURCE

#include "manager/catalog.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__SWITCH__)
#include <switch.h>
#endif

#include "mounter/nso.h"

static bool commitSd(void) {
#if defined(__SWITCH__)
    return R_SUCCEEDED(fsdevCommitDevice("sdmc"));
#else
    return true;
#endif
}

static const char* baseName(const char* path) {
    const char* slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static bool sameFileName(const Tile* tile, const char* name) {
    return !tile->is_game && strcasecmp(baseName(tile->path), name) == 0;
}

/* A marker in hidden/ is named after a title id or a file name. */
static bool markerMatches(const Tile* tile, const char* marker) {
    if (tile->is_game) {
        return false;
    }
    uint64_t title_id = 0;
    if (titleIdParse16(marker, strlen(marker), &title_id)) {
        return title_id == tile->title_id;
    }
    return sameFileName(tile, marker);
}

static bool markerPath(char out[NRO_TITLE_FS_PATH_MAX], const char* marker) {
    const int length = snprintf(out, NRO_TITLE_FS_PATH_MAX, "%s/%s",
                                MOUNTER_HIDDEN_DIR, marker);
    return length > 0 && length < (int)NRO_TITLE_FS_PATH_MAX;
}

/* Reading the hidden state */

static bool readMarkers(Catalog* catalog) {
    DIR* dir = opendir(MOUNTER_HIDDEN_DIR);
    if (!dir) {
        return errno == ENOENT;
    }
    for (;;) {
        errno = 0;
        const struct dirent* item = readdir(dir);
        if (!item) {
            break;
        }
        for (size_t i = 0; i < catalog->count; i++) {
            Tile* tile = &catalog->tiles[i];
            tile->hidden = tile->hidden || markerMatches(tile, item->d_name);
        }
    }
    const bool complete = errno == 0;
    closedir(dir);
    return complete;
}

/* Calls visit for each name listed in hidden.txt, with the position of the
 * name in the file. A missing file lists nothing. */
static bool readHiddenList(const char* mode,
                           bool (*visit)(FILE* file, long offset,
                                         const char* name, void* context),
                           void* context) {
    FILE* file = fopen(MOUNTER_HIDDEN_LIST_PATH, mode);
    if (!file) {
        return errno == ENOENT;
    }
    bool ok = true;
    for (bool first_line = true; ok; first_line = false) {
        char line[NRO_TITLE_PATH_MAX];
        size_t length = 0;
        const long line_offset = ftell(file);
        const TitleReadResult read =
            titleFileReadLine(file, line, sizeof(line), &length);
        if (read == TITLE_READ_EOF) {
            break;
        }
        if (line_offset < 0 || read != TITLE_READ_OK) {
            ok = false;
            break;
        }
        const char* name = titleHiddenLineName(line, length, first_line);
        if (name) {
            ok = visit(file, line_offset + (long)(name - line), name, context);
        }
    }
    return fclose(file) == 0 && ok;
}

static bool markListed(FILE* file, long offset, const char* name,
                       void* context) {
    (void)file;
    (void)offset;
    Catalog* catalog = context;
    for (size_t i = 0; i < catalog->count; i++) {
        Tile* tile = &catalog->tiles[i];
        tile->hidden = tile->hidden || sameFileName(tile, name);
    }
    return true;
}

static bool readHidden(Catalog* catalog) {
    for (size_t i = 0; i < catalog->count; i++) {
        catalog->tiles[i].hidden = false;
    }
    const bool markers_ok = readMarkers(catalog);
    return readHiddenList("rb", markListed, catalog) && markers_ok;
}

/* Changing the hidden state */

static bool writeMarker(const Tile* tile) {
    if (mkdir(MOUNTER_HIDDEN_DIR, 0777) != 0 && errno != EEXIST) {
        return false;
    }
    char id[17];
    char path[NRO_TITLE_FS_PATH_MAX];
    titleIdFormat(tile->title_id, id);
    if (!markerPath(path, id)) {
        return false;
    }
    FILE* file = fopen(path, "wb");
    if (!file) {
        return false;
    }
    /* Only the name of the marker counts. The path tells a person who opens
     * the file which app it hides. */
    const bool written = fprintf(file, "%s\n", tile->path) > 0;
    return fclose(file) == 0 && written;
}

/* Finds one marker that hides the tile. *out_path is empty without one. */
static bool findMarker(const Tile* tile, char out_path[NRO_TITLE_FS_PATH_MAX]) {
    out_path[0] = '\0';
    DIR* dir = opendir(MOUNTER_HIDDEN_DIR);
    if (!dir) {
        return errno == ENOENT;
    }
    bool ok = true;
    for (;;) {
        errno = 0;
        const struct dirent* item = readdir(dir);
        if (!item) {
            ok = errno == 0;
            break;
        }
        if (markerMatches(tile, item->d_name)) {
            ok = markerPath(out_path, item->d_name);
            break;
        }
    }
    closedir(dir);
    return ok;
}

static bool deleteMarkers(const Tile* tile) {
    char path[NRO_TITLE_FS_PATH_MAX];
    /* Search again after each deletion instead of deleting files from a
     * folder that is being listed. */
    while (findMarker(tile, path)) {
        if (path[0] == '\0') {
            return true;
        }
        if (unlink(path) != 0) {
            return false;
        }
    }
    return false;
}

/* Overwrites the name with spaces: the plugin ignores blank lines, and it may
 * read hidden.txt at any moment, so the file must never be missing or
 * shortened. */
static bool blankListed(FILE* file, long offset, const char* name,
                        void* context) {
    if (!sameFileName(context, name)) {
        return true;
    }
    const long next_line = ftell(file);
    if (next_line < 0 || fseek(file, offset, SEEK_SET) != 0) {
        return false;
    }
    for (size_t i = strlen(name); i > 0; i--) {
        if (fputc(' ', file) == EOF) {
            return false;
        }
    }
    return fseek(file, next_line, SEEK_SET) == 0;
}

static bool showTile(const Catalog* catalog, Tile* tile) {
    /* A file name can hide several tiles. Give the others their own marker
     * before removing that name. */
    for (size_t i = 0; i < catalog->count; i++) {
        const Tile* other = &catalog->tiles[i];
        if (other != tile && other->hidden &&
            sameFileName(other, baseName(tile->path)) && !writeMarker(other)) {
            return false;
        }
    }
    return readHiddenList("r+b", blankListed, tile) && deleteMarkers(tile);
}

bool catalogSetHidden(Catalog* catalog, size_t index, bool hidden) {
    if (index >= catalog->count || catalog->tiles[index].is_game) {
        return false;
    }
    /* The plugin or the user may have changed the files since the last read. */
    bool ok = readHidden(catalog);
    Tile* tile = &catalog->tiles[index];
    if (tile->is_self && hidden) {
        return false;
    }
    if (ok && tile->hidden != hidden) {
        ok = hidden ? writeMarker(tile) : showTile(catalog, tile);
        ok = commitSd() && ok;
    }
    return readHidden(catalog) && ok && tile->hidden == hidden;
}

/* Deleting an app */

/* ids.txt can be edited by hand. Never delete a file from a folder that the
 * plugin does not scan. */
static bool inScannedFolder(const char* path) {
    if (strncasecmp(path, "/switch/", 8) != 0) {
        return false;
    }
    const char* rest = path + 8;
    const char* slash = strchr(rest, '/');
    return !slash || (!strchr(slash + 1, '/') && strncmp(rest, "../", 3) != 0);
}

/* rmdir leaves a folder that still has files, such as saves or settings. */
static void removeFolderIfEmpty(const char* sd_path) {
    const int length = (int)(baseName(sd_path) - sd_path) - 1;
    char folder[NRO_TITLE_FS_PATH_MAX];
    const int written = snprintf(folder, sizeof(folder), "%s%.*s",
                                 MOUNTER_SD_PREFIX, length, sd_path);
    if (written > 0 && written < (int)sizeof(folder)) {
        (void)rmdir(folder);
    }
}

/* Without this, the same app copied back would still be hidden. Markers and
 * hidden.txt lines that name a file stay: they may hide other apps too. */
static void removeIdMarker(const Tile* tile) {
    char id[17];
    char path[NRO_TITLE_FS_PATH_MAX];
    titleIdFormat(tile->title_id, id);
    if (markerPath(path, id)) {
        (void)unlink(path);
    }
}

static void dropTile(Catalog* catalog, size_t index) {
    size_t slots = 0;
    size_t previous = CATALOG_NO_TILE;
    for (size_t i = 0; i < catalog->count; i++) {
        const size_t tile = catalog->order[i];
        if (tile != index) {
            catalog->order[slots++] = tile > index ? tile - 1 : tile;
        } else if (slots > 0) {
            previous = catalog->order[slots - 1];
        }
    }
    for (size_t i = 0; i < catalog->unmatched_count; i++) {
        size_t* after = &catalog->unmatched_after[i];
        if (*after == index) {
            *after = previous;
        } else if (*after != CATALOG_NO_TILE && *after > index) {
            (*after)--;
        }
    }
    memmove(&catalog->tiles[index], &catalog->tiles[index + 1],
            (catalog->count - index - 1) * sizeof(catalog->tiles[0]));
    catalog->count = slots;
}

bool catalogDelete(Catalog* catalog, size_t index) {
    if (index >= catalog->count) {
        return false;
    }
    const Tile* tile = &catalog->tiles[index];
    char path[NRO_TITLE_FS_PATH_MAX];
    if (tile->is_game || tile->is_self || !inScannedFolder(tile->path) ||
        !titlePathToFs(tile->path, path, sizeof(path)) ||
        (unlink(path) != 0 && errno != ENOENT)) {
        return false;
    }
    removeIdMarker(tile);
    if (strchr(tile->path + 8, '/')) {
        removeFolderIfEmpty(tile->path);
    }
    (void)commitSd();
    dropTile(catalog, index);
    return true;
}

/* Listing the tiles */

static bool canBeTile(const char* path) {
    char fs_path[NRO_TITLE_FS_PATH_MAX];
    struct stat info;
    if (!titlePathToFs(path, fs_path, sizeof(fs_path)) ||
        stat(fs_path, &info) != 0 || !S_ISREG(info.st_mode)) {
        return false;
    }
    /* ids.txt also lists the system modules the scan found in /switch. */
    return titlePathIsNro(path) ||
           nsoClassifyFile(fs_path) == NSO_KIND_APPLICATION;
}

static int compareNames(const void* left, const void* right) {
    const Tile* a = left;
    const Tile* b = right;
    const int order = strcasecmp(a->name, b->name);
    return order != 0 ? order : strcasecmp(a->path, b->path);
}

static void addTile(Catalog* catalog, const TitleIdRecord* record,
                    bool is_self, bool on_home) {
    Tile* tile = &catalog->tiles[catalog->count++];
    tile->title_id = record->title_id;
    tile->hidden = false;
    tile->is_self = is_self;
    tile->is_game = false;
    tile->on_home = on_home;
    memcpy(tile->path, record->path, sizeof(tile->path));
    memcpy(tile->name, record->name, sizeof(tile->name));
    if (tile->name[0] == '\0') {
        (void)titlePathNsoName(tile->path, tile->name);
    }
}

static void addGame(Catalog* catalog, uint64_t title_id) {
    if (catalog->count < CATALOG_MAX_TILES) {
        Tile* tile = &catalog->tiles[catalog->count++];
        memset(tile, 0, sizeof(*tile));
        tile->title_id = title_id;
        tile->is_game = true;
        tile->on_home = true;
    }
}

static TileOrder g_order_scratch;

static TileOrderItem orderItem(const Tile* tile) {
    return (TileOrderItem){tile->title_id, tile->is_game ? NULL : tile->path};
}

/* The order of HOME, then the tiles that are not on it. */
static void orderLikeHome(Catalog* catalog, const HomeListing* home) {
    static bool placed[CATALOG_MAX_TILES];
    memset(placed, 0, sizeof(placed));
    size_t slots = 0;
    for (size_t i = 0; home && i < home->count; i++) {
        for (size_t tile = 0; tile < catalog->count; tile++) {
            if (!placed[tile] &&
                catalog->tiles[tile].title_id == home->ids[i]) {
                placed[tile] = true;
                catalog->order[slots++] = tile;
                break;
            }
        }
    }
    for (size_t tile = 0; tile < catalog->count; tile++) {
        if (!placed[tile]) {
            catalog->order[slots++] = tile;
        }
    }
}

static void orderLikeFile(Catalog* catalog, const TileOrder* order) {
    static TileOrderItem items[CATALOG_MAX_TILES];
    size_t sorted = 0;
    /* The games are last in tiles. The plugin leaves them behind the
     * homebrews when the file lists none. */
    while (sorted < catalog->count &&
           (order->has_games || !catalog->tiles[sorted].is_game)) {
        items[sorted] = orderItem(&catalog->tiles[sorted]);
        sorted++;
    }
    (void)tileOrderSort(order, items, sorted, catalog->order);
    for (size_t i = sorted; i < catalog->count; i++) {
        catalog->order[i] = i;
    }
}

static void keepUnmatched(Catalog* catalog, const TileOrder* order) {
    size_t after = CATALOG_NO_TILE;
    for (size_t i = 0; i < order->count; i++) {
        const char* entry = order->entries[i].entry;
        bool matched = false;
        /* A file name can match several tiles: stay behind the last one. */
        for (size_t slot = 0; slot < catalog->count; slot++) {
            const size_t tile = catalog->order[slot];
            const TileOrderItem item = orderItem(&catalog->tiles[tile]);
            if (tileOrderMatches(entry, &item)) {
                matched = true;
                after = tile;
            }
        }
        if (!matched) {
            const size_t index = catalog->unmatched_count++;
            memcpy(catalog->unmatched[index], entry, NRO_TITLE_PATH_MAX);
            catalog->unmatched_after[index] = after;
        }
    }
}

static bool applyOrder(Catalog* catalog, const HomeListing* home) {
    TileOrder* order = &g_order_scratch;
    const TileOrderLoadResult result = tileOrderLoad(order, TILE_ORDER_PATH);
    catalog->unmatched_count = 0;
    catalog->order_enabled = result == TILE_ORDER_LOAD_OK && !order->disabled;
    catalog->recent_first = !catalog->order_enabled || order->recent_first;
    if (result != TILE_ORDER_LOAD_OK) {
        orderLikeHome(catalog, home);
        return result == TILE_ORDER_LOAD_MISSING;
    }
    orderLikeFile(catalog, order);
    keepUnmatched(catalog, order);
    return true;
}

bool catalogLoad(Catalog* catalog, const char* own_path,
                 const HomeListing* home) {
    /* A title of ids.txt is never a game, even when its file is missing. */
    static bool homebrew[CATALOG_MAX_TILES];
    memset(homebrew, 0, sizeof(homebrew));
    catalog->count = 0;
    catalog->unmatched_count = 0;
    catalog->bypass_user = access(MOUNTER_ASK_USER_PATH, F_OK) != 0;
    FILE* file = fopen(MOUNTER_IDS_PATH, "rb");
    if (!file && errno == ENOENT) {
        /* The plugin was interrupted while replacing ids.txt. */
        file = fopen(MOUNTER_IDS_TMP_PATH, "rb");
    }
    if (!file) {
        return false;
    }
    /* own_path starts with the device name, "sdmc:" on the console. */
    const char* own_sd_path = own_path ? strchr(own_path, '/') : NULL;
    TitleReadResult read = TITLE_READ_OK;
    while (catalog->count < MOUNTER_TITLE_ID_COUNT) {
        static char line[NRO_TITLE_LINE_MAX];
        static TitleIdRecord record;
        size_t length = 0;
        read = titleFileReadLine(file, line, sizeof(line), &length);
        if (read == TITLE_READ_EOF || read == TITLE_READ_ERROR) {
            break;
        }
        if (read != TITLE_READ_OK ||
            titleIdRecordParseLine(line, length, &record) != TITLE_ID_LINE_OK) {
            continue;
        }
        bool on_home = !home;
        for (size_t i = 0; home && i < home->count; i++) {
            if (home->ids[i] == record.title_id) {
                homebrew[i] = true;
                on_home = true;
            }
        }
        if (canBeTile(record.path)) {
            const bool is_self =
                own_sd_path && titlePathEquals(record.path, own_sd_path);
            addTile(catalog, &record, is_self, on_home);
        }
    }
    (void)fclose(file);
    qsort(catalog->tiles, catalog->count, sizeof(catalog->tiles[0]),
          compareNames);
    for (size_t i = 0; home && i < home->count; i++) {
        if (!homebrew[i] && !titleIdIsMounter(home->ids[i])) {
            addGame(catalog, home->ids[i]);
        }
    }
    const bool hidden_ok = readHidden(catalog);
    const bool order_ok = applyOrder(catalog, home);
    return hidden_ok && order_ok && read != TITLE_READ_ERROR;
}

bool catalogMoveTile(Catalog* catalog, size_t from_slot, size_t to_slot) {
    if (from_slot >= catalog->count || to_slot >= catalog->count) {
        return false;
    }
    if (from_slot == to_slot) {
        return true;
    }
    const size_t moved = catalog->order[from_slot];
    if (from_slot < to_slot) {
        for (size_t i = from_slot; i < to_slot; i++) {
            catalog->order[i] = catalog->order[i + 1];
        }
    } else {
        for (size_t i = from_slot; i > to_slot; i--) {
            catalog->order[i] = catalog->order[i - 1];
        }
    }
    catalog->order[to_slot] = moved;
    return true;
}

static void orderKeyForTile(const Catalog* catalog, size_t tile_index,
                            char out[NRO_TITLE_PATH_MAX]) {
    const Tile* tile = &catalog->tiles[tile_index];
    if (tile->is_game) {
        titleIdFormat(tile->title_id, out);
        return;
    }
    const char* name = baseName(tile->path);
    size_t same = 0;
    for (size_t i = 0; i < catalog->count; i++) {
        same += strcasecmp(baseName(catalog->tiles[i].path), name) == 0;
    }
    if (same == 1) {
        (void)snprintf(out, NRO_TITLE_PATH_MAX, "%s", name);
        return;
    }
    const char* relative = tile->path;
    if (strncmp(relative, "/switch/", 8) == 0) {
        relative += 8;
    }
    (void)snprintf(out, NRO_TITLE_PATH_MAX, "%s", relative);
}

static bool addUnmatched(const Catalog* catalog, size_t after,
                         TileOrder* order) {
    for (size_t i = 0; i < catalog->unmatched_count; i++) {
        if (catalog->unmatched_after[i] == after &&
            !tileOrderAdd(order, catalog->unmatched[i])) {
            return false;
        }
    }
    return true;
}

static bool collectOrder(const Catalog* catalog, TileOrder* order) {
    tileOrderClear(order);
    if (!addUnmatched(catalog, CATALOG_NO_TILE, order)) {
        return false;
    }
    for (size_t i = 0; i < catalog->count; i++) {
        char key[NRO_TITLE_PATH_MAX];
        orderKeyForTile(catalog, catalog->order[i], key);
        if (!tileOrderAdd(order, key) ||
            !addUnmatched(catalog, catalog->order[i], order)) {
            return false;
        }
    }
    return true;
}

bool catalogSaveOrder(const Catalog* catalog) {
    TileOrder* order = &g_order_scratch;
    if (!collectOrder(catalog, order)) {
        return false;
    }
    order->disabled = !catalog->order_enabled;
    order->recent_first = catalog->recent_first;
    return tileOrderSave(order, TILE_ORDER_PATH, TILE_ORDER_TMP_PATH);
}

bool catalogSetOrderOptions(Catalog* catalog, bool enabled, bool recent_first) {
    TileOrder* order = &g_order_scratch;
    const TileOrderLoadResult result = tileOrderLoad(order, TILE_ORDER_PATH);
    if (result == TILE_ORDER_LOAD_INVALID ||
        (result == TILE_ORDER_LOAD_MISSING && !collectOrder(catalog, order))) {
        return false;
    }
    recent_first = recent_first || !enabled;
    order->disabled = !enabled;
    order->recent_first = recent_first;
    if (!tileOrderSave(order, TILE_ORDER_PATH, TILE_ORDER_TMP_PATH)) {
        return false;
    }
    catalog->order_enabled = enabled;
    catalog->recent_first = recent_first;
    return true;
}

bool catalogResetOrder(Catalog* catalog, const uint32_t* last_played) {
    static size_t sorted[CATALOG_MAX_TILES];
    static uint64_t title_ids[CATALOG_MAX_TILES];
    for (size_t i = 0; i < catalog->count; i++) {
        /* Tiles that were never played keep their current order. */
        const size_t tile = catalog->order[i];
        size_t slot = i;
        while (slot > 0 && last_played[sorted[slot - 1]] < last_played[tile]) {
            sorted[slot] = sorted[slot - 1];
            slot--;
        }
        sorted[slot] = tile;
    }
    for (size_t i = 0; i < catalog->count; i++) {
        title_ids[i] = catalog->tiles[sorted[i]].title_id;
    }
    /* The plugin ignores this file as long as order.txt is active. */
    if (!tileOrderSaveOnce(title_ids, catalog->count)) {
        return false;
    }
    if (remove(TILE_ORDER_PATH) != 0 && errno != ENOENT) {
        (void)remove(TILE_ORDER_ONCE_PATH);
        return false;
    }
    (void)tileOrderCommit();
    memcpy(catalog->order, sorted, catalog->count * sizeof(sorted[0]));
    catalog->unmatched_count = 0;
    catalog->order_enabled = false;
    catalog->recent_first = true;
    return true;
}

bool catalogSetBypassUser(Catalog* catalog, bool bypass_user) {
    bool ok;
    if (bypass_user) {
        ok = remove(MOUNTER_ASK_USER_PATH) == 0 || errno == ENOENT;
    } else {
        FILE* file = fopen(MOUNTER_ASK_USER_PATH, "wb");
        ok = file && fclose(file) == 0;
    }
    ok = commitSd() && ok;
    catalog->bypass_user = access(MOUNTER_ASK_USER_PATH, F_OK) != 0;
    return ok && catalog->bypass_user == bypass_user;
}
