DEVKITPRO ?= /opt/devkitpro
export DEVKITPRO
SDK := $(DEVKITPRO)/libounce
CC := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-gcc
ELF2NSO := $(DEVKITPRO)/tools/bin/elf2nso
HOST_CC ?= cc
.DEFAULT_GOAL := all
include $(SDK)/switch2_cpu.mk
SW2LOG ?= ../sw2-log-lib
include $(SW2LOG)/sw2log.mk

ARCH_FLAGS := $(SWITCH2_CPU) -mtp=soft -fPIE
CFLAGS := $(ARCH_FLAGS) -O2 -Wall -Wextra -Werror \
          -ffunction-sections -fdata-sections -D__SWITCH__ -D__SWITCH2__ \
          -I$(SDK)/include -Isrc $(SW2LOG_CFLAGS)
LDFLAGS := $(ARCH_FLAGS) -specs=$(SDK)/switch.specs -Wl,--gc-sections
LIBS := -L$(SDK)/lib -lounce_core

BUILD := build
APP_NAME := sw2-home-tiles
# Of the next release, whose tag is v$(VERSION). The companion installs any
# release with a higher number.
VERSION := 0.4.0
include kaihen.mk
include manager.mk
NRO_HOST_C_SOURCES := src/nro-host/main.c src/shared/title_files.c
NRO_HOST_OBJECTS := \
    $(BUILD)/obj/nro-host/main.o \
    $(BUILD)/obj/nro-host/nro_entry.o $(BUILD)/obj/shared/title_files.o
.PHONY: all clean check test
all: kaihen manager

check: check-kaihen check-manager
	$(CC) $(CFLAGS) -fsyntax-only $(NRO_HOST_C_SOURCES)

# Header changes must rebuild every object.
HEADERS := $(wildcard src/mounter/*.h src/shared/*.h) $(SW2LOG_HEADERS)

$(BUILD)/obj/%.o: src/%.c $(HEADERS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/obj/nro-host/nro_entry.o: src/nro-host/nro_entry.S | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(ARCH_FLAGS) -c $< -o $@

$(BUILD)/obj/mounter/nro_host_blob.o: src/mounter/nro_host_blob.S $(BUILD)/nro-host.nso | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(ARCH_FLAGS) -c $< -o $@

# Both modules log under /switch/$(APP_NAME)/logs/; the NRO host sets its own file suffix.
$(BUILD)/nro-host.elf: $(NRO_HOST_OBJECTS) $(SW2LOG_LIB)
	$(CC) $(LDFLAGS) -Wl,--nx-module-name=$(APP_NAME) \
	    $(NRO_HOST_OBJECTS) $(SW2LOG_LIB) $(LIBS) -o $@

$(BUILD)/nro-host.nso: $(BUILD)/nro-host.elf
	$(ELF2NSO) $< $@

$(BUILD):
	mkdir -p $(BUILD)

HOST_CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror -Isrc $(SW2LOG_CFLAGS)
TEST_SOURCES := \
    tests/test_formats.c \
    src/shared/sha256.c \
    src/mounter/nro.c \
    src/mounter/nso.c \
    src/mounter/npdm.c \
    src/mounter/nca.c \
    src/mounter/fs_patch_code.c \
    src/mounter/donor.c \
    src/mounter/ticket.c \
    src/mounter/default_icon.c \
    src/shared/title_files.c \
    src/shared/tile_order.c
CATALOG_TEST_SOURCES := \
    tests/test_catalog.c \
    tests/nro_host_blob.c \
    src/shared/sha256.c \
    src/shared/title_files.c \
    src/mounter/nro.c \
    src/mounter/nso.c \
    src/mounter/npdm.c \
    src/mounter/nca.c \
    src/mounter/donor.c \
    src/mounter/default_icon.c \
    src/mounter/titles.c \
    src/kaihen/home.c \
    src/kaihen/home_order.c \
    src/kaihen/install.c \
    src/shared/tile_order.c
TITLES_TEST_SOURCES := \
    tests/test_titles.c \
    src/shared/title_files.c
INSTALL_TEST_SOURCES := \
    tests/test_install.c \
    tests/nro_host_blob.c \
    src/kaihen/install.c \
    src/mounter/titles.c \
    src/mounter/nro.c \
    src/mounter/nso.c \
    src/mounter/npdm.c \
    src/mounter/nca.c \
    src/mounter/donor.c \
    src/mounter/default_icon.c \
    src/shared/sha256.c \
    src/shared/title_files.c

$(BUILD)/test_formats: $(TEST_SOURCES) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) $(TEST_SOURCES) -o $@

$(BUILD)/test_order: tests/test_order.c src/shared/tile_order.c \
    src/shared/tile_order.h src/shared/title_files.c src/shared/title_files.h | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -DMOUNTER_SD_PREFIX='"."' \
	    tests/test_order.c src/shared/tile_order.c src/shared/title_files.c -o $@

$(BUILD)/test_titles: $(TITLES_TEST_SOURCES) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) $(TITLES_TEST_SOURCES) -o $@

$(BUILD)/test_install: $(INSTALL_TEST_SOURCES) $(SW2LOG_HOST_LIB) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -DMOUNTER_SD_PREFIX='"."' $(INSTALL_TEST_SOURCES) $(SW2LOG_HOST_LIB) -o $@

$(BUILD)/test_catalog: $(CATALOG_TEST_SOURCES) $(SW2LOG_HOST_LIB) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -DMOUNTER_SD_PREFIX='"/tmp/home-tiles-catalog"' $(CATALOG_TEST_SOURCES) $(SW2LOG_HOST_LIB) -o $@

# tests/power_stub comes first so that its headers replace the SDK's.
$(BUILD)/test_power: tests/test_power.c src/mounter/power.c src/mounter/power.h \
    $(wildcard tests/power_stub/*.h tests/power_stub/switch/services/*.h) | $(BUILD)
	$(HOST_CC) -Itests/power_stub $(HOST_CFLAGS) tests/test_power.c \
	    src/mounter/power.c -o $@

test: $(BUILD)/test_formats $(BUILD)/test_order $(BUILD)/test_catalog \
      $(BUILD)/test_titles $(BUILD)/test_install $(BUILD)/test_power \
      test-kaihen test-manager
	./$(BUILD)/test_formats
	./$(BUILD)/test_order
	./$(BUILD)/test_titles
	./$(BUILD)/test_install
	./$(BUILD)/test_power
	./$(BUILD)/test_catalog

clean:
	rm -rf $(BUILD)
