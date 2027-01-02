/* Draws the manager on a PC: manager_preview <sd root> <out.ppm> <selected>
 * <font>... The SD root needs config/ids.txt and the homebrew files. */
#define _DEFAULT_SOURCE

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "manager/catalog.h"
#include "manager/ui.h"

static uint8_t* readFont(const char* path) {
    FILE* file = fopen(path, "rb");
    assert(file && fseek(file, 0, SEEK_END) == 0);
    const long size = ftell(file);
    assert(size > 0 && fseek(file, 0, SEEK_SET) == 0);
    uint8_t* data = malloc((size_t)size);
    assert(data && fread(data, (size_t)size, 1, file) == 1);
    fclose(file);
    return data;
}

int main(int argc, char** argv) {
    static Catalog catalog;
    static uint32_t pixels[UI_WIDTH_PX * UI_HEIGHT_PX];
    assert(argc >= 5);
    for (int i = 4; i < argc; i++) {
        assert(uiAddFont(readFont(argv[i])));
    }
    FILE* out = fopen(argv[2], "wb");
    assert(out && chdir(argv[1]) == 0);
    /* Games need the console, so the preview invents some. */
    static const HomeListing home = {
        {0x0100c3601518c000, 0x0400f00000008000, 0x0400c3f00006e000,
         0x0400f0000000a000, 0x01007d8018fe2000},
        5};
    (void)catalogLoad(&catalog, NULL, getenv("PREVIEW_GAMES") ? &home : NULL);
    for (size_t i = 0; i < catalog.count; i++) {
        Tile* tile = &catalog.tiles[i];
        if (tile->is_game) {
            strcpy(tile->name, tile->title_id == home.ids[0]
                                   ? "Sid Meier's Civilization VII"
                               : tile->title_id == home.ids[2]
                                   ? "Mario Kart World"
                                   : "Palia");
        }
    }

    Ui ui = {.catalog = &catalog, .version = "v0.5.0"};
    const char* mode = getenv("PREVIEW_MODE");
    for (int i = atoi(argv[3]); i > 0; i--) {
        /* As a user would: along the row, then down and back to its start. */
        const size_t before = ui.selected;
        uiMove(&ui, 1, 0);
        if (ui.selected == before) {
            uiMove(&ui, 0, 1);
            for (int column = 0; column < 5; column++) {
                uiMove(&ui, -1, 0);
            }
        }
    }
    if (mode && strcmp(mode, "moving") == 0) {
        uiStartMove(&ui);
        uiMoveGrabbed(&ui, &catalog, 1, 0);
    }
    if (mode && strcmp(mode, "delete") == 0) {
        ui.dialog = UI_DIALOG_DELETE;
    } else if (mode && strcmp(mode, "settings") == 0) {
        ui.dialog = UI_DIALOG_SETTINGS;
        ui.single_user = getenv("PREVIEW_SINGLE_USER") != NULL;
        const char* setting = getenv("PREVIEW_SETTING");
        ui.setting = setting ? (UiSetting)atoi(setting) : UI_SETTING_ORDER;
    } else if (mode && strcmp(mode, "reset") == 0) {
        ui.dialog = UI_DIALOG_RESET;
    }
    ui.update_tag = mode && strncmp(mode, "update", 6) == 0 ? "v0.6.0" : NULL;
    ui.message = getenv("PREVIEW_MESSAGE");
    ui.donor = getenv("PREVIEW_NO_DONOR") ? UI_DONOR_MISSING : UI_DONOR_READY;
    ui.busy = mode && strcmp(mode, "update-busy") == 0 ? "Installing v0.6.0"
                                                      : NULL;
    uiDraw(&ui, pixels, UI_WIDTH_PX);
    fprintf(out, "P6 %d %d 255\n", UI_WIDTH_PX, UI_HEIGHT_PX);
    for (size_t i = 0; i < UI_WIDTH_PX * UI_HEIGHT_PX; i++) {
        fwrite(&pixels[i], 3, 1, out);
    }
    return fclose(out) == 0 ? 0 : 1;
}
