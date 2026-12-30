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

    assert(tileOrderMatchesPath("APP.nro", "/switch/x/app.nro"));
    assert(!tileOrderMatchesPath("app.nro", "/switch/a/other.nro"));
    assert(tileOrderMatchesPath("a/app.nro", "/switch/A/APP.nro"));
    assert(tileOrderMatchesPath("/switch/a/app.nro", "/switch/a/app.nro"));
    assert(tileOrderMatchesPath("sdmc:/switch/a/app.nro",
                                "/switch/a/app.nro"));
    assert(!tileOrderMatchesPath("b/app.nro", "/switch/a/app.nro"));
    assert(tileOrderFindEntry(&order, "/switch/a/app.nro") == 0);
    assert(tileOrderFindEntry(&order, "/switch/x/app.nro") == 0);
    assert(tileOrderFindEntry(&order, "/switch/folder/other.NRO") == 2);
    assert(tileOrderFindEntry(&order, "/switch/none.nro") == -1);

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
    uint64_t ids[TILE_ORDER_MAX_ENTRIES];
    size_t count = 0;
    assert(tileOrderBuildDesired(&order, items, 5, ids, TILE_ORDER_MAX_ENTRIES,
                                 &count));
    assert(count == 5);
    const uint64_t expected[] = {5, 4, 3, 1, 2};
    for (size_t i = 0; i < count; i++) {
        assert(ids[i] == expected[i]);
    }
    printf("[PASS] new homebrews first, then listed order\n");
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
               "# Managed by sw2-home-tiles. Each line is a homebrew before "
               "the games.\n"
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
    testTouches();
    testSave();
    return 0;
}
