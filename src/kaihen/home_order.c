#define _POSIX_C_SOURCE 200809L
#include "home_order.h"

#include "install.h"
#include "mounter/titles.h"
#include "shared/tile_order.h"
#include "sw2log.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* When order.txt lists no game, the last running game still precedes a full
 * catalog of homebrews. */
#define DESIRED_MAX (TILE_ORDER_MAX_ITEMS + 1u)

/* How long the tiles of the last order have to come back. */
#define RESTORE_MAX_POLLS 12u

static TileOrder g_order;
static unsigned char g_saved_text[16384];
static size_t g_saved_size;
static bool g_cached;
static TileOrderItem g_items[TILE_ORDER_MAX_ITEMS];
static size_t g_item_count;
static uint64_t g_path_revision;
static uint64_t g_base_ids[TILE_ORDER_MAX_ITEMS];
static size_t g_base_count;
static uint64_t g_desired_ids[DESIRED_MAX];
static uint32_t g_positions[DESIRED_MAX];
static uint64_t g_recent_id;
static bool g_invalid_reported;
static bool g_games_reported;
static unsigned g_cooldown_polls;
static uint64_t g_last_ids[TILE_ORDER_MAX_ITEMS];
static size_t g_last_count;
static bool g_last_guessed;
static unsigned g_restore_polls;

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

/* Updates one item and reports whether it changed. */
static bool setItem(size_t index, uint64_t title_id, const char* path) {
    TileOrderItem* item = &g_items[index];
    if (index < g_item_count && item->title_id == title_id &&
        item->path == path) {
        return false;
    }
    *item = (TileOrderItem){title_id, path};
    return true;
}

static bool updateBaseOrder(const RegistryMenu* menu) {
    const TitleEntry* entries = titlesEntries();
    const size_t count = titlesCount();
    const uint64_t revision = titlesPathRevision();
    bool changed = revision != g_path_revision;
    size_t active = 0;
    for (size_t i = 0; i < count; i++) {
        const TitleEntry* entry = &entries[i];
        if (activeHomebrew(entry)) {
            /* Paths live in the catalog's fixed array. The revision detects a
             * rename in place; the ID and address detect rebinding and
             * hiding. */
            changed |= setItem(active++, entry->title_id, entry->path);
        }
    }
    /* A file without games predates their support, or was saved without any.
     * It keeps the homebrews in front and never moves the other games. */
    for (size_t i = 0; g_order.has_games && i < menu->game_count; i++) {
        changed |= setItem(active++, menu->games[i].title_id, NULL);
    }
    if (changed || active != g_item_count || g_base_count != active) {
        static size_t indices[TILE_ORDER_MAX_ITEMS];
        g_path_revision = revision;
        g_item_count = active;
        g_base_count = 0;
        if (!tileOrderSort(&g_order, g_items, active, indices)) {
            return false;
        }
        for (size_t i = 0; i < active; i++) {
            g_base_ids[i] = g_items[indices[i]].title_id;
        }
        g_base_count = active;
    }
    return g_base_count != 0;
}

static uint32_t menuPosition(const RegistryMenu* menu, uint64_t title_id) {
    const int slot = titleIdIndexFor(installTitleBase(), title_id);
    if (slot >= 0) {
        return menu->position[slot];
    }
    for (size_t i = 0; i < menu->game_count; i++) {
        if (menu->games[i].title_id == title_id) {
            return menu->games[i].position;
        }
    }
    return 0;
}

static bool recentIsVisible(const RegistryMenu* menu) {
    if (!g_recent_id || !menuPosition(menu, g_recent_id)) {
        return false;
    }
    // A hidden homebrew can keep its HOME record until it is removed.
    bool visible = titleIdIndexFor(installTitleBase(), g_recent_id) < 0;
    for (size_t i = 0; !visible && i < g_base_count; i++) {
        visible = g_base_ids[i] == g_recent_id;
    }
    return visible;
}

static size_t desiredOrder(const RegistryMenu* menu) {
    size_t count = 0;
    if (recentIsVisible(menu)) {
        g_desired_ids[count++] = g_recent_id;
    } else {
        g_recent_id = 0;
    }
    for (size_t i = 0; i < g_base_count; i++) {
        if (g_base_ids[i] != g_recent_id) {
            g_desired_ids[count++] = g_base_ids[i];
        }
    }
    for (size_t i = 0; i < count; i++) {
        g_positions[i] = menuPosition(menu, g_desired_ids[i]);
    }
    return count;
}

void homeOrderObserve(uint64_t running_id) {
    // Installation and our own moves also change the first tile on HOME.
    if (running_id != 0u) {
        g_recent_id = running_id;
    }
}

/* Lists every title by HOME position. Returns 0 when one is missing. */
static size_t homeIds(const RegistryMenu* menu, uint64_t title_base,
                      uint64_t out[TILE_ORDER_MAX_ITEMS]) {
    size_t count = menu->game_count;
    for (unsigned slot = 0; slot < MOUNTER_TITLE_ID_COUNT; slot++) {
        count += menu->position[slot] != 0;
    }
    if (menu->duplicate || menu->games_incomplete) {
        return 0;
    }
    /* Without duplicates or omissions, the positions are exactly 1 to count. */
    for (unsigned slot = 0; slot < MOUNTER_TITLE_ID_COUNT; slot++) {
        if (menu->position[slot]) {
            out[menu->position[slot] - 1] = titleIdForIndex(title_base, slot);
        }
    }
    for (size_t i = 0; i < menu->game_count; i++) {
        out[menu->games[i].position - 1] = menu->games[i].title_id;
    }
    return count;
}

static bool wasOnHome(uint64_t title_id) {
    for (size_t i = 0; i < g_last_count; i++) {
        if (g_last_ids[i] == title_id) {
            return true;
        }
    }
    return false;
}

/* A failure leaves no file, so the next start keeps the order it finds. */
void homeOrderSave(uint64_t title_base) {
    static RegistryMenu menu;
    static uint64_t ids[TILE_ORDER_MAX_ITEMS];
    if (access(TILE_ORDER_ONCE_PATH, F_OK) == 0) {
        // The companion just reset the order: leave it for the next start.
        return;
    }
    if (g_last_count > 0) {
        // Stopped before the restoration: the last order is still the right one.
        memcpy(ids, g_last_ids, sizeof(ids));
    }
    size_t count = g_last_count;
    if (count == 0 && registryListMenu(title_base, &menu)) {
        count = homeIds(&menu, title_base, ids);
    }
    if (count == 0) {
        return;
    }
    (void)tileOrderSaveOnce(ids, count);
}

void homeOrderKeep(const RegistryMenu* menu, uint64_t title_base) {
    if (g_last_count > 0) {
        return; // An earlier order is still waiting to be restored.
    }
    g_last_count = homeIds(menu, title_base, g_last_ids);
    g_last_guessed = false;
    g_restore_polls = 0;
}

static void loadOnce(void) {
    g_last_count = 0;
    g_last_guessed = false;
    g_restore_polls = 0;
    FILE* file = fopen(TILE_ORDER_ONCE_PATH, "rb");
    if (!file) {
        return;
    }
    char line[32];
    size_t length = 0;
    TitleReadResult read = TITLE_READ_OK;
    while (g_last_count < TILE_ORDER_MAX_ITEMS &&
           (read = titleFileReadLine(file, line, sizeof(line), &length)) ==
               TITLE_READ_OK &&
           titleIdParse16(line, length, &g_last_ids[g_last_count])) {
        g_last_count++;
    }
    if (read == TITLE_READ_ERROR || read == TITLE_READ_OVERLONG) {
        g_last_count = 0;
    }
    (void)fclose(file);
    /* After a crash, this order would be older than the one of HOME. */
    if (remove(TILE_ORDER_ONCE_PATH) != 0 || !tileOrderCommit()) {
        g_last_count = 0;
    }
}

void homeOrderStart(void) {
    loadOnce();
}

void homeOrderCheckStart(const RegistryMenu* menu,
                         const MounterTitleRecord* const installed[]) {
    /* After a crash, the tiles are still on HOME in the right order. */
    bool removed = false;
    for (unsigned slot = 0; slot < MOUNTER_TITLE_ID_COUNT; slot++) {
        removed |= installed[slot] && !menu->position[slot];
    }
    if (g_last_count > 0 || !removed) {
        return;
    }
    g_last_guessed = true;
    for (size_t i = 0; i < menu->game_count; i++) {
        g_last_ids[g_last_count++] = menu->games[i].title_id;
    }
    for (unsigned slot = 0; slot < MOUNTER_TITLE_ID_COUNT; slot++) {
        if (installed[slot]) {
            g_last_ids[g_last_count++] = installed[slot]->title_id;
        }
    }
}

/* Moves the first tiles of g_desired_ids that are not in place. */
static bool applyDesired(size_t count) {
    size_t moves = 0;
    if (!tileOrderPlanTouches(g_positions, count, &moves) || !moves) {
        return true;
    }
    for (size_t i = moves; i > 0; i--) {
        const uint64_t id = g_desired_ids[i - 1];
        const uint32_t rc = registryTouchApplication(id);
        if (rc != 0u) {
            logLine("order: move of 0x%016llx failed: 0x%x",
                    (unsigned long long)id, (unsigned)rc);
            return false;
        }
    }
    logLine("order: applied %u move(s)", (unsigned)moves);
    return true;
}

static bool lastTilesAreBack(const RegistryMenu* menu) {
    const TitleEntry* entries = titlesEntries();
    const size_t count = titlesCount();
    for (size_t i = 0; i < count; i++) {
        const TitleEntry* entry = &entries[i];
        if (entry->has_title_id && !entry->hidden &&
            wasOnHome(entry->title_id) &&
            !menuPosition(menu, entry->title_id)) {
            return false;
        }
    }
    return true;
}

/* Runs after a start or a reset, when order.txt does not decide the order. */
static void restoreLastOrder(const RegistryMenu* menu) {
    if (!lastTilesAreBack(menu) && ++g_restore_polls < RESTORE_MAX_POLLS) {
        return;
    }
    static uint64_t ids[TILE_ORDER_MAX_ITEMS];
    const size_t current = homeIds(menu, installTitleBase(), ids);
    size_t count = 0;
    /* An app launched since the start, then new tiles, stay in front. */
    if (g_recent_id && menuPosition(menu, g_recent_id)) {
        g_desired_ids[count++] = g_recent_id;
    }
    for (size_t i = 0; i < current; i++) {
        if (ids[i] != g_recent_id && !wasOnHome(ids[i])) {
            g_desired_ids[count++] = ids[i];
        }
    }
    for (size_t i = 0; current > 0 && i < g_last_count; i++) {
        if (g_last_ids[i] != g_recent_id && menuPosition(menu, g_last_ids[i])) {
            g_desired_ids[count++] = g_last_ids[i];
        }
    }
    for (size_t i = 0; i < count; i++) {
        g_positions[i] = menuPosition(menu, g_desired_ids[i]);
    }
    g_last_count = 0;
    (void)applyDesired(current > 0 ? count : 0);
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
    if (loaded == TILE_ORDER_LOAD_MISSING || g_order.disabled) {
        if (g_last_count == 0) {
            loadOnce();
        }
        if (g_last_count > 0) {
            if (menu_changed && !registryListMenu(installTitleBase(), menu)) {
                return;
            }
            restoreLastOrder(menu);
        }
        if (g_last_count == 0) {
            g_recent_id = 0;
        }
        return;
    }
    if (g_last_count > 0) {
        /* order.txt decides the rest, but not which app ran last. */
        if (!g_recent_id && !g_last_guessed) {
            g_recent_id = g_last_ids[0];
        }
        g_last_count = 0;
    }
    if (!g_order.recent_first) {
        g_recent_id = 0;
    }
    if (menu_changed && !registryListMenu(installTitleBase(), menu)) {
        return;
    }
    if (menu->duplicate) {
        return;
    }
    if (g_order.has_games && menu->games_incomplete) {
        if (!g_games_reported) {
            logLine("order: more than %u games; keeping the current order",
                    TILE_ORDER_MAX_GAMES);
            g_games_reported = true;
        }
        return;
    }
    g_games_reported = false;
    if (!updateBaseOrder(menu)) {
        g_recent_id = 0;
        return;
    }
    if (!applyDesired(desiredOrder(menu))) {
        g_cooldown_polls = 6u;
    }
}

void homeOrderStop(void) {
    g_cached = false;
    g_base_count = 0;
    g_recent_id = 0;
    g_cooldown_polls = 0u;
    g_invalid_reported = false;
    g_games_reported = false;
    g_last_count = 0;
}
