# The optional app that shows and hides tiles. It needs sw2-notify-lib next to
# this repository; the plugin does not.
SW2NOTIFY ?= ../sw2-notify-lib
-include $(SW2NOTIFY)/notify.mk
MANAGER := $(BUILD)/sw2-tile-manager
MANAGER_ICON := src/manager/icon.jpg
MANAGER_CATALOG_SRC := src/manager/catalog.c src/mounter/nso.c \
    src/shared/title_files.c src/shared/tile_order.c
MANAGER_UI_SRC := src/manager/ui.c src/manager/icons.c src/mounter/nro.c \
    src/mounter/default_icon.c $(MANAGER_CATALOG_SRC)
# Installing a release, apart from what talks to the console.
MANAGER_UPDATE_SRC := src/manager/http.c src/manager/release.c \
    src/manager/update.c src/shared/sha256.c
MANAGER_SRC := src/manager/main.c src/manager/https.c src/manager/updater.c \
    src/manager/plugin_restart.c src/manager/games.c \
    src/mounter/donor.c src/mounter/npdm.c $(MANAGER_UI_SRC) $(MANAGER_UPDATE_SRC)
MANAGER_HEADERS := $(wildcard src/manager/*.h src/mounter/*.h src/shared/*.h) \
    manager.mk Makefile
# -isystem: the warnings of the stb headers are not ours to fix.
# The kaiHEN headers come from the copy the plugin builds with.
MANAGER_FLAGS := $(SW2NOTIFY_CFLAGS) -isystem $(SW2NOTIFY)/third_party \
    -I$(KAIHEN_SDK)/include -DHOME_TILES_VERSION='"$(VERSION)"'

.PHONY: manager check-manager test-manager manager-preview manager-deps
manager: $(MANAGER).nro

manager-deps:
	@test -f $(SW2NOTIFY)/notify.mk || { \
	    echo "sw2-notify-lib not found in $(SW2NOTIFY). Clone it there or set SW2NOTIFY." >&2; \
	    exit 1; }

check-manager: | manager-deps $(KAIHEN_LIB)
	$(CC) $(CFLAGS) $(MANAGER_FLAGS) -fsyntax-only $(MANAGER_SRC)

$(MANAGER).elf: $(MANAGER_SRC) $(MANAGER_HEADERS) $(SW2NOTIFY_LIB) \
    $(SW2NOTIFY_HEADERS) | $(BUILD) manager-deps $(KAIHEN_LIB)
	$(CC) $(CFLAGS) $(MANAGER_FLAGS) $(LDFLAGS) \
	    -Wl,--nx-module-name=sw2-tile-manager $(MANAGER_SRC) \
	    $(SW2NOTIFY_LIB) -L$(SDK)/lib -lounce -lm -o $@

$(MANAGER).nro: $(MANAGER).elf $(MANAGER_ICON)
	$(DEVKITPRO)/tools/bin/nacptool --create "Home Tiles" "sw2-home-tiles" \
	    $(VERSION) $(MANAGER).nacp
	$(DEVKITPRO)/tools/bin/elf2nro $< $@ --icon=$(MANAGER_ICON) \
	    --nacp=$(MANAGER).nacp

$(BUILD)/test_manager: tests/test_manager.c $(MANAGER_CATALOG_SRC) \
    $(MANAGER_HEADERS) | $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -DMOUNTER_SD_PREFIX='"."' \
	    tests/test_manager.c $(MANAGER_CATALOG_SRC) -o $@

$(BUILD)/test_update: tests/test_update.c $(MANAGER_UPDATE_SRC) \
    $(MANAGER_HEADERS) | $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -DMOUNTER_SD_PREFIX='"."' \
	    tests/test_update.c $(MANAGER_UPDATE_SRC) -o $@

$(BUILD)/test_ui: tests/test_ui.c $(MANAGER_UI_SRC) $(MANAGER_HEADERS) \
    | $(BUILD) manager-deps
	$(HOST_CC) $(HOST_CFLAGS) $(MANAGER_FLAGS) -DMOUNTER_SD_PREFIX='"."' \
	    tests/test_ui.c $(MANAGER_UI_SRC) -lm -o $@

test-manager: $(BUILD)/test_manager $(BUILD)/test_ui $(BUILD)/test_update
	./$(BUILD)/test_manager
	./$(BUILD)/test_ui
	./$(BUILD)/test_update

# Example: make manager-preview PREVIEW_SD=path/to/sd PREVIEW_SELECTED=1
PREVIEW_FONTS ?= /usr/share/fonts/truetype/noto/NotoSans-Regular.ttf
PREVIEW_SD ?= .
PREVIEW_SELECTED ?= 0
$(BUILD)/manager_preview: tests/manager_preview.c $(MANAGER_UI_SRC) \
    $(MANAGER_HEADERS) | $(BUILD) manager-deps
	$(HOST_CC) $(HOST_CFLAGS) $(MANAGER_FLAGS) \
	    -DMOUNTER_SD_PREFIX='"."' tests/manager_preview.c \
	    $(MANAGER_UI_SRC) -lm -o $@

manager-preview: $(BUILD)/manager_preview
	./$< $(PREVIEW_SD) $(BUILD)/manager.ppm $(PREVIEW_SELECTED) $(PREVIEW_FONTS)
