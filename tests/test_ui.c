#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "manager/ui.h"

static Catalog g_catalog;
static Ui g_ui;

/* Tile i starts in slot i of the order. */
static void reset(size_t count) {
    memset(&g_catalog, 0, sizeof(g_catalog));
    g_catalog.count = count;
    for (size_t i = 0; i < count; i++) {
        g_catalog.order[i] = i;
    }
    g_ui = (Ui){.catalog = &g_catalog};
}

static void expectOrder(const size_t* tiles, size_t count) {
    assert(memcmp(g_catalog.order, tiles, count * sizeof(tiles[0])) == 0);
}

static void testHiddenLast(void) {
    reset(5);
    g_catalog.tiles[1].hidden = true;
    g_catalog.tiles[3].hidden = true;
    const size_t shown[] = {0, 2, 4, 1, 3};
    for (size_t slot = 0; slot < 5; slot++) {
        assert(uiTileAt(&g_ui, slot) == shown[slot]);
    }
    assert(uiTileAt(&g_ui, 5) == CATALOG_NO_TILE);
    uiSelectTile(&g_ui, 3);
    assert(g_ui.selected == 4 && uiCurrentTile(&g_ui) == &g_catalog.tiles[3]);
    uiStartMove(&g_ui);
    assert(!g_ui.moving);
    g_catalog.tiles[3].hidden = false;
    uiSelectTile(&g_ui, 3);
    assert(g_ui.selected == 2); // Back at its place.
    printf("[PASS] hidden tiles are last and keep their place\n");
}

static void testMove(void) {
    reset(5);
    g_catalog.tiles[1].hidden = true;
    const size_t original[] = {0, 1, 2, 3, 4};
    uiStartMove(&g_ui);
    assert(g_ui.moving && !uiHasMoved(&g_ui));
    uiMoveGrabbed(&g_ui, &g_catalog, 1, 0);
    const size_t passed_hidden[] = {1, 2, 0, 3, 4};
    expectOrder(passed_hidden, 5);
    assert(g_ui.selected == 1 && uiHasMoved(&g_ui));
    uiMoveGrabbedToEdge(&g_ui, &g_catalog, true);
    assert(g_ui.selected == 3 && uiTileAt(&g_ui, 3) == 0);
    /* The hidden tile is not a destination. */
    uiMoveGrabbed(&g_ui, &g_catalog, 1, 0);
    assert(g_ui.selected == 3);
    uiCancelMove(&g_ui, &g_catalog);
    expectOrder(original, 5);
    assert(!g_ui.moving && g_ui.selected == 0);

    uiSelectTile(&g_ui, 4);
    uiStartMove(&g_ui);
    uiMoveGrabbedToEdge(&g_ui, &g_catalog, false);
    const size_t first[] = {4, 0, 1, 2, 3};
    expectOrder(first, 5);
    uiStopMove(&g_ui);
    assert(g_ui.selected == 0 && !g_ui.moving);
    printf("[PASS] move: hidden tiles, edges and cancel\n");
}

static void testPages(void) {
    reset(27);
    uiMove(&g_ui, 2, 0);
    uiMovePage(&g_ui, 1);
    assert(g_ui.selected == 14 && g_ui.first_row == 1);
    uiMovePage(&g_ui, 1);
    assert(g_ui.selected == 26 && g_ui.first_row == 3);
    uiMovePage(&g_ui, 1);
    assert(g_ui.selected == 26);
    size_t first = 0;
    size_t end = 0;
    uiVisibleSlots(&g_ui, &first, &end);
    assert(first == 18 && end == 27);
    uiMovePage(&g_ui, -1);
    uiMovePage(&g_ui, -1);
    uiMovePage(&g_ui, -1);
    assert(g_ui.selected == 2 && g_ui.first_row == 0);
    reset(0);
    uiMovePage(&g_ui, 1);
    uiStartMove(&g_ui);
    assert(!g_ui.moving && !uiCurrentTile(&g_ui));
    printf("[PASS] pages and empty grid\n");
}

static void testSettings(void) {
    Ui ui = {.catalog = &g_catalog, .setting = UI_SETTING_BYPASS_USER};
    assert(uiCanChangeSetting(&ui));
    ui.single_user = true;
    assert(!uiCanChangeSetting(&ui));
    ui.setting = UI_SETTING_ORDER;
    assert(uiCanChangeSetting(&ui));
    ui.setting = UI_SETTING_RECENT;
    g_catalog.order_enabled = false;
    assert(!uiCanChangeSetting(&ui));
    g_catalog.order_enabled = true;
    assert(uiCanChangeSetting(&ui));
}

int main(void) {
    testHiddenLast();
    testMove();
    testPages();
    testSettings();
    return 0;
}
