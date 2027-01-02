#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "manager/catalog.h"

/* The screen of the app. Uses no console API, so that `make manager-preview`
 * can draw it on a PC. */

#define UI_WIDTH_PX 1280
#define UI_HEIGHT_PX 720

typedef enum {
    UI_DIALOG_NONE,
    UI_DIALOG_SETTINGS,
    UI_DIALOG_RESET,  /* Asks before resetting the order. */
    UI_DIALOG_DELETE, /* Asks before deleting the selected app. */
} UiDialog;

typedef enum {
    UI_SETTING_ORDER,
    UI_SETTING_RECENT,
    UI_SETTING_RESET,
    UI_SETTING_BYPASS_USER,
    UI_SETTING_COUNT,
} UiSetting;

/* The Switch 2 donor that the plugin needs to create tiles. */
typedef enum {
    UI_DONOR_UNKNOWN, /* Not shown. */
    UI_DONOR_READY,
    UI_DONOR_MISSING,
} UiDonor;

/* The grid shows the tiles in catalog order, then the hidden ones. Its slots
 * therefore differ from those of catalog->order. */
typedef struct {
    const Catalog* catalog;
    size_t selected;     /* A slot of the grid. */
    size_t first_row;    /* The first of the two rows on screen. */
    const char* message; /* With the details of the selected tile, or NULL. */
    const char* version; /* Of this build, in the top right corner, or NULL. */
    UiDonor donor;
    bool moving;         /* The selected tile is being moved. */
    size_t move_origin;  /* Slot in catalog->order before the move. */
    UiDialog dialog;
    UiSetting setting;   /* The selected line of the settings. */
    bool single_user;    /* The plugin then never bypasses the selection. */
    const char* update_tag; /* A newer release that R installs, or NULL. */
    const char* busy;       /* Over the screen while nothing answers, or NULL. */
} Ui;

/* Adds a font, whose data must stay valid. A character comes from the first
 * font that has it. */
bool uiAddFont(const uint8_t* data);

/* Moves the selection and scrolls to it. Stops at the edges of the grid. */
void uiMove(Ui* ui, int columns, int rows);

/* Moves the selection one screen up (-1) or down (1). */
void uiMovePage(Ui* ui, int direction);
void uiSelectTile(Ui* ui, size_t tile_index);

/* Direct tile movement, among the tiles that are not hidden. Moving changes
 * catalog->order immediately; canceling restores it. */
void uiStartMove(Ui* ui);
void uiMoveGrabbed(Ui* ui, Catalog* catalog, int columns, int rows);
void uiMoveGrabbedToEdge(Ui* ui, Catalog* catalog, bool end);
bool uiHasMoved(const Ui* ui);
void uiStopMove(Ui* ui);
void uiCancelMove(Ui* ui, Catalog* catalog);
const Tile* uiCurrentTile(const Ui* ui);

/* The grid slots on screen, from *first up to but not including *end. */
void uiVisibleSlots(const Ui* ui, size_t* first, size_t* end);
/* Index in catalog->tiles of the tile at a grid slot, or CATALOG_NO_TILE. */
size_t uiTileAt(const Ui* ui, size_t slot);

/* Keeps the selection and the scroll on the grid after a tile leaves the
 * catalog. */
void uiTileRemoved(Ui* ui);

/* False when the selected setting has no effect and A must not change it. */
bool uiCanChangeSetting(const Ui* ui);

/* Draws everything, as opaque RGBA8 pixels stored row by row. */
void uiDraw(const Ui* ui, uint32_t* pixels, size_t stride_px);
