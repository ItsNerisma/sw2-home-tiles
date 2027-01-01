# The library of kaiHEN 1.0.0, pinned rather than taken from the installed
# portlib: HEN only starts plugins whose library uses its startup protocol.
# 1.0.0 uses version 2, and main uses version 3 since 0595f95, so moving this
# revision past that commit drops support for 1.0.0.
KAIHEN_REPO ?= ouncebrew/kaihen
KAIHEN_REV := fc233a0618d8b3b5e1fbdfd3e2056612798c0f17
KAIHEN_SHA256 := 193d9c0be9edf7640379fc9a6dd6ac642334c89f0781551d461ce877c83e069c
KAIHEN_DEPS := $(BUILD)/deps/kaihen-$(KAIHEN_REV)
KAIHEN_TARBALL_DIR := $(notdir $(KAIHEN_REPO))-$(KAIHEN_REV)
KAIHEN_ARCHIVE ?= $(KAIHEN_DEPS).tar.gz
KAIHEN_SDK := $(KAIHEN_DEPS)/libkaihen
KAIHEN_LIB := $(KAIHEN_SDK)/build/libkaihen_plugin.a
KAIHEN_FLAGS := -I$(KAIHEN_SDK)/include $(CFLAGS)
KAIHEN_OUT := $(BUILD)/kaihen/plugins/$(APP_NAME)
KAIHEN_PLUGIN := $(KAIHEN_OUT)/$(APP_NAME)
KAIHEN_CATALOG_SRC := src/kaihen/home.c src/kaihen/home_order.c src/kaihen/install.c \
    src/mounter/titles.c src/mounter/nro.c src/mounter/nso.c \
    src/mounter/npdm.c src/mounter/nca.c src/mounter/donor.c \
    src/mounter/default_icon.c src/shared/sha256.c
KAIHEN_PLUGIN_SRC := src/kaihen/plugin.c src/kaihen/heap.c \
    src/kaihen/running.c src/kaihen/fs_patch.c \
    src/kaihen/donor_fetch.c src/shared/title_files.c \
    src/shared/tile_order.c \
    src/mounter/power.c src/mounter/tickets.c src/mounter/ticket.c \
    $(KAIHEN_CATALOG_SRC) src/mounter/registry.c \
    src/mounter/fs_patch_code.c
# The plugin embeds the NRO host in the tile of each NRO.
KAIHEN_BLOB_OBJ := $(BUILD)/obj/mounter/nro_host_blob.o
KAIHEN_HEADERS := $(wildcard src/kaihen/*.h src/shared/*.h src/mounter/*.h) kaihen.mk Makefile

KAIHEN_TEST_SRC := tests/test_kaihen.c tests/nro_host_blob.c \
    src/shared/title_files.c src/shared/tile_order.c $(KAIHEN_CATALOG_SRC)

.PHONY: kaihen-sdk kaihen check-kaihen test-kaihen
test-kaihen: $(BUILD)/test_kaihen
	./$(BUILD)/test_kaihen

$(BUILD)/test_kaihen: $(KAIHEN_TEST_SRC) $(KAIHEN_HEADERS) $(SW2LOG_HOST_LIB) | $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -DMOUNTER_SD_PREFIX='"."' $(KAIHEN_TEST_SRC) $(SW2LOG_HOST_LIB) -o $@

kaihen-sdk: $(KAIHEN_LIB)
kaihen: $(KAIHEN_PLUGIN).nso

$(KAIHEN_DEPS).tar.gz:
	mkdir -p $(@D)
	curl -fLsS --retry 2 -o $@.part https://codeload.github.com/$(KAIHEN_REPO)/tar.gz/$(KAIHEN_REV)
	mv $@.part $@

$(KAIHEN_LIB): $(KAIHEN_ARCHIVE)
	printf '%s  %s\n' '$(KAIHEN_SHA256)' '$<' | sha256sum -c -
	mkdir -p $(KAIHEN_DEPS)
	tar -xzf $< -C $(KAIHEN_DEPS) --strip-components=1 $(KAIHEN_TARBALL_DIR)/libkaihen
	$(MAKE) -C $(KAIHEN_SDK) LIBOUNCE=$(abspath $(SDK)) build/libkaihen_plugin.a

check-kaihen: $(KAIHEN_LIB)
	$(CC) $(KAIHEN_FLAGS) -fsyntax-only $(KAIHEN_PLUGIN_SRC)

$(KAIHEN_PLUGIN).elf: $(KAIHEN_PLUGIN_SRC) $(KAIHEN_BLOB_OBJ) $(KAIHEN_HEADERS) $(KAIHEN_LIB) $(SW2LOG_LIB) $(SW2LOG_HEADERS)
	mkdir -p $(@D)
	$(CC) $(KAIHEN_FLAGS) $(LDFLAGS) -Wl,--nx-module-name=$(APP_NAME) \
	    $(KAIHEN_PLUGIN_SRC) $(KAIHEN_BLOB_OBJ) $(SW2LOG_LIB) $(KAIHEN_LIB) $(LIBS) -o $@

$(KAIHEN_PLUGIN).nso: $(KAIHEN_PLUGIN).elf
	$(ELF2NSO) $< $@
