#define _DEFAULT_SOURCE

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "manager/catalog.h"

#define CONFIG "." MOUNTER_CONFIG_PATH

static Catalog g_catalog;

static void writeText(const char* path, const char* text) {
    FILE* file = fopen(path, "wb");
    assert(file && fputs(text, file) >= 0 && fclose(file) == 0);
}

static void expectText(const char* path, const char* expected) {
    char text[512] = {0};
    FILE* file = fopen(path, "rb");
    assert(file);
    const size_t length = fread(text, 1, sizeof(text) - 1, file);
    assert(fclose(file) == 0);
    assert(length == strlen(expected) && strcmp(text, expected) == 0);
}

static size_t indexOf(const char* path) {
    for (size_t i = 0; i < g_catalog.count; i++) {
        if (strcmp(g_catalog.tiles[i].path, path) == 0) {
            return i;
        }
    }
    assert(!"tile not listed");
    return 0;
}

static bool isHidden(const char* path) {
    return g_catalog.tiles[indexOf(path)].hidden;
}

static bool setHidden(const char* path, bool hidden) {
    return catalogSetHidden(&g_catalog, indexOf(path), hidden);
}

static void testList(void) {
    assert(!catalogLoad(&g_catalog, NULL, NULL) && g_catalog.count == 0);

    writeText(MOUNTER_IDS_PATH,
              "# comment\n"
              "0400f00000000000\t/switch/zed.nro\tZed\tMe\n"
              "0400f00000002000\t/switch/a/app.nro\tapp one\t\n"
              "0400f00000004000\t/switch/b/app.nro\tApp Two\t\n"
              "0400f00000006000\t/switch/gone.nro\tGone\t\n"
              "0400f00000008000\t/switch/own.nro\tManager\t\n"
              "not a record\n"
              "0400f0000000a000\t/switch/noname.nro\t\t\n"
              "0400f0000000c000\t/switch/module.nso\tmodule\t\n");
    writeText("switch/zed.nro", "x");
    writeText("switch/a/app.nro", "x");
    writeText("switch/b/app.nro", "x");
    writeText("switch/own.nro", "x");
    writeText("switch/noname.nro", "x");
    writeText("switch/module.nso", "not an application");
    assert(catalogLoad(&g_catalog, "sdmc:/switch/OWN.nro", NULL));
    assert(g_catalog.count == 5);
    assert(strcmp(g_catalog.tiles[0].name, "app one") == 0);
    assert(strcmp(g_catalog.tiles[1].name, "App Two") == 0);
    assert(strcmp(g_catalog.tiles[2].name, "Manager") == 0 &&
           g_catalog.tiles[2].is_self);
    assert(strcmp(g_catalog.tiles[3].name, "noname") == 0);
    assert(strcmp(g_catalog.tiles[4].name, "Zed") == 0);
    assert(!catalogSetHidden(&g_catalog, 2, true) &&
           !g_catalog.tiles[2].hidden);
    printf("[PASS] list: names, missing files, own tile, system modules\n");
}

static void testMarker(void) {
    const char* marker = MOUNTER_HIDDEN_DIR "/0400f00000000000";
    assert(setHidden("/switch/zed.nro", true));
    assert(isHidden("/switch/zed.nro"));
    expectText(marker, "/switch/zed.nro\n");
    assert(!isHidden("/switch/a/app.nro"));

    assert(setHidden("/switch/zed.nro", false));
    assert(!isHidden("/switch/zed.nro") && access(marker, F_OK) != 0);

    /* The plugin writes the same marker when a tile is deleted from HOME,
     * possibly after the app read the state. */
    writeText(marker, "/switch/zed.nro\n");
    assert(setHidden("/switch/zed.nro", false));
    assert(access(marker, F_OK) != 0);
    printf("[PASS] hide and show with a marker\n");
}

static void testHiddenList(void) {
    writeText(MOUNTER_HIDDEN_LIST_PATH,
              "\xef\xbb\xbfZED.nro\r\n# zed.nro\n\n  zed.nro \nother.nro");
    assert(catalogLoad(&g_catalog, NULL, NULL));
    assert(isHidden("/switch/zed.nro"));
    assert(setHidden("/switch/zed.nro", false));
    expectText(MOUNTER_HIDDEN_LIST_PATH,
               "\xef\xbb\xbf       \r\n# zed.nro\n\n          \nother.nro");
    assert(catalogLoad(&g_catalog, NULL, NULL) && !isHidden("/switch/zed.nro"));
    printf("[PASS] show a tile listed in hidden.txt\n");
}

static void testSharedName(void) {
    writeText(MOUNTER_HIDDEN_LIST_PATH, "app.nro\n");
    writeText(MOUNTER_HIDDEN_DIR "/APP.NRO", "");
    assert(catalogLoad(&g_catalog, NULL, NULL));
    assert(isHidden("/switch/a/app.nro") && isHidden("/switch/b/app.nro"));

    assert(setHidden("/switch/a/app.nro", false));
    assert(catalogLoad(&g_catalog, NULL, NULL));
    assert(!isHidden("/switch/a/app.nro") && isHidden("/switch/b/app.nro"));
    assert(setHidden("/switch/b/app.nro", false));
    assert(!isHidden("/switch/a/app.nro") && !isHidden("/switch/b/app.nro"));
    printf("[PASS] apps with the same file name stay independent\n");
}

static void testFailures(void) {
    /* A file in place of the folder blocks every marker. */
    assert(rmdir(MOUNTER_HIDDEN_DIR) == 0);
    writeText(MOUNTER_HIDDEN_DIR, "");
    assert(!setHidden("/switch/zed.nro", true));
    assert(!isHidden("/switch/zed.nro"));
    assert(unlink(MOUNTER_HIDDEN_DIR) == 0);

    /* The folder is created when it does not exist. */
    assert(setHidden("/switch/zed.nro", true));
    assert(setHidden("/switch/zed.nro", false));

    /* The plugin ignores the whole hidden state in this case. */
    char line[NRO_TITLE_PATH_MAX + 2];
    memset(line, 'x', sizeof(line) - 1);
    line[sizeof(line) - 1] = '\0';
    writeText(MOUNTER_HIDDEN_LIST_PATH, line);
    assert(!setHidden("/switch/zed.nro", true));
    assert(unlink(MOUNTER_HIDDEN_LIST_PATH) == 0);
    assert(!catalogSetHidden(&g_catalog, g_catalog.count, true));

    assert(rename(MOUNTER_IDS_PATH, MOUNTER_IDS_TMP_PATH) == 0);
    assert(catalogLoad(&g_catalog, NULL, NULL) && g_catalog.count == 5);
    printf("[PASS] SD card failures\n");
}

static void testOrder(void) {
    assert(catalogLoad(&g_catalog, NULL, NULL));
    for (size_t i = 0; i < g_catalog.count; i++) {
        assert(g_catalog.order[i] == i);
    }
    assert(g_catalog.unmatched_count == 0 && !g_catalog.order_enabled);
    assert(g_catalog.recent_first);
    assert(catalogSetOrderOptions(&g_catalog, true, g_catalog.recent_first));
    assert(catalogLoad(&g_catalog, NULL, NULL) && g_catalog.recent_first);
    for (size_t i = 0; i < g_catalog.count; i++) {
        assert(g_catalog.order[i] == i);
    }

    writeText(MOUNTER_DIR "/order.txt",
              "\xef\xbb\xbf# test\r\nposition=before\r\n"
              "ZED.nro\na/app.nro\nb/app.nro\ngone.nro\n");
    assert(catalogLoad(&g_catalog, NULL, NULL));
    assert(g_catalog.count == 5 && g_catalog.unmatched_count == 1);
    assert(!g_catalog.recent_first);
    assert(strcmp(g_catalog.unmatched[0], "gone.nro") == 0);
    const size_t expected[] = {3, 2, 4, 0, 1};
    for (size_t i = 0; i < 5; i++) {
        assert(g_catalog.order[i] == expected[i]);
    }
    assert(catalogSetHidden(&g_catalog, indexOf("/switch/noname.nro"), true));
    assert(catalogLoad(&g_catalog, NULL, NULL));
    assert(isHidden("/switch/noname.nro"));
    assert(catalogMoveTile(&g_catalog, 0, 2));
    const size_t moved[] = {2, 4, 3, 0, 1};
    for (size_t i = 0; i < 5; i++) {
        assert(g_catalog.order[i] == moved[i]);
    }
    assert(catalogSaveOrder(&g_catalog));
    expectText(MOUNTER_DIR "/order.txt",
               "# Managed by sw2-home-tiles. One HOME tile per line, in "
               "order. Games are listed by title ID.\n"
               "position=before\n\n"
               "own.nro\nzed.nro\nnoname.nro\na/app.nro\nb/app.nro\n"
               "gone.nro\n");
    assert(catalogLoad(&g_catalog, NULL, NULL));
    assert(g_catalog.unmatched_count == 1 &&
           strcmp(g_catalog.unmatched[0], "gone.nro") == 0);
    assert(isHidden("/switch/noname.nro"));
    for (size_t i = 0; i < 5; i++) {
        assert(g_catalog.order[i] == moved[i]);
    }
    printf("[PASS] order: new first, insertion, hidden tiles and absent entries\n");

    writeText(MOUNTER_DIR "/order.txt", "zed.nro\ngone.nro\nown.nro\n");
    assert(catalogLoad(&g_catalog, NULL, NULL));
    assert(g_catalog.recent_first && g_catalog.order_enabled);
    assert(catalogSetOrderOptions(&g_catalog, false, true));
    assert(catalogLoad(&g_catalog, NULL, NULL) && !g_catalog.order_enabled);
    assert(g_catalog.recent_first && g_catalog.unmatched_count == 1);
    assert(catalogSetOrderOptions(&g_catalog, true, g_catalog.recent_first));
    expectText(MOUNTER_DIR "/order.txt",
               "# Managed by sw2-home-tiles. One HOME tile per line, in "
               "order. Games are listed by title ID.\nposition=after_recent\n\nzed.nro\ngone.nro\nown.nro\n");
    assert(catalogLoad(&g_catalog, NULL, NULL) && g_catalog.recent_first);
    assert(catalogMoveTile(&g_catalog, 1, 0) && catalogSaveOrder(&g_catalog));
    assert(catalogLoad(&g_catalog, NULL, NULL) && g_catalog.recent_first);
    assert(catalogSetOrderOptions(&g_catalog, true, false));
    assert(catalogLoad(&g_catalog, NULL, NULL) && !g_catalog.recent_first);
    /* Without the custom order, HOME puts the last app first by itself. */
    assert(catalogSetOrderOptions(&g_catalog, false, false));
    assert(g_catalog.recent_first);
    writeText(MOUNTER_DIR "/order.txt", "enabled=off\nposition=before\nzed.nro\n");
    assert(catalogLoad(&g_catalog, NULL, NULL) && g_catalog.recent_first);
    assert(catalogSetOrderOptions(&g_catalog, true, g_catalog.recent_first));
    assert(catalogLoad(&g_catalog, NULL, NULL) && g_catalog.order_enabled &&
           g_catalog.recent_first);
    assert(catalogSetOrderOptions(&g_catalog, true, false));
    writeText(MOUNTER_DIR "/order.txt", "position=unknown\n");
    assert(!catalogSetOrderOptions(&g_catalog, true, true));
    assert(!g_catalog.recent_first);
    expectText(MOUNTER_DIR "/order.txt", "position=unknown\n");
    printf("[PASS] last app first: toggle, move, reload and invalid order\n");
}

static void expectSlots(const uint64_t* ids, size_t count) {
    assert(g_catalog.count == count);
    for (size_t i = 0; i < count; i++) {
        assert(g_catalog.tiles[g_catalog.order[i]].title_id == ids[i]);
    }
}

static void testGames(void) {
    const uint64_t zed = 0x0400f00000000000;
    const uint64_t a = 0x0400f00000002000;
    const uint64_t b = 0x0400f00000004000;
    const uint64_t gone = 0x0400f00000006000;
    const uint64_t own = 0x0400f00000008000;
    const uint64_t noname = 0x0400f0000000a000;
    const uint64_t kart = 0x0400c3f00006e000;
    const uint64_t civ = 0x0100c3601518c000;
    const uint64_t added = 0x0100000000001000;
    static HomeListing home;
    /* gone has no file: the plugin is about to remove it. */
    home = (HomeListing){{own, kart, zed, gone, civ, a}, 6};
    assert(unlink(MOUNTER_DIR "/order.txt") == 0);
    assert(catalogLoad(&g_catalog, NULL, &home));
    const uint64_t like_home[] = {own, kart, zed, civ, a, b, noname};
    expectSlots(like_home, 7);
    for (size_t slot = 0; slot < 7; slot++) {
        /* b and noname are in ids.txt but have no tile on HOME yet. */
        assert(g_catalog.tiles[g_catalog.order[slot]].on_home == (slot < 5));
    }

    const size_t game = g_catalog.order[1];
    assert(g_catalog.tiles[game].is_game);
    assert(!catalogSetHidden(&g_catalog, game, true));
    assert(!catalogDelete(&g_catalog, game));
    writeText(MOUNTER_HIDDEN_DIR "/0400c3f00006e000", "");
    assert(catalogLoad(&g_catalog, NULL, &home));
    assert(!g_catalog.tiles[g_catalog.order[1]].hidden);
    assert(unlink(MOUNTER_HIDDEN_DIR "/0400c3f00006e000") == 0);

    /* Turning the order on keeps what HOME shows. */
    assert(catalogSetOrderOptions(&g_catalog, true, true));
    assert(catalogLoad(&g_catalog, NULL, &home));
    expectSlots(like_home, 7);
    assert(catalogMoveTile(&g_catalog, 3, 0) && catalogSaveOrder(&g_catalog));
    expectText(MOUNTER_DIR "/order.txt",
               "# Managed by sw2-home-tiles. One HOME tile per line, in "
               "order. Games are listed by title ID.\n"
               "position=after_recent\n\n"
               "0100c3601518c000\nown.nro\n0400c3f00006e000\nzed.nro\n"
               "a/app.nro\nb/app.nro\nnoname.nro\n");

    /* A removed game keeps its place, and a new one comes first. */
    home = (HomeListing){{zed, civ, own, added}, 4};
    assert(catalogLoad(&g_catalog, NULL, &home));
    const uint64_t changed[] = {added, civ, own, zed, a, b, noname};
    expectSlots(changed, 7);
    assert(catalogSaveOrder(&g_catalog));
    home = (HomeListing){{zed, civ, own, added, kart}, 5};
    assert(catalogLoad(&g_catalog, NULL, &home));
    const uint64_t restored[] = {added, civ, own, kart, zed, a, b, noname};
    expectSlots(restored, 8);

    /* The list of games cannot be read: saving must not lose their places. */
    assert(catalogLoad(&g_catalog, NULL, NULL));
    assert(g_catalog.count == 5 && g_catalog.unmatched_count == 3);
    for (size_t i = 0; i < g_catalog.count; i++) {
        assert(g_catalog.tiles[i].on_home);
    }
    assert(catalogSaveOrder(&g_catalog));
    assert(catalogLoad(&g_catalog, NULL, &home));
    expectSlots(restored, 8);

    /* A list saved before games could be moved. */
    writeText(MOUNTER_DIR "/order.txt", "zed.nro\nown.nro\n");
    assert(catalogLoad(&g_catalog, NULL, &home));
    const uint64_t old[] = {a, b, noname, zed, own, civ, added, kart};
    expectSlots(old, 8);
    printf("[PASS] games: order, absence, new games and refusals\n");
}

static void testReset(void) {
    const uint64_t zed = 0x0400f00000000000;
    const uint64_t own = 0x0400f00000008000;
    const uint64_t kart = 0x0400c3f00006e000;
    const uint64_t civ = 0x0100c3601518c000;
    static HomeListing home;
    home = (HomeListing){{zed, kart, own, civ}, 4};
    writeText(MOUNTER_DIR "/order.txt",
              "position=before\nzed.nro\ngone.nro\n0400c3f00006e000\n"
              "own.nro\na/app.nro\nb/app.nro\nnoname.nro\n"
              "0100c3601518c000\n");
    assert(catalogLoad(&g_catalog, NULL, &home) && g_catalog.count == 7);
    static uint32_t last_played[CATALOG_MAX_TILES];
    for (size_t i = 0; i < g_catalog.count; i++) {
        const uint64_t id = g_catalog.tiles[i].title_id;
        last_played[i] = id == civ ? 9 : id == own ? 30 : 0;
    }

    /* A folder in place of the file makes the first write fail. */
    assert(mkdir(TILE_ORDER_ONCE_PATH, 0700) == 0);
    assert(!catalogResetOrder(&g_catalog, last_played));
    assert(g_catalog.order_enabled && g_catalog.unmatched_count == 1 &&
           access(MOUNTER_DIR "/order.txt", F_OK) == 0);
    assert(rmdir(TILE_ORDER_ONCE_PATH) == 0);

    assert(catalogResetOrder(&g_catalog, last_played));
    const uint64_t a = 0x0400f00000002000;
    const uint64_t b = 0x0400f00000004000;
    const uint64_t noname = 0x0400f0000000a000;
    const uint64_t sorted[] = {own, civ, zed, kart, a, b, noname};
    expectSlots(sorted, 7);
    assert(!g_catalog.order_enabled && g_catalog.recent_first &&
           g_catalog.unmatched_count == 0);
    expectText(TILE_ORDER_ONCE_PATH,
               "0400f00000008000\n0100c3601518c000\n0400f00000000000\n"
               "0400c3f00006e000\n0400f00000002000\n0400f00000004000\n"
               "0400f0000000a000\n");
    assert(access(MOUNTER_DIR "/order.txt", F_OK) != 0);
    assert(unlink(TILE_ORDER_ONCE_PATH) == 0);
    printf("[PASS] reset: last played first, failure and forgotten list\n");
}

static void testDelete(void) {
    assert(mkdir("switch/keep", 0700) == 0 && mkdir("switch/solo", 0700) == 0);
    writeText(MOUNTER_IDS_PATH,
              "0400f00000000000\t/switch/zed.nro\tZed\t\n"
              "0400f00000002000\t/switch/keep/keep.nro\tKeep\t\n"
              "0400f00000004000\t/switch/solo/solo.nro\tSolo\t\n"
              "0400f00000006000\t/switch/own.nro\tManager\t\n"
              "0400f00000008000\t/outside.nro\tOutside\t\n");
    writeText("switch/keep/keep.nro", "x");
    writeText("switch/keep/save.dat", "x");
    writeText("switch/solo/solo.nro", "x");
    writeText("outside.nro", "x");
    assert(catalogLoad(&g_catalog, "sdmc:/switch/own.nro", NULL));
    assert(g_catalog.count == 5);

    assert(!catalogDelete(&g_catalog, g_catalog.count));
    assert(!catalogDelete(&g_catalog, indexOf("/switch/own.nro")));
    assert(!catalogDelete(&g_catalog, indexOf("/outside.nro")));
    assert(access("switch/own.nro", F_OK) == 0);
    assert(access("outside.nro", F_OK) == 0);

    /* A file that cannot be deleted leaves the tile and its state. */
    const char* marker = MOUNTER_HIDDEN_DIR "/0400f00000000000";
    assert(setHidden("/switch/zed.nro", true));
    assert(unlink("switch/zed.nro") == 0 && mkdir("switch/zed.nro", 0700) == 0);
    assert(!catalogDelete(&g_catalog, indexOf("/switch/zed.nro")));
    assert(g_catalog.count == 5 && access(marker, F_OK) == 0);
    assert(rmdir("switch/zed.nro") == 0);
    writeText("switch/zed.nro", "x");

    /* The order keeps naming the remaining tiles. */
    assert(catalogMoveTile(&g_catalog, indexOf("/switch/zed.nro"), 0));
    assert(catalogDelete(&g_catalog, indexOf("/switch/zed.nro")));
    assert(access("switch/zed.nro", F_OK) != 0 && access(marker, F_OK) != 0);
    assert(g_catalog.count == 4);
    const char* left[] = {"/switch/keep/keep.nro", "/switch/own.nro",
                          "/outside.nro", "/switch/solo/solo.nro"};
    for (size_t i = 0; i < 4; i++) {
        assert(strcmp(g_catalog.tiles[i].path, left[i]) == 0);
    }
    const size_t slots[] = {0, 1, 2, 3};
    for (size_t i = 0; i < 4; i++) {
        assert(g_catalog.order[i] == slots[i]);
    }
    printf("[PASS] delete: refusals, failure, hidden marker and order\n");

    /* An absent entry survives the tile it followed. */
    writeText(MOUNTER_DIR "/order.txt",
              "own.nro\nkeep.nro\n0100000000001000\nsolo.nro\n");
    assert(catalogLoad(&g_catalog, NULL, NULL) && g_catalog.count == 4);

    assert(catalogDelete(&g_catalog, indexOf("/switch/keep/keep.nro")));
    assert(access("switch/keep/keep.nro", F_OK) != 0);
    assert(access("switch/keep/save.dat", F_OK) == 0);
    assert(g_catalog.unmatched_count == 1 &&
           g_catalog.unmatched_after[0] == indexOf("/switch/own.nro"));
    assert(catalogDelete(&g_catalog, indexOf("/switch/solo/solo.nro")));
    assert(access("switch/solo", F_OK) != 0);
    assert(catalogLoad(&g_catalog, NULL, NULL) && g_catalog.count == 2);
    printf("[PASS] delete: other files stay, an empty folder goes\n");

    /* Removed by another program since the list was read. */
    assert(unlink("switch/own.nro") == 0);
    assert(catalogDelete(&g_catalog, indexOf("/switch/own.nro")));
    assert(g_catalog.count == 1 && g_catalog.order[0] == 0);
    printf("[PASS] delete: a missing file counts as deleted\n");
}

static void testBypassUser(void) {
    assert(catalogLoad(&g_catalog, NULL, NULL) && g_catalog.bypass_user);
    assert(catalogSetBypassUser(&g_catalog, false) && !g_catalog.bypass_user);
    assert(access(MOUNTER_ASK_USER_PATH, F_OK) == 0);
    assert(catalogLoad(&g_catalog, NULL, NULL) && !g_catalog.bypass_user);
    assert(catalogSetBypassUser(&g_catalog, true) && g_catalog.bypass_user);
    assert(catalogSetBypassUser(&g_catalog, true)); // Already on.
    assert(access(MOUNTER_ASK_USER_PATH, F_OK) != 0);
}

int main(void) {
    char root[] = "/tmp/home-tiles-manager.XXXXXX";
    assert(mkdtemp(root) && chdir(root) == 0);
    const char* folders[] = {"switch", "switch/a", "switch/b",
                             "." MOUNTER_HOME_PATH, CONFIG};
    for (size_t i = 0; i < sizeof(folders) / sizeof(folders[0]); i++) {
        assert(mkdir(folders[i], 0700) == 0);
    }
    testList();
    testMarker();
    testHiddenList();
    testSharedName();
    testFailures();
    testOrder();
    testGames();
    testReset();
    testDelete();
    testBypassUser();
    return 0;
}
