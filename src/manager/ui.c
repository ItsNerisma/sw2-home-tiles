#include "manager/ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>

#include "manager/icons.h"

#define MAX_FONTS 6u

/* Layout, in pixels */

#define MARGIN 60
#define CONTENT_WIDTH (UI_WIDTH_PX - 2 * MARGIN)
#define HEADER_MIDDLE 43
#define HEADER_LINE_TOP 80
#define FOOTER_LINE_TOP 648
#define FOOTER_MIDDLE 685
#define SWITCH_WIDTH 44
#define SHOULDER_WIDTH 38
#define SHOULDER_HEIGHT 24
#define SHOULDER_CORNER 6
#define SHOULDER_OUTER_CORNER 14
/* One screen holds the 12 tiles of the HOME row. */
#define COLUMN_COUNT 6
#define ROW_COUNT 2
#define HOME_ROW_TILES 12u
#define GRID_LEFT 64
#define GRID_TOP 110
#define COLUMN_PITCH 200
#define ROW_PITCH 204
#define ROW_LIMIT_HEIGHT 26
#define NAME_WIDTH (ICON_SIZE_PX + 34)
#define FRAME_GAP 4
#define FRAME_THICKNESS 4
/* In proportion to the icons of HOME. */
#define ICON_CORNER 11
#define SCROLL_LEFT 1238
#define SCROLL_HEIGHT (ROW_COUNT * ROW_PITCH - 14)
#define DETAILS_TOP 546
#define DETAILS_HEIGHT 84
#define DETAILS_PADDING 24
#define PANEL_CORNER 12
#define DIALOG_WIDTH 820
#define DIALOG_HEIGHT 270
#define DIALOG_PADDING 40
#define DIALOG_CORNER 16
#define SETTING_PITCH 100
#define SETTING_HEIGHT 90
#define SETTINGS_HEIGHT (84 + UI_SETTING_COUNT * SETTING_PITCH + 66)
#define BUSY_HEIGHT 150

/* The plugin only searches while no application runs, this one included. */
#define NO_DONOR_HELP \
    "New tiles need a native Switch 2 game once (Switch 2 Editions may not " \
    "work). Add one, close this app and wait on HOME."

/* 0xRRGGBB */

#define BACKGROUND 0x2D2D2D
#define LINE 0x555555
#define PANEL 0x383838
#define TEXT 0xFFFFFF
#define DIM_TEXT 0x999999
#define ACCENT 0x19D3E0
#define MOVING 0xFFD45C
#define DANGER 0xFF6B6B

typedef struct {
    uint32_t* pixels;
    size_t stride_px;
} Canvas;

static size_t itemCount(const Ui* ui) {
    return ui->catalog ? ui->catalog->count : 0;
}

static size_t shownCount(const Ui* ui) {
    size_t shown = 0;
    for (size_t i = 0; i < itemCount(ui); i++) {
        shown += !ui->catalog->tiles[i].hidden;
    }
    return shown;
}

static size_t notCreatedCount(const Ui* ui) {
    size_t missing = 0;
    for (size_t i = 0; i < itemCount(ui); i++) {
        const Tile* tile = &ui->catalog->tiles[i];
        missing += !tile->hidden && !tile->on_home;
    }
    return missing;
}

/* Converts a grid slot, which must hold a tile, to a slot of catalog->order. */
static size_t orderSlot(const Ui* ui, size_t slot) {
    const Catalog* catalog = ui->catalog;
    const size_t shown = shownCount(ui);
    const bool hidden = slot >= shown;
    size_t left = hidden ? slot - shown : slot;
    size_t i = 0;
    while (catalog->tiles[catalog->order[i]].hidden != hidden || left-- > 0) {
        i++;
    }
    return i;
}

size_t uiTileAt(const Ui* ui, size_t slot) {
    return slot < itemCount(ui) ? ui->catalog->order[orderSlot(ui, slot)]
                                : CATALOG_NO_TILE;
}

const Tile* uiCurrentTile(const Ui* ui) {
    const size_t tile = uiTileAt(ui, ui->selected);
    return tile == CATALOG_NO_TILE ? NULL : &ui->catalog->tiles[tile];
}

void uiVisibleSlots(const Ui* ui, size_t* first, size_t* end) {
    const size_t count = itemCount(ui);
    *first = ui->first_row * COLUMN_COUNT;
    *end = *first + ROW_COUNT * COLUMN_COUNT;
    if (*end > count) {
        *end = count;
    }
}

static void scrollToSelection(Ui* ui) {
    const size_t row = ui->selected / COLUMN_COUNT;
    if (row < ui->first_row) {
        ui->first_row = row;
    } else if (row >= ui->first_row + ROW_COUNT) {
        ui->first_row = row - ROW_COUNT + 1;
    }
}

static bool gridTarget(size_t count, size_t selected, int columns, int rows,
                       size_t* out) {
    if (count == 0) {
        return false;
    }
    const int row = (int)(selected / COLUMN_COUNT);
    const int column = (int)(selected % COLUMN_COUNT) + columns;
    const int last_row = (int)((count - 1) / COLUMN_COUNT);
    if (column < 0 || column >= COLUMN_COUNT || row + rows < 0 ||
        row + rows > last_row) {
        return false;
    }
    size_t target = (size_t)((row + rows) * COLUMN_COUNT + column);
    if (target >= count) {
        /* The last row can be shorter than the one above. */
        target = count - 1;
    }
    *out = target;
    return true;
}

void uiMove(Ui* ui, int columns, int rows) {
    const size_t count = itemCount(ui);
    size_t target = 0;
    if (!gridTarget(count, ui->selected, columns, rows, &target)) {
        return;
    }
    ui->selected = target;
    scrollToSelection(ui);
}

void uiMovePage(Ui* ui, int direction) {
    const size_t count = itemCount(ui);
    if (count == 0) {
        return;
    }
    const int row = (int)(ui->selected / COLUMN_COUNT);
    const int last_row = (int)((count - 1) / COLUMN_COUNT);
    int target = row + direction * ROW_COUNT;
    target = target < 0 ? 0 : target > last_row ? last_row : target;
    uiMove(ui, 0, target - row);
}

void uiSelectTile(Ui* ui, size_t tile_index) {
    for (size_t slot = 0; slot < itemCount(ui); slot++) {
        if (uiTileAt(ui, slot) == tile_index) {
            ui->selected = slot;
            scrollToSelection(ui);
            return;
        }
    }
}

void uiStartMove(Ui* ui) {
    if (ui->selected < shownCount(ui)) {
        ui->moving = true;
        ui->move_origin = orderSlot(ui, ui->selected);
    }
}

static void placeGrabbed(Ui* ui, Catalog* catalog, size_t target) {
    if (catalogMoveTile(catalog, orderSlot(ui, ui->selected),
                        orderSlot(ui, target))) {
        ui->selected = target;
        scrollToSelection(ui);
    }
}

void uiMoveGrabbed(Ui* ui, Catalog* catalog, int columns, int rows) {
    size_t target = 0;
    if (ui->moving &&
        gridTarget(shownCount(ui), ui->selected, columns, rows, &target)) {
        placeGrabbed(ui, catalog, target);
    }
}

void uiMoveGrabbedToEdge(Ui* ui, Catalog* catalog, bool end) {
    if (ui->moving) {
        placeGrabbed(ui, catalog, end ? shownCount(ui) - 1 : 0);
    }
}

bool uiHasMoved(const Ui* ui) {
    return ui->moving && orderSlot(ui, ui->selected) != ui->move_origin;
}

void uiStopMove(Ui* ui) {
    ui->moving = false;
}

void uiCancelMove(Ui* ui, Catalog* catalog) {
    if (!ui->moving) {
        return;
    }
    const size_t tile = uiTileAt(ui, ui->selected);
    if (catalogMoveTile(catalog, orderSlot(ui, ui->selected),
                        ui->move_origin)) {
        uiSelectTile(ui, tile);
    }
    ui->moving = false;
}

void uiTileRemoved(Ui* ui) {
    const size_t count = itemCount(ui);
    if (count == 0) {
        ui->selected = 0;
        ui->first_row = 0;
        return;
    }
    if (ui->selected >= count) {
        ui->selected = count - 1;
    }
    const size_t rows = (count - 1) / COLUMN_COUNT + 1;
    const size_t last_first_row = rows > ROW_COUNT ? rows - ROW_COUNT : 0;
    if (ui->first_row > last_first_row) {
        ui->first_row = last_first_row;
    }
    scrollToSelection(ui);
}

/* Shapes */

static void blend(const Canvas* canvas, int x, int y, uint32_t rgb,
                  float coverage) {
    if (x < 0 || y < 0 || x >= UI_WIDTH_PX || y >= UI_HEIGHT_PX ||
        coverage <= 0) {
        return;
    }
    uint8_t* pixel =
        (uint8_t*)&canvas->pixels[(size_t)y * canvas->stride_px + (size_t)x];
    for (int i = 0; i < 3; i++) {
        const float target = (float)(rgb >> (16 - 8 * i) & 0xFF);
        pixel[i] = (uint8_t)((float)pixel[i] +
                             (target - (float)pixel[i]) * coverage + 0.5f);
    }
}

/* The box must be inside the screen. */
static void drawBox(const Canvas* canvas, int left, int top, int width,
                    int height, uint32_t rgb) {
    uint32_t color = 0;
    const uint8_t bytes[4] = {(uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8),
                              (uint8_t)rgb, 0xFF};
    memcpy(&color, bytes, sizeof(color));
    for (int y = top; y < top + height; y++) {
        uint32_t* row = canvas->pixels + (size_t)y * canvas->stride_px;
        for (int x = left; x < left + width; x++) {
            row[x] = color;
        }
    }
}

static void dimScreen(const Canvas* canvas) {
    for (int y = 0; y < UI_HEIGHT_PX; y++) {
        uint32_t* row = canvas->pixels + (size_t)y * canvas->stride_px;
        for (int x = 0; x < UI_WIDTH_PX; x++) {
            /* Halves each color byte; the alpha byte, last, stays opaque. */
            row[x] = (row[x] >> 1 & 0x007F7F7Fu) | 0xFF000000u;
        }
    }
}

static void drawDisc(const Canvas* canvas, int center_x, int center_y,
                     int radius, uint32_t rgb) {
    for (int y = -radius; y < radius; y++) {
        for (int x = -radius; x < radius; x++) {
            const float distance = hypotf((float)x + 0.5f, (float)y + 0.5f);
            blend(canvas, center_x + x, center_y + y, rgb,
                  fminf(fmaxf((float)radius + 0.5f - distance, 0), 1));
        }
    }
}

/* The shape of a shoulder button: low, with a rounder top corner on its outer
 * side. A disc would read as a stick. */
static void drawShoulder(const Canvas* canvas, int left, int top,
                         bool outer_right, uint32_t rgb) {
    for (int y = 0; y < SHOULDER_HEIGHT; y++) {
        for (int x = 0; x < SHOULDER_WIDTH; x++) {
            const float px = (float)x + 0.5f;
            const float py = (float)y + 0.5f;
            const bool right = px > SHOULDER_WIDTH / 2.0f;
            const bool upper = py < SHOULDER_HEIGHT / 2.0f;
            const float radius =
                right == outer_right && upper ? SHOULDER_OUTER_CORNER
                                              : SHOULDER_CORNER;
            /* How far the pixel is past the center of its corner. */
            const float dx = radius - (right ? SHOULDER_WIDTH - px : px);
            const float dy = radius - (upper ? py : SHOULDER_HEIGHT - py);
            const float distance = hypotf(fmaxf(dx, 0), fmaxf(dy, 0));
            blend(canvas, left + x, top + y, rgb,
                  fminf(fmaxf(radius + 0.5f - distance, 0), 1));
        }
    }
}

/* How much of the pixel at (x, y) is inside a box with round corners. */
static float boxCoverage(int x, int y, int width, int height, int corner) {
    const float middle_x = (float)width / 2;
    const float middle_y = (float)height / 2;
    const float dx =
        fabsf((float)x + 0.5f - middle_x) - (middle_x - (float)corner);
    const float dy =
        fabsf((float)y + 0.5f - middle_y) - (middle_y - (float)corner);
    const float distance = hypotf(fmaxf(dx, 0), fmaxf(dy, 0));
    return fminf(fmaxf((float)corner + 0.5f - distance, 0), 1);
}

static void drawRoundBox(const Canvas* canvas, int left, int top, int width,
                         int height, int corner, uint32_t rgb) {
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            blend(canvas, left + x, top + y, rgb,
                  boxCoverage(x, y, width, height, corner));
        }
    }
}

/* Around an icon, with a gap. */
static void drawFrame(const Canvas* canvas, int left, int top, uint32_t rgb) {
    const int inset = FRAME_GAP + FRAME_THICKNESS;
    const int outer = ICON_SIZE_PX + 2 * inset;
    const int inner = ICON_SIZE_PX + 2 * FRAME_GAP;
    for (int y = 0; y < outer; y++) {
        for (int x = 0; x < outer; x++) {
            const float hole =
                boxCoverage(x - FRAME_THICKNESS, y - FRAME_THICKNESS, inner,
                            inner, ICON_CORNER + FRAME_GAP);
            blend(canvas, left - inset + x, top - inset + y, rgb,
                  boxCoverage(x, y, outer, outer, ICON_CORNER + inset) - hole);
        }
    }
}

static void drawIcon(const Canvas* canvas, const uint32_t* icon, int left,
                     int top, bool faded) {
    for (int y = 0; y < ICON_SIZE_PX; y++) {
        for (int x = 0; x < ICON_SIZE_PX; x++) {
            const uint8_t* pixel = (const uint8_t*)&icon[y * ICON_SIZE_PX + x];
            uint32_t rgb = (uint32_t)pixel[0] << 16 | (uint32_t)pixel[1] << 8 |
                           pixel[2];
            if (faded) {
                const uint32_t gray =
                    (pixel[0] * 54u + pixel[1] * 183u + pixel[2] * 19u) >> 8;
                rgb = gray * 0x010101u;
            }
            blend(canvas, left + x, top + y, rgb,
                  boxCoverage(x, y, ICON_SIZE_PX, ICON_SIZE_PX, ICON_CORNER) *
                      (faded ? 0.28f : 1));
        }
    }
}

/* Text */

static stbtt_fontinfo g_fonts[MAX_FONTS];
static size_t g_font_count;

bool uiAddFont(const uint8_t* data) {
    const int offset = stbtt_GetFontOffsetForIndex(data, 0);
    if (g_font_count >= MAX_FONTS || offset < 0 ||
        !stbtt_InitFont(&g_fonts[g_font_count], data, offset)) {
        return false;
    }
    g_font_count++;
    return true;
}

/* Names come from the homebrew files and may not be valid UTF-8. An invalid
 * byte becomes a question mark. */
static int nextCharacter(const char** cursor) {
    const uint8_t* bytes = (const uint8_t*)*cursor;
    const int extra = bytes[0] < 0x80                       ? 0
                      : bytes[0] >= 0xC2 && bytes[0] < 0xE0 ? 1
                      : bytes[0] >= 0xE0 && bytes[0] < 0xF0 ? 2
                      : bytes[0] >= 0xF0 && bytes[0] < 0xF5 ? 3
                                                            : -1;
    int character = extra <= 0 ? bytes[0] : bytes[0] & (0x3F >> extra);
    for (int i = 1; i <= extra; i++) {
        if ((bytes[i] & 0xC0) != 0x80) {
            *cursor += 1;
            return '?';
        }
        character = character << 6 | (bytes[i] & 0x3F);
    }
    *cursor += extra < 0 ? 1 : extra + 1;
    return extra < 0 ? '?' : character;
}

static const stbtt_fontinfo* findFont(int character) {
    for (size_t i = 0; i < g_font_count; i++) {
        if (stbtt_FindGlyphIndex(&g_fonts[i], character) != 0) {
            return &g_fonts[i];
        }
    }
    return &g_fonts[0];
}

static float advanceOf(int character, float size) {
    const stbtt_fontinfo* font = findFont(character);
    int advance = 0, bearing = 0;
    stbtt_GetCodepointHMetrics(font, character, &advance, &bearing);
    return (float)advance * stbtt_ScaleForMappingEmToPixels(font, size);
}

static float measureText(const char* text, float size) {
    float width = 0;
    while (*text != '\0') {
        width += advanceOf(nextCharacter(&text), size);
    }
    return width;
}

/* Draws one line, centered vertically on middle. Returns where it ends. */
static float drawText(const Canvas* canvas, const char* text, float left,
                      int middle, float size, uint32_t rgb) {
    /* Capital letters are about 0.72 em high. */
    const int baseline = middle + (int)(size * 0.36f);
    while (*text != '\0') {
        const int character = nextCharacter(&text);
        const stbtt_fontinfo* font = findFont(character);
        const float scale = stbtt_ScaleForMappingEmToPixels(font, size);
        const float whole = floorf(left);
        int width = 0, height = 0, offset_x = 0, offset_y = 0;
        uint8_t* bitmap = stbtt_GetCodepointBitmapSubpixel(
            font, scale, scale, left - whole, 0, character, &width, &height,
            &offset_x, &offset_y);
        for (int i = 0; bitmap && i < width * height; i++) {
            blend(canvas, (int)whole + offset_x + i % width,
                  baseline + offset_y + i / width, rgb,
                  (float)bitmap[i] / 255);
        }
        stbtt_FreeBitmap(bitmap, NULL);
        left += advanceOf(character, size);
    }
    return left;
}

/* A line that is too long ends with three dots. */
static void fitLine(char* line, size_t capacity, const char* text, float size,
                    int max_width) {
    static const char dots[] = "...";
    (void)snprintf(line, capacity - sizeof(dots) + 1, "%s", text);
    if (measureText(line, size) <= (float)max_width) {
        return;
    }
    const float room = (float)max_width - measureText(dots, size);
    const char* end = line;
    float width = 0;
    for (const char* next = line; *next != '\0'; end = next) {
        width += advanceOf(nextCharacter(&next), size);
        if (width > room) {
            break;
        }
    }
    memcpy(line + (end - line), dots, sizeof(dots));
}

static void drawCentered(const Canvas* canvas, const char* text, int center,
                         int middle, float size, int max_width, uint32_t rgb) {
    char line[NRO_TITLE_NAME_MAX + 4];
    fitLine(line, sizeof(line), text, size, max_width);
    drawText(canvas, line, (float)center - measureText(line, size) / 2, middle,
             size, rgb);
}

static void drawLeft(const Canvas* canvas, const char* text, int left,
                     int middle, float size, int max_width, uint32_t rgb) {
    char line[NRO_TITLE_NAME_MAX + 4];
    fitLine(line, sizeof(line), text, size, max_width);
    drawText(canvas, line, (float)left, middle, size, rgb);
}

/* Ends at right. */
static void drawRight(const Canvas* canvas, const char* text, int right,
                      int middle, float size, int max_width, uint32_t rgb) {
    char line[NRO_TITLE_NAME_MAX + 4];
    fitLine(line, sizeof(line), text, size, max_width);
    drawText(canvas, line, (float)right - measureText(line, size), middle,
             size, rgb);
}

/* Screen */

/* Draws a button and its label, ending at right. Returns where it starts. */
static int drawButton(const Canvas* canvas, const char* key, const char* label,
                      int right, int middle, uint32_t ink) {
    const int text_left = right - (int)measureText(label, 18);
    const bool shoulder = strcmp(key, "R") == 0 || key[0] == 'Z';
    const int key_width = (int)measureText(key, 17);
    int radius = key_width / 2 + 7;
    if (shoulder) {
        radius = SHOULDER_WIDTH / 2;
    } else if (radius < 13) {
        radius = 13;
    }
    const int center = text_left - 12 - radius;
    drawText(canvas, label, (float)text_left, middle, 18, ink);
    if (shoulder) {
        drawShoulder(canvas, center - radius, middle - SHOULDER_HEIGHT / 2,
                     strchr(key, 'R') != NULL, ink);
    } else {
        drawDisc(canvas, center, middle, radius, ink);
    }
    if (strcmp(key, "-") == 0) {
        /* The font's hyphen is too short to read as the minus button. */
        drawBox(canvas, center - 7, middle - 1, 14, 3, BACKGROUND);
    } else {
        drawCentered(canvas, key, center, middle, 17, 2 * radius, BACKGROUND);
    }
    return center - radius;
}

static void drawSwitch(const Canvas* canvas, bool on, bool available,
                       int right, int middle) {
    const uint32_t ink = available ? TEXT : DIM_TEXT;
    const uint32_t color = on ? (available ? ACCENT : 0x417073) : 0x626262;
    const int track = right - SWITCH_WIDTH;
    drawRoundBox(canvas, track, middle - 12, SWITCH_WIDTH, 24, 12, color);
    drawDisc(canvas, track + (on ? 32 : 12), middle, 9,
             on && available ? BACKGROUND : ink);
}

/* The version of this build, then the newer release if there is one. */
static void drawVersion(const Canvas* canvas, const Ui* ui) {
    int right = UI_WIDTH_PX - MARGIN;
    if (ui->update_tag) {
        right = drawButton(canvas, "R", "Update", right, HEADER_MIDDLE, TEXT);
        char newer[64];
        (void)snprintf(newer, sizeof(newer), "%s available", ui->update_tag);
        right -= 20 + (int)measureText(newer, 18);
        drawText(canvas, newer, (float)right, HEADER_MIDDLE, 18, ACCENT);
        right -= 28;
    }
    if (ui->version) {
        right -= (int)measureText(ui->version, 18);
        drawText(canvas, ui->version, (float)right, HEADER_MIDDLE, 18,
                 DIM_TEXT);
    }
}

static void drawDonor(const Canvas* canvas, const Ui* ui, int left) {
    if (ui->donor == UI_DONOR_UNKNOWN) {
        return;
    }
    const bool ready = ui->donor == UI_DONOR_READY;
    drawDisc(canvas, left + 5, HEADER_MIDDLE + 3, 5, ready ? ACCENT : DANGER);
    drawText(canvas, ready ? "Donor ready" : "No donor", (float)left + 18,
             HEADER_MIDDLE + 3, 17, ready ? DIM_TEXT : DANGER);
}

static void drawHeader(const Canvas* canvas, const Ui* ui) {
    const Catalog* catalog = ui->catalog;
    float end =
        drawText(canvas, "Home Tiles", MARGIN, HEADER_MIDDLE, 28, TEXT);
    if (catalog->count > 0) {
        const size_t shown = shownCount(ui);
        const size_t hidden = catalog->count - shown;
        /* With a donor, the plugin is about to create the missing tiles. */
        const size_t missing =
            ui->donor == UI_DONOR_MISSING ? notCreatedCount(ui) : 0;
        char count[96];
        if (missing > 0) {
            (void)snprintf(count, sizeof(count),
                           "%zu on HOME, %zu not created, %zu hidden",
                           shown - missing, missing, hidden);
        } else {
            (void)snprintf(count, sizeof(count), "%zu on HOME, %zu hidden",
                           shown, hidden);
        }
        end = drawText(canvas, count, end + 18, HEADER_MIDDLE + 3, 17,
                       DIM_TEXT);
    }
    drawDonor(canvas, ui, (int)end + 24);
    drawVersion(canvas, ui);
    drawBox(canvas, MARGIN, HEADER_LINE_TOP, UI_WIDTH_PX - 2 * MARGIN, 1, LINE);
}

static void drawTile(const Ui* ui, const Canvas* canvas, size_t slot, int top) {
    const size_t tile_index = uiTileAt(ui, slot);
    const Tile* tile = &ui->catalog->tiles[tile_index];
    const int left = GRID_LEFT + (int)(slot % COLUMN_COUNT) * COLUMN_PITCH;
    const uint32_t* icon = iconGet(ui->catalog, tile_index);
    if (icon) {
        drawIcon(canvas, icon, left, top, tile->hidden);
    }
    if (slot == ui->selected) {
        drawFrame(canvas, left, top, ui->moving ? MOVING : ACCENT);
    }
    drawCentered(canvas, tile->name, left + ICON_SIZE_PX / 2,
                 top + ICON_SIZE_PX + 23, 17, NAME_WIDTH,
                 tile->hidden ? DIM_TEXT : TEXT);
}

/* HOME itself only shows its first tiles. */
static void drawRowLimit(const Canvas* canvas, int middle) {
    static const char text[] =
        "End of the HOME row. The next tiles are in All Software.";
    const int half = (int)measureText(text, 15) / 2 + 12;
    const int center = UI_WIDTH_PX / 2;
    drawBox(canvas, MARGIN, middle, center - half - MARGIN, 1, LINE);
    drawBox(canvas, center + half, middle, center - half - MARGIN, 1, LINE);
    drawCentered(canvas, text, center, middle, 15, CONTENT_WIDTH, DIM_TEXT);
}

static void drawGrid(const Ui* ui, const Canvas* canvas) {
    const size_t count = itemCount(ui);
    if (count == 0) {
        drawCentered(canvas, "No homebrew found", UI_WIDTH_PX / 2, 340, 26,
                     UI_WIDTH_PX, TEXT);
        drawCentered(canvas,
                     "Start the sw2-home-tiles plugin, then open this app again.",
                     UI_WIDTH_PX / 2, 380, 18, UI_WIDTH_PX, DIM_TEXT);
        if (ui->donor == UI_DONOR_MISSING) {
            drawCentered(canvas, NO_DONOR_HELP, UI_WIDTH_PX / 2, 430, 18,
                         CONTENT_WIDTH, DANGER);
        }
        return;
    }
    size_t first = 0;
    size_t end = 0;
    uiVisibleSlots(ui, &first, &end);
    int top = GRID_TOP;
    for (size_t slot = first; slot < end; slot++) {
        if (slot > first && slot % COLUMN_COUNT == 0) {
            top += ROW_PITCH;
            if (slot == HOME_ROW_TILES && shownCount(ui) > HOME_ROW_TILES) {
                drawRowLimit(canvas, top + 4);
                top += ROW_LIMIT_HEIGHT;
            }
        }
        drawTile(ui, canvas, slot, top);
    }
    const int rows = (int)((count - 1) / COLUMN_COUNT) + 1;
    if (rows > ROW_COUNT) {
        drawBox(canvas, SCROLL_LEFT, GRID_TOP, 4, SCROLL_HEIGHT, 0x444444);
        drawBox(canvas, SCROLL_LEFT,
                GRID_TOP + SCROLL_HEIGHT * (int)ui->first_row / rows, 4,
                SCROLL_HEIGHT * ROW_COUNT / rows, DIM_TEXT);
    }
}

static void drawDetails(const Ui* ui, const Canvas* canvas) {
    const Tile* tile = uiCurrentTile(ui);
    const int left = MARGIN + DETAILS_PADDING;
    const int right = UI_WIDTH_PX - MARGIN - DETAILS_PADDING;
    const int first_line = DETAILS_TOP + 28;
    const int second_line = DETAILS_TOP + 60;
    if (tile || ui->message) {
        drawRoundBox(canvas, MARGIN, DETAILS_TOP, CONTENT_WIDTH,
                     DETAILS_HEIGHT, PANEL_CORNER, PANEL);
    }
    if (tile) {
        char name[NRO_TITLE_NAME_MAX + 16];
        (void)snprintf(name, sizeof(name), "%s%s", ui->moving ? "Moving " : "",
                       tile->name);
        drawLeft(canvas, name, left, first_line, 22, 860,
                 ui->moving ? MOVING : TEXT);
        char id[20];
        (void)snprintf(id, sizeof(id), "%016llX",
                       (unsigned long long)tile->title_id);
        drawRight(canvas, id, right, first_line, 16, 200, DIM_TEXT);
    }
    if (ui->message) {
        drawLeft(canvas, ui->message, left, second_line, 17, right - left,
                 TEXT);
    } else if (tile && ui->donor == UI_DONOR_MISSING && !ui->moving) {
        drawLeft(canvas, NO_DONOR_HELP, left, second_line, 17, right - left,
                 DANGER);
    } else if (tile) {
        const char* kind = tile->is_self   ? "This app"
                           : tile->is_game ? "Game"
                                           : "Homebrew";
        char state[64];
        if (tile->hidden) {
            (void)snprintf(state, sizeof(state), "%s, hidden from HOME", kind);
        } else {
            (void)snprintf(state, sizeof(state), "%s, position %zu of %zu",
                           kind, ui->selected + 1, shownCount(ui));
        }
        drawLeft(canvas, state, left, second_line, 16, 340, DIM_TEXT);
        drawRight(canvas, tile->path, right, second_line, 16, 740, DIM_TEXT);
    }
}

static void drawFooter(const Ui* ui, const Canvas* canvas) {
    drawBox(canvas, MARGIN, FOOTER_LINE_TOP, CONTENT_WIDTH, 1, LINE);
    const int gap = 32;
    int left = UI_WIDTH_PX - MARGIN;
    if (ui->moving) {
        left = drawButton(canvas, "B", "Cancel", left, FOOTER_MIDDLE, TEXT);
        left = drawButton(canvas, "A", "Place", left - gap, FOOTER_MIDDLE, TEXT);
        left = drawButton(canvas, "ZR", "To the end", left - gap,
                          FOOTER_MIDDLE, TEXT);
        drawButton(canvas, "ZL", "To the start", left - gap, FOOTER_MIDDLE,
                   TEXT);
        return;
    }
    left = drawButton(canvas, "B", "Exit", left, FOOTER_MIDDLE, TEXT);
    const Tile* tile = uiCurrentTile(ui);
    if (!tile) {
        return;
    }
    const bool editable = !tile->is_self && !tile->is_game;
    if (editable) {
        left = drawButton(canvas, "A", tile->hidden ? "Show" : "Hide",
                          left - gap, FOOTER_MIDDLE, TEXT);
    }
    if (!tile->hidden) {
        left = drawButton(canvas, "X", "Move", left - gap, FOOTER_MIDDLE, TEXT);
    }
    if (editable) {
        left = drawButton(canvas, "+", "Delete", left - gap, FOOTER_MIDDLE,
                          TEXT);
    }
    drawButton(canvas, "-", "Settings", left - gap, FOOTER_MIDDLE, TEXT);
}

/* Returns the top of the dialog, centered over the dimmed screen. */
static int drawDialog(const Canvas* canvas, int height) {
    const int top = (UI_HEIGHT_PX - height) / 2;
    dimScreen(canvas);
    drawRoundBox(canvas, (UI_WIDTH_PX - DIALOG_WIDTH) / 2, top, DIALOG_WIDTH,
                 height, DIALOG_CORNER, BACKGROUND);
    return top;
}

static bool settingAvailable(const Ui* ui, UiSetting setting) {
    if (setting == UI_SETTING_RECENT) {
        return ui->catalog->order_enabled;
    }
    return setting != UI_SETTING_BYPASS_USER || !ui->single_user;
}

bool uiCanChangeSetting(const Ui* ui) {
    return settingAvailable(ui, ui->setting);
}

static void drawSetting(const Ui* ui, const Canvas* canvas, UiSetting setting,
                        int top) {
    static const char* const texts[UI_SETTING_COUNT][3] = {
        [UI_SETTING_ORDER] = {"Custom order",
                              "On: HOME follows the list you arrange here.",
                              "Off: HOME sorts its tiles by itself."},
        [UI_SETTING_RECENT] = {"Keep the last played tile first",
                               "On: it stays in front, as on a standard HOME Menu.",
                               "Off: it goes back to its place in your list."},
        [UI_SETTING_RESET] = {"Reset the order",
                              "Sorts the tiles by last played, as HOME does.",
                              "Turns off Custom order and forgets your list."},
        [UI_SETTING_BYPASS_USER] = {
            "Bypass user selection",
            "On: homebrew tiles start without asking who is playing.",
            "Off: HOME asks, for homebrews that need a user."},
    };
    const Catalog* catalog = ui->catalog;
    const int left = (UI_WIDTH_PX - DIALOG_WIDTH) / 2 + 20;
    const int width = DIALOG_WIDTH - 40;
    const bool available = settingAvailable(ui, setting);
    static const char* const single_user[3] = {
        "Bypass user selection",
        "Not needed: this console has a single user.",
        "Homebrew tiles start with that user, without asking."};
    const char* const* text =
        setting == UI_SETTING_BYPASS_USER && !available ? single_user
                                                        : texts[setting];
    if (setting == ui->setting) {
        drawRoundBox(canvas, left, top, width, SETTING_HEIGHT, PANEL_CORNER,
                     ACCENT);
        drawRoundBox(canvas, left + 3, top + 3, width - 6, SETTING_HEIGHT - 6,
                     PANEL_CORNER - 3, PANEL);
    }
    drawLeft(canvas, text[0], left + 24, top + 22, 20, width - 120,
             available ? TEXT : DIM_TEXT);
    for (int i = 1; i < 3; i++) {
        drawLeft(canvas, text[i], left + 24, top + 25 + 22 * i, 16,
                 width - 120, DIM_TEXT);
    }
    if (setting != UI_SETTING_RESET) {
        const bool on = setting == UI_SETTING_ORDER    ? catalog->order_enabled
                        : setting == UI_SETTING_RECENT ? catalog->recent_first
                                                       : catalog->bypass_user &&
                                                             available;
        drawSwitch(canvas, on, available, left + width - 24,
                   top + SETTING_HEIGHT / 2);
    }
}

static void drawSettings(const Ui* ui, const Canvas* canvas) {
    const int top = drawDialog(canvas, SETTINGS_HEIGHT);
    const int left = (UI_WIDTH_PX - DIALOG_WIDTH) / 2;
    drawLeft(canvas, "Settings", left + 44, top + 46, 26, 400, TEXT);
    for (int i = 0; i < UI_SETTING_COUNT; i++) {
        drawSetting(ui, canvas, (UiSetting)i, top + 84 + i * SETTING_PITCH);
    }
    const int middle = top + SETTINGS_HEIGHT - 34;
    const int close = drawButton(canvas, "B", "Close",
                                 left + DIALOG_WIDTH - DIALOG_PADDING, middle,
                                 TEXT);
    if (ui->setting == UI_SETTING_RESET) {
        drawButton(canvas, "A", "Reset", close - 32, middle, TEXT);
    } else if (uiCanChangeSetting(ui)) {
        drawButton(canvas, "A", "Change", close - 32, middle, TEXT);
    }
}

static void drawQuestion(const Canvas* canvas, const char* title,
                         const char* const lines[3], const char* action) {
    const int top = drawDialog(canvas, DIALOG_HEIGHT);
    const int center = UI_WIDTH_PX / 2;
    const int width = DIALOG_WIDTH - 2 * DIALOG_PADDING;
    drawCentered(canvas, title, center, top + 48, 26, width, TEXT);
    drawCentered(canvas, lines[0], center, top + 90, 18, width, DIM_TEXT);
    drawCentered(canvas, lines[1], center, top + 134, 18, width, TEXT);
    drawCentered(canvas, lines[2], center, top + 162, 18, width, TEXT);
    const int cancel =
        drawButton(canvas, "B", "Cancel",
                   center + DIALOG_WIDTH / 2 - DIALOG_PADDING, top + 226, TEXT);
    drawButton(canvas, "A", action, cancel - 32, top + 226, DANGER);
}

static void drawOpenDialog(const Ui* ui, const Canvas* canvas) {
    const Tile* tile = uiCurrentTile(ui);
    if (ui->dialog == UI_DIALOG_SETTINGS) {
        drawSettings(ui, canvas);
    } else if (ui->dialog == UI_DIALOG_RESET) {
        static const char* const lines[3] = {
            "The last played tile comes first, as on a standard HOME Menu.",
            "Custom order is turned off and your list is forgotten.",
            "Games, apps and saves are not deleted."};
        drawQuestion(canvas, "Reset the order of HOME?", lines, "Reset");
    } else if (ui->dialog == UI_DIALOG_DELETE && tile) {
        char title[NRO_TITLE_NAME_MAX + 16];
        (void)snprintf(title, sizeof(title), "Delete %s?", tile->name);
        const char* const lines[3] = {
            tile->path,
            "The file is removed from the SD card. This cannot be undone.",
            "Other files in its folder, such as saves and settings, stay."};
        drawQuestion(canvas, title, lines, "Delete");
    }
}

static void drawBusy(const Canvas* canvas, const char* title) {
    const int top = drawDialog(canvas, BUSY_HEIGHT);
    const int width = DIALOG_WIDTH - 2 * DIALOG_PADDING;
    drawCentered(canvas, title, UI_WIDTH_PX / 2, top + 54, 26, width, TEXT);
    drawCentered(canvas, "Do not close Home Tiles.", UI_WIDTH_PX / 2, top + 100,
                 18, width, DIM_TEXT);
}

void uiDraw(const Ui* ui, uint32_t* pixels, size_t stride_px) {
    const Canvas canvas = {pixels, stride_px};
    drawBox(&canvas, 0, 0, UI_WIDTH_PX, UI_HEIGHT_PX, BACKGROUND);
    if (g_font_count == 0) {
        return;
    }
    drawHeader(&canvas, ui);
    drawGrid(ui, &canvas);
    drawDetails(ui, &canvas);
    drawFooter(ui, &canvas);
    drawOpenDialog(ui, &canvas);
    if (ui->busy) {
        drawBusy(&canvas, ui->busy);
    }
}
