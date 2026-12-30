#define _DEFAULT_SOURCE

#include "shared/tile_order.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#if defined(__SWITCH__)
#include <switch.h>
#endif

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

static char* trim(char* text) {
    while (*text == ' ' || *text == '\t' || *text == '\r') {
        text++;
    }
    char* end = text + strlen(text);
    while (end > text &&
           (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) {
        *--end = '\0';
    }
    return text;
}

static bool relativePath(const char* path, const char** out, size_t* length) {
    static const char prefix[] = "/switch/";
    if (strncasecmp(path, prefix, sizeof(prefix) - 1) == 0) {
        *out = path + sizeof(prefix) - 1;
        *length = strlen(*out);
        return true;
    }
    return false;
}

bool tileOrderMatchesPath(const char* entry, const char* tile_path) {
    if (!entry || !tile_path || entry[0] == '\0') {
        return false;
    }
    if (strchr(entry, '/') == NULL) {
        return strcasecmp(entry, baseName(tile_path)) == 0;
    }
    const char* normalized = entry;
    if (strncasecmp(normalized, "sdmc:", 5) == 0) {
        normalized += 5;
    }
    if (strncasecmp(normalized, "/switch/", 8) == 0) {
        return strcasecmp(normalized, tile_path) == 0;
    }
    const char* relative = NULL;
    size_t relative_len = 0;
    if (!relativePath(tile_path, &relative, &relative_len)) {
        return false;
    }
    const char* without_slash = normalized;
    if (without_slash[0] == '/') {
        without_slash++;
    }
    return strlen(without_slash) == relative_len &&
           strncasecmp(without_slash, relative, relative_len) == 0;
}

int tileOrderFindEntry(const TileOrder* order, const char* tile_path) {
    for (size_t i = 0; i < order->count; i++) {
        if (tileOrderMatchesPath(order->entries[i].entry, tile_path)) {
            return (int)i;
        }
    }
    return -1;
}

bool tileOrderAdd(TileOrder* order, const char* entry) {
    if (!entry || entry[0] == '\0' || order->count >= TILE_ORDER_MAX_ENTRIES) {
        return false;
    }
    const size_t length = strlen(entry);
    if (length >= NRO_TITLE_PATH_MAX) {
        return false;
    }
    for (size_t i = 0; i < order->count; i++) {
        if (strcasecmp(order->entries[i].entry, entry) == 0) {
            return true;
        }
    }
    memcpy(order->entries[order->count].entry, entry, length + 1u);
    order->count++;
    return true;
}

static const char* settingValue(const char* line, const char* key) {
    const size_t length = strlen(key);
    if (strncasecmp(line, key, length) != 0) {
        return NULL;
    }
    const char* rest = line + length;
    while (*rest == ' ' || *rest == '\t') {
        rest++;
    }
    if (*rest != '=') {
        return NULL;
    }
    rest++;
    while (*rest == ' ' || *rest == '\t') {
        rest++;
    }
    return rest;
}

TileOrderLoadResult tileOrderLoad(TileOrder* order, const char* path) {
    order->count = 0;
    order->disabled = false;
    order->recent_first = true;
    FILE* file = fopen(path, "rb");
    if (!file) {
        return errno == ENOENT ? TILE_ORDER_LOAD_MISSING
                               : TILE_ORDER_LOAD_INVALID;
    }
    const bool ok = tileOrderRead(order, file);
    return fclose(file) == 0 && ok ? TILE_ORDER_LOAD_OK : TILE_ORDER_LOAD_INVALID;
}

bool tileOrderRead(TileOrder* order, FILE* file) {
    order->count = 0;
    order->disabled = false;
    order->recent_first = true;
    bool ok = true;
    for (bool first = true; ok; first = false) {
        char line[NRO_TITLE_PATH_MAX];
        size_t length = 0;
        const TitleReadResult read =
            titleFileReadLine(file, line, sizeof(line), &length);
        if (read == TITLE_READ_EOF) {
            break;
        }
        if (read != TITLE_READ_OK) {
            ok = false;
            break;
        }
        char* text = line;
        if (first && length >= 3u && (unsigned char)text[0] == 0xEF &&
            (unsigned char)text[1] == 0xBB &&
            (unsigned char)text[2] == 0xBF) {
            text += 3;
        }
        text = trim(text);
        if (text[0] == '\0' || text[0] == '#') {
            continue;
        }
        const char* enabled = settingValue(text, "enabled");
        if (enabled) {
            order->disabled = strcasecmp(enabled, "off") == 0;
            ok = order->disabled || strcasecmp(enabled, "on") == 0;
            continue;
        }
        const char* position = settingValue(text, "position");
        if (position) {
            order->recent_first = strcasecmp(position, "after_recent") == 0;
            ok = order->recent_first || strcasecmp(position, "before") == 0;
            continue;
        }
        if (!tileOrderAdd(order, text)) {
            ok = false;
        }
    }
    return ok;
}

static int comparePathStrings(const char* left, const char* right) {
    const int order = strcasecmp(left, right);
    return order != 0 ? order : strcmp(left, right);
}

static void sortItemIndices(const TileOrderItem* items, size_t* indices,
                            size_t count, const TileOrder* order) {
    int ranks[TILE_ORDER_MAX_ENTRIES];
    for (size_t i = 0; i < count; i++) {
        ranks[i] = tileOrderFindEntry(order, items[i].path);
    }
    for (size_t i = 1; i < count; i++) {
        const size_t current = indices[i];
        const int current_entry = ranks[current];
        size_t j = i;
        while (j > 0) {
            const size_t previous = indices[j - 1];
            const int previous_entry = ranks[previous];
            // Unlisted paths have rank -1, ahead of all saved entries.
            if (current_entry > previous_entry ||
                (current_entry == previous_entry &&
                 comparePathStrings(items[current].path, items[previous].path) >= 0)) {
                break;
            }
            indices[j] = previous;
            j--;
        }
        indices[j] = current;
    }
}

bool tileOrderBuildDesired(const TileOrder* order,
                           const TileOrderItem* items, size_t item_count,
                           uint64_t* out_ids, size_t out_cap, size_t* out_count) {
    if (!order || !items || !out_ids || !out_count ||
        item_count > TILE_ORDER_MAX_ENTRIES || item_count > out_cap) {
        return false;
    }
    size_t indices[TILE_ORDER_MAX_ENTRIES];
    for (size_t i = 0; i < item_count; i++) {
        indices[i] = i;
    }
    sortItemIndices(items, indices, item_count, order);
    for (size_t i = 0; i < item_count; i++) {
        out_ids[i] = items[indices[i]].title_id;
    }
    *out_count = item_count;
    return true;
}

bool tileOrderPlanTouches(const uint32_t* positions, size_t count,
                          size_t* out_count) {
    if (!positions || !out_count || count > TILE_ORDER_MAX_ENTRIES) {
        return false;
    }
    bool occupied[TILE_ORDER_MAX_ENTRIES] = {false};
    for (size_t i = 0; i < count; i++) {
        const uint32_t pos = positions[i];
        if (!pos) {
            return false;
        }
        if (pos <= count) {
            if (occupied[pos - 1]) {
                return false;
            }
            occupied[pos - 1] = true;
        }
    }
    /* A tile behind an unrelated game cannot stay in place. Before that
     * game, keep the longest suffix already in increasing HOME order. */
    size_t limit = 0;
    while (limit < count && occupied[limit]) {
        limit++;
    }
    size_t moves = count;
    while (moves && positions[moves - 1] <= limit) {
        limit = positions[--moves] - 1u;
    }
    *out_count = moves;
    return true;
}

bool tileOrderSave(const TileOrder* order, const char* path,
                   const char* tmp_path) {
    FILE* file = fopen(tmp_path, "wb");
    if (!file) {
        return false;
    }
    static const char header[] =
        "# Managed by sw2-home-tiles. Each line is a homebrew before the "
        "games.\n";
    const char* position = order->recent_first ? "after_recent" : "before";
    bool ok = fprintf(file, "%s%sposition=%s\n\n", header,
                      order->disabled ? "enabled=off\n" : "", position) > 0;
    for (size_t i = 0; i < order->count && ok; i++) {
        const char* entry = order->entries[i].entry;
        if (entry[0] == '\0' || fputs(entry, file) < 0 ||
            fputc('\n', file) == EOF) {
            ok = false;
        }
    }
    if (ok && fflush(file) != 0) {
        ok = false;
    }
    if (ok) {
        const int fd = fileno(file);
        if (fd < 0 || fsync(fd) != 0) {
            ok = false;
        }
    }
    if (fclose(file) != 0) {
        ok = false;
    }
    if (ok && !commitSd()) {
        ok = false;
    }
    if (!ok) {
        (void)remove(tmp_path);
        return false;
    }
    if (rename(tmp_path, path) != 0) {
        if (remove(path) != 0 && errno != ENOENT) {
            (void)remove(tmp_path);
            return false;
        }
        if (rename(tmp_path, path) != 0) {
            return false;
        }
    }
    if (!commitSd()) {
        return false;
    }
    return true;
}
