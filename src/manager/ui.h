#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "manager/catalog.h"

/* The screen of the app. Uses no console API, so that `make manager-preview`
 * can draw it on a PC. */

#define UI_WIDTH_PX 1280
#define UI_HEIGHT_PX 720

typedef struct {
    const Catalog* catalog;
    size_t selected;
    size_t first_row;    /* The first of the two rows on screen. */
    const char* message; /* At the bottom of the screen, or NULL. */
    const char* version; /* Of this build, in the top right corner, or NULL. */
    bool moving;         /* The selected tile is being moved. */
    size_t move_origin;  /* Display slot before the tile was grabbed. */
    bool confirming_delete; /* Asks before deleting the selected app. */
    const char* update_tag; /* A newer release that R installs, or NULL. */
    const char* busy;       /* Over the screen while nothing answers, or NULL. */
} Ui;

/* Adds a font, whose data must stay valid. A character comes from the first
 * font that has it. */
bool uiAddFont(const uint8_t* data);

/* Moves the selection and scrolls to it. Stops at the edges of the grid. */
void uiMove(Ui* ui, int columns, int rows);

/* Direct tile movement. Moving changes catalog->order immediately; canceling
 * puts the tile back at the slot where it was grabbed. */
void uiStartMove(Ui* ui);
void uiMoveGrabbed(Ui* ui, Catalog* catalog, int columns, int rows);
void uiStopMove(Ui* ui);
void uiCancelMove(Ui* ui, Catalog* catalog);
const Tile* uiCurrentTile(const Ui* ui);

/* Keeps the selection and the scroll on the grid after a tile leaves the
 * catalog. */
void uiTileRemoved(Ui* ui);

/* Draws everything, as opaque RGBA8 pixels stored row by row. */
void uiDraw(const Ui* ui, uint32_t* pixels, size_t stride_px);
