/* This file only connects the app to the console:
 * see catalog.c for the files the plugin reads, and ui.c for the screen. */
#include <stdio.h>
#include <switch.h>

#include "manager/catalog.h"
#include "manager/icons.h"
#include "manager/ui.h"
#include "notify.h"

#define FRAME_NS 16666667ll
#define REPEAT_DELAY_FRAMES 20
#define REPEAT_INTERVAL_FRAMES 6

typedef struct {
    Ui ui;
    PadState pad;
    PadRepeater repeater;
    NotifyId card;
    char message[NRO_TITLE_NAME_MAX + 64];
} App;

static Catalog g_catalog;

/* Reuses the card on screen, so that several changes in a row do not pile up.
 * Without notifications, the message goes to the bottom of the screen. */
static void announce(App* app, const char* title, const char* text,
                     NotifyType type) {
    const Notification notification = {
        .title = title, .text = text, .type = type};
    app->ui.message = NULL;
    if (app->card != 0 && notifyUpdate(app->card, &notification)) {
        return;
    }
    app->card = notifyShow(&notification);
    if (app->card == 0) {
        (void)snprintf(app->message, sizeof(app->message), "%s. %s", title,
                       text);
        app->ui.message = app->message;
    }
}

static void toggleSelected(App* app) {
    const Tile* tile = uiCurrentTile(&app->ui);
    if (!tile) {
        return;
    }
    static char title[NRO_TITLE_NAME_MAX + 32];
    if (tile->is_self) {
        announce(app, "Home Tiles", "This app cannot hide its own tile.",
                 NotifyType_Warning);
        return;
    }
    const size_t index = (size_t)(tile - g_catalog.tiles);
    const bool hide = !tile->hidden;
    if (catalogSetHidden(&g_catalog, index, hide)) {
        (void)snprintf(title, sizeof(title), "%s %s", tile->name,
                       hide ? "hidden" : "shown");
        announce(app, title, "HOME updates within about 5 seconds.",
                 NotifyType_Plain);
    } else {
        (void)snprintf(title, sizeof(title), "%s not changed", tile->name);
        announce(app, title, "The SD card could not be read or written.",
                 NotifyType_Error);
    }
}

static void askDelete(App* app) {
    const Tile* tile = uiCurrentTile(&app->ui);
    if (!tile) {
        return;
    }
    if (tile->is_self) {
        announce(app, "Home Tiles", "This app cannot delete itself.",
                 NotifyType_Warning);
        return;
    }
    app->ui.message = NULL;
    app->ui.confirming_delete = true;
}

static void deleteSelected(App* app) {
    const Tile* tile = uiCurrentTile(&app->ui);
    if (!tile) {
        return;
    }
    static char title[NRO_TITLE_NAME_MAX + 32];
    const size_t index = (size_t)(tile - g_catalog.tiles);
    /* The name leaves the catalog with the tile. */
    (void)snprintf(title, sizeof(title), "%s deleted", tile->name);
    if (catalogDelete(&g_catalog, index)) {
        iconRemove(index);
        uiTileRemoved(&app->ui);
        announce(app, title, "HOME updates within about 5 seconds.",
                 NotifyType_Plain);
    } else {
        (void)snprintf(title, sizeof(title), "%s not deleted", tile->name);
        announce(app, title, "Its file could not be removed from the SD card.",
                 NotifyType_Error);
    }
}

static void setOrderOptions(App* app, bool enabled, bool recent_first) {
    if (!catalogSetOrderOptions(&g_catalog, enabled, recent_first)) {
        announce(app, "Setting not saved", "Could not read or write order.txt.",
                 NotifyType_Error);
        return;
    }
    app->ui.message = NULL;
}

static void validateMove(App* app) {
    Ui* ui = &app->ui;
    if (ui->selected == ui->move_origin) {
        uiStopMove(ui);
        return;
    }
    if (catalogSaveOrder(&g_catalog)) {
        uiStopMove(ui);
        announce(app, "Tile order saved",
                 "The plugin will apply it to HOME.", NotifyType_Success);
    } else {
        announce(app, "Tile order not saved",
                 "The SD card could not be written.", NotifyType_Error);
    }
}

static void run(App* app, Framebuffer* framebuffer) {
    /* Only draw what changed: the last image stays on the screen. */
    bool changed = true;
    while (appletMainLoop()) {
        if (changed) {
            u32 stride_bytes = 0;
            u32* pixels = framebufferBegin(framebuffer, &stride_bytes);
            if (!pixels) {
                return;
            }
            uiDraw(&app->ui, pixels, stride_bytes / sizeof(*pixels));
            framebufferEnd(framebuffer);
        }
        svcSleepThread(FRAME_NS);

        padUpdate(&app->pad);
        const u64 pressed = padGetButtonsDown(&app->pad);
        padRepeaterUpdate(&app->repeater,
                          padGetButtons(&app->pad) &
                              (HidNpadButton_AnyLeft | HidNpadButton_AnyRight |
                               HidNpadButton_AnyUp | HidNpadButton_AnyDown));
        const u64 moves = pressed | padRepeaterGetButtons(&app->repeater);
        const int dx = !!(moves & HidNpadButton_AnyRight) -
                       !!(moves & HidNpadButton_AnyLeft);
        const int dy = !!(moves & HidNpadButton_AnyDown) -
                       !!(moves & HidNpadButton_AnyUp);
        Ui* ui = &app->ui;
        if (ui->confirming_delete) {
            changed = (pressed & (HidNpadButton_A | HidNpadButton_B)) != 0;
            if (changed) {
                ui->confirming_delete = false;
                /* B wins when both are pressed. */
                if (!(pressed & HidNpadButton_B)) {
                    deleteSelected(app);
                }
            }
            continue;
        }
        if (ui->moving) {
            if (pressed & (HidNpadButton_X | HidNpadButton_A)) {
                validateMove(app);
            } else if (pressed & HidNpadButton_B) {
                uiCancelMove(ui, &g_catalog);
                ui->message = NULL;
            } else if (dx || dy) {
                uiMoveGrabbed(ui, &g_catalog, dx, dy);
            }
            changed = (pressed != 0 || dx != 0 || dy != 0);
            continue;
        }
        if (pressed & HidNpadButton_B) {
            return;
        }
        if (pressed & HidNpadButton_A) {
            toggleSelected(app);
            changed = true;
        } else if (pressed & HidNpadButton_Plus) {
            askDelete(app);
            changed = true;
        } else if ((pressed & HidNpadButton_Minus) && g_catalog.count > 0) {
            setOrderOptions(app, !g_catalog.order_enabled, g_catalog.recent_first);
            changed = true;
        } else if ((pressed & HidNpadButton_Y) && g_catalog.order_enabled) {
            setOrderOptions(app, true, !g_catalog.recent_first);
            changed = true;
        } else if ((pressed & HidNpadButton_X) && g_catalog.order_enabled &&
                   g_catalog.count > 0) {
            ui->message = NULL;
            uiStartMove(ui);
            changed = true;
        } else if (dx || dy) {
            uiMove(ui, dx, dy);
            changed = true;
        } else {
            changed = false;
        }
    }
}

/* The standard font comes first. The others add Chinese and Korean names. */
static bool openFonts(void) {
    if (R_FAILED(plInitialize(PlServiceType_User))) {
        return false;
    }
    bool opened = false;
    for (int type = 0; type < PlSharedFontType_NintendoExt; type++) {
        PlFontData font;
        if (R_SUCCEEDED(plGetSharedFontByType(&font, (PlSharedFontType)type)) &&
            uiAddFont(font.address)) {
            opened = true;
        }
    }
    if (!opened) {
        plExit();
    }
    return opened;
}

int main(int argc, char** argv) {
    static App app;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&app.pad);
    padRepeaterInitialize(&app.repeater, REPEAT_DELAY_FRAMES,
                          REPEAT_INTERVAL_FRAMES);
    app.ui.catalog = &g_catalog;
    if (!catalogLoad(&g_catalog, argc > 0 ? argv[0] : NULL) &&
        g_catalog.count > 0) {
        app.ui.message = "Some files or the tile order could not be read.";
    }
    if (!openFonts()) {
        return 1;
    }
    Framebuffer framebuffer;
    Result rc = framebufferCreate(&framebuffer, nwindowGetDefault(),
                                  UI_WIDTH_PX, UI_HEIGHT_PX,
                                  PIXEL_FORMAT_RGBA_8888, 2);
    if (R_SUCCEEDED(rc)) {
        rc = framebufferMakeLinear(&framebuffer);
        if (R_SUCCEEDED(rc)) {
            if (notifyInitialize()) {
                notifyUseNroIcon();
            }
            run(&app, &framebuffer);
            notifyExit();
        }
        framebufferClose(&framebuffer);
    }
    plExit();
    return R_SUCCEEDED(rc) ? 0 : 1;
}
