#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "sw2log.h"
#include "mounter/donor.h"
#include "mounter/registry.h"
#include "mounter/sync.h"
#include "shared/nca_mark.h"
#include "shared/title_files.h"
#include "shared/title_id.h"

#define SYNC_TEST_ROOT "/tmp/home-tiles-sync"
#define SYNC_TEST_DIR SYNC_TEST_ROOT "/switch/sw2-home-tiles/config"

static size_t buildDonor(uint8_t* data);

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
static bool g_list_incomplete;
static bool g_unreadable_id_set;
static uint64_t g_deleted_id;
static uint64_t g_unreadable_id;
static DonorNpdm g_donor;
static long g_next_mtime = 1700000000;
static uint64_t g_now_ms;
static bool g_register_fails;
static size_t g_register_attempts;
static size_t g_refresh_calls;
static size_t g_refresh_last_count;
static uint64_t g_refresh_last_ids[64];
static uint64_t g_retracted[64];
static size_t g_retract_count;

bool registryInitialize(void) {
    return true;
}

void registryExit(void) {}

size_t registryListMounterTitles(uint64_t id_min, uint64_t id_max,
                                 MounterTitleRecord* out, size_t max,
                                 RegistryListReport* report) {
    assert(out != NULL || max == 0u);
    g_list_min = id_min;
    g_list_max = id_max;
    if (report) {
        memset(report, 0, sizeof(*report));
        report->incomplete = g_list_incomplete;
        if (g_unreadable_id_set) {
            const int index = titleIdIndexFor(id_min, g_unreadable_id);
            if (index >= 0) {
                report->unreadable[index] = true;
            }
        }
    }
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
    if (err_cap > 0u) {
        err[0] = '\0';
    }
    assert(set != NULL && out_info != NULL);
    g_register_attempts++;
    if (g_register_fails) {
        return false;
    }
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

RegistryPresence registryCheckTitle(uint64_t title_id,
                                    const RegisteredTitleInfo* info) {
    assert(info != NULL && info->valid);
    return title_id == g_deleted_id ? REGISTRY_TITLE_DELETED
                                    : REGISTRY_TITLE_INSTALLED;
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

void registryRefreshMenu(const uint64_t* title_ids, size_t count) {
    g_refresh_calls++;
    g_refresh_last_count = count;
    assert(count <= 64u);
    for (size_t i = 0; i < count && title_ids; i++) {
        g_refresh_last_ids[i] = title_ids[i];
    }
}

bool registryRetractTile(uint64_t title_id, char* err, size_t err_cap) {
    if (err_cap > 0u) {
        err[0] = '\0';
    }
    assert(g_retract_count < 64u);
    g_retracted[g_retract_count++] = title_id;
    return true;
}

static void resetMocks(void) {
    g_register_fails = false;
    g_register_attempts = 0u;
    g_refresh_calls = 0u;
    g_refresh_last_count = 0u;
    g_retract_count = 0u;
    g_register_count = 0u;
    g_remove_count = 0u;
    g_installed_record_count = 0u;
    g_list_min = 0u;
    g_list_max = 0u;
    g_list_incomplete = false;
    g_unreadable_id_set = false;
    g_unreadable_id = 0u;
    g_deleted_id = 0u;
    memset(g_registered, 0, sizeof(g_registered));
    memset(g_registered_content, 0, sizeof(g_registered_content));
    memset(g_removed, 0, sizeof(g_removed));
    memset(g_removed_storage, 0, sizeof(g_removed_storage));
    memset(g_installed_records, 0, sizeof(g_installed_records));
}

static void writeFixtureDonor(void);

static void resetFixture(void) {
    assert(system("rm -rf '" SYNC_TEST_ROOT "'") == 0);
    assert(mkdir(SYNC_TEST_ROOT, 0777) == 0);
    assert(mkdir(SYNC_TEST_ROOT "/switch", 0777) == 0);
    assert(mkdir(SYNC_TEST_ROOT "/switch/sw2-home-tiles", 0777) == 0);
    assert(mkdir(SYNC_TEST_DIR, 0777) == 0);
    assert(mkdir(SYNC_TEST_ROOT "/switch/apps", 0777) == 0);
    assert(mkdir(SYNC_TEST_ROOT "/switch/webfile", 0777) == 0);
    writeFixtureDonor();
    resetMocks();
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

static void fsPath(const char* sd_path, char out[NRO_TITLE_FS_PATH_MAX]) {
    assert(titlePathToFs(sd_path, out, NRO_TITLE_FS_PATH_MAX));
}

static void bumpMtimeAt(const char* path) {
    g_next_mtime++;
    const struct timespec times[2] = {
        {g_next_mtime, 123456000},
        {g_next_mtime, 123456000},
    };
    assert(utimensat(AT_FDCWD, path, times, 0) == 0);
}

static void writeFileDirect(const char* path, const uint8_t* data,
                            size_t size, const char* mode) {
    FILE* file = fopen(path, mode);
    assert(file != NULL);
    assert(fwrite(data, 1u, size, file) == size);
    fclose(file);
}

static void writeText(const char* path, const char* text) {
    writeFileDirect(path, (const uint8_t*)text, strlen(text), "wb");
}

static void writeIds(const char* text) {
    writeText(MOUNTER_IDS_PATH, text);
    bumpMtimeAt(MOUNTER_IDS_PATH);
}

static void readText(const char* path, char* out, size_t cap) {
    FILE* file = fopen(path, "rb");
    assert(file != NULL);
    const size_t got = fread(out, 1u, cap - 1u, file);
    assert(!ferror(file));
    out[got] = '\0';
    fclose(file);
}

static void writeCodeInfo(const char* path) {
    uint8_t info[NCA_CODE_INFO_BYTES];
    memset(info, 0, sizeof(info));
    for (size_t i = 0; i < NCA_CODE_INFO_BYTES; i++) {
        info[i] = (uint8_t)(i * 17u + 5u);
    }
    info[NCA_CODE_INFO_SIGNED_OFFSET] = 1u;
    writeFileDirect(path, info, sizeof(info), "wb");
}

static void writeFixtureDonor(void) {
    uint8_t donor[0x600];
    const size_t donor_size = buildDonor(donor);
    writeFileDirect(SYNC_TEST_DIR "/donor.npdm", donor, donor_size, "wb");
    writeCodeInfo(SYNC_TEST_DIR "/codeinfo.bin");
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
    putService(sac, &sac_size, "bsd:u", false);
    writeLe32(data + 0x400u + 0x20u, 0x40u);
    writeLe32(data + 0x400u + 0x24u, 0x1Cu);
    writeLe32(data + 0x400u + 0x28u, 0x60u);
    writeLe32(data + 0x400u + 0x2Cu, (uint32_t)sac_size);
    return 0x600u;
}

static void bumpMtimeFs(const char* sd_path);

static void makeNroFileFs(const char* sd_path, const char* name,
                          const char* author) {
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
    if (name) {
        assert(strlen(name) < 0x200u);
        for (unsigned i = 0; i < 16u; i++) {
            memcpy(nacp + 0x300u * i, name, strlen(name));
        }
    }
    if (author) {
        assert(strlen(author) < 0x100u);
        for (unsigned i = 0; i < 16u; i++) {
            memcpy(nacp + 0x300u * i + 0x200u, author, strlen(author));
        }
    }
    char full[NRO_TITLE_FS_PATH_MAX];
    fsPath(sd_path, full);
    writeFileDirect(full, buffer, total, "wb");
    free(buffer);
    bumpMtimeFs(sd_path);
}

/* An uncompressed NSO0 whose code optionally loads the loader attach magic
 * and whose rodata optionally names mig:usr, as the loader's does. */
static void writeNsoFs(const char* sd_path, bool loader_child, bool loader) {
    uint8_t image[0x1200];
    memset(image, 0, sizeof(image));
    memcpy(image, "NSO0", 4u);
    writeLe32(image + 0x10u, 0x100u);  /* text file offset */
    writeLe32(image + 0x18u, 0x1000u); /* text size */
    writeLe32(image + 0x60u, 0x1000u);
    writeLe32(image + 0x20u, 0x1100u); /* rodata file offset */
    writeLe32(image + 0x28u, 0x100u);  /* rodata size */
    writeLe32(image + 0x64u, 0x100u);
    if (loader_child) {
        writeLe32(image + 0x100u, 0x5289AA68u); /* movz w8, #0x4d53 */
        writeLe32(image + 0x108u, 0x72A628C8u); /* movk w8, #0x3146, lsl 16 */
    }
    if (loader) {
        memcpy(image + 0x1100u, "mig:usr", 7u);
    }
    char full[NRO_TITLE_FS_PATH_MAX];
    fsPath(sd_path, full);
    writeFileDirect(full, image, sizeof(image), "wb");
    bumpMtimeFs(sd_path);
}

static void makeNsoFileFs(const char* sd_path) {
    writeNsoFs(sd_path, false, false);
}

static void makeDirFs(const char* sd_path) {
    char full[NRO_TITLE_FS_PATH_MAX];
    fsPath(sd_path, full);
    assert(mkdir(full, 0777) == 0);
}

static void markerPath(unsigned index, char* out, size_t cap) {
    char hex[17];
    titleIdFormat(TITLE_ID_FROM_INDEX(index), hex);
    snprintf(out, cap, "%s/%s", MOUNTER_HIDDEN_DIR, hex);
}

static void hideIndex(unsigned index) {
    char path[NRO_TITLE_FS_PATH_MAX];
    (void)mkdir(MOUNTER_HIDDEN_DIR, 0777);
    markerPath(index, path, sizeof(path));
    writeText(path, "hidden\n");
}

static void unhideIndex(unsigned index) {
    char path[NRO_TITLE_FS_PATH_MAX];
    markerPath(index, path, sizeof(path));
    assert(remove(path) == 0);
}

/* Polls at the normal pace. */
static void pollOnce(void) {
    g_now_ms += 5000u;
    syncPoll(g_now_ms);
}

/* A change seen by one poll is applied by the next one. */
static void pollTwice(void) {
    pollOnce();
    pollOnce();
}

static void bumpMtimeFs(const char* sd_path) {
    char full[NRO_TITLE_FS_PATH_MAX];
    fsPath(sd_path, full);
    bumpMtimeAt(full);
}

static void removeFs(const char* sd_path) {
    char full[NRO_TITLE_FS_PATH_MAX];
    fsPath(sd_path, full);
    assert(remove(full) == 0);
}

static void renameFs(const char* old_sd_path, const char* new_sd_path) {
    char old_full[NRO_TITLE_FS_PATH_MAX];
    char new_full[NRO_TITLE_FS_PATH_MAX];
    fsPath(old_sd_path, old_full);
    fsPath(new_sd_path, new_full);
    assert(rename(old_full, new_full) == 0);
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

static void testScanAndMount(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNsoFileFs("/switch/apps/beta.nso");
    makeNroFileFs("/switch/top.nro", "Top", NULL);
    makeNroFileFs("/switch/apps/._alpha.nro", "Junk", NULL);
    makeDirFs("/switch/apps/deep");
    makeNroFileFs("/switch/apps/deep/deep.nro", "Deep", NULL);
    writeText(SYNC_TEST_ROOT "/switch/apps/readme.txt", "not an nro");
    writeText(SYNC_TEST_ROOT "/switch/apps/broken.nso", "not an nso");

    assert(syncInitialize(&g_donor));
    pollOnce();
    assert(syncMountedCount() == 3u);
    assert(g_remove_count == 0u);
    assert(syncIsMounterTitle(TITLE_ID_FROM_INDEX(0u)));
    assert(!syncIsMounterTitle(TITLE_ID_FROM_INDEX(0u) + 0x1000u));

    char ids[4096];
    readText(MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(ids[0] == '#');
    assert(strstr(ids, "\n0400f00000000000\t/switch/apps/alpha.nro\tAlpha\t"
                       "Homebrew\n") != NULL);
    assert(strstr(ids, "\n0400f00000002000\t/switch/apps/beta.nso\tbeta\t\n")
           != NULL);
    assert(strstr(ids, "\n0400f00000004000\t/switch/top.nro\tTop\t") !=
           NULL);
    assert(strstr(ids, "deep.nro") == NULL);
    assert(strstr(ids, "broken") == NULL);
    assert(strstr(ids, "._alpha") == NULL);

    pollOnce();
    assert(g_register_count == 3u);
    assert(g_remove_count == 0u);
    printf("[PASS] /switch scan and mounting\n");
}

static void testSysModulesAndExclusions(void) {
    resetFixture();
    makeDirFs("/switch/daemon");
    writeNsoFs("/switch/daemon/homebrew.nso", true, false);
    writeNsoFs("/switch/loader.nso", true, true);
    assert(syncInitialize(&g_donor));
    pollOnce();
    assert(syncMountedCount() == 1u);
    char ids[2048];
    readText(MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "\t/switch/daemon/homebrew.nso\tdaemon\t\n") != NULL);
    assert(strstr(ids, "loader.nso") == NULL);

    /* A sys module needs a socket to reach the loader. */
    DonorNpdm no_bsd = g_donor;
    no_bsd.info.has_bsd_service = false;
    g_register_count = 0u;
    assert(syncInitialize(&no_bsd));
    pollOnce();
    assert(g_register_count == 0u);
    printf("[PASS] sys modules and loader exclusion\n");
}

static void testDeletedFromConsole(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/apps/beta.nro", "Beta", NULL);
    assert(syncInitialize(&g_donor));
    pollOnce();
    assert(syncMountedCount() == 2u);

    g_deleted_id = TITLE_ID_FROM_INDEX(0u);
    pollOnce();
    assert(syncMountedCount() == 1u);
    assert(g_remove_count == 1u);
    char marker[NRO_TITLE_FS_PATH_MAX];
    markerPath(0u, marker, sizeof(marker));
    char text[512];
    readText(marker, text, sizeof(text));
    assert(strcmp(text, "/switch/apps/alpha.nro\n") == 0);

    g_deleted_id = 0u;
    pollTwice();
    assert(syncMountedCount() == 1u);
    assert(g_register_count == 2u);
    unhideIndex(0u);
    pollOnce();
    assert(syncMountedCount() == 2u);
    assert(g_registered[2] == TITLE_ID_FROM_INDEX(0u));
    printf("[PASS] title deleted from the console stays hidden\n");
}

static void testIdsCorruptAndManualReload(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    const char* corrupt =
        "# header\n"
        "garbage line\n"
        "0100000000000000\t/switch/apps/out.nro\tOut\t\n"
        "0400f00000001000\t/switch/apps/stride.nro\tStride\t\n"
        "0400f00000200000\t/switch/apps/far.nro\tFar\t\n"
        "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n";
    writeIds(corrupt);
    assert(syncInitialize(&g_donor));
    pollOnce();
    /* A corrupt ids.txt is untrusted: no new id, nothing mounted, file
     * left untouched. */
    assert(g_register_count == 0u);
    assert(syncMountedCount() == 0u);
    char ids[4096];
    readText(MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strcmp(ids, corrupt) == 0);

    /* A manual edit to a valid binding mounts the entry under that id. */
    writeIds("# header\n"
             "0400f00000002000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n");
    pollOnce();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(1u));
    assert(syncMountedCount() == 1u);

    /* A second manual edit moves the path binding to title id 0. */
    writeIds("# header\n"
             "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n");
    pollOnce();
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(1u));
    assert(g_register_count == 2u);
    assert(g_registered[1] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 1u);
    printf("[PASS] untrusted ids.txt and manual reload\n");
}

static void testIdsTmpRecoveryAndRetry(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    writeText(MOUNTER_IDS_TMP_PATH,
              "# header\n"
              "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n");
    assert(syncInitialize(&g_donor));
    assert(access(MOUNTER_IDS_PATH, F_OK) == 0);
    assert(access(MOUNTER_IDS_TMP_PATH, F_OK) != 0);
    pollOnce();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 1u);

    /* Failed ids.txt writes leave the old file untouched, hold back the new
     * association, and succeed on a later poll. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    assert(syncInitialize(&g_donor));
    pollOnce();
    assert(g_register_count == 1u);
    assert(syncMountedCount() == 1u);
    char ids_before[1024];
    readText(MOUNTER_IDS_PATH, ids_before, sizeof(ids_before));
    makeNroFileFs("/switch/apps/retry.nro", "Retry", NULL);
    assert(mkdir(MOUNTER_IDS_TMP_PATH, 0777) == 0);
    pollOnce(); /* observes the new file */
    pollOnce(); /* stable: assigns id1, but flush fails */
    assert(g_register_count == 1u);
    assert(syncMountedCount() == 1u);
    assert(g_remove_count == 0u);
    char ids_blocked[1024];
    readText(MOUNTER_IDS_PATH, ids_blocked, sizeof(ids_blocked));
    assert(strcmp(ids_blocked, ids_before) == 0);
    assert(rmdir(MOUNTER_IDS_TMP_PATH) == 0);
    pollOnce();
    assert(g_register_count == 2u);
    assert(g_registered[1] == TITLE_ID_FROM_INDEX(1u));
    assert(syncMountedCount() == 2u);
    assert(g_remove_count == 0u);
    char ids[1024];
    readText(MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\t"
                       "Homebrew\n") != NULL);
    assert(strstr(ids, "0400f00000002000\t/switch/apps/retry.nro\tRetry\t"
                       "Homebrew\n") != NULL);
    printf("[PASS] ids.txt.tmp recovery and write retry\n");
}

static void testAttributionRules(void) {
    /* Same path, new version: same id and updated identity. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", "OldAuthor");
    assert(syncInitialize(&g_donor));
    pollOnce();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha v2", "NewAuthor");
    pollTwice();
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(0u));
    assert(g_register_count == 2u);
    assert(g_registered[1] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 1u);
    pollOnce(); /* identity update is flushed on the next poll */
    assert(g_register_count == 2u);
    char ids[4096];
    readText(MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "0400f00000000000\t/switch/apps/alpha.nro\t"
                       "Alpha v2\tNewAuthor\n") != NULL);
    printf("[PASS] same path new version keeps id and updates identity\n");

    /* Moved NRO with the same identity keeps id and updates the path. */
    resetFixture();
    makeNroFileFs("/switch/apps/moved.nro", "Moved App", "Auth");
    assert(syncInitialize(&g_donor));
    pollOnce();
    renameFs("/switch/apps/moved.nro", "/switch/webfile/moved.nro");
    pollTwice();
    assert(g_register_count == 2u);
    assert(g_registered[1] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 1u);
    readText(MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "0400f00000000000\t/switch/webfile/moved.nro\t"
                       "Moved App\tAuth\n") != NULL);
    assert(strstr(ids, "/switch/apps/moved.nro") == NULL);
    char nro_host_path[NRO_TITLE_PATH_MAX];
    assert(titleIdLookupPathInFile(MOUNTER_IDS_PATH,
                                   TITLE_ID_FROM_INDEX(0u),
                                   nro_host_path) == TITLE_ID_LOOKUP_FOUND);
    assert(strcmp(nro_host_path, "/switch/webfile/moved.nro") == 0);
    printf("[PASS] moved NRO keeps id and updates path\n");

    /* Moved and renamed NSO changes identity: new id, old association kept. */
    resetFixture();
    makeNsoFileFs("/switch/apps/old.nso");
    assert(syncInitialize(&g_donor));
    pollOnce();
    renameFs("/switch/apps/old.nso", "/switch/webfile/new.nso");
    pollTwice();
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 1u);
    assert(g_register_count == 2u);
    assert(g_registered[1] == TITLE_ID_FROM_INDEX(1u));
    readText(MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "0400f00000000000\t/switch/apps/old.nso\told\t\n") !=
           NULL);
    assert(strstr(ids, "0400f00000002000\t/switch/webfile/new.nso\tnew\t\n")
           != NULL);
    printf("[PASS] moved and renamed NSO gets a new id\n");

    /* Two copies with the same identity get distinct ids. */
    resetFixture();
    makeNroFileFs("/switch/apps/copy1.nro", "Twin", "Auth");
    makeNroFileFs("/switch/apps/copy2.nro", "Twin", "Auth");
    assert(syncInitialize(&g_donor));
    pollOnce();
    assert(g_register_count == 2u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(g_registered[1] == TITLE_ID_FROM_INDEX(1u));
    readText(MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "0400f00000000000\t/switch/apps/copy1.nro\tTwin\tAuth\n")
           != NULL);
    assert(strstr(ids, "0400f00000002000\t/switch/apps/copy2.nro\tTwin\tAuth\n")
           != NULL);
    printf("[PASS] two copies get distinct ids\n");

    /* Hidden, then shown again: same id. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    assert(syncInitialize(&g_donor));
    pollOnce();
    hideIndex(0u);
    pollOnce();
    assert(g_remove_count == 1u);
    assert(syncMountedCount() == 0u);
    readText(MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "0400f00000000000\t/switch/apps/alpha.nro") != NULL);
    unhideIndex(0u);
    pollOnce();
    assert(g_register_count == 2u);
    assert(g_registered[1] == TITLE_ID_FROM_INDEX(0u));

    /* File deleted: unmount, keep id; recreated file remounts the same id. */
    removeFs("/switch/apps/alpha.nro");
    pollOnce();
    assert(g_remove_count == 2u);
    assert(syncMountedCount() == 0u);
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    pollTwice();
    assert(g_register_count == 3u);
    assert(g_registered[2] == TITLE_ID_FROM_INDEX(0u));

    /* A marker named after the file hides it without an id lookup. */
    writeText(MOUNTER_HIDDEN_DIR "/ALPHA.NRO", "");
    pollOnce();
    assert(g_remove_count == 3u);
    assert(syncMountedCount() == 0u);
    assert(remove(MOUNTER_HIDDEN_DIR "/ALPHA.NRO") == 0);
    pollOnce();
    assert(g_register_count == 4u);
    assert(g_registered[3] == TITLE_ID_FROM_INDEX(0u));

    /* hidden.txt hides by file name, with comments and blank lines. */
    writeText(MOUNTER_HIDDEN_LIST_PATH, "# comment\n\n  ALPHA.NRO  \n");
    pollOnce();
    assert(g_remove_count == 4u);
    assert(syncMountedCount() == 0u);
    assert(remove(MOUNTER_HIDDEN_LIST_PATH) == 0);
    pollOnce();
    assert(g_register_count == 5u);
    assert(g_registered[4] == TITLE_ID_FROM_INDEX(0u));
    printf("[PASS] hidden or deleted file keeps its id\n");
}

static void testAdoption(void) {
    uint8_t dummy_ids[NCA_COUNT][16];
    for (size_t c = 0; c < NCA_COUNT; c++) {
        for (size_t b = 0; b < 16u; b++) {
            dummy_ids[c][b] = (uint8_t)(0x10u + c * 0x20u + b);
        }
    }

    /* Capture the content ids built for unchanged.nro at title id 0. */
    resetFixture();
    makeNroFileFs("/switch/apps/unchanged.nro", "Unchanged", NULL);
    assert(syncInitialize(&g_donor));
    pollOnce();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    uint8_t built_ids[NCA_COUNT][16];
    memcpy(built_ids, g_registered_content[0], sizeof(built_ids));

    /* Orphan adopted title without a listed file is removed. */
    resetFixture();
    assert(syncInitialize(&g_donor));
    g_installed_records[0] =
        makeRecord(TITLE_ID_FROM_INDEX(1u), 4u, dummy_ids);
    g_installed_record_count = 1u;
    syncAdoptInstalled();
    assert(g_list_min == MOUNTER_TITLE_ID_BASE);
    assert(g_list_max ==
           MOUNTER_TITLE_ID_BASE +
               (uint64_t)MOUNTER_TITLE_ID_COUNT *
                   MOUNTER_TITLE_ID_STRIDE);
    assert(syncMountedCount() == 1u);
    assert(g_remove_count == 0u);
    pollOnce();
    assert(syncMountedCount() == 0u);
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(1u));
    assert(g_removed_storage[0] == 4u);
    printf("[PASS] adopted orphan removal\n");

    /* Unchanged adopted title re-registers idempotently, no removal. */
    resetFixture();
    makeNroFileFs("/switch/apps/unchanged.nro", "Unchanged", NULL);
    writeIds("# header\n"
             "0400f00000000000\t/switch/apps/unchanged.nro\tUnchanged\t"
             "Homebrew\n");
    assert(syncInitialize(&g_donor));
    g_installed_records[0] =
        makeRecord(TITLE_ID_FROM_INDEX(0u), 4u, built_ids);
    g_installed_record_count = 1u;
    syncAdoptInstalled();
    assert(g_register_count == 0u);
    assert(syncMountedCount() == 1u);
    pollOnce();
    assert(g_remove_count == 0u);
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 1u);
    pollOnce();
    assert(g_register_count == 1u); /* stat is now known, no rebuild */
    printf("[PASS] adopted unchanged re-register\n");

    /* Changed content replaces the old registration. */
    resetFixture();
    makeNroFileFs("/switch/apps/changed.nro", "Changed", NULL);
    writeIds("# header\n"
             "0400f00000000000\t/switch/apps/changed.nro\tChanged\tHomebrew\n");
    assert(syncInitialize(&g_donor));
    uint8_t old_ids[NCA_COUNT][16];
    memcpy(old_ids, built_ids, sizeof(old_ids));
    old_ids[0][0] ^= 0xFFu;
    g_installed_records[0] =
        makeRecord(TITLE_ID_FROM_INDEX(0u), 4u, old_ids);
    g_installed_record_count = 1u;
    syncAdoptInstalled();
    assert(syncMountedCount() == 1u);
    pollOnce();
    assert(syncMountedCount() == 1u);
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(0u));
    printf("[PASS] adopted changed replacement\n");

    /* An adopted title id is never reassigned to a new entry. */
    resetFixture();
    makeNroFileFs("/switch/apps/new.nro", "New", NULL);
    assert(syncInitialize(&g_donor));
    g_installed_records[0] =
        makeRecord(TITLE_ID_FROM_INDEX(0u), 4u, dummy_ids);
    g_installed_record_count = 1u;
    syncAdoptInstalled();
    pollOnce();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(1u));
    assert(syncMountedCount() == 1u);
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(0u));
    char ids[2048];
    readText(MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "0400f00000000000") == NULL);
    assert(strstr(ids, "0400f00000002000\t/switch/apps/new.nro\tNew\t"
                       "Homebrew\n") != NULL);
    printf("[PASS] adopted id is not reassigned\n");

    /* A title outside the adoption range is ignored and never removed. */
    resetFixture();
    assert(syncInitialize(&g_donor));
    g_installed_records[0] =
        makeRecord(0x0100000000000000ull, 4u, dummy_ids);
    g_installed_record_count = 1u;
    syncAdoptInstalled();
    assert(syncMountedCount() == 0u);
    pollOnce();
    assert(g_remove_count == 0u);
    assert(syncMountedCount() == 0u);
    printf("[PASS] out-of-range installation ignored\n");

    /* Duplicate across storages: keep first, remove second. */
    resetFixture();
    assert(syncInitialize(&g_donor));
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
}

static void testShutdown(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNsoFileFs("/switch/apps/beta.nso");
    assert(syncInitialize(&g_donor));
    pollOnce();
    assert(syncMountedCount() == 2u);
    syncUnmountAll();
    assert(syncMountedCount() == 0u);
    /* Shutdown retracts the records but keeps the contents: no full delete. */
    assert(g_retract_count == 2u);
    assert(g_remove_count == 0u);
    pollOnce();
    assert(g_register_count == 2u);
    printf("[PASS] shutdown retracts tiles and keeps contents\n");
}

static void assertMountedIds(uint64_t first, uint64_t second) {
    assert(syncMountedCount() == 2u);
    uint64_t tid0 = 0;
    uint64_t tid1 = 0;
    uint8_t storage0 = 0;
    uint8_t storage1 = 0;
    assert(syncMountedInfo(0u, &tid0, &storage0));
    assert(syncMountedInfo(1u, &tid1, &storage1));
    assert(tid0 == first);
    assert(tid1 == second);
}

static void testUploadStabilization(void) {
    resetFixture();
    assert(syncInitialize(&g_donor));
    pollOnce();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    pollOnce();
    assert(g_register_count == 0u);
    bumpMtimeFs("/switch/apps/alpha.nro"); /* still being written */
    pollOnce();
    assert(g_register_count == 0u);
    pollOnce();
    assert(g_register_count == 1u);
    printf("[PASS] a file is mounted once it stops changing\n");
}

static void testInterruptedRemovalIsRepaired(void) {
    uint8_t stale_ids[NCA_COUNT][16];
    memset(stale_ids, 0x5A, sizeof(stale_ids));
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    writeIds("# header\n"
             "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n");
    assert(syncInitialize(&g_donor));
    g_installed_records[0] =
        makeRecord(TITLE_ID_FROM_INDEX(0u), 4u, stale_ids);
    g_installed_record_count = 1u;
    g_deleted_id = TITLE_ID_FROM_INDEX(0u);
    syncAdoptInstalled();

    /* A failed repair must not turn into a deletion by the user either. */
    g_register_fails = true;
    pollOnce();
    char marker[NRO_TITLE_FS_PATH_MAX];
    markerPath(0u, marker, sizeof(marker));
    assert(access(marker, F_OK) != 0);
    g_register_fails = false;
    pollOnce();
    assert(access(marker, F_OK) != 0);
    assert(g_register_count == 1u);
    assert(syncMountedCount() == 1u);

    /* Once repaired, a disappearance is a deletion again. */
    pollOnce();
    assert(access(marker, F_OK) == 0);
    assert(syncMountedCount() == 0u);
    printf("[PASS] interrupted removal is repaired, not hidden\n");
}

static void testFailedMountBacksOff(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    assert(syncInitialize(&g_donor));
    g_register_fails = true;
    const uint64_t start = g_now_ms;
    syncPoll(start);
    assert(g_register_attempts == 1u);
    syncPoll(start + 4999u);
    assert(g_register_attempts == 1u);
    syncPoll(start + 5000u);
    assert(g_register_attempts == 2u);
    syncPoll(start + 34999u);
    assert(g_register_attempts == 2u);
    syncPoll(start + 35000u);
    assert(g_register_attempts == 3u);
    syncPoll(start + 334999u);
    assert(g_register_attempts == 3u);
    syncPoll(start + 335000u);
    assert(g_register_attempts == 4u);
    syncPoll(start + 634999u);
    assert(g_register_attempts == 4u);

    /* A new version of the file is tried as soon as it has settled. */
    g_register_fails = false;
    bumpMtimeFs("/switch/apps/alpha.nro");
    syncPoll(start + 635000u - 2u);
    assert(g_register_attempts == 4u);
    syncPoll(start + 635000u - 1u);
    assert(g_register_attempts == 5u);
    assert(syncMountedCount() == 1u);
    g_now_ms = start + 635000u;
    printf("[PASS] failed mounts back off until the file changes\n");
}

static void testUpdatedNroKeepsTile(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    assert(syncInitialize(&g_donor));
    pollOnce();
    assert(g_register_count == 1u);
    bumpMtimeFs("/switch/apps/alpha.nro");
    pollTwice();
    assert(g_register_count == 1u);
    assert(g_remove_count == 0u);
    assert(syncMountedCount() == 1u);
    printf("[PASS] an NRO update with the same metadata keeps its tile\n");
}

static void testSettlingPollDelay(void) {
    resetFixture();
    assert(syncInitialize(&g_donor));
    pollOnce();
    assert(syncPollDelayMs() == 5000u);
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    pollOnce();
    assert(syncPollDelayMs() == 1000u);
    pollOnce();
    assert(syncMountedCount() == 1u);
    assert(syncPollDelayMs() == 5000u);

    /* A file that never settles only gets ten quick polls. */
    for (unsigned i = 0; i < 10u; i++) {
        bumpMtimeFs("/switch/apps/alpha.nro");
        pollOnce();
        assert(syncPollDelayMs() == 1000u);
    }
    for (unsigned i = 0; i < 3u; i++) {
        bumpMtimeFs("/switch/apps/alpha.nro");
        pollOnce();
        assert(syncPollDelayMs() == 5000u);
    }
    printf("[PASS] quick polls while a file settles are bounded\n");
}

static void testMenuRefreshBatched(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/apps/beta.nro", "Beta", NULL);
    assert(syncInitialize(&g_donor));

    /* Two tiles mount in one poll: the menu is refreshed once, for both. */
    pollOnce();
    assert(g_register_count == 2u);
    assert(g_refresh_calls == 1u);
    assert(g_refresh_last_count == 2u);

    /* A poll that changes nothing does not touch the menu. */
    pollOnce();
    assert(g_refresh_calls == 1u);

    /* A removal refreshes once, for the removed id alone. */
    removeFs("/switch/apps/alpha.nro");
    pollOnce();
    assert(g_remove_count == 1u);
    assert(g_refresh_calls == 2u);
    assert(g_refresh_last_count == 1u);
    assert(g_refresh_last_ids[0] == TITLE_ID_FROM_INDEX(0u));
    printf("[PASS] menu refreshed once per poll, only when tiles change\n");
}

static void testUnreadableFolder(void) {
    resetFixture();
    makeDirFs("/switch/locked");
    makeNroFileFs("/switch/locked/app.nro", "Locked", NULL);
    assert(syncInitialize(&g_donor));
    pollOnce();
    assert(syncMountedCount() == 1u);
    assert(chmod(SYNC_TEST_ROOT "/switch/locked", 0000) == 0);
    pollTwice();
    assert(syncMountedCount() == 1u);
    assert(g_register_count == 1u);
    assert(g_remove_count == 0u);
    assert(chmod(SYNC_TEST_ROOT "/switch/locked", 0755) == 0);
    pollOnce();
    assert(g_register_count == 1u);
    assert(g_remove_count == 0u);
    printf("[PASS] unreadable folder keeps its titles\n");
}

static void testIdsUnreadableAtStartup(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    const char* ids_text =
        "# header\n"
        "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n";
    writeIds(ids_text);
    assert(chmod(MOUNTER_IDS_PATH, 0000) == 0);
    assert(syncInitialize(&g_donor));
    pollOnce();
    assert(g_register_count == 0u);
    assert(syncMountedCount() == 0u);
    char path[NRO_TITLE_PATH_MAX];
    assert(titleIdLookupPathInFile(MOUNTER_IDS_PATH,
                                   TITLE_ID_FROM_INDEX(0u),
                                   path) == TITLE_ID_LOOKUP_UNREADABLE);
    assert(chmod(MOUNTER_IDS_PATH, 0644) == 0);
    char ids[4096];
    readText(MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strcmp(ids, ids_text) == 0);
    assert(titleIdLookupPathInFile(MOUNTER_IDS_PATH,
                                   TITLE_ID_FROM_INDEX(0u),
                                   path) == TITLE_ID_LOOKUP_FOUND);
    assert(strcmp(path, "/switch/apps/alpha.nro") == 0);
    printf("[PASS] unreadable ids.txt at startup leaves ids and lookup intact\n");
}

static void setupTwoMountedTitles(char* ids_before, size_t cap) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/apps/beta.nro", "Beta", NULL);
    writeIds("# header\n"
             "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n"
             "0400f00000002000\t/switch/apps/beta.nro\tBeta\tHomebrew\n");
    assert(syncInitialize(&g_donor));
    pollOnce();
    assertMountedIds(TITLE_ID_FROM_INDEX(0u), TITLE_ID_FROM_INDEX(1u));
    readText(MOUNTER_IDS_PATH, ids_before, cap);
    assert(g_register_count == 2u);
    assert(g_remove_count == 0u);
}

static void testIdsUntrustedKeepsAssociations(void) {
    char ids_before[4096];
    const char* header_only = "# header\n";
    const char* corrupt_line =
        "# header\n"
        "garbage line\n"
        "0400f00000002000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n"
        "0400f00000000000\t/switch/apps/beta.nro\tBeta\tHomebrew\n";
    const char* duplicate_id =
        "# header\n"
        "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n"
        "0400f00000000000\t/switch/apps/beta.nro\tBeta\tHomebrew\n";
    const char* duplicate_path =
        "# header\n"
        "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n"
        "0400f00000002000\t/SWITCH/apps/ALPHA.NRO\tAlpha\tHomebrew\n";
    const char* variants[] = {corrupt_line, duplicate_id, duplicate_path};

    setupTwoMountedTitles(ids_before, sizeof(ids_before));
    writeIds(header_only);
    pollOnce();
    assertMountedIds(TITLE_ID_FROM_INDEX(0u), TITLE_ID_FROM_INDEX(1u));
    assert(g_register_count == 2u);
    assert(g_remove_count == 0u);
    readText(MOUNTER_IDS_PATH, ids_before, sizeof(ids_before));
    assert(strcmp(ids_before, header_only) == 0);

    /* No new id is attributed while ids.txt stays untrusted. */
    makeNroFileFs("/switch/apps/gamma.nro", "Gamma", NULL);
    pollOnce();
    pollOnce();
    assert(syncMountedCount() == 2u);
    assert(g_register_count == 2u);
    assert(g_remove_count == 0u);
    char ids_after[4096];
    readText(MOUNTER_IDS_PATH, ids_after, sizeof(ids_after));
    assert(strcmp(ids_after, header_only) == 0);

    for (size_t i = 0; i < sizeof(variants) / sizeof(variants[0]); i++) {
        setupTwoMountedTitles(ids_before, sizeof(ids_before));
        writeIds(variants[i]);
        pollOnce();
        assertMountedIds(TITLE_ID_FROM_INDEX(0u), TITLE_ID_FROM_INDEX(1u));
        assert(g_register_count == 2u);
        assert(g_remove_count == 0u);
        char ids[4096];
        readText(MOUNTER_IDS_PATH, ids, sizeof(ids));
        assert(strcmp(ids, variants[i]) == 0);
    }
    printf("[PASS] untrusted ids.txt keeps ids, mounts and file intact\n");
}

static void testIdsTmpCoexistenceAndRenameFailure(void) {
    /* ids.txt wins over a stale ids.txt.tmp, which is removed. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    writeIds("# header\n"
             "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n");
    writeText(MOUNTER_IDS_TMP_PATH,
              "# header\n"
              "0400f00000002000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n");
    assert(syncInitialize(&g_donor));
    assert(access(MOUNTER_IDS_PATH, F_OK) == 0);
    assert(access(MOUNTER_IDS_TMP_PATH, F_OK) != 0);
    pollOnce();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 1u);

    /* A failed recovery rename freezes writes and new ids and never touches
     * ids.txt.tmp; the rename retried each poll succeeds once allowed. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/apps/beta.nro", "Beta", NULL);
    const char* tmp_text =
        "# header\n"
        "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n";
    writeText(MOUNTER_IDS_TMP_PATH, tmp_text);
    assert(chmod(MOUNTER_DIR, 0555) == 0);
    assert(syncInitialize(&g_donor));
    assert(access(MOUNTER_IDS_PATH, F_OK) != 0);
    assert(access(MOUNTER_IDS_TMP_PATH, F_OK) == 0);
    pollOnce();
    assert(syncMountedCount() == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(g_register_count == 1u);
    assert(access(MOUNTER_IDS_PATH, F_OK) != 0);
    char tmp_read[1024];
    readText(MOUNTER_IDS_TMP_PATH, tmp_read, sizeof(tmp_read));
    assert(strcmp(tmp_read, tmp_text) == 0);
    pollOnce();
    pollOnce();
    assert(g_register_count == 1u);
    assert(syncMountedCount() == 1u);
    readText(MOUNTER_IDS_TMP_PATH, tmp_read, sizeof(tmp_read));
    assert(strcmp(tmp_read, tmp_text) == 0);
    assert(chmod(MOUNTER_DIR, 0755) == 0);
    pollOnce();
    assert(access(MOUNTER_IDS_PATH, F_OK) == 0);
    assert(access(MOUNTER_IDS_TMP_PATH, F_OK) != 0);
    assert(g_register_count == 2u);
    assert(syncMountedCount() == 2u);
    char ids[2048];
    readText(MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\t"
                       "Homebrew\n") != NULL);
    assert(strstr(ids, "0400f00000002000\t/switch/apps/beta.nro\tBeta\t"
                       "Homebrew\n") != NULL);
    printf("[PASS] ids.txt.tmp coexistence and frozen recovery rename\n");
}

static void testAdoptionIncomplete(void) {
    /* Simulated list failure disables new ids for the session. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    assert(syncInitialize(&g_donor));
    g_list_incomplete = true;
    syncAdoptInstalled();
    pollOnce();
    assert(g_register_count == 0u);
    assert(syncMountedCount() == 0u);
    assert(access(MOUNTER_IDS_PATH, F_OK) != 0);
    pollOnce();
    assert(g_register_count == 0u);
    assert(access(MOUNTER_IDS_PATH, F_OK) != 0);

    /* An unreadable listed title also disables new ids. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    assert(syncInitialize(&g_donor));
    g_unreadable_id_set = true;
    g_unreadable_id = TITLE_ID_FROM_INDEX(0u);
    syncAdoptInstalled();
    pollOnce();
    assert(g_register_count == 0u);
    assert(syncMountedCount() == 0u);
    assert(access(MOUNTER_IDS_PATH, F_OK) != 0);

    /* No listing error (for example an unopened storage) leaves rule 3 on. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    assert(syncInitialize(&g_donor));
    syncAdoptInstalled();
    pollOnce();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 1u);
    printf("[PASS] incomplete adoption disables new title ids\n");
}

int main(void) {
    resetFixture();

    assert(donorScan(SYNC_TEST_ROOT, &g_donor));
    assert(g_donor.has_code_info);
    assert(syncInitialize(&g_donor));
    assert(syncMountedCount() == 0);

    testScanAndMount();
    testSysModulesAndExclusions();
    testDeletedFromConsole();
    testIdsCorruptAndManualReload();
    testIdsTmpRecoveryAndRetry();
    testAttributionRules();
    testAdoption();
    testShutdown();
    testUploadStabilization();
    testInterruptedRemovalIsRepaired();
    testFailedMountBacksOff();
    testUpdatedNroKeepsTile();
    testSettlingPollDelay();
    testMenuRefreshBatched();
    testUnreadableFolder();
    testIdsUnreadableAtStartup();
    testIdsUntrustedKeepsAssociations();
    testIdsTmpCoexistenceAndRenameFailure();
    testAdoptionIncomplete();

    assert(system("rm -rf " SYNC_TEST_ROOT) == 0);
    printf("[PASS] sync titles, ids, attribution, adoption, shutdown\n");
    return 0;
}
