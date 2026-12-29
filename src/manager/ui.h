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
} Ui;

/* Adds a font, whose data must stay valid. A character comes from the first
 * font that has it. */
bool uiAddFont(const uint8_t* data);

/* Moves the selection and scrolls to it. Stops at the edges of the grid. */
void uiMove(Ui* ui, int columns, int rows);

/* Draws everything, as opaque RGBA8 pixels stored row by row. */
void uiDraw(const Ui* ui, uint32_t* pixels, size_t stride_px);
