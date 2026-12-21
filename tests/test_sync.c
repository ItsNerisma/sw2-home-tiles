#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "log.h"
#include "mounter/donor.h"
#include "mounter/registry.h"
#include "mounter/sync.h"
#include "shared/nca_mark.h"
#include "shared/title_id.h"

#define SYNC_TEST_ROOT "/tmp/nro-mounter-sync"
#define SYNC_TEST_DIR SYNC_TEST_ROOT "/nro-mounter"

static uint64_t g_registered[64];
static uint8_t g_registered_content[64][NCA_COUNT][16];
static size_t g_register_count;
static uint64_t g_removed[64];
static uint8_t g_removed_storage[64];
static size_t g_remove_count;

static MounterTitleRecord g_installed_records[16];
static size_t g_installed_record_count;
static uint64_t g_list_min;
static uint64_t g_list_max;

bool registryInitialize(void) {
    return true;
}

void registryExit(void) {}

size_t registryListMounterTitles(uint64_t id_min, uint64_t id_max,
                                 MounterTitleRecord* out, size_t max) {
    assert(out != NULL || max == 0u);
    g_list_min = id_min;
    g_list_max = id_max;
    const size_t count =
        g_installed_record_count < max ? g_installed_record_count : max;
    for (size_t i = 0; i < count; i++) {
        out[i] = g_installed_records[i];
    }
    return count;
}

bool registryRegisterTitle(uint64_t title_id, const NcaTitleSet* set,
                           RegisteredTitleInfo* out_info, char* err,
                           size_t err_cap) {
    (void)err;
    (void)err_cap;
    assert(set != NULL && out_info != NULL);
    assert(g_register_count < 64u);
    g_registered[g_register_count] = title_id;
    for (size_t i = 0; i < NCA_COUNT; i++) {
        memcpy(g_registered_content[g_register_count][i], set->content_id[i],
               16u);
    }
    g_register_count++;
    memset(out_info, 0, sizeof(*out_info));
    out_info->valid = true;
    out_info->storage_id = 4u;
    for (size_t i = 0; i < NCA_COUNT; i++) {
        memcpy(out_info->content_id[i], set->content_id[i], 16u);
    }
    return true;
}

bool registryRemoveTitle(uint64_t title_id,
                         const RegisteredTitleInfo* info, char* err,
                         size_t err_cap) {
    (void)err;
    (void)err_cap;
    assert(info != NULL && info->valid);
    assert(g_remove_count < 64u);
    g_removed[g_remove_count] = title_id;
    g_removed_storage[g_remove_count] = info->storage_id;
    g_remove_count++;
    return true;
}

static void resetMocks(void) {
    g_register_count = 0u;
    g_remove_count = 0u;
    g_installed_record_count = 0u;
    g_list_min = 0u;
    g_list_max = 0u;
    memset(g_registered, 0, sizeof(g_registered));
    memset(g_registered_content, 0, sizeof(g_registered_content));
    memset(g_removed, 0, sizeof(g_removed));
    memset(g_removed_storage, 0, sizeof(g_removed_storage));
    memset(g_installed_records, 0, sizeof(g_installed_records));
}

static void writeLe32(uint8_t* p, uint32_t value) {
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
    p[2] = (uint8_t)((value >> 16) & 0xFFu);
    p[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static void writeLe64(uint8_t* p, uint64_t value) {
    for (unsigned i = 0; i < 8u; i++) {
        p[i] = (uint8_t)((value >> (8u * i)) & 0xFFu);
    }
}

static void putService(uint8_t* sac, size_t* at, const char* name,
                       bool server) {
    const size_t length = strlen(name);
    sac[(*at)++] =
        (uint8_t)(((length - 1u) & 0x7u) | (server ? 0x80u : 0u));
    memcpy(sac + *at, name, length);
    *at += length;
}

static void writeFile(const char* path, const uint8_t* data, size_t size,
                      const char* mode);

static void writeCodeInfo(const char* path) {
    uint8_t info[NCA_CODE_INFO_BYTES];
    memset(info, 0, sizeof(info));
    for (size_t i = 0; i < NCA_CODE_INFO_BYTES; i++) {
        info[i] = (uint8_t)(i * 17u + 5u);
    }
    info[NCA_CODE_INFO_SIGNED_OFFSET] = 1u;
    writeFile(path, info, sizeof(info), "wb");
}

static size_t buildDonor(uint8_t* data) {
    memset(data, 0, 0x600u);
    memcpy(data, "META", 4u);
    writeLe32(data + 0x70u, 0x400u);
    writeLe32(data + 0x74u, 0x200u);
    writeLe32(data + 0x78u, 0x80u);
    writeLe32(data + 0x7Cu, 0x340u);
    memcpy(data + 0x80u + 0x300u, "ACID", 4u);
    writeLe32(data + 0x80u + 0x30Cu, 1u);
    writeLe64(data + 0x80u + 0x310u, 0x0400000000010000ull);
    writeLe64(data + 0x80u + 0x318u, 0x04FFFFFFFFFFF000ull);
    memcpy(data + 0x400u, "ACI0", 4u);
    writeLe64(data + 0x400u + 0x10u, 0x0400E00000100000ull);
    uint8_t* sac = data + 0x400u + 0x60u;
    size_t sac_size = 0;
    putService(sac, &sac_size, "fsp-srv", false);
    putService(sac, &sac_size, "ldr:ro", false);
    writeLe32(data + 0x400u + 0x20u, 0x40u);
    writeLe32(data + 0x400u + 0x24u, 0x1Cu);
    writeLe32(data + 0x400u + 0x28u, 0x60u);
    writeLe32(data + 0x400u + 0x2Cu, (uint32_t)sac_size);
    return 0x600u;
}

static void writeFile(const char* path, const uint8_t* data, size_t size,
                      const char* mode) {
    FILE* file = fopen(path, mode);
    assert(file != NULL);
    assert(fwrite(data, 1u, size, file) == size);
    fclose(file);
}

static void makeNroFile(const char* path, const char* name) {
    const size_t image_size = 0x1000u;
    const size_t asset_offset = image_size + 0x38u + 0x40u;
    const size_t total = asset_offset + 0x4000u;
    uint8_t* buffer = (uint8_t*)calloc(1u, total);
    assert(buffer != NULL);
    memcpy(buffer + 0x10u, "NRO0", 4u);
    writeLe32(buffer + 0x18u, (uint32_t)image_size);
    memcpy(buffer + image_size, "ASET", 4u);
    writeLe64(buffer + image_size + 0x18u, 0x40u);
    writeLe64(buffer + image_size + 0x20u, 0x4000u);
    uint8_t* nacp = buffer + image_size + 0x40u;
    for (unsigned i = 0; i < 16u; i++) {
        memcpy(nacp + 0x300u * i, name, strlen(name));
    }
    writeFile(path, buffer, total, "wb");
    free(buffer);
}

static void makeNsoFile(const char* path) {
    uint8_t image[0x1100];
    memset(image, 0, sizeof(image));
    memcpy(image, "NSO0", 4u);
    writeLe32(image + 0x10u, 0x100u); /* text file offset */
    writeLe32(image + 0x60u, 0x1000u); /* text file size */
    writeFile(path, image, sizeof(image), "wb");
}

static bool fileExists(const char* path) {
    struct stat info;
    return stat(path, &info) == 0;
}

static void clearNroNso(void) {
    assert(system("rm -f " SYNC_TEST_DIR "/*.nro " SYNC_TEST_DIR
                  "/*.nso") == 0);
}

static MounterTitleRecord makeRecord(uint64_t title_id, uint8_t storage,
                                     const uint8_t ids[NCA_COUNT][16]) {
    MounterTitleRecord record;
    memset(&record, 0, sizeof(record));
    record.title_id = title_id;
    record.info.valid = true;
    record.info.storage_id = storage;
    memcpy(record.info.content_id, ids, sizeof(record.info.content_id));
    return record;
}

static void testMigration(const DonorNpdm* donor) {
    clearNroNso();
    resetMocks();
    assert(syncInitialize(donor));
    makeNroFile(SYNC_TEST_DIR "/0400f00000001000.nro", "Legacy");
    makeNroFile(SYNC_TEST_DIR "/0100000000000000.nro", "Foreign");
    syncPoll();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 1u);
    assert(fileExists(SYNC_TEST_DIR "/0400f00000000000.nro"));
    assert(!fileExists(SYNC_TEST_DIR "/0400f00000001000.nro"));
    assert(fileExists(SYNC_TEST_DIR "/0100000000000000.nro"));
    printf("[PASS] pre-0x2000 title id migration\n");
}

static void testAdoption(const DonorNpdm* donor) {
    uint8_t dummy_ids[NCA_COUNT][16];
    for (size_t c = 0; c < NCA_COUNT; c++) {
        for (size_t b = 0; b < 16u; b++) {
            dummy_ids[c][b] = (uint8_t)(0x10u + c * 0x20u + b);
        }
    }

    /* Capture the content ids built for unchanged.nro at title id 0. */
    clearNroNso();
    resetMocks();
    assert(syncInitialize(donor));
    makeNroFile(SYNC_TEST_DIR "/unchanged.nro", "Unchanged");
    syncPoll();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    uint8_t built_ids[NCA_COUNT][16];
    memcpy(built_ids, g_registered_content[0], sizeof(built_ids));
    assert(fileExists(SYNC_TEST_DIR "/0400f00000000000.nro"));

    /* Orphan adopted title without a file is removed. */
    clearNroNso();
    resetMocks();
    assert(syncInitialize(donor));
    g_installed_records[0] =
        makeRecord(TITLE_ID_FROM_INDEX(1u), 4u, dummy_ids);
    g_installed_record_count = 1u;
    syncAdoptInstalled();
    assert(g_list_min == NRO_MOUNTER_TITLE_ID_BASE);
    assert(g_list_max ==
           NRO_MOUNTER_TITLE_ID_BASE +
               (uint64_t)NRO_MOUNTER_TITLE_ID_COUNT *
                   NRO_MOUNTER_TITLE_ID_STRIDE);
    assert(syncMountedCount() == 1u);
    assert(g_remove_count == 0u);
    syncPoll();
    assert(syncMountedCount() == 0u);
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(1u));
    assert(g_removed_storage[0] == 4u);
    printf("[PASS] adopted orphan removal\n");

    /* Unchanged adopted title re-registers idempotently, no removal. */
    clearNroNso();
    resetMocks();
    assert(syncInitialize(donor));
    makeNroFile(SYNC_TEST_DIR "/0400f00000000000.nro", "Unchanged");
    g_installed_records[0] =
        makeRecord(TITLE_ID_FROM_INDEX(0u), 4u, built_ids);
    g_installed_record_count = 1u;
    syncAdoptInstalled();
    assert(g_register_count == 0u);
    assert(syncMountedCount() == 1u);
    syncPoll();
    assert(g_remove_count == 0u);
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 1u);
    syncPoll();
    assert(g_register_count == 1u); /* size is now known, no rebuild */
    printf("[PASS] adopted unchanged re-register\n");

    /* Changed content replaces the old registration. */
    clearNroNso();
    resetMocks();
    assert(syncInitialize(donor));
    makeNroFile(SYNC_TEST_DIR "/0400f00000000000.nro", "Changed");
    uint8_t old_ids[NCA_COUNT][16];
    memcpy(old_ids, built_ids, sizeof(old_ids));
    old_ids[0][0] ^= 0xFFu;
    g_installed_records[0] =
        makeRecord(TITLE_ID_FROM_INDEX(0u), 4u, old_ids);
    g_installed_record_count = 1u;
    syncAdoptInstalled();
    assert(syncMountedCount() == 1u);
    syncPoll();
    assert(syncMountedCount() == 1u);
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(0u));
    printf("[PASS] adopted changed replacement\n");

    /* A title outside the adoption range is ignored and never removed. */
    clearNroNso();
    resetMocks();
    assert(syncInitialize(donor));
    g_installed_records[0] =
        makeRecord(0x0100000000000000ull, 4u, dummy_ids);
    g_installed_record_count = 1u;
    syncAdoptInstalled();
    assert(syncMountedCount() == 0u);
    assert(g_remove_count == 0u);
    printf("[PASS] out-of-range installation ignored\n");

    /* Duplicate across storages: keep first, remove second. */
    clearNroNso();
    resetMocks();
    assert(syncInitialize(donor));
    g_installed_records[0] =
        makeRecord(TITLE_ID_FROM_INDEX(2u), 5u, dummy_ids);
    g_installed_records[1] =
        makeRecord(TITLE_ID_FROM_INDEX(2u), 4u, dummy_ids);
    g_installed_record_count = 2u;
    syncAdoptInstalled();
    assert(syncMountedCount() == 1u);
    uint64_t tid = 0;
    uint8_t storage = 0;
    assert(syncMountedInfo(0u, &tid, &storage));
    assert(tid == TITLE_ID_FROM_INDEX(2u));
    assert(storage == 5u);
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(2u));
    assert(g_removed_storage[0] == 4u);
    printf("[PASS] duplicate storage handling\n");

    /* Non-adopted entries keep normal removal behavior. */
    clearNroNso();
    resetMocks();
    assert(syncInitialize(donor));
    makeNroFile(SYNC_TEST_DIR "/transient.nro", "Transient");
    syncPoll();
    assert(g_register_count == 1u);
    assert(syncMountedCount() == 1u);
    assert(remove(SYNC_TEST_DIR "/0400f00000000000.nro") == 0);
    syncPoll();
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 0u);
    printf("[PASS] transient entry removal\n");
}

int main(void) {
    assert(system("rm -rf " SYNC_TEST_ROOT) == 0);
    assert(mkdir(SYNC_TEST_ROOT, 0777) == 0);
    assert(mkdir(SYNC_TEST_DIR, 0777) == 0);

    uint8_t donor[0x600];
    const size_t donor_size = buildDonor(donor);
    writeFile(SYNC_TEST_DIR "/donor.npdm", donor, donor_size, "wb");
    writeCodeInfo(SYNC_TEST_DIR "/codeinfo.bin");

    DonorNpdm selected;
    assert(donorScan(SYNC_TEST_ROOT, &selected));
    assert(selected.has_code_info);
    assert(syncInitialize(&selected));
    assert(syncMountedCount() == 0);

    makeNroFile(SYNC_TEST_DIR "/alpha.nro", "Alpha");
    makeNroFile(SYNC_TEST_DIR "/beta.nro", "Beta");
    syncPoll();
    assert(g_register_count == 2u);
    assert(syncMountedCount() == 2u);
    assert(fileExists(SYNC_TEST_DIR "/0400f00000000000.nro"));
    assert(fileExists(SYNC_TEST_DIR "/0400f00000002000.nro"));
    assert(!fileExists(SYNC_TEST_DIR "/alpha.nro"));
    assert(!fileExists(SYNC_TEST_DIR "/beta.nro"));
    assert(syncIsMounterTitle(0x0400F00000000000ull));
    assert(syncIsMounterTitle(0x0400F00000002000ull));
    assert(!syncIsMounterTitle(0x0400F00000001000ull));
    assert(!syncIsMounterTitle(0x0100000000000000ull));

    /* Removing the NRO removes its tile on the next poll. */
    assert(remove(SYNC_TEST_DIR "/0400f00000000000.nro") == 0);
    syncPoll();
    assert(g_remove_count == 1u);
    assert(g_removed[0] == 0x0400F00000000000ull);
    assert(syncMountedCount() == 1u);

    /* A new arbitrary-named NRO reuses the free index. */
    makeNroFile(SYNC_TEST_DIR "/gamma.nro", "Gamma");
    syncPoll();
    assert(g_register_count == 3u);
    assert(g_registered[2] == 0x0400F00000000000ull);
    assert(fileExists(SYNC_TEST_DIR "/0400f00000000000.nro"));
    assert(syncMountedCount() == 2u);

    /* A size change with identical NCAs re-registers without removing. */
    static const uint8_t extra[1] = {0xAAu};
    writeFile(SYNC_TEST_DIR "/0400f00000002000.nro", extra, sizeof(extra),
              "ab");
    syncPoll();
    assert(g_remove_count == 1u);
    assert(g_register_count == 4u);
    assert(g_registered[3] == 0x0400F00000002000ull);
    assert(syncMountedCount() == 2u);

    /* A 16-hex filename outside the allocated range is left untouched. */
    makeNroFile(SYNC_TEST_DIR "/0100000000000000.nro", "Foreign");
    syncPoll();
    assert(g_register_count == 4u);
    assert(syncMountedCount() == 2u);
    assert(fileExists(SYNC_TEST_DIR "/0100000000000000.nro"));

    /* An NSO with a valid title id is mounted directly without renaming. */
    makeNsoFile(SYNC_TEST_DIR "/0400f00000004000.nso");
    syncPoll();
    assert(g_register_count == 5u);
    assert(g_registered[4] == 0x0400F00000004000ull);
    assert(syncMountedCount() == 3u);
    assert(fileExists(SYNC_TEST_DIR "/0400f00000004000.nso"));

    /* An arbitrary-named NSO gets the next free title id and keeps .nso. */
    makeNsoFile(SYNC_TEST_DIR "/omega.nso");
    syncPoll();
    assert(g_register_count == 6u);
    assert(g_registered[5] == 0x0400F00000006000ull);
    assert(syncMountedCount() == 4u);
    assert(fileExists(SYNC_TEST_DIR "/0400f00000006000.nso"));
    assert(!fileExists(SYNC_TEST_DIR "/omega.nso"));

    /* Removing the NSO removes its tile on the next poll. */
    assert(remove(SYNC_TEST_DIR "/0400f00000006000.nso") == 0);
    syncPoll();
    assert(g_remove_count == 2u);
    assert(g_removed[1] == 0x0400F00000006000ull);
    assert(syncMountedCount() == 3u);

    /* Renaming a mounted file to an ignored suffix unmounts it without
     * deleting it; renaming it back remounts the same title id. */
    assert(rename(SYNC_TEST_DIR "/0400f00000004000.nso",
                  SYNC_TEST_DIR "/0400f00000004000.nso.disabled") == 0);
    syncPoll();
    assert(g_remove_count == 3u);
    assert(g_removed[2] == 0x0400F00000004000ull);
    assert(syncMountedCount() == 2u);
    assert(fileExists(SYNC_TEST_DIR "/0400f00000004000.nso.disabled"));
    assert(rename(SYNC_TEST_DIR "/0400f00000004000.nso.disabled",
                  SYNC_TEST_DIR "/0400f00000004000.nso") == 0);
    syncPoll();
    assert(g_register_count == 7u);
    assert(g_registered[6] == 0x0400F00000004000ull);
    assert(syncMountedCount() == 3u);

    /* A shutdown unmounts every title and stops further rescans. */
    syncUnmountAll();
    assert(g_remove_count == 6u);
    assert(syncMountedCount() == 0u);
    syncPoll();
    assert(g_register_count == 7u);

    testMigration(&selected);
    testAdoption(&selected);

    assert(system("rm -rf " SYNC_TEST_ROOT) == 0);
    printf("[PASS] sync scan, rename, remove, rebuild, nso, shutdown, "
           "migration, adoption\n");
    return 0;
}
