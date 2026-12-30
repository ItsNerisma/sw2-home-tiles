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
#define HEADER_MIDDLE 45
#define HEADER_LINE_TOP 87
#define NOTE_MIDDLE 628
#define FOOTER_LINE_TOP 648
#define FOOTER_MIDDLE 685
#define SWITCH_WIDTH 44
#define SHOULDER_WIDTH 38
#define SHOULDER_HEIGHT 24
#define SHOULDER_CORNER 6
#define SHOULDER_OUTER_CORNER 14
#define COLUMN_COUNT 5
#define ROW_COUNT 2
#define GRID_LEFT 100
#define GRID_TOP 124
#define COLUMN_PITCH (ICON_SIZE_PX + 60)
#define ROW_PITCH 261
#define NAME_WIDTH (ICON_SIZE_PX + 40)
#define FRAME_GAP 5
#define FRAME_THICKNESS 4
#define SCROLL_LEFT 1236
#define SCROLL_HEIGHT (FOOTER_LINE_TOP - 24 - GRID_TOP)
#define DIALOG_WIDTH 820
#define DIALOG_HEIGHT 270
#define DIALOG_PADDING 40
#define BUSY_HEIGHT 150

/* 0xRRGGBB */

#define BACKGROUND 0x2D2D2D
#define LINE 0x777777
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

static size_t tileAt(const Ui* ui, size_t index) {
    return ui->catalog ? ui->catalog->order[index] : CATALOG_NO_TILE;
}

const Tile* uiCurrentTile(const Ui* ui) {
    if (!ui->catalog || ui->selected >= itemCount(ui)) {
        return NULL;
    }
    const size_t tile = tileAt(ui, ui->selected);
    return tile == CATALOG_NO_TILE ? NULL : &ui->catalog->tiles[tile];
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

void uiStartMove(Ui* ui) {
    if (itemCount(ui) == 0) {
        return;
    }
    ui->moving = true;
    ui->move_origin = ui->selected;
}

void uiMoveGrabbed(Ui* ui, Catalog* catalog, int columns, int rows) {
    if (!ui->moving || !catalog) {
        return;
    }
    size_t target = ui->selected;
    if (!gridTarget(catalog->count, ui->selected, columns, rows, &target) ||
        target == ui->selected) {
        return;
    }
    if (!catalogMoveTile(catalog, ui->selected, target)) {
        return;
    }
    ui->selected = target;
    scrollToSelection(ui);
}

void uiStopMove(Ui* ui) {
    ui->moving = false;
}

void uiCancelMove(Ui* ui, Catalog* catalog) {
    if (!ui->moving || !catalog) {
        return;
    }
    if (ui->selected != ui->move_origin &&
        catalogMoveTile(catalog, ui->selected, ui->move_origin)) {
        ui->selected = ui->move_origin;
        scrollToSelection(ui);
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

/* The shape of the R button: low, with a rounder top right corner. A disc
 * would read as a stick. */
static void drawShoulder(const Canvas* canvas, int left, int top,
                         uint32_t rgb) {
    for (int y = 0; y < SHOULDER_HEIGHT; y++) {
        for (int x = 0; x < SHOULDER_WIDTH; x++) {
            const float px = (float)x + 0.5f;
            const float py = (float)y + 0.5f;
            const bool right = px > SHOULDER_WIDTH / 2.0f;
            const bool upper = py < SHOULDER_HEIGHT / 2.0f;
            const float radius =
                right && upper ? SHOULDER_OUTER_CORNER : SHOULDER_CORNER;
            /* How far the pixel is past the center of its corner. */
            const float dx = radius - (right ? SHOULDER_WIDTH - px : px);
            const float dy = radius - (upper ? py : SHOULDER_HEIGHT - py);
            const float distance = hypotf(fmaxf(dx, 0), fmaxf(dy, 0));
            blend(canvas, left + x, top + y, rgb,
                  fminf(fmaxf(radius + 0.5f - distance, 0), 1));
        }
    }
}

static void drawFrame(const Canvas* canvas, int left, int top, uint32_t rgb,
                      int thickness) {
    const int inset = FRAME_GAP + thickness;
    const int size = ICON_SIZE_PX + 2 * inset;
    left -= inset;
    top -= inset;
    drawBox(canvas, left, top, size, thickness, rgb);
    drawBox(canvas, left, top + size - thickness, size, thickness, rgb);
    drawBox(canvas, left, top, thickness, size, rgb);
    drawBox(canvas, left + size - thickness, top, thickness, size, rgb);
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
            blend(canvas, left + x, top + y, rgb, faded ? 0.28f : 1);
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
static void fitLine(char line[NRO_TITLE_NAME_MAX + 4], const char* text,
                    float size, int max_width) {
    static const char dots[] = "...";
    (void)snprintf(line, NRO_TITLE_NAME_MAX + sizeof(dots), "%s", text);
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
    fitLine(line, text, size, max_width);
    drawText(canvas, line, (float)center - measureText(line, size) / 2, middle,
             size, rgb);
}

static void drawLeft(const Canvas* canvas, const char* text, int left,
                     int middle, float size, int max_width, uint32_t rgb) {
    char line[NRO_TITLE_NAME_MAX + 4];
    fitLine(line, text, size, max_width);
    drawText(canvas, line, (float)left, middle, size, rgb);
}

/* Screen */

/* Draws a button and its label, ending at right. Returns where it starts. */
static int drawButton(const Canvas* canvas, const char* key, const char* label,
                      int right, int middle, uint32_t ink) {
    const int text_left = right - (int)measureText(label, 18);
    const bool shoulder = strcmp(key, "R") == 0;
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
                     ink);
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

/* A footer button followed by the switch it flips. Returns where it starts. */
static int drawToggle(const Canvas* canvas, const char* key, const char* label,
                      bool on, bool available, int right) {
    const uint32_t ink = available ? TEXT : DIM_TEXT;
    const uint32_t color = on ? (available ? ACCENT : 0x417073) : 0x626262;
    const int track = right - SWITCH_WIDTH;
    drawDisc(canvas, track + 12, FOOTER_MIDDLE, 12, color);
    drawDisc(canvas, track + 32, FOOTER_MIDDLE, 12, color);
    drawBox(canvas, track + 12, FOOTER_MIDDLE - 12, 20, 24, color);
    drawDisc(canvas, track + (on ? 32 : 12), FOOTER_MIDDLE, 9,
             on && available ? BACKGROUND : ink);
    return drawButton(canvas, key, label, track - 12, FOOTER_MIDDLE, ink);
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

static void drawHeader(const Canvas* canvas, const Ui* ui) {
    const Catalog* catalog = ui->catalog;
    const float end =
        drawText(canvas, "Home Tiles", MARGIN, HEADER_MIDDLE, 28, TEXT);
    if (catalog->count > 0) {
        size_t shown = 0;
        for (size_t i = 0; i < catalog->count; i++) {
            shown += !catalog->tiles[i].hidden;
        }
        char count[48];
        (void)snprintf(count, sizeof(count), "%zu of %zu shown", shown,
                       catalog->count);
        drawText(canvas, count, end + 20, HEADER_MIDDLE + 3, 18, DIM_TEXT);
    }
    drawVersion(canvas, ui);
    drawBox(canvas, MARGIN, HEADER_LINE_TOP, UI_WIDTH_PX - 2 * MARGIN, 1, LINE);
}

static void drawTile(const Ui* ui, const Canvas* canvas, size_t index) {
    const size_t tile_index = tileAt(ui, index);
    if (tile_index == CATALOG_NO_TILE) {
        return;
    }
    const Tile* tile = &ui->catalog->tiles[tile_index];
    const int left = GRID_LEFT + (int)(index % COLUMN_COUNT) * COLUMN_PITCH;
    const int top =
        GRID_TOP + (int)(index / COLUMN_COUNT - ui->first_row) * ROW_PITCH;
    const uint32_t* icon = iconGet(ui->catalog, tile_index);
    const bool faded = tile->hidden;
    if (icon) {
        drawIcon(canvas, icon, left, top, faded);
    }
    if (index == ui->selected) {
        if (ui->moving) {
            drawFrame(canvas, left, top, MOVING, 6);
        } else {
            drawFrame(canvas, left, top, ACCENT, FRAME_THICKNESS);
        }
    }
    const int center = left + ICON_SIZE_PX / 2;
    drawCentered(canvas, tile->name, center, top + ICON_SIZE_PX + 27, 18,
                 NAME_WIDTH, faded ? DIM_TEXT : TEXT);
    const char* status = tile->is_self
                             ? "This app"
                             : (tile->hidden ? "Hidden" : "Shown");
    drawCentered(canvas, status, center, top + ICON_SIZE_PX + 50, 15,
                 NAME_WIDTH, faded ? DIM_TEXT : ACCENT);
}

static void drawGrid(const Ui* ui, const Canvas* canvas) {
    const size_t count = itemCount(ui);
    if (count == 0) {
        drawCentered(canvas, "No homebrew found", UI_WIDTH_PX / 2, 340, 26,
                     UI_WIDTH_PX, TEXT);
        drawCentered(canvas,
                     "Start the sw2-home-tiles plugin, then open this app again.",
                     UI_WIDTH_PX / 2, 380, 18, UI_WIDTH_PX, DIM_TEXT);
        return;
    }
    const size_t first = ui->first_row * COLUMN_COUNT;
    for (size_t i = first; i < count && i < first + ROW_COUNT * COLUMN_COUNT;
         i++) {
        drawTile(ui, canvas, i);
    }
    const int rows = (int)((count - 1) / COLUMN_COUNT) + 1;
    if (rows > ROW_COUNT) {
        drawBox(canvas, SCROLL_LEFT, GRID_TOP, 4, SCROLL_HEIGHT, 0x444444);
        drawBox(canvas, SCROLL_LEFT,
                GRID_TOP + SCROLL_HEIGHT * (int)ui->first_row / rows, 4,
                SCROLL_HEIGHT * ROW_COUNT / rows, DIM_TEXT);
    }
}

static void drawFooter(const Ui* ui, const Canvas* canvas) {
    drawBox(canvas, MARGIN, FOOTER_LINE_TOP, UI_WIDTH_PX - 2 * MARGIN, 1, LINE);
    const int right = UI_WIDTH_PX - MARGIN;
    int left = right;
    const Catalog* catalog = ui->catalog;
    char moving[NRO_TITLE_NAME_MAX + 16] = {0};
    const char* note = ui->message;
    uint32_t note_color = DIM_TEXT;
    if (ui->moving) {
        left = drawButton(canvas, "B", "Cancel", right, FOOTER_MIDDLE, TEXT);
        drawButton(canvas, "X/A", "Place", left - 36, FOOTER_MIDDLE, TEXT);
        if (!note) {
            const Tile* tile = uiCurrentTile(ui);
            (void)snprintf(moving, sizeof(moving), "Moving %s",
                           tile ? tile->name : "tile");
            note = moving;
            note_color = MOVING;
        }
    } else {
        left = drawButton(canvas, "B", "Exit", right, FOOTER_MIDDLE, TEXT);
        const Tile* current = uiCurrentTile(ui);
        if (current && !current->is_self) {
            left = drawButton(canvas, "A", current->hidden ? "Show" : "Hide",
                              left - 36, FOOTER_MIDDLE, TEXT);
        }
        if (catalog->count > 0 && catalog->order_enabled) {
            left = drawButton(canvas, "X", "Move", left - 36, FOOTER_MIDDLE,
                              TEXT);
        }
        if (current && !current->is_self) {
            left = drawButton(canvas, "+", "Delete", left - 36, FOOTER_MIDDLE,
                              TEXT);
        }
        if (catalog->count > 0) {
            left = drawToggle(canvas, "Y", "Last app first",
                              catalog->recent_first, catalog->order_enabled,
                              left - 36);
            drawToggle(canvas, "-", "Custom order", catalog->order_enabled,
                       true, left - 36);
        }
    }
    if (note) {
        drawLeft(canvas, note, MARGIN, NOTE_MIDDLE, 18,
                 UI_WIDTH_PX - 2 * MARGIN, note_color);
    }
}

static void drawDeleteDialog(const Canvas* canvas, const Tile* tile) {
    const int left = (UI_WIDTH_PX - DIALOG_WIDTH) / 2;
    const int top = (UI_HEIGHT_PX - DIALOG_HEIGHT) / 2;
    const int center = UI_WIDTH_PX / 2;
    const int width = DIALOG_WIDTH - 2 * DIALOG_PADDING;
    dimScreen(canvas);
    drawBox(canvas, left, top, DIALOG_WIDTH, DIALOG_HEIGHT, BACKGROUND);
    drawBox(canvas, left, top, DIALOG_WIDTH, 4, DANGER);
    char title[NRO_TITLE_NAME_MAX + 16];
    (void)snprintf(title, sizeof(title), "Delete %s?", tile->name);
    drawCentered(canvas, title, center, top + 48, 26, width, TEXT);
    drawCentered(canvas, tile->path, center, top + 88, 18, width, DIM_TEXT);
    drawCentered(canvas,
                 "The file is removed from the SD card. This cannot be undone.",
                 center, top + 134, 18, width, TEXT);
    drawCentered(canvas,
                 "Other files in its folder, such as saves and settings, stay.",
                 center, top + 162, 18, width, TEXT);
    const int cancel = drawButton(canvas, "B", "Cancel",
                                  left + DIALOG_WIDTH - DIALOG_PADDING,
                                  top + 224, TEXT);
    drawButton(canvas, "A", "Delete", cancel - 36, top + 224, TEXT);
}

static void drawBusy(const Canvas* canvas, const char* title) {
    const int left = (UI_WIDTH_PX - DIALOG_WIDTH) / 2;
    const int top = (UI_HEIGHT_PX - BUSY_HEIGHT) / 2;
    const int width = DIALOG_WIDTH - 2 * DIALOG_PADDING;
    dimScreen(canvas);
    drawBox(canvas, left, top, DIALOG_WIDTH, BUSY_HEIGHT, BACKGROUND);
    drawBox(canvas, left, top, DIALOG_WIDTH, 4, ACCENT);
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
    drawFooter(ui, &canvas);
    const Tile* tile = uiCurrentTile(ui);
    if (ui->confirming_delete && tile) {
        drawDeleteDialog(&canvas, tile);
    }
    if (ui->busy) {
        drawBusy(&canvas, ui->busy);
    }
}
