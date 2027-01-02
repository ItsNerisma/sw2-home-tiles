/* This file only connects the app to the console: see catalog.c for the files
 * the plugin reads, ui.c for the screen and update.c for new releases. */
#include <stdio.h>
#include <string.h>
#include <switch.h>

#include "manager/catalog.h"
#include "manager/games.h"
#include "manager/https.h"
#include "manager/icons.h"
#include "manager/plugin_restart.h"
#include "manager/ui.h"
#include "mounter/donor.h"
#include "manager/update.h"
#include "manager/updater.h"
#include "notify.h"

#define FRAME_NS 16666667ll
#define REPEAT_DELAY_FRAMES 20
#define REPEAT_INTERVAL_FRAMES 6
#define PLUGIN_PATH \
    MOUNTER_SD_PREFIX "/kaihen/plugins/" PLUGIN_NAME "/" PLUGIN_NAME ".nso"
/* Passed to the app that replaces this one. */
#define UPDATED_ARGUMENT "updated"

typedef struct {
    Ui ui;
    PadState pad;
    PadRepeater repeater;
    NotifyId card;
    char message[NRO_TITLE_NAME_MAX + 64];
    const char* own_path;  /* This app's NRO, or NULL. */
    const Release* update; /* A newer release, or NULL. */
    bool relaunch;         /* The new app starts when this one exits. */
} App;

static Catalog g_catalog;

#define DONOR_CHECK_FRAMES (5u * 1000000000ull / FRAME_NS)

/* Looks for the donor files as the plugin does. Returns true when the screen
 * must change. */
static bool checkDonor(App* app) {
    static DonorNpdm donor;
    const UiDonor state = donorScan(MOUNTER_SD_PREFIX, &donor)
                              ? UI_DONOR_READY
                              : UI_DONOR_MISSING;
    const bool changed = app->ui.donor != state;
    app->ui.donor = state;
    return changed;
}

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
    if (!tile || tile->is_game) {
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
        /* Hidden tiles are last. Stay on this one, so that A undoes it. */
        uiSelectTile(&app->ui, index);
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
    if (!tile || tile->is_game) {
        return;
    }
    if (tile->is_self) {
        announce(app, "Home Tiles", "This app cannot delete itself.",
                 NotifyType_Warning);
        return;
    }
    app->ui.message = NULL;
    app->ui.dialog = UI_DIALOG_DELETE;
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

/* Reading every game at startup would take too long with a large library. */
static void readVisibleGames(const Ui* ui) {
    size_t first = 0;
    size_t end = 0;
    uiVisibleSlots(ui, &first, &end);
    for (size_t slot = first; slot < end; slot++) {
        const size_t index = uiTileAt(ui, slot);
        Tile* tile = &g_catalog.tiles[index];
        if (!tile->is_game || tile->name[0] != '\0') {
            continue;
        }
        static GameDetails details;
        if (gamesReadDetails(tile->title_id, &details)) {
            iconSet(index, details.jpeg, details.jpeg_size);
        }
        /* A name also marks the game as read, so that a failure is not
         * repeated at each image. */
        (void)snprintf(tile->name, sizeof(tile->name), "%s",
                       details.name[0] ? details.name : "Unknown game");
    }
}

static bool draw(App* app, Framebuffer* framebuffer) {
    readVisibleGames(&app->ui);
    u32 stride_bytes = 0;
    u32* pixels = framebufferBegin(framebuffer, &stride_bytes);
    if (!pixels) {
        return false;
    }
    uiDraw(&app->ui, pixels, stride_bytes / sizeof(*pixels));
    framebufferEnd(framebuffer);
    return true;
}

static void showProgress(void* context, uint64_t done, uint64_t total) {
    App* app = context;
    const Notification notification = {
        .title = "Updating Home Tiles",
        .text = done < total ? "Downloading..." : "Installing...",
        .type = NotifyType_Info,
        /* The plugin restart that follows the download takes a while. */
        .duration_ms = 10000,
        .progress = done,
        .progress_total = total,
        .ignore_touch = true};
    if (app->card == 0 || !notifyUpdate(app->card, &notification)) {
        app->card = notifyShow(&notification);
    }
}

/* Returns once the update is installed or has failed. The screen keeps the
 * same picture meanwhile. */
static void installUpdate(App* app, Framebuffer* framebuffer) {
    static char busy[RELEASE_TAG_MAX + 16];
    (void)snprintf(busy, sizeof(busy), "Installing %s", app->update->tag);
    app->ui.busy = busy;
    app->ui.message = NULL;
    (void)draw(app, framebuffer);

    const UpdatePaths paths = {PLUGIN_PATH, app->own_path};
    const UpdateConsole console = {httpsGet, pluginRestart, showProgress, app};
    UpdateResult result;
    static char error[192];
    const bool ok = updateInstall(app->update, &paths, &console, &result,
                                  error, sizeof(error));
    app->ui.busy = NULL;
    if (!ok) {
        announce(app, "Update failed", error, NotifyType_Error);
        return;
    }
    app->update = NULL;
    app->ui.update_tag = NULL;
    if (result.companion_replaced && envHasNextLoad()) {
        static char arguments[NRO_TITLE_FS_PATH_MAX + 16];
        (void)snprintf(arguments, sizeof(arguments), "\"%s\" %s",
                       app->own_path, UPDATED_ARGUMENT);
        app->relaunch = R_SUCCEEDED(envSetNextLoad(app->own_path, arguments));
        if (app->relaunch) {
            return;
        }
    }
    const char* outcome = result.companion_replaced ? "Open it again to use it."
                          : result.plugin_replaced ? "The plugin was updated."
                                                   : "No file had changed.";
    announce(app, "Home Tiles updated", outcome, NotifyType_Success);
}

/* True when the update check just finished and the screen must change. */
static bool pollUpdate(App* app) {
    const Release* newer = NULL;
    const char* error = NULL;
    if (!updaterPoll(&newer, &error)) {
        return false;
    }
    if (newer) {
        static char text[RELEASE_TAG_MAX + 32];
        (void)snprintf(text, sizeof(text), "Press R to install %s.",
                       newer->tag);
        app->update = newer;
        app->ui.update_tag = newer->tag;
        announce(app, "Update available", text, NotifyType_Info);
    } else if (error && !app->ui.message) {
        (void)snprintf(app->message, sizeof(app->message),
                       "Update check failed: %s", error);
        app->ui.message = app->message;
    }
    return true;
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
    if (!uiHasMoved(ui)) {
        uiStopMove(ui);
        return;
    }
    /* Moving a tile is also how to turn the custom order on. */
    const bool was_enabled = g_catalog.order_enabled;
    g_catalog.order_enabled = true;
    if (catalogSaveOrder(&g_catalog)) {
        uiStopMove(ui);
        announce(app, "Tile order saved",
                 "The plugin will apply it to HOME.", NotifyType_Success);
    } else {
        g_catalog.order_enabled = was_enabled;
        announce(app, "Tile order not saved",
                 "The SD card could not be written.", NotifyType_Error);
    }
}

static void resetOrder(App* app) {
    static uint32_t last_played[CATALOG_MAX_TILES];
    if (!gamesReadLastPlayed(&g_catalog, last_played)) {
        announce(app, "Order not reset", "The play history could not be read.",
                 NotifyType_Error);
        return;
    }
    for (size_t i = 0; i < g_catalog.count; i++) {
        if (g_catalog.tiles[i].is_self) {
            last_played[i] = UINT32_MAX; // Running now.
        }
    }
    if (catalogResetOrder(&g_catalog, last_played)) {
        app->ui.selected = 0;
        app->ui.first_row = 0;
        announce(app, "Order reset", "HOME updates within about 5 seconds.",
                 NotifyType_Success);
    } else {
        announce(app, "Order not reset", "The SD card could not be written.",
                 NotifyType_Error);
    }
}

/* Returns false when the count is not known, which keeps the setting usable. */
static bool hasSingleUser(void) {
    s32 count = 0;
    if (R_FAILED(accountInitialize(AccountServiceType_Application))) {
        return false;
    }
    const Result rc = accountGetUserCount(&count);
    accountExit();
    return R_SUCCEEDED(rc) && count == 1;
}

static void toggleBypassUser(App* app) {
    if (catalogSetBypassUser(&g_catalog, !g_catalog.bypass_user)) {
        app->ui.message = NULL;
    } else {
        announce(app, "Setting not saved", "The SD card could not be written.",
                 NotifyType_Error);
    }
}

static void changeSetting(App* app) {
    if (!uiCanChangeSetting(&app->ui)) {
        return;
    }
    const bool enabled = g_catalog.order_enabled;
    if (app->ui.setting == UI_SETTING_RESET) {
        app->ui.dialog = UI_DIALOG_RESET;
    } else if (app->ui.setting == UI_SETTING_ORDER) {
        setOrderOptions(app, !enabled, g_catalog.recent_first);
    } else if (app->ui.setting == UI_SETTING_BYPASS_USER) {
        toggleBypassUser(app);
    } else {
        setOrderOptions(app, true, !g_catalog.recent_first);
    }
}

/* In the handlers below, B wins when it is pressed with another button. */

static void handleDialog(App* app, u64 pressed, int dy) {
    Ui* ui = &app->ui;
    const UiDialog dialog = ui->dialog;
    if (dialog == UI_DIALOG_SETTINGS) {
        if (pressed & (HidNpadButton_B | HidNpadButton_Minus)) {
            ui->dialog = UI_DIALOG_NONE;
        } else if (pressed & HidNpadButton_A) {
            changeSetting(app);
            if (ui->message) {
                ui->dialog = UI_DIALOG_NONE; // It is behind the settings.
            }
        } else if (dy != 0 && (int)ui->setting + dy >= 0 &&
                   (int)ui->setting + dy < UI_SETTING_COUNT) {
            ui->setting = (UiSetting)((int)ui->setting + dy);
        }
    } else if (pressed & HidNpadButton_B) {
        ui->dialog = dialog == UI_DIALOG_RESET ? UI_DIALOG_SETTINGS
                                               : UI_DIALOG_NONE;
    } else if (pressed & HidNpadButton_A) {
        ui->dialog = UI_DIALOG_NONE;
        if (dialog == UI_DIALOG_RESET) {
            resetOrder(app);
        } else {
            deleteSelected(app);
        }
    }
}

static void handleMove(App* app, u64 pressed, int dx, int dy) {
    Ui* ui = &app->ui;
    if (pressed & HidNpadButton_B) {
        uiCancelMove(ui, &g_catalog);
        ui->message = NULL;
    } else if (pressed & (HidNpadButton_X | HidNpadButton_A)) {
        validateMove(app);
    } else if (pressed & (HidNpadButton_ZL | HidNpadButton_ZR)) {
        uiMoveGrabbedToEdge(ui, &g_catalog, (pressed & HidNpadButton_ZR) != 0);
    } else if (dx || dy) {
        uiMoveGrabbed(ui, &g_catalog, dx, dy);
    }
}

static void handleGrid(App* app, Framebuffer* framebuffer, u64 pressed, int dx,
                       int dy) {
    Ui* ui = &app->ui;
    if (pressed & HidNpadButton_A) {
        toggleSelected(app);
    } else if (pressed & HidNpadButton_Plus) {
        askDelete(app);
    } else if ((pressed & HidNpadButton_Minus) && g_catalog.count > 0) {
        ui->message = NULL;
        ui->setting = UI_SETTING_ORDER;
        ui->single_user = hasSingleUser();
        ui->dialog = UI_DIALOG_SETTINGS;
    } else if (pressed & HidNpadButton_X) {
        ui->message = NULL;
        uiStartMove(ui);
    } else if ((pressed & HidNpadButton_R) && app->update) {
        installUpdate(app, framebuffer);
    } else if (pressed & (HidNpadButton_ZL | HidNpadButton_ZR)) {
        uiMovePage(ui, pressed & HidNpadButton_ZR ? 1 : -1);
    } else if (dx || dy) {
        uiMove(ui, dx, dy);
    }
}

static void run(App* app, Framebuffer* framebuffer) {
    /* Only draw after an input: the last image stays on the screen. */
    bool changed = true;
    u64 frames = 0;
    while (!app->relaunch && appletMainLoop()) {
        if (frames++ % DONOR_CHECK_FRAMES == 0) {
            changed = checkDonor(app) || changed;
        }
        changed = pollUpdate(app) || changed;
        if (changed && !draw(app, framebuffer)) {
            return;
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
        changed = pressed != 0 || dx != 0 || dy != 0;
        if (app->ui.dialog != UI_DIALOG_NONE) {
            handleDialog(app, pressed, dy);
        } else if (app->ui.moving) {
            handleMove(app, pressed, dx, dy);
        } else if (pressed & HidNpadButton_B) {
            return;
        } else {
            handleGrid(app, framebuffer, pressed, dx, dy);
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
    /* With a single player allowed, HID disconnects any second controller,
     * including the virtual one that khtools connects. */
    padConfigureInput(8, HidNpadStyleSet_NpadStandard);
    padInitializeAny(&app.pad);
    padRepeaterInitialize(&app.repeater, REPEAT_DELAY_FRAMES,
                          REPEAT_INTERVAL_FRAMES);
    app.ui.catalog = &g_catalog;
    app.ui.version = "v" HOME_TILES_VERSION;
    app.own_path = argc > 0 && titlePathIsNro(argv[0]) ? argv[0] : NULL;
    static HomeListing home;
    const bool listed = gamesInitialize() && gamesListHome(&home);
    const bool loaded = catalogLoad(&g_catalog, argc > 0 ? argv[0] : NULL,
                                    listed ? &home : NULL);
    if (g_catalog.count > 0 && !loaded) {
        app.ui.message = "Some files or the tile order could not be read.";
    } else if (g_catalog.count > 0 && !listed) {
        app.ui.message = "The games could not be listed. Their places are kept.";
    }
    if (!openFonts()) {
        gamesExit();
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
            if (argc > 1 && strcmp(argv[1], UPDATED_ARGUMENT) == 0) {
                announce(&app, "Home Tiles updated",
                         "Version " HOME_TILES_VERSION " is running.",
                         NotifyType_Success);
            }
            (void)updaterStart();
            run(&app, &framebuffer);
            updaterStop();
            notifyExit();
        }
        framebufferClose(&framebuffer);
    }
    plExit();
    gamesExit();
    return R_SUCCEEDED(rc) ? 0 : 1;
}
