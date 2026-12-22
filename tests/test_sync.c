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

#include "log.h"
#include "mounter/donor.h"
#include "mounter/registry.h"
#include "mounter/sync.h"
#include "shared/nca_mark.h"
#include "shared/title_files.h"
#include "shared/title_id.h"

#define SYNC_TEST_ROOT "/tmp/nro-mounter-sync"
#define SYNC_TEST_DIR SYNC_TEST_ROOT "/nro-mounter"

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
static uint64_t g_unreadable_id;
static DonorNpdm g_donor;
static long g_next_mtime = 1700000000;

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
    g_list_incomplete = false;
    g_unreadable_id_set = false;
    g_unreadable_id = 0u;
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
    assert(mkdir(SYNC_TEST_DIR, 0777) == 0);
    assert(mkdir(SYNC_TEST_ROOT "/switch", 0777) == 0);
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

static void writeTitles(const char* text) {
    writeText(NRO_MOUNTER_TITLES_PATH, text);
    bumpMtimeAt(NRO_MOUNTER_TITLES_PATH);
}

static void writeIds(const char* text) {
    writeText(NRO_MOUNTER_IDS_PATH, text);
    bumpMtimeAt(NRO_MOUNTER_IDS_PATH);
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

static void makeNsoFileFs(const char* sd_path) {
    uint8_t image[0x1100];
    memset(image, 0, sizeof(image));
    memcpy(image, "NSO0", 4u);
    writeLe32(image + 0x10u, 0x100u); /* text file offset */
    writeLe32(image + 0x60u, 0x1000u); /* text file size */
    char full[NRO_TITLE_FS_PATH_MAX];
    fsPath(sd_path, full);
    writeFileDirect(full, image, sizeof(image), "wb");
    bumpMtimeFs(sd_path);
}

static void bumpMtimeFs(const char* sd_path) {
    char full[NRO_TITLE_FS_PATH_MAX];
    fsPath(sd_path, full);
    bumpMtimeAt(full);
}

static bool fileExistsFs(const char* sd_path) {
    char full[NRO_TITLE_FS_PATH_MAX];
    fsPath(sd_path, full);
    return access(full, F_OK) == 0;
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

static void testTitlesParsingAndMount(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNsoFileFs("/switch/apps/beta.nso");
    writeText(NRO_MOUNTER_DIR "/ignored.txt", "not an nro");
    writeTitles("# comment line\n"
                "  # indented comment\n"
                "  /switch/apps/alpha.nro   \r\n"
                "relative/path.nro\n"
                "/switch/apps/ignored.txt\n"
                "/switch/apps/bad\tname.nro\n"
                "/switch/apps/ALPHA.NRO\n"
                "/switch/apps/beta.nso\n"
                "/switch/apps/missing.nro\n");

    assert(syncInitialize(&g_donor));
    syncPoll();
    assert(g_register_count == 2u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(g_registered[1] == TITLE_ID_FROM_INDEX(1u));
    assert(syncMountedCount() == 2u);
    assert(g_remove_count == 0u);
    assert(fileExistsFs("/switch/apps/alpha.nro"));
    assert(fileExistsFs("/switch/apps/beta.nso"));
    assert(!fileExistsFs("/switch/apps/missing.nro"));
    assert(syncIsMounterTitle(TITLE_ID_FROM_INDEX(0u)));
    assert(syncIsMounterTitle(TITLE_ID_FROM_INDEX(1u)));
    assert(!syncIsMounterTitle(TITLE_ID_FROM_INDEX(0u) + 0x1000u));

    char ids[4096];
    readText(NRO_MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(ids[0] == '#');
    assert(strstr(ids, "\n0400f00000000000\t/switch/apps/alpha.nro\tAlpha\t"
                       "Homebrew\n") != NULL);
    assert(strstr(ids, "\n0400f00000002000\t/switch/apps/beta.nso\tbeta\t\n")
           != NULL);
    assert(strstr(ids, "missing.nro") == NULL);

    syncPoll();
    assert(g_register_count == 2u);
    assert(g_remove_count == 0u);
    assert(syncMountedCount() == 2u);
    printf("[PASS] titles.txt parsing and mounting\n");
}

static void testIdsCorruptAndManualReload(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    writeTitles("/switch/apps/alpha.nro\n");
    const char* corrupt =
        "# header\n"
        "garbage line\n"
        "0100000000000000\t/switch/apps/out.nro\tOut\t\n"
        "0400f00000001000\t/switch/apps/stride.nro\tStride\t\n"
        "0400f00000200000\t/switch/apps/far.nro\tFar\t\n"
        "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n";
    writeIds(corrupt);
    assert(syncInitialize(&g_donor));
    syncPoll();
    /* A corrupt ids.txt is untrusted: no new id, nothing mounted, file
     * left untouched. */
    assert(g_register_count == 0u);
    assert(syncMountedCount() == 0u);
    char ids[4096];
    readText(NRO_MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strcmp(ids, corrupt) == 0);

    /* A manual edit to a valid binding mounts the entry under that id. */
    writeIds("# header\n"
             "0400f00000002000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n");
    syncPoll();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(1u));
    assert(syncMountedCount() == 1u);

    /* A second manual edit moves the path binding to title id 0. */
    writeIds("# header\n"
             "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n");
    syncPoll();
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
    writeTitles("/switch/apps/alpha.nro\n");
    writeText(NRO_MOUNTER_IDS_TMP_PATH,
              "# header\n"
              "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n");
    assert(syncInitialize(&g_donor));
    assert(access(NRO_MOUNTER_IDS_PATH, F_OK) == 0);
    assert(access(NRO_MOUNTER_IDS_TMP_PATH, F_OK) != 0);
    syncPoll();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 1u);

    /* Failed ids.txt writes leave the old file untouched, hold back the new
     * association, and succeed on a later poll. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/apps/retry.nro", "Retry", NULL);
    writeTitles("/switch/apps/alpha.nro\n");
    assert(syncInitialize(&g_donor));
    syncPoll();
    assert(g_register_count == 1u);
    assert(syncMountedCount() == 1u);
    char ids_before[1024];
    readText(NRO_MOUNTER_IDS_PATH, ids_before, sizeof(ids_before));
    writeTitles("/switch/apps/alpha.nro\n/switch/apps/retry.nro\n");
    assert(mkdir(NRO_MOUNTER_IDS_TMP_PATH, 0777) == 0);
    syncPoll(); /* observes the titles.txt change */
    syncPoll(); /* stable: assigns id1, but flush fails */
    assert(g_register_count == 1u);
    assert(syncMountedCount() == 1u);
    assert(g_remove_count == 0u);
    char ids_blocked[1024];
    readText(NRO_MOUNTER_IDS_PATH, ids_blocked, sizeof(ids_blocked));
    assert(strcmp(ids_blocked, ids_before) == 0);
    assert(rmdir(NRO_MOUNTER_IDS_TMP_PATH) == 0);
    syncPoll();
    assert(g_register_count == 2u);
    assert(g_registered[1] == TITLE_ID_FROM_INDEX(1u));
    assert(syncMountedCount() == 2u);
    assert(g_remove_count == 0u);
    char ids[1024];
    readText(NRO_MOUNTER_IDS_PATH, ids, sizeof(ids));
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
    writeTitles("/switch/apps/alpha.nro\n");
    assert(syncInitialize(&g_donor));
    syncPoll();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha v2", "NewAuthor");
    syncPoll();
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(0u));
    assert(g_register_count == 2u);
    assert(g_registered[1] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 1u);
    syncPoll(); /* identity update is flushed on the next poll */
    assert(g_register_count == 2u);
    char ids[4096];
    readText(NRO_MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "0400f00000000000\t/switch/apps/alpha.nro\t"
                       "Alpha v2\tNewAuthor\n") != NULL);
    printf("[PASS] same path new version keeps id and updates identity\n");

    /* Moved NRO with the same identity keeps id and updates the path. */
    resetFixture();
    makeNroFileFs("/switch/apps/moved.nro", "Moved App", "Auth");
    writeTitles("/switch/apps/moved.nro\n");
    assert(syncInitialize(&g_donor));
    syncPoll();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    renameFs("/switch/apps/moved.nro", "/switch/webfile/moved.nro");
    writeTitles("/switch/webfile/moved.nro\n");
    syncPoll(); /* first poll only observes the new stat */
    syncPoll();
    assert(g_register_count == 1u);
    assert(g_remove_count == 0u);
    assert(syncMountedCount() == 1u);
    readText(NRO_MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "0400f00000000000\t/switch/webfile/moved.nro\t"
                       "Moved App\tAuth\n") != NULL);
    assert(strstr(ids, "/switch/apps/moved.nro") == NULL);
    char stub_path[NRO_TITLE_PATH_MAX];
    assert(titleIdLookupPathInFile(NRO_MOUNTER_IDS_PATH,
                                   TITLE_ID_FROM_INDEX(0u),
                                   stub_path) == TITLE_ID_LOOKUP_FOUND);
    assert(strcmp(stub_path, "/switch/webfile/moved.nro") == 0);
    printf("[PASS] moved NRO keeps id and updates path\n");

    /* Moved and renamed NSO changes identity: new id, old association kept. */
    resetFixture();
    makeNsoFileFs("/switch/apps/old.nso");
    writeTitles("/switch/apps/old.nso\n");
    assert(syncInitialize(&g_donor));
    syncPoll();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    renameFs("/switch/apps/old.nso", "/switch/webfile/new.nso");
    writeTitles("/switch/webfile/new.nso\n");
    syncPoll();
    syncPoll();
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 1u);
    assert(g_register_count == 2u);
    assert(g_registered[1] == TITLE_ID_FROM_INDEX(1u));
    readText(NRO_MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "0400f00000000000\t/switch/apps/old.nso\told\t\n") !=
           NULL);
    assert(strstr(ids, "0400f00000002000\t/switch/webfile/new.nso\tnew\t\n")
           != NULL);
    printf("[PASS] moved and renamed NSO gets a new id\n");

    /* Two copies with the same identity get distinct ids. */
    resetFixture();
    makeNroFileFs("/switch/apps/copy1.nro", "Twin", "Auth");
    makeNroFileFs("/switch/apps/copy2.nro", "Twin", "Auth");
    writeTitles("/switch/apps/copy1.nro\n/switch/apps/copy2.nro\n");
    assert(syncInitialize(&g_donor));
    syncPoll();
    assert(g_register_count == 2u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(g_registered[1] == TITLE_ID_FROM_INDEX(1u));
    assert(syncMountedCount() == 2u);
    readText(NRO_MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "0400f00000000000\t/switch/apps/copy1.nro\tTwin\tAuth\n")
           != NULL);
    assert(strstr(ids, "0400f00000002000\t/switch/apps/copy2.nro\tTwin\tAuth\n")
           != NULL);
    printf("[PASS] two copies get distinct ids\n");

    /* Removed from titles.txt, then re-added: same id kept in ids.txt. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    writeTitles("/switch/apps/alpha.nro\n");
    assert(syncInitialize(&g_donor));
    syncPoll();
    assert(syncMountedCount() == 1u);
    writeTitles(""); /* no entries: unmount, association stays */
    syncPoll();
    syncPoll();
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 0u);
    readText(NRO_MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\t"
                       "Homebrew\n") != NULL);
    writeTitles("/switch/apps/alpha.nro\n");
    syncPoll();
    syncPoll();
    assert(g_register_count == 2u);
    assert(g_registered[1] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 1u);

    /* File missing while listed: unmount, keep id; recreate remounts same id. */
    removeFs("/switch/apps/alpha.nro");
    syncPoll();
    assert(g_remove_count == 2u);
    assert(g_removed[1] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 0u);
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    syncPoll();
    assert(g_register_count == 3u);
    assert(g_registered[2] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 1u);
    printf("[PASS] removed and re-added keeps id\n");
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
    writeTitles("/switch/apps/unchanged.nro\n");
    assert(syncInitialize(&g_donor));
    syncPoll();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    uint8_t built_ids[NCA_COUNT][16];
    memcpy(built_ids, g_registered_content[0], sizeof(built_ids));

    /* Orphan adopted title without a listed file is removed. */
    resetFixture();
    writeTitles("");
    assert(syncInitialize(&g_donor));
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
    resetFixture();
    makeNroFileFs("/switch/apps/unchanged.nro", "Unchanged", NULL);
    writeTitles("/switch/apps/unchanged.nro\n");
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
    syncPoll();
    assert(g_remove_count == 0u);
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 1u);
    syncPoll();
    assert(g_register_count == 1u); /* stat is now known, no rebuild */
    printf("[PASS] adopted unchanged re-register\n");

    /* Changed content replaces the old registration. */
    resetFixture();
    makeNroFileFs("/switch/apps/changed.nro", "Changed", NULL);
    writeTitles("/switch/apps/changed.nro\n");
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
    syncPoll();
    assert(syncMountedCount() == 1u);
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(0u));
    printf("[PASS] adopted changed replacement\n");

    /* An adopted title id is never reassigned to a new entry. */
    resetFixture();
    makeNroFileFs("/switch/apps/new.nro", "New", NULL);
    writeTitles("/switch/apps/new.nro\n");
    assert(syncInitialize(&g_donor));
    g_installed_records[0] =
        makeRecord(TITLE_ID_FROM_INDEX(0u), 4u, dummy_ids);
    g_installed_record_count = 1u;
    syncAdoptInstalled();
    syncPoll();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(1u));
    assert(syncMountedCount() == 1u);
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(0u));
    char ids[2048];
    readText(NRO_MOUNTER_IDS_PATH, ids, sizeof(ids));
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
    syncPoll();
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

static void testMissingTitlesAndShutdown(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNsoFileFs("/switch/apps/beta.nso");
    writeTitles("/switch/apps/alpha.nro\n/switch/apps/beta.nso\n");
    assert(syncInitialize(&g_donor));
    syncPoll();
    assert(syncMountedCount() == 2u);

    /* Missing titles.txt unmounts everything but keeps ids.txt records. */
    assert(remove(NRO_MOUNTER_TITLES_PATH) == 0);
    syncPoll();
    assert(syncMountedCount() == 0u);
    assert(g_remove_count == 2u);
    char ids[4096];
    readText(NRO_MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "/switch/apps/alpha.nro") != NULL);
    assert(strstr(ids, "/switch/apps/beta.nso") != NULL);
    syncPoll();
    assert(g_remove_count == 2u);
    writeTitles("/switch/apps/alpha.nro\n");
    syncPoll();
    syncPoll();
    assert(syncMountedCount() == 1u);
    assert(g_registered[g_register_count - 1u] == TITLE_ID_FROM_INDEX(0u));

    /* Shutdown unmounts every title and stops further polls. */
    const size_t registers_before = g_register_count;
    const size_t removes_before = g_remove_count;
    syncUnmountAll();
    assert(syncMountedCount() == 0u);
    assert(g_remove_count == removes_before + 1u);
    syncPoll();
    assert(g_register_count == registers_before);
    printf("[PASS] missing titles.txt and shutdown\n");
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

static void testTitlesStabilizationAndReadErrors(void) {
    /* chmod 000: keep previous entries and mounted titles. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    writeTitles("/switch/apps/alpha.nro\n");
    assert(syncInitialize(&g_donor));
    syncPoll();
    assert(syncMountedCount() == 1u);
    assert(chmod(NRO_MOUNTER_TITLES_PATH, 0000) == 0);
    syncPoll();
    syncPoll();
    assert(syncMountedCount() == 1u);
    assert(g_remove_count == 0u);
    assert(g_register_count == 1u);
    assert(chmod(NRO_MOUNTER_TITLES_PATH, 0644) == 0);

    /* titles.txt as a directory: keep previous entries. */
    assert(remove(NRO_MOUNTER_TITLES_PATH) == 0);
    assert(mkdir(NRO_MOUNTER_TITLES_PATH, 0777) == 0);
    syncPoll();
    assert(syncMountedCount() == 1u);
    assert(g_remove_count == 0u);
    assert(rmdir(NRO_MOUNTER_TITLES_PATH) == 0);

    /* Changing size between polls is not applied; the next stable poll is. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/apps/beta.nro", "Beta", NULL);
    writeTitles("/switch/apps/alpha.nro\n/switch/apps/beta.nro\n");
    assert(syncInitialize(&g_donor));
    syncPoll();
    assertMountedIds(TITLE_ID_FROM_INDEX(0u), TITLE_ID_FROM_INDEX(1u));
    const size_t registers_before = g_register_count;

    writeTitles("/switch/apps/alpha.nro\n");
    syncPoll();
    assert(syncMountedCount() == 2u);
    assert(g_remove_count == 0u);
    writeTitles("/switch/apps/alpha.nro\n\n");
    syncPoll();
    assert(syncMountedCount() == 2u);
    assert(g_register_count == registers_before);
    assert(g_remove_count == 0u);
    syncPoll(); /* stable: the alpha-only title list applies */
    assert(syncMountedCount() == 1u);
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(1u));
    printf("[PASS] titles.txt read errors and upload stabilization\n");
}

static void testTitlesStartupErrorAndBom(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    writeTitles("/switch/apps/alpha.nro\n");
    assert(chmod(NRO_MOUNTER_TITLES_PATH, 0000) == 0);
    assert(syncInitialize(&g_donor));
    syncPoll();
    assert(syncMountedCount() == 0u);
    assert(chmod(NRO_MOUNTER_TITLES_PATH, 0644) == 0);
    syncPoll();
    assert(syncMountedCount() == 1u);

    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    writeTitles("\xEF\xBB\xBF/switch/apps/alpha.nro\n");
    assert(syncInitialize(&g_donor));
    syncPoll();
    assert(syncMountedCount() == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    printf("[PASS] titles.txt startup read error and UTF-8 BOM\n");
}

static void testListedFileStatErrors(void) {
    resetFixture();
    assert(mkdir(SYNC_TEST_ROOT "/switch/apps/locked", 0777) == 0);
    makeNroFileFs("/switch/apps/locked/hidden.nro", "Hidden", NULL);
    makeNroFileFs("/switch/apps/locked/new.nro", "NewLocked", NULL);
    writeTitles("/switch/apps/locked/hidden.nro\n");
    assert(syncInitialize(&g_donor));
    syncPoll();
    assert(syncMountedCount() == 1u);
    assert(g_register_count == 1u);
    assert(chmod(SYNC_TEST_ROOT "/switch/apps/locked", 0000) == 0);

    /* EACCES on an already mounted listed file neither unmounts nor rebuilds. */
    syncPoll();
    assert(syncMountedCount() == 1u);
    assert(g_register_count == 1u);
    assert(g_remove_count == 0u);

    /* EACCES on a newly listed file does not mount it. */
    writeTitles("/switch/apps/locked/hidden.nro\n"
                "/switch/apps/locked/new.nro\n");
    syncPoll();
    syncPoll();
    assert(syncMountedCount() == 1u);
    assert(g_register_count == 1u);
    assert(g_remove_count == 0u);

    assert(chmod(SYNC_TEST_ROOT "/switch/apps/locked", 0755) == 0);
    syncPoll();
    assert(syncMountedCount() == 2u);
    assert(g_register_count == 2u);
    assert(g_remove_count == 0u);
    printf("[PASS] listed file stat EACCES keeps previous state\n");
}

static void testIdsUnreadableAtStartup(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    writeTitles("/switch/apps/alpha.nro\n");
    const char* ids_text =
        "# header\n"
        "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n";
    writeIds(ids_text);
    assert(chmod(NRO_MOUNTER_IDS_PATH, 0000) == 0);
    assert(syncInitialize(&g_donor));
    syncPoll();
    assert(g_register_count == 0u);
    assert(syncMountedCount() == 0u);
    char path[NRO_TITLE_PATH_MAX];
    assert(titleIdLookupPathInFile(NRO_MOUNTER_IDS_PATH,
                                   TITLE_ID_FROM_INDEX(0u),
                                   path) == TITLE_ID_LOOKUP_UNREADABLE);
    assert(chmod(NRO_MOUNTER_IDS_PATH, 0644) == 0);
    char ids[4096];
    readText(NRO_MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strcmp(ids, ids_text) == 0);
    assert(titleIdLookupPathInFile(NRO_MOUNTER_IDS_PATH,
                                   TITLE_ID_FROM_INDEX(0u),
                                   path) == TITLE_ID_LOOKUP_FOUND);
    assert(strcmp(path, "/switch/apps/alpha.nro") == 0);
    printf("[PASS] unreadable ids.txt at startup leaves ids and lookup intact\n");
}

static void setupTwoMountedTitles(char* ids_before, size_t cap) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/apps/beta.nro", "Beta", NULL);
    writeTitles("/switch/apps/alpha.nro\n/switch/apps/beta.nro\n");
    writeIds("# header\n"
             "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n"
             "0400f00000002000\t/switch/apps/beta.nro\tBeta\tHomebrew\n");
    assert(syncInitialize(&g_donor));
    syncPoll();
    assertMountedIds(TITLE_ID_FROM_INDEX(0u), TITLE_ID_FROM_INDEX(1u));
    readText(NRO_MOUNTER_IDS_PATH, ids_before, cap);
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
    syncPoll();
    assertMountedIds(TITLE_ID_FROM_INDEX(0u), TITLE_ID_FROM_INDEX(1u));
    assert(g_register_count == 2u);
    assert(g_remove_count == 0u);
    readText(NRO_MOUNTER_IDS_PATH, ids_before, sizeof(ids_before));
    assert(strcmp(ids_before, header_only) == 0);

    /* No new id is attributed while ids.txt stays untrusted. */
    makeNroFileFs("/switch/apps/gamma.nro", "Gamma", NULL);
    writeTitles("/switch/apps/alpha.nro\n"
                "/switch/apps/beta.nro\n"
                "/switch/apps/gamma.nro\n");
    syncPoll();
    syncPoll();
    assert(syncMountedCount() == 2u);
    assert(g_register_count == 2u);
    assert(g_remove_count == 0u);
    char ids_after[4096];
    readText(NRO_MOUNTER_IDS_PATH, ids_after, sizeof(ids_after));
    assert(strcmp(ids_after, header_only) == 0);

    for (size_t i = 0; i < sizeof(variants) / sizeof(variants[0]); i++) {
        setupTwoMountedTitles(ids_before, sizeof(ids_before));
        writeIds(variants[i]);
        syncPoll();
        assertMountedIds(TITLE_ID_FROM_INDEX(0u), TITLE_ID_FROM_INDEX(1u));
        assert(g_register_count == 2u);
        assert(g_remove_count == 0u);
        char ids[4096];
        readText(NRO_MOUNTER_IDS_PATH, ids, sizeof(ids));
        assert(strcmp(ids, variants[i]) == 0);
    }
    printf("[PASS] untrusted ids.txt keeps ids, mounts and file intact\n");
}

static void testIdsTmpCoexistenceAndRenameFailure(void) {
    /* ids.txt wins over a stale ids.txt.tmp, which is removed. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    writeTitles("/switch/apps/alpha.nro\n");
    writeIds("# header\n"
             "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n");
    writeText(NRO_MOUNTER_IDS_TMP_PATH,
              "# header\n"
              "0400f00000002000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n");
    assert(syncInitialize(&g_donor));
    assert(access(NRO_MOUNTER_IDS_PATH, F_OK) == 0);
    assert(access(NRO_MOUNTER_IDS_TMP_PATH, F_OK) != 0);
    syncPoll();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 1u);

    /* A failed recovery rename freezes writes and new ids and never touches
     * ids.txt.tmp; the rename retried each poll succeeds once allowed. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/apps/beta.nro", "Beta", NULL);
    writeTitles("/switch/apps/alpha.nro\n/switch/apps/beta.nro\n");
    const char* tmp_text =
        "# header\n"
        "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n";
    writeText(NRO_MOUNTER_IDS_TMP_PATH, tmp_text);
    assert(chmod(NRO_MOUNTER_DIR, 0555) == 0);
    assert(syncInitialize(&g_donor));
    assert(access(NRO_MOUNTER_IDS_PATH, F_OK) != 0);
    assert(access(NRO_MOUNTER_IDS_TMP_PATH, F_OK) == 0);
    syncPoll();
    assert(syncMountedCount() == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(g_register_count == 1u);
    assert(access(NRO_MOUNTER_IDS_PATH, F_OK) != 0);
    char tmp_read[1024];
    readText(NRO_MOUNTER_IDS_TMP_PATH, tmp_read, sizeof(tmp_read));
    assert(strcmp(tmp_read, tmp_text) == 0);
    syncPoll();
    syncPoll();
    assert(g_register_count == 1u);
    assert(syncMountedCount() == 1u);
    readText(NRO_MOUNTER_IDS_TMP_PATH, tmp_read, sizeof(tmp_read));
    assert(strcmp(tmp_read, tmp_text) == 0);
    assert(chmod(NRO_MOUNTER_DIR, 0755) == 0);
    syncPoll();
    assert(access(NRO_MOUNTER_IDS_PATH, F_OK) == 0);
    assert(access(NRO_MOUNTER_IDS_TMP_PATH, F_OK) != 0);
    assert(g_register_count == 2u);
    assert(syncMountedCount() == 2u);
    char ids[2048];
    readText(NRO_MOUNTER_IDS_PATH, ids, sizeof(ids));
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
    writeTitles("/switch/apps/alpha.nro\n");
    assert(syncInitialize(&g_donor));
    g_list_incomplete = true;
    syncAdoptInstalled();
    syncPoll();
    assert(g_register_count == 0u);
    assert(syncMountedCount() == 0u);
    assert(access(NRO_MOUNTER_IDS_PATH, F_OK) != 0);
    syncPoll();
    assert(g_register_count == 0u);
    assert(access(NRO_MOUNTER_IDS_PATH, F_OK) != 0);

    /* An unreadable listed title also disables new ids. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    writeTitles("/switch/apps/alpha.nro\n");
    assert(syncInitialize(&g_donor));
    g_unreadable_id_set = true;
    g_unreadable_id = TITLE_ID_FROM_INDEX(0u);
    syncAdoptInstalled();
    syncPoll();
    assert(g_register_count == 0u);
    assert(syncMountedCount() == 0u);
    assert(access(NRO_MOUNTER_IDS_PATH, F_OK) != 0);

    /* No listing error (for example an unopened storage) leaves rule 3 on. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    writeTitles("/switch/apps/alpha.nro\n");
    assert(syncInitialize(&g_donor));
    syncAdoptInstalled();
    syncPoll();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(syncMountedCount() == 1u);
    printf("[PASS] incomplete adoption disables new title ids\n");
}

static void testEmptyIdentityDoesNotMove(void) {
    resetFixture();
    const char* ids_text =
        "# header\n"
        "0400f00000000000\t/switch/apps/old.nro\t\t\n";
    writeIds(ids_text);
    makeNroFileFs("/.nro", NULL, NULL);
    writeTitles("/.nro\n");
    assert(syncInitialize(&g_donor));
    syncPoll();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(1u));
    assert(syncMountedCount() == 1u);
    char ids[2048];
    readText(NRO_MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "0400f00000000000\t/switch/apps/old.nro\t\t\n") != NULL);
    assert(strstr(ids, "0400f00000002000\t/.nro\t\t\n") != NULL);
    printf("[PASS] empty identity never matches rule 2\n");
}

int main(void) {
    resetFixture();

    assert(donorScan(SYNC_TEST_ROOT, &g_donor));
    assert(g_donor.has_code_info);
    assert(syncInitialize(&g_donor));
    assert(syncMountedCount() == 0);

    testTitlesParsingAndMount();
    testIdsCorruptAndManualReload();
    testIdsTmpRecoveryAndRetry();
    testAttributionRules();
    testAdoption();
    testMissingTitlesAndShutdown();
    testTitlesStabilizationAndReadErrors();
    testTitlesStartupErrorAndBom();
    testListedFileStatErrors();
    testIdsUnreadableAtStartup();
    testIdsUntrustedKeepsAssociations();
    testIdsTmpCoexistenceAndRenameFailure();
    testAdoptionIncomplete();
    testEmptyIdentityDoesNotMove();

    assert(system("rm -rf " SYNC_TEST_ROOT) == 0);
    printf("[PASS] sync titles, ids, attribution, adoption, shutdown\n");
    return 0;
}
