DEVKITPRO ?= /opt/devkitpro
export DEVKITPRO
SDK := $(DEVKITPRO)/libounce
CC := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-gcc
ELF2NSO := $(DEVKITPRO)/tools/bin/elf2nso
HOST_CC ?= cc
.DEFAULT_GOAL := all
include $(SDK)/switch2_cpu.mk

ARCH_FLAGS := $(SWITCH2_CPU) -mtp=soft -fPIE
CFLAGS := $(ARCH_FLAGS) -O2 -Wall -Wextra -Werror \
          -ffunction-sections -fdata-sections -D__SWITCH__ -D__SWITCH2__ \
          -I$(SDK)/include -Isrc
LDFLAGS := $(ARCH_FLAGS) -specs=$(SDK)/switch.specs -Wl,--gc-sections
LIBS := -L$(SDK)/lib -lounce_core

BUILD := build
MONTER_C_SOURCES := \
    src/mounter/main.c \
    src/mounter/boot.c \
    src/mounter/child_sm.c \
    src/mounter/power.c \
    src/mounter/child_fs.c \
    src/mounter/installed_donor.c \
    src/mounter/tickets.c \
    src/mounter/ticket.c \
    src/mounter/fs_patch.c \
    src/mounter/fs_patch_code.c \
    src/log.c \
    src/mounter/nro.c \
    src/mounter/nso.c \
    src/mounter/npdm.c \
    src/mounter/nca.c \
    src/mounter/donor.c \
    src/mounter/registry.c \
    src/mounter/fs_endpoint.c \
    src/mounter/hook.c \
    src/mounter/titles.c \
    src/mounter/sync.c \
    src/mounter/default_icon.c \
    src/shared/title_files.c \
    src/shared/sha256.c
MONTER_OBJECTS := \
    $(patsubst src/%.c,$(BUILD)/obj/%.o,$(MONTER_C_SOURCES)) \
    $(BUILD)/obj/mounter/stub_blob.o
STUB_C_SOURCES := src/stub/main.c src/log.c src/shared/title_files.c
STUB_OBJECTS := \
    $(BUILD)/obj/stub/main.o $(BUILD)/obj/stub/log.o \
    $(BUILD)/obj/stub/nro_entry.o $(BUILD)/obj/shared/title_files.o
PROBE_C_SOURCES := \
    src/probe/aci0.c \
    src/mounter/boot.c \
    src/mounter/child_sm.c \
    src/log.c
PROBE_OBJECTS := \
    $(patsubst src/%.c,$(BUILD)/obj/probe/%.o,$(PROBE_C_SOURCES))
PROBE_FS_C_SOURCES := \
    src/probe/fs_probe.c \
    src/mounter/boot.c \
    src/mounter/child_sm.c \
    src/mounter/fs_patch.c \
    src/mounter/fs_patch_code.c \
    src/mounter/registry.c \
    src/mounter/nca.c \
    src/mounter/default_icon.c \
    src/shared/sha256.c \
    src/log.c
PROBE_FS_OBJECTS := \
    $(patsubst src/%.c,$(BUILD)/obj/probe_fs/%.o,$(PROBE_FS_C_SOURCES))



.PHONY: all clean check test probe probe_fs
all: $(BUILD)/mounter.nso $(BUILD)/stub.nso
probe: $(BUILD)/probe.nso
probe_fs: $(BUILD)/probe_fs.nso

check:
	$(CC) $(CFLAGS) -fsyntax-only $(MONTER_C_SOURCES)
	$(CC) $(CFLAGS) -fsyntax-only $(STUB_C_SOURCES) \
	    $(PROBE_C_SOURCES) $(PROBE_FS_C_SOURCES)

# Header changes must rebuild every object: a stale child_sm.o linked the old
# mig:usr handshake name after the protocol header moved to ro:1.
HEADERS := $(wildcard src/*.h src/mounter/*.h src/shared/*.h)

$(BUILD)/obj/%.o: src/%.c $(HEADERS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/obj/probe/%.o: src/%.c $(HEADERS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@
$(BUILD)/obj/probe_fs/%.o: src/%.c $(HEADERS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# Each NSO writes its daily logs under its own deployed name on the SD card.
$(BUILD)/obj/log.o: src/log.c src/log.h Makefile $(HEADERS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DLOG_NSO_NAME='"mounter"' -c $< -o $@
$(BUILD)/obj/stub/log.o: src/log.c src/log.h Makefile $(HEADERS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DLOG_NSO_NAME='"stub"' -c $< -o $@
$(BUILD)/obj/probe/log.o: src/log.c src/log.h Makefile $(HEADERS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DLOG_NSO_NAME='"probe"' -c $< -o $@
$(BUILD)/obj/probe_fs/log.o: src/log.c src/log.h Makefile $(HEADERS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DLOG_NSO_NAME='"probe_fs"' -c $< -o $@

$(BUILD)/obj/stub/nro_entry.o: src/stub/nro_entry.S | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(ARCH_FLAGS) -c $< -o $@

$(BUILD)/obj/mounter/stub_blob.o: src/mounter/stub_blob.S $(BUILD)/stub.nso | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(ARCH_FLAGS) -c $< -o $@

$(BUILD)/stub.elf: $(STUB_OBJECTS)
	$(CC) $(LDFLAGS) $(STUB_OBJECTS) $(LIBS) -o $@

$(BUILD)/stub.nso: $(BUILD)/stub.elf
	$(ELF2NSO) $< $@

$(BUILD)/mounter.elf: $(MONTER_OBJECTS)
	$(CC) $(LDFLAGS) $(MONTER_OBJECTS) $(LIBS) -o $@

$(BUILD)/mounter.nso: $(BUILD)/mounter.elf
	$(ELF2NSO) $< $@

$(BUILD)/probe.elf: $(PROBE_OBJECTS)
	$(CC) $(LDFLAGS) $(PROBE_OBJECTS) $(LIBS) -o $@

$(BUILD)/probe.nso: $(BUILD)/probe.elf
	$(ELF2NSO) $< $@

$(BUILD)/probe_fs.elf: $(PROBE_FS_OBJECTS)
	$(CC) $(LDFLAGS) $(PROBE_FS_OBJECTS) $(LIBS) -o $@

$(BUILD)/probe_fs.nso: $(BUILD)/probe_fs.elf
	$(ELF2NSO) $< $@

$(BUILD):
	mkdir -p $(BUILD)

HOST_CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror -Isrc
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
    src/shared/title_files.c
SYNC_TEST_SOURCES := \
    tests/test_sync.c \
    tests/stub_blob_host.c \
    src/shared/sha256.c \
    src/shared/title_files.c \
    src/mounter/nro.c \
    src/mounter/nso.c \
    src/mounter/npdm.c \
    src/mounter/nca.c \
    src/mounter/donor.c \
    src/mounter/default_icon.c \
    src/mounter/titles.c \
    src/log.c \
    src/mounter/sync.c
TITLES_TEST_SOURCES := \
    tests/test_titles.c \
    src/shared/title_files.c

$(BUILD)/test_formats: $(TEST_SOURCES) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) $(TEST_SOURCES) -o $@

$(BUILD)/test_titles: $(TITLES_TEST_SOURCES) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) $(TITLES_TEST_SOURCES) -o $@

$(BUILD)/test_sync: $(SYNC_TEST_SOURCES) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -DNRO_MOUNTER_DIR='"/tmp/nro-mounter-sync/nro-mounter"' -DNRO_MOUNTER_SD_PREFIX='"/tmp/nro-mounter-sync"' $(SYNC_TEST_SOURCES) -o $@

test: $(BUILD)/test_formats $(BUILD)/test_sync $(BUILD)/test_titles
	./$(BUILD)/test_formats
	./$(BUILD)/test_titles
	./$(BUILD)/test_sync

clean:
	rm -rf $(BUILD)
