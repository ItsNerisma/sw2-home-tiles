#define _POSIX_C_SOURCE 200809L
#include "home_order.h"

#include "install.h"
#include "mounter/titles.h"
#include "shared/tile_order.h"
#include "sw2log.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

// A game can precede a full catalog of homebrews.
#define ORDER_PREFIX_MAX (MOUNTER_TITLE_ID_COUNT + 1u)

static TileOrder g_order;
static unsigned char g_saved_text[8192];
static size_t g_saved_size;
static bool g_cached;
static TileOrderItem g_items[MOUNTER_TITLE_ID_COUNT];
static uint64_t g_path_revision;
static uint64_t g_base_ids[MOUNTER_TITLE_ID_COUNT];
static size_t g_base_count;
static uint64_t g_desired_ids[ORDER_PREFIX_MAX];
static uint32_t g_positions[ORDER_PREFIX_MAX];
static uint64_t g_recent_id;
static bool g_invalid_reported;
static unsigned g_cooldown_polls;

static bool activeHomebrew(const TitleEntry* entry) {
    return entry->has_title_id && entry->title_id_persisted && !entry->hidden &&
           entry->state == TITLE_ENTRY_PRESENT &&
           (!entry->is_nso || entry->nso_kind == NSO_KIND_APPLICATION);
}

/* Equal size and FAT timestamps do not rule out a quick swap of two tiles.
 * Compare the bytes instead. Larger files still use the full stream parser. */
static TileOrderLoadResult loadOrder(void) {
    static unsigned char text[sizeof(g_saved_text)];
    FILE* file = fopen(TILE_ORDER_PATH, "rb");
    if (!file) {
        return errno == ENOENT ? TILE_ORDER_LOAD_MISSING : TILE_ORDER_LOAD_INVALID;
    }
    const size_t size = fread(text, 1, sizeof(text), file);
    const bool complete = feof(file) && !ferror(file);
    if (complete && g_cached && size == g_saved_size &&
        memcmp(text, g_saved_text, size) == 0) {
        return fclose(file) == 0 ? TILE_ORDER_LOAD_OK : TILE_ORDER_LOAD_INVALID;
    }
    g_cached = false;
    g_base_count = 0;
    if (complete && size > 0) {
        // Parse exactly the bytes being cached, without a second SD read.
        if (fclose(file) != 0) {
            return TILE_ORDER_LOAD_INVALID;
        }
        file = fmemopen(text, size, "r");
        if (!file) {
            return TILE_ORDER_LOAD_INVALID;
        }
    } else if (ferror(file) || fseek(file, 0, SEEK_SET) != 0) {
        (void)fclose(file);
        return TILE_ORDER_LOAD_INVALID;
    }
    const bool ok = tileOrderRead(&g_order, file);
    if (fclose(file) != 0 || !ok) {
        return TILE_ORDER_LOAD_INVALID;
    }
    if (complete) {
        memcpy(g_saved_text, text, size);
        g_saved_size = size;
        g_cached = true;
    }
    return TILE_ORDER_LOAD_OK;
}

static bool updateBaseOrder(void) {
    const TitleEntry* entries = titlesEntries();
    const size_t count = titlesCount();
    const uint64_t revision = titlesPathRevision();
    bool changed = revision != g_path_revision;
    size_t active = 0;
    for (size_t i = 0; i < count; i++) {
        const TitleEntry* entry = &entries[i];
        if (!activeHomebrew(entry)) {
            continue;
        }
        /* Paths live in the catalog's fixed array. The revision detects a
         * rename in place; the ID and address detect rebinding and hiding. */
        TileOrderItem* item = &g_items[active++];
        if (item->title_id != entry->title_id || item->path != entry->path) {
            item->title_id = entry->title_id;
            item->path = entry->path;
            changed = true;
        }
    }
    if (changed || active != g_base_count) {
        g_path_revision = revision;
        g_base_count = 0;
        if (active && !tileOrderBuildDesired(&g_order, g_items, active,
                                             g_base_ids, MOUNTER_TITLE_ID_COUNT,
                                             &g_base_count)) {
            return false;
        }
    }
    return g_base_count != 0;
}

static size_t desiredOrder(const RegistryMenu* menu) {
    const uint64_t base = installTitleBase();
    size_t count = 0;
    if (g_recent_id && menu->recent_position) {
        const int slot = titleIdIndexFor(base, g_recent_id);
        bool visible = slot < 0;
        for (size_t i = 0; !visible && i < g_base_count; i++) {
            visible = g_base_ids[i] == g_recent_id;
        }
        if (visible) {
            g_desired_ids[count] = g_recent_id;
            g_positions[count++] = menu->recent_position;
        }
    }
    if (!count) {
        g_recent_id = 0;
    }
    for (size_t i = 0; i < g_base_count; i++) {
        const uint64_t id = g_base_ids[i];
        if (id == g_recent_id) {
            continue;
        }
        const int slot = titleIdIndexFor(base, id);
        if (slot < 0) {
            return 0;
        }
        g_desired_ids[count] = id;
        g_positions[count++] = menu->position[slot];
    }
    return count;
}

uint64_t homeOrderObserve(uint64_t running_id) {
    // Installation and our own moves also change the first tile on HOME.
    if (running_id != 0u) {
        g_recent_id = running_id;
    }
    return g_recent_id;
}

void homeOrderPoll(RegistryMenu* menu, bool menu_changed) {
    if (g_cooldown_polls > 0u) {
        g_cooldown_polls--;
        return;
    }
    const TileOrderLoadResult loaded = loadOrder();
    if (loaded == TILE_ORDER_LOAD_INVALID) {
        if (!g_invalid_reported) {
            logLine("order: order.txt is invalid; keeping the current order");
            g_invalid_reported = true;
        }
        return;
    }
    g_invalid_reported = false;
    if (loaded == TILE_ORDER_LOAD_MISSING || g_order.disabled || !updateBaseOrder()) {
        g_recent_id = 0;
        return;
    }
    if (!g_order.recent_first) {
        g_recent_id = 0;
    }
    if (menu_changed && !registryListMenu(installTitleBase(), g_recent_id, menu)) {
        return;
    }
    if (menu->duplicate) {
        return;
    }
    const size_t count = desiredOrder(menu);
    size_t moves = 0;
    if (!tileOrderPlanTouches(g_positions, count, &moves) || !moves) {
        return;
    }
    for (size_t i = moves; i > 0; i--) {
        const uint64_t id = g_desired_ids[i - 1];
        const uint32_t rc = registryTouchApplication(id);
        if (rc != 0u) {
            logLine("order: move of 0x%016llx failed: 0x%x",
                    (unsigned long long)id, (unsigned)rc);
            g_cooldown_polls = 6u;
            return;
        }
    }
    logLine("order: applied %u move(s)", (unsigned)moves);
}

void homeOrderStop(void) {
    g_cached = false;
    g_base_count = 0;
    g_recent_id = 0;
    g_cooldown_polls = 0u;
    g_invalid_reported = false;
}
