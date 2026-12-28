# Keep the plugin ABI and its headers together. The installed portlib can be
# older than the HEN build that implements cooperative plugin shutdown.
KAIHEN_REPO ?= HerXayah/okaihen
KAIHEN_REV := f4997d13dc85d13e5b2ba3d7ca7634497fa5dbdb
KAIHEN_SHA256 := 670b5218f6d15b7e87f3ffa74dc124963e066bb6663dd216f5b93ca3609022a5
KAIHEN_DEPS := $(BUILD)/deps/kaihen-$(KAIHEN_REV)
KAIHEN_TARBALL_DIR := $(notdir $(KAIHEN_REPO))-$(KAIHEN_REV)
KAIHEN_ARCHIVE ?= $(KAIHEN_DEPS).tar.gz
KAIHEN_SDK := $(KAIHEN_DEPS)/libkaihen
KAIHEN_LIB := $(KAIHEN_SDK)/build/libkaihen_plugin.a
KAIHEN_FLAGS := -I$(KAIHEN_SDK)/include $(CFLAGS)
KAIHEN_OUT := $(BUILD)/kaihen/plugins/$(APP_NAME)
KAIHEN_PLUGIN := $(KAIHEN_OUT)/$(APP_NAME)
KAIHEN_LAUNCHER := $(KAIHEN_OUT)/sw2-tile-launcher
KAIHEN_CATALOG_SRC := src/kaihen/home.c src/kaihen/install.c \
    src/mounter/titles.c src/mounter/nro.c src/mounter/nso.c \
    src/mounter/npdm.c src/mounter/nca.c src/mounter/donor.c \
    src/mounter/default_icon.c src/shared/sha256.c
KAIHEN_PLUGIN_SRC := src/kaihen/plugin.c src/kaihen/heap.c src/kaihen/router.c \
    src/kaihen/menu.c src/kaihen/running.c src/kaihen/fs_patch.c \
    src/kaihen/donor_fetch.c src/shared/title_files.c \
    src/mounter/power.c src/mounter/tickets.c src/mounter/ticket.c \
    $(KAIHEN_CATALOG_SRC) src/mounter/registry.c \
    src/mounter/fs_patch_code.c
KAIHEN_LAUNCHER_SRC := src/kaihen/launcher.c src/kaihen/reply.c
# The plugin embeds the same NRO host as the legacy mounter.
KAIHEN_BLOB_OBJ := $(BUILD)/obj/mounter/nro_host_blob.o
KAIHEN_HEADERS := $(wildcard src/kaihen/*.h src/shared/*.h src/mounter/*.h) kaihen.mk Makefile

KAIHEN_TEST_SRC := tests/test_kaihen.c tests/nro_host_blob.c src/kaihen/menu.c \
    src/kaihen/router.c \
    src/kaihen/reply.c src/shared/title_files.c $(KAIHEN_CATALOG_SRC)

.PHONY: kaihen-sdk kaihen check-kaihen test-kaihen
test-kaihen: $(BUILD)/test_kaihen
	./$(BUILD)/test_kaihen

$(BUILD)/test_kaihen: $(KAIHEN_TEST_SRC) $(KAIHEN_HEADERS) $(SW2LOG_HOST_LIB) | $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -DMOUNTER_SD_PREFIX='"."' $(KAIHEN_TEST_SRC) $(SW2LOG_HOST_LIB) -o $@

kaihen-sdk: $(KAIHEN_LIB)
kaihen: $(KAIHEN_PLUGIN).nso $(KAIHEN_LAUNCHER).nro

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
	$(CC) $(KAIHEN_FLAGS) -fsyntax-only $(KAIHEN_PLUGIN_SRC) $(KAIHEN_LAUNCHER_SRC)

$(KAIHEN_PLUGIN).elf: $(KAIHEN_PLUGIN_SRC) $(KAIHEN_BLOB_OBJ) $(KAIHEN_HEADERS) $(KAIHEN_LIB) $(SW2LOG_LIB) $(SW2LOG_HEADERS)
	mkdir -p $(@D)
	$(CC) $(KAIHEN_FLAGS) $(LDFLAGS) -Wl,--nx-module-name=$(APP_NAME) \
	    $(KAIHEN_PLUGIN_SRC) $(KAIHEN_BLOB_OBJ) $(SW2LOG_LIB) $(KAIHEN_LIB) $(LIBS) -o $@

$(KAIHEN_PLUGIN).nso: $(KAIHEN_PLUGIN).elf
	$(ELF2NSO) $< $@

$(KAIHEN_LAUNCHER).elf: $(KAIHEN_LAUNCHER_SRC) $(KAIHEN_HEADERS) $(KAIHEN_LIB)
	mkdir -p $(@D)
	$(CC) $(KAIHEN_FLAGS) $(LDFLAGS) $(KAIHEN_LAUNCHER_SRC) -L$(SDK)/lib -lounce -o $@

$(KAIHEN_LAUNCHER).nro: $(KAIHEN_LAUNCHER).elf
	$(DEVKITPRO)/tools/bin/elf2nro $< $@
