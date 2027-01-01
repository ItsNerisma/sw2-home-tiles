#define _DEFAULT_SOURCE

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "shared/tile_order.h"

static void writeText(const char* path, const char* text) {
    FILE* file = fopen(path, "wb");
    assert(file && fputs(text, file) >= 0 && fclose(file) == 0);
}

static void expectText(const char* path, const char* expected) {
    char text[1024] = {0};
    FILE* file = fopen(path, "rb");
    assert(file);
    const size_t length = fread(text, 1, sizeof(text) - 1, file);
    assert(fclose(file) == 0);
    assert(length == strlen(expected) && strcmp(text, expected) == 0);
}

static bool matchesPath(const char* entry, const char* path) {
    return tileOrderMatches(entry, &(TileOrderItem){.path = path});
}

static int findPath(const TileOrder* order, const char* path) {
    return tileOrderFindEntry(order, &(TileOrderItem){.path = path});
}

static void testParse(void) {
    static TileOrder order;
    assert(tileOrderLoad(&order, "missing.txt") == TILE_ORDER_LOAD_MISSING);
    assert(order.count == 0);

    writeText("order.txt",
              "\xef\xbb\xbf# comment\r\n"
              "position = Before\r\n"
              "\r\n"
              "  app.nro  \r\n"
              "APP.NRO\n"
              "a/app.nro\n"
              "  # another comment\n"
              "folder/other.NRO");
    assert(tileOrderLoad(&order, "order.txt") == TILE_ORDER_LOAD_OK);
    assert(order.count == 3 && !order.disabled && !order.recent_first);
    assert(strcmp(order.entries[0].entry, "app.nro") == 0);
    assert(strcmp(order.entries[1].entry, "a/app.nro") == 0);
    assert(strcmp(order.entries[2].entry, "folder/other.NRO") == 0);

    assert(matchesPath("APP.nro", "/switch/x/app.nro"));
    assert(!matchesPath("app.nro", "/switch/a/other.nro"));
    assert(matchesPath("a/app.nro", "/switch/A/APP.nro"));
    assert(matchesPath("/switch/a/app.nro", "/switch/a/app.nro"));
    assert(matchesPath("sdmc:/switch/a/app.nro", "/switch/a/app.nro"));
    assert(!matchesPath("b/app.nro", "/switch/a/app.nro"));
    assert(findPath(&order, "/switch/a/app.nro") == 0);
    assert(findPath(&order, "/switch/x/app.nro") == 0);
    assert(findPath(&order, "/switch/folder/other.NRO") == 2);
    assert(findPath(&order, "/switch/none.nro") == -1);

    writeText("order.txt", "enabled = Off\napp.nro\n");
    assert(tileOrderLoad(&order, "order.txt") == TILE_ORDER_LOAD_OK);
    assert(order.disabled && order.recent_first && order.count == 1);
    writeText("order.txt", "enabled=maybe\n");
    assert(tileOrderLoad(&order, "order.txt") == TILE_ORDER_LOAD_INVALID);
    writeText("bad-position.txt", "position=after\napp.nro\n");
    assert(tileOrderLoad(&order, "bad-position.txt") ==
           TILE_ORDER_LOAD_INVALID);
    assert(order.count == 0);

    char overlong[NRO_TITLE_PATH_MAX + 2];
    memset(overlong, 'a', sizeof(overlong) - 2);
    overlong[sizeof(overlong) - 2] = '\n';
    overlong[sizeof(overlong) - 1] = '\0';
    writeText("overlong.txt", overlong);
    assert(tileOrderLoad(&order, "overlong.txt") == TILE_ORDER_LOAD_INVALID);
    printf("[PASS] order.txt parsing and path matching\n");
}

static void testDesired(void) {
    static TileOrder order;
    order.count = 2;
    strcpy(order.entries[0].entry, "a.nro");
    strcpy(order.entries[1].entry, "b.nro");
    const TileOrderItem items[] = {
        {.title_id = 3, .path = "/switch/z.nro"},
        {.title_id = 2, .path = "/switch/b.nro"},
        {.title_id = 1, .path = "/switch/a.nro"},
        {.title_id = 4, .path = "/switch/new-b.nro"},
        {.title_id = 5, .path = "/switch/new-a.nro"},
    };
    size_t indices[5];
    assert(tileOrderSort(&order, items, 5, indices));
    const uint64_t expected[] = {5, 4, 3, 1, 2};
    for (size_t i = 0; i < 5; i++) {
        assert(items[indices[i]].title_id == expected[i]);
    }
    assert(!tileOrderSort(&order, items, TILE_ORDER_MAX_ITEMS + 1u, indices));
    printf("[PASS] new homebrews first, then listed order\n");
}

static void testGames(void) {
    static TileOrder order;
    writeText("games.txt", "a.nro\n0100C3601518C000\nb.nro\n0100000000001000\n");
    assert(tileOrderLoad(&order, "games.txt") == TILE_ORDER_LOAD_OK);
    assert(order.count == 4 && order.has_games);
    const TileOrderItem items[] = {
        {.title_id = 0x0100000000001000},
        {.title_id = 0x0100000000009000},
        {.title_id = 1, .path = "/switch/b.nro"},
        {.title_id = 0x0100c3601518c000},
        {.title_id = 0x0100000000005000},
        {.title_id = 2, .path = "/switch/a.nro"},
        {.title_id = 3, .path = "/switch/new.nro"},
    };
    size_t indices[7];
    assert(tileOrderSort(&order, items, 7, indices));
    /* New homebrew, new games by title ID, then the file. */
    const size_t expected[] = {6, 4, 1, 5, 3, 2, 0};
    for (size_t i = 0; i < 7; i++) {
        assert(indices[i] == expected[i]);
    }
    // Only a whole title ID names a game.
    assert(!tileOrderMatches("0100c3601518c00", &items[3]));
    assert(!tileOrderMatches("a.nro", &items[3]));
    writeText("games.txt", "a.nro\n0100c3601518c000.nro\n");
    assert(tileOrderLoad(&order, "games.txt") == TILE_ORDER_LOAD_OK);
    assert(!order.has_games);
    printf("[PASS] games and homebrews share one list\n");
}

static void testTouches(void) {
    size_t count = 0;
    const uint32_t mixed[] = {2, 4, 1, 3};
    assert(tileOrderPlanTouches(mixed, 4, &count) && count == 2);
    const uint32_t same[] = {1, 2, 3, 4};
    assert(tileOrderPlanTouches(same, 4, &count) && count == 0);
    const uint32_t front[] = {4, 1, 2, 3};
    assert(tileOrderPlanTouches(front, 4, &count) && count == 1);
    const uint32_t game_first[] = {5, 2, 3, 4};
    assert(tileOrderPlanTouches(game_first, 4, &count) && count == 4);
    // Only the first desired tile is behind a game, so one move suffices.
    const uint32_t interleaved[] = {5000, 1, 2, 3};
    assert(tileOrderPlanTouches(interleaved, 4, &count) && count == 1);
    const uint32_t missing[] = {1, 2, 3, 0};
    assert(!tileOrderPlanTouches(missing, 4, &count));
    const uint32_t duplicate[] = {1, 2, 3, 3};
    assert(!tileOrderPlanTouches(duplicate, 4, &count));
    printf("[PASS] minimal move-to-front plans\n");
}

static void testSave(void) {
    static TileOrder order;
    order.count = 2;
    strcpy(order.entries[0].entry, "a/app.nro");
    strcpy(order.entries[1].entry, "b.nro");
    assert(tileOrderSave(&order, "saved.txt", "saved.tmp"));
    expectText("saved.txt",
               "# Managed by sw2-home-tiles. One HOME tile per line, in "
               "order. Games are listed by title ID.\n"
               "position=before\n\n"
               "a/app.nro\nb.nro\n");
    static TileOrder read;
    assert(tileOrderLoad(&read, "saved.txt") == TILE_ORDER_LOAD_OK);
    assert(read.count == 2 && strcmp(read.entries[0].entry, "a/app.nro") == 0 &&
           strcmp(read.entries[1].entry, "b.nro") == 0);
    printf("[PASS] order.txt save and reload\n");
}

int main(void) {
    char root[] = "/tmp/home-tiles-order.XXXXXX";
    assert(mkdtemp(root) && chdir(root) == 0);
    testParse();
    testDesired();
    testGames();
    testTouches();
    testSave();
    return 0;
}
