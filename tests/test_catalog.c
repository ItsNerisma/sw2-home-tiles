/* Drives the plugin catalog through homePoll() against a simulated console:
 * the registry mock below remembers which titles are installed. */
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

#include "kaihen/users.h"
#include "kaihen/donor_fetch.h"
#include "kaihen/home.h"
#include "mounter/donor.h"
#include "mounter/registry.h"
#include "mounter/titles.h"
#include "shared/nca_mark.h"
#include "shared/title_files.h"
#include "shared/title_id.h"

#define CATALOG_TEST_ROOT "/tmp/home-tiles-catalog"
#define CATALOG_TEST_DIR CATALOG_TEST_ROOT "/switch/sw2-home-tiles/config"

static size_t buildDonor(uint8_t* data);

static uint64_t g_registered[64];
static uint8_t g_registered_content[64][NCA_COUNT][16];
static size_t g_register_count;
static uint64_t g_removed[64];
static size_t g_remove_count;

static MounterTitleRecord g_installed_records[16];
static size_t g_installed_record_count;
static bool g_list_incomplete;
static bool g_unreadable_id_set;
static uint64_t g_unreadable_id;
static bool g_register_fails;
/* The metadata is listed but registryCheckTitle finds a content missing. */
static bool g_contents_missing;
static size_t g_register_attempts;
static size_t g_refresh_calls;
static size_t g_refresh_last_count;
static uint64_t g_refresh_last_ids[64];
static long g_next_mtime = 1700000000;
static uint64_t g_retracted[64];
static size_t g_retract_count;
static size_t g_menu_listings;
static uint64_t g_ns_order[64];
static size_t g_ns_order_count;
static uint64_t g_touch_log[64];
static size_t g_touch_count;
/* Like HOME, show a title that was just registered in front. */
static bool g_register_in_front;
#define GAME_ID UINT64_C(0x0100000000001000)

bool usersReadSingle(bool* single) {
    *single = false;
    return true;
}

bool registryInitialize(void) {
    return true;
}

void registryExit(void) {}

bool donorFetchInstalled(DonorNpdm* out) {
    (void)out;
    return false;
}

static int findInstalled(uint64_t title_id) {
    for (size_t i = 0; i < g_installed_record_count; i++) {
        if (g_installed_records[i].title_id == title_id) {
            return (int)i;
        }
    }
    return -1;
}

/* What the console does when the user deletes a title from the HOME Menu. */
static void consoleDelete(uint64_t title_id) {
    const int at = findInstalled(title_id);
    assert(at >= 0);
    g_installed_records[at] = g_installed_records[--g_installed_record_count];
}

size_t registryListMounterTitles(uint64_t id_min, uint64_t id_max,
                                 MounterTitleRecord* out, size_t max,
                                 RegistryListReport* report) {
    assert(id_min == MOUNTER_TITLE_ID_BASE && id_max > id_min);
    assert(g_installed_record_count <= max);
    report->incomplete = g_list_incomplete;
    report->opened_mask = (uint8_t)(1u << REGISTRY_STORAGE_BUILTIN_USER);
    if (g_unreadable_id_set) {
        const int index = titleIdIndexFor(id_min, g_unreadable_id);
        if (index >= 0) {
            report->unreadable[index] = true;
            report->occupied[index] = true;
        }
    }
    size_t count = 0;
    for (size_t i = 0; i < g_installed_record_count; i++) {
        const uint64_t id = g_installed_records[i].title_id;
        if (id >= id_min && id < id_max) {
            out[count++] = g_installed_records[i];
        }
    }
    return count;
}

bool registryListMenu(uint64_t base, RegistryMenu* menu) {
    g_menu_listings++;
    memset(menu, 0, sizeof(*menu));
    for (size_t i = 0; i < g_ns_order_count; i++) {
        const int slot = titleIdIndexFor(base, g_ns_order[i]);
        if (slot >= 0) {
            menu->duplicate |= menu->position[slot] != 0;
            menu->position[slot] = (uint32_t)i + 1;
        } else {
            menu->games[menu->game_count++] =
                (RegistryGame){g_ns_order[i], (uint32_t)i + 1};
        }
    }
    return true;
}

uint32_t registryTouchApplication(uint64_t title_id) {
    assert(g_touch_count < 64u);
    g_touch_log[g_touch_count++] = title_id;
    size_t at = g_ns_order_count;
    for (size_t i = 0; i < g_ns_order_count; i++) {
        if (g_ns_order[i] == title_id) {
            at = i;
            break;
        }
    }
    assert(at < g_ns_order_count);
    for (size_t i = at; i > 0; i--) {
        g_ns_order[i] = g_ns_order[i - 1];
    }
    g_ns_order[0] = title_id;
    return 0;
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
    memset(out_info, 0, sizeof(*out_info));
    out_info->valid = true;
    out_info->storage_id = 4u;
    for (size_t i = 0; i < NCA_COUNT; i++) {
        memcpy(g_registered_content[g_register_count][i], set->content_id[i],
               16u);
        memcpy(out_info->content_id[i], set->content_id[i], 16u);
    }
    g_register_count++;
    int at = findInstalled(title_id);
    if (at < 0) {
        assert(g_installed_record_count < 16u);
        at = (int)g_installed_record_count++;
    }
    g_installed_records[at].title_id = title_id;
    g_installed_records[at].info = *out_info;
    if (g_register_in_front) {
        size_t place = 0;
        while (place < g_ns_order_count && g_ns_order[place] != title_id) {
            place++;
        }
        assert(place < g_ns_order_count);
        memmove(g_ns_order + 1, g_ns_order, place * sizeof(g_ns_order[0]));
        g_ns_order[0] = title_id;
    }
    return true;
}

RegistryPresence registryCheckTitle(uint64_t title_id,
                                    const RegisteredTitleInfo* info) {
    assert(info != NULL && info->valid);
    return !g_contents_missing && findInstalled(title_id) >= 0
               ? REGISTRY_TITLE_INSTALLED
               : REGISTRY_TITLE_DELETED;
}

bool registryRemoveTitle(uint64_t title_id,
                         const RegisteredTitleInfo* info, char* err,
                         size_t err_cap) {
    if (err_cap > 0u) {
        err[0] = '\0';
    }
    assert(info != NULL && info->valid);
    assert(g_remove_count < 64u);
    g_removed[g_remove_count++] = title_id;
    if (findInstalled(title_id) >= 0) {
        consoleDelete(title_id);
    }
    return true;
}

void registryRefreshMenu(const uint64_t* title_ids, size_t count) {
    g_refresh_calls++;
    g_refresh_last_count = count;
    assert(count > 0u && count <= 64u);
    memcpy(g_refresh_last_ids, title_ids, count * sizeof(title_ids[0]));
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
    g_list_incomplete = false;
    g_unreadable_id_set = false;
    g_unreadable_id = 0u;
    g_contents_missing = false;
    memset(g_registered, 0, sizeof(g_registered));
    memset(g_registered_content, 0, sizeof(g_registered_content));
    memset(g_removed, 0, sizeof(g_removed));
    memset(g_installed_records, 0, sizeof(g_installed_records));
    g_menu_listings = 0;
    g_ns_order_count = 0u;
    g_touch_count = 0u;
    g_register_in_front = false;
    memset(g_ns_order, 0, sizeof(g_ns_order));
    memset(g_touch_log, 0, sizeof(g_touch_log));
}

static void writeFixtureDonor(void);

static void resetFixture(void) {
    homeStop(0u);
    assert(system("rm -rf '" CATALOG_TEST_ROOT "'") == 0);
    assert(mkdir(CATALOG_TEST_ROOT, 0777) == 0);
    assert(mkdir(CATALOG_TEST_ROOT "/switch", 0777) == 0);
    assert(mkdir(CATALOG_TEST_ROOT "/switch/sw2-home-tiles", 0777) == 0);
    assert(mkdir(CATALOG_TEST_DIR, 0777) == 0);
    assert(mkdir(CATALOG_TEST_ROOT "/switch/apps", 0777) == 0);
    assert(mkdir(CATALOG_TEST_ROOT "/switch/webfile", 0777) == 0);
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
    writeFileDirect(CATALOG_TEST_DIR "/donor.npdm", donor, donor_size, "wb");
    writeCodeInfo(CATALOG_TEST_DIR "/codeinfo.bin");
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

/* Starts the plugin, or restarts it: installed titles are kept. */
static void startCatalog(void) {
    homeStop(0u);
    assert(homeStart());
}

static uint32_t pollOnce(void) {
    return homePoll(0u, true);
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
    writeText(CATALOG_TEST_ROOT "/switch/apps/readme.txt", "not an nro");
    writeText(CATALOG_TEST_ROOT "/switch/apps/broken.nso", "not an nso");

    startCatalog();
    pollOnce();
    assert(g_installed_record_count == 3u);
    assert(g_remove_count == 0u);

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
    makeNsoFileFs("/switch/tool.nso");
    startCatalog();
    pollOnce();
    assert(g_installed_record_count == 1u);
    char ids[2048];
    readText(MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "\t/switch/tool.nso\ttool\t\n") != NULL);
    assert(strstr(ids, "homebrew.nso") == NULL);
    assert(strstr(ids, "loader.nso") == NULL);
    printf("[PASS] loader and sys modules get no tile\n");
}

static void testDeletedFromConsole(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/apps/beta.nro", "Beta", NULL);
    startCatalog();
    pollOnce();
    assert(g_installed_record_count == 2u);

    consoleDelete(TITLE_ID_FROM_INDEX(0u));
    pollOnce();
    assert(g_installed_record_count == 1u);
    assert(g_remove_count == 1u);
    char marker[NRO_TITLE_FS_PATH_MAX];
    markerPath(0u, marker, sizeof(marker));
    char text[512];
    readText(marker, text, sizeof(text));
    assert(strcmp(text, "/switch/apps/alpha.nro\n") == 0);

    pollTwice();
    assert(g_installed_record_count == 1u);
    assert(g_register_count == 2u);
    unhideIndex(0u);
    pollOnce();
    assert(g_installed_record_count == 2u);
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
    startCatalog();
    pollOnce();
    /* A corrupt ids.txt is untrusted: no new id, nothing mounted, file
     * left untouched. */
    assert(g_register_count == 0u);
    assert(g_installed_record_count == 0u);
    char ids[4096];
    readText(MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strcmp(ids, corrupt) == 0);

    /* A manual edit to a valid binding mounts the entry under that id. */
    writeIds("# header\n"
             "0400f00000002000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n");
    pollOnce();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(1u));
    assert(g_installed_record_count == 1u);

    /* A second manual edit moves the path binding to title id 0. */
    writeIds("# header\n"
             "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n");
    pollOnce();
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(1u));
    assert(g_register_count == 2u);
    assert(g_registered[1] == TITLE_ID_FROM_INDEX(0u));
    assert(g_installed_record_count == 1u);
    printf("[PASS] untrusted ids.txt and manual reload\n");
}

static void testIdsTmpRecoveryAndRetry(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    writeText(MOUNTER_IDS_TMP_PATH,
              "# header\n"
              "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n");
    startCatalog();
    assert(access(MOUNTER_IDS_PATH, F_OK) == 0);
    assert(access(MOUNTER_IDS_TMP_PATH, F_OK) != 0);
    pollOnce();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(g_installed_record_count == 1u);

    /* Failed ids.txt writes leave the old file untouched, hold back the new
     * association, and succeed on a later poll. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    startCatalog();
    pollOnce();
    assert(g_register_count == 1u);
    assert(g_installed_record_count == 1u);
    char ids_before[1024];
    readText(MOUNTER_IDS_PATH, ids_before, sizeof(ids_before));
    makeNroFileFs("/switch/apps/retry.nro", "Retry", NULL);
    assert(mkdir(MOUNTER_IDS_TMP_PATH, 0777) == 0);
    pollOnce(); /* observes the new file */
    pollOnce(); /* stable: assigns id1, but flush fails */
    assert(g_register_count == 1u);
    assert(g_installed_record_count == 1u);
    assert(g_remove_count == 0u);
    char ids_blocked[1024];
    readText(MOUNTER_IDS_PATH, ids_blocked, sizeof(ids_blocked));
    assert(strcmp(ids_blocked, ids_before) == 0);
    assert(rmdir(MOUNTER_IDS_TMP_PATH) == 0);
    pollOnce();
    assert(g_register_count == 2u);
    assert(g_registered[1] == TITLE_ID_FROM_INDEX(1u));
    assert(g_installed_record_count == 2u);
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
    startCatalog();
    pollOnce();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha v2", "NewAuthor");
    pollTwice();
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(0u));
    assert(g_register_count == 2u);
    assert(g_registered[1] == TITLE_ID_FROM_INDEX(0u));
    assert(g_installed_record_count == 1u);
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
    startCatalog();
    pollOnce();
    renameFs("/switch/apps/moved.nro", "/switch/webfile/moved.nro");
    pollTwice();
    assert(g_register_count == 2u);
    assert(g_registered[1] == TITLE_ID_FROM_INDEX(0u));
    assert(g_installed_record_count == 1u);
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
    startCatalog();
    pollOnce();
    renameFs("/switch/apps/old.nso", "/switch/webfile/new.nso");
    pollTwice();
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(0u));
    assert(g_installed_record_count == 1u);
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
    startCatalog();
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
    startCatalog();
    pollOnce();
    hideIndex(0u);
    pollOnce();
    assert(g_remove_count == 1u);
    assert(g_installed_record_count == 0u);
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
    assert(g_installed_record_count == 0u);
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    pollTwice();
    assert(g_register_count == 3u);
    assert(g_registered[2] == TITLE_ID_FROM_INDEX(0u));

    /* A marker named after the file hides it without an id lookup. */
    writeText(MOUNTER_HIDDEN_DIR "/ALPHA.NRO", "");
    pollOnce();
    assert(g_remove_count == 3u);
    assert(g_installed_record_count == 0u);
    assert(remove(MOUNTER_HIDDEN_DIR "/ALPHA.NRO") == 0);
    pollOnce();
    assert(g_register_count == 4u);
    assert(g_registered[3] == TITLE_ID_FROM_INDEX(0u));

    /* hidden.txt hides by file name, with comments and blank lines. */
    writeText(MOUNTER_HIDDEN_LIST_PATH, "# comment\n\n  ALPHA.NRO  \n");
    pollOnce();
    assert(g_remove_count == 4u);
    assert(g_installed_record_count == 0u);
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
    startCatalog();
    pollOnce();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    uint8_t built_ids[NCA_COUNT][16];
    memcpy(built_ids, g_registered_content[0], sizeof(built_ids));

    /* An installed title without an association is left alone, and its id
     * is not given to a new file. */
    resetFixture();
    makeNroFileFs("/switch/apps/new.nro", "New", NULL);
    g_installed_records[0] =
        makeRecord(TITLE_ID_FROM_INDEX(0u), 4u, dummy_ids);
    g_installed_record_count = 1u;
    startCatalog();
    pollOnce();
    assert(g_remove_count == 0u);
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(1u));
    assert(g_installed_record_count == 2u);
    char ids[2048];
    readText(MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "0400f00000000000") == NULL);
    assert(strstr(ids, "0400f00000002000\t/switch/apps/new.nro\tNew\t"
                       "Homebrew\n") != NULL);
    printf("[PASS] unknown installed title is left alone\n");

    /* An associated title whose file is gone is removed. */
    resetFixture();
    writeIds("# header\n"
             "0400f00000002000\t/switch/apps/gone.nro\tGone\tHomebrew\n");
    g_installed_records[0] =
        makeRecord(TITLE_ID_FROM_INDEX(1u), 4u, dummy_ids);
    g_installed_record_count = 1u;
    startCatalog();
    pollOnce();
    assert(g_installed_record_count == 0u);
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(1u));
    printf("[PASS] adopted title without a file is removed\n");

    /* Unchanged adopted title re-registers idempotently, no removal. */
    resetFixture();
    makeNroFileFs("/switch/apps/unchanged.nro", "Unchanged", NULL);
    writeIds("# header\n"
             "0400f00000000000\t/switch/apps/unchanged.nro\tUnchanged\t"
             "Homebrew\n");
    g_installed_records[0] =
        makeRecord(TITLE_ID_FROM_INDEX(0u), 4u, built_ids);
    g_installed_record_count = 1u;
    startCatalog();
    assert(g_register_count == 0u);
    assert(g_installed_record_count == 1u);
    pollOnce();
    assert(g_remove_count == 0u);
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(g_installed_record_count == 1u);
    pollOnce();
    assert(g_register_count == 1u); /* stat is now known, no rebuild */
    printf("[PASS] adopted unchanged re-register\n");

    /* Changed content replaces the old registration. */
    resetFixture();
    makeNroFileFs("/switch/apps/changed.nro", "Changed", NULL);
    writeIds("# header\n"
             "0400f00000000000\t/switch/apps/changed.nro\tChanged\tHomebrew\n");
    uint8_t old_ids[NCA_COUNT][16];
    memcpy(old_ids, built_ids, sizeof(old_ids));
    old_ids[0][0] ^= 0xFFu;
    g_installed_records[0] =
        makeRecord(TITLE_ID_FROM_INDEX(0u), 4u, old_ids);
    g_installed_record_count = 1u;
    startCatalog();
    assert(g_installed_record_count == 1u);
    pollOnce();
    assert(g_installed_record_count == 1u);
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(g_remove_count == 1u);
    assert(g_removed[0] == TITLE_ID_FROM_INDEX(0u));
    printf("[PASS] adopted changed replacement\n");
}

static void testShutdown(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNsoFileFs("/switch/apps/beta.nso");
    startCatalog();
    pollOnce();
    assert(g_installed_record_count == 2u);
    homeStop(0u);
    /* Shutdown retracts the records but keeps the contents: no full delete. */
    assert(g_retract_count == 2u);
    assert(g_remove_count == 0u);
    pollOnce();
    assert(g_register_count == 2u);
    printf("[PASS] shutdown retracts tiles and keeps contents\n");
}

static void assertMountedIds(uint64_t first, uint64_t second) {
    assert(g_installed_record_count == 2u);
    assert(findInstalled(first) >= 0);
    assert(findInstalled(second) >= 0);
}

static void testUploadStabilization(void) {
    resetFixture();
    startCatalog();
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
    g_installed_records[0] =
        makeRecord(TITLE_ID_FROM_INDEX(0u), 4u, stale_ids);
    g_installed_record_count = 1u;
    g_contents_missing = true;
    startCatalog();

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
    assert(g_installed_record_count == 1u);

    /* Once repaired, a disappearance is a deletion again. */
    g_contents_missing = false;
    consoleDelete(TITLE_ID_FROM_INDEX(0u));
    pollOnce();
    assert(access(marker, F_OK) == 0);
    assert(g_installed_record_count == 0u);
    printf("[PASS] interrupted removal is repaired, not hidden\n");
}

static void pollTimes(unsigned count) {
    for (unsigned i = 0; i < count; i++) {
        pollOnce();
    }
}

/* On the host, install.c advances its clock by 5 s per poll. */
static void testFailedMountBacksOff(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    startCatalog();
    g_register_fails = true;
    pollOnce();
    assert(g_register_attempts == 1u);
    pollOnce(); /* 5 s later */
    assert(g_register_attempts == 2u);
    pollTimes(5u);
    assert(g_register_attempts == 2u);
    pollOnce(); /* 30 s later */
    assert(g_register_attempts == 3u);
    pollTimes(59u);
    assert(g_register_attempts == 3u);
    pollOnce(); /* 300 s later */
    assert(g_register_attempts == 4u);
    pollTimes(59u);
    assert(g_register_attempts == 4u);

    /* A new version of the file is tried as soon as it has settled. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    startCatalog();
    g_register_fails = true;
    pollTimes(3u);
    assert(g_register_attempts == 2u);
    g_register_fails = false;
    bumpMtimeFs("/switch/apps/alpha.nro");
    pollOnce();
    assert(g_register_attempts == 2u);
    pollOnce();
    assert(g_register_attempts == 3u);
    assert(g_installed_record_count == 1u);
    printf("[PASS] failed mounts back off until the file changes\n");
}

static void testUpdatedNroKeepsTile(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    startCatalog();
    pollOnce();
    assert(g_register_count == 1u);
    bumpMtimeFs("/switch/apps/alpha.nro");
    pollTwice();
    assert(g_register_count == 1u);
    assert(g_remove_count == 0u);
    assert(g_installed_record_count == 1u);
    printf("[PASS] an NRO update with the same metadata keeps its tile\n");
}

static void testSettlingPollDelay(void) {
    resetFixture();
    startCatalog();
    assert(pollOnce() == 5000u);
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    assert(pollOnce() == 1000u);
    assert(pollOnce() == 5000u);
    assert(g_installed_record_count == 1u);

    /* A file that never settles only gets ten quick polls. */
    for (unsigned i = 0; i < 10u; i++) {
        bumpMtimeFs("/switch/apps/alpha.nro");
        assert(pollOnce() == 1000u);
    }
    for (unsigned i = 0; i < 3u; i++) {
        bumpMtimeFs("/switch/apps/alpha.nro");
        assert(pollOnce() == 5000u);
    }
    printf("[PASS] quick polls while a file settles are bounded\n");
}

static void testMenuRefreshBatched(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/apps/beta.nro", "Beta", NULL);
    startCatalog();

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
    startCatalog();
    pollOnce();
    assert(g_installed_record_count == 1u);
    assert(chmod(CATALOG_TEST_ROOT "/switch/locked", 0000) == 0);
    pollTwice();
    assert(g_installed_record_count == 1u);
    assert(g_register_count == 1u);
    assert(g_remove_count == 0u);
    assert(chmod(CATALOG_TEST_ROOT "/switch/locked", 0755) == 0);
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
    startCatalog();
    pollOnce();
    assert(g_register_count == 0u);
    assert(g_installed_record_count == 0u);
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
    startCatalog();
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
    assert(g_installed_record_count == 2u);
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
    startCatalog();
    assert(access(MOUNTER_IDS_PATH, F_OK) == 0);
    assert(access(MOUNTER_IDS_TMP_PATH, F_OK) != 0);
    pollOnce();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));
    assert(g_installed_record_count == 1u);

    /* A failed recovery rename freezes writes and installs and never touches
     * ids.txt.tmp; the rename retried each poll succeeds once allowed. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/apps/beta.nro", "Beta", NULL);
    const char* tmp_text =
        "# header\n"
        "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\tHomebrew\n";
    writeText(MOUNTER_IDS_TMP_PATH, tmp_text);
    assert(chmod(MOUNTER_DIR, 0555) == 0);
    startCatalog();
    assert(access(MOUNTER_IDS_PATH, F_OK) != 0);
    assert(access(MOUNTER_IDS_TMP_PATH, F_OK) == 0);
    pollOnce();
    assert(g_register_count == 0u);
    assert(access(MOUNTER_IDS_PATH, F_OK) != 0);
    char tmp_read[1024];
    readText(MOUNTER_IDS_TMP_PATH, tmp_read, sizeof(tmp_read));
    assert(strcmp(tmp_read, tmp_text) == 0);
    pollOnce();
    pollOnce();
    assert(g_register_count == 0u);
    readText(MOUNTER_IDS_TMP_PATH, tmp_read, sizeof(tmp_read));
    assert(strcmp(tmp_read, tmp_text) == 0);
    assert(chmod(MOUNTER_DIR, 0755) == 0);
    pollOnce();
    assert(access(MOUNTER_IDS_PATH, F_OK) == 0);
    assert(access(MOUNTER_IDS_TMP_PATH, F_OK) != 0);
    assert(g_register_count == 2u);
    assert(g_installed_record_count == 2u);
    char ids[2048];
    readText(MOUNTER_IDS_PATH, ids, sizeof(ids));
    assert(strstr(ids, "0400f00000000000\t/switch/apps/alpha.nro\tAlpha\t"
                       "Homebrew\n") != NULL);
    assert(strstr(ids, "0400f00000002000\t/switch/apps/beta.nro\tBeta\t"
                       "Homebrew\n") != NULL);
    printf("[PASS] ids.txt.tmp coexistence and frozen recovery rename\n");
}

static void testListingProblems(void) {
    /* Without a complete listing, no id is assigned and nothing installed. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    g_list_incomplete = true;
    startCatalog();
    pollTwice();
    assert(g_register_count == 0u);
    assert(access(MOUNTER_IDS_PATH, F_OK) != 0);
    g_list_incomplete = false;
    pollOnce();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(0u));

    /* The id of a title that cannot be read is not reused. */
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    g_unreadable_id_set = true;
    g_unreadable_id = TITLE_ID_FROM_INDEX(0u);
    startCatalog();
    pollOnce();
    assert(g_register_count == 1u);
    assert(g_registered[0] == TITLE_ID_FROM_INDEX(1u));
    printf("[PASS] listing problems never reuse an installed id\n");
}

static void testOrderOnConsole(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/apps/beta.nro", "Beta", NULL);
    makeNroFileFs("/switch/top.nro", "Top", NULL);
    startCatalog();
    pollOnce();
    assert(g_installed_record_count == 3u);

    /* The console lists the three tiles, followed by a game. */
    const uint64_t alpha = TITLE_ID_FROM_INDEX(0u);
    const uint64_t beta = TITLE_ID_FROM_INDEX(1u);
    const uint64_t top = TITLE_ID_FROM_INDEX(2u);
    g_ns_order[0] = top;
    g_ns_order[1] = alpha;
    g_ns_order[2] = beta;
    g_ns_order[3] = GAME_ID;
    g_ns_order_count = 4u;

    writeText(MOUNTER_DIR "/order.txt", "position=before\ntop.nro\nalpha.nro\n");
    pollOnce();
    /* beta is absent from order.txt, so it is new and moves to the head. */
    assert(g_touch_count == 1u && g_touch_log[0] == beta);
    assert(g_ns_order[0] == beta && g_ns_order[1] == top &&
           g_ns_order[2] == alpha && g_ns_order[3] == GAME_ID);

    g_menu_listings = 0;
    for (int i = 0; i < 10; i++) {
        pollOnce();
    }
    assert(g_touch_count == 1u && g_menu_listings == 10u);
    printf("[PASS] 10 unchanged polls: %zu HOME listings, no extra moves\n",
           g_menu_listings);

    /* Save the current order, then add a fourth tile at the end of NS. */
    writeText(MOUNTER_DIR "/order.txt",
              "position=before\nbeta.nro\ntop.nro\nalpha.nro\n");
    makeNroFileFs("/switch/apps/zeta.nro", "Zeta", NULL);
    pollOnce();
    pollOnce();
    pollOnce();
    const uint64_t zeta = TITLE_ID_FROM_INDEX(3u);
    assert(g_installed_record_count == 4u);
    g_ns_order[3] = zeta;
    g_ns_order[4] = GAME_ID;
    g_ns_order_count = 5u;
    pollOnce();
    pollOnce();
    assert(g_touch_count == 2u && g_touch_log[1] == zeta);
    assert(g_ns_order[0] == zeta && g_ns_order[1] == beta &&
           g_ns_order[2] == top && g_ns_order[3] == alpha &&
           g_ns_order[4] == GAME_ID);

    /* A game ahead of the tiles makes every homebrew move, in reverse
     * desired order, without touching the game. */
    g_ns_order[0] = GAME_ID;
    g_ns_order[1] = alpha;
    g_ns_order[2] = beta;
    g_ns_order[3] = top;
    g_ns_order[4] = zeta;
    g_touch_count = 0u;
    pollOnce();
    pollOnce();
    assert(g_touch_count == 4u);
    assert(g_touch_log[0] == alpha && g_touch_log[1] == top &&
           g_touch_log[2] == beta && g_touch_log[3] == zeta);
    assert(g_ns_order[0] == zeta && g_ns_order[1] == beta &&
           g_ns_order[2] == top && g_ns_order[3] == alpha &&
           g_ns_order[4] == GAME_ID);
    printf("[PASS] order.txt applies to NS with new homebrews first\n");
}

static void testOrderUpdates(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/apps/beta.nro", "Beta", NULL);
    startCatalog();
    pollOnce();
    const uint64_t alpha = TITLE_ID_FROM_INDEX(0u);
    const uint64_t beta = TITLE_ID_FROM_INDEX(1u);
    g_ns_order[0] = alpha;
    g_ns_order[1] = beta;
    g_ns_order_count = 2;
    const char* path = MOUNTER_DIR "/order.txt";
    const struct timespec times[2] = {{1700000000, 0}, {1700000000, 0}};
    writeText(path, "alpha.nro\nbeta.nro\n");
    assert(utimensat(AT_FDCWD, path, times, 0) == 0);
    pollTwice();
    assert(g_touch_count == 0);
    writeText(path, "beta.nro\nalpha.nro\n");
    assert(utimensat(AT_FDCWD, path, times, 0) == 0);
    pollOnce();
    assert(g_touch_count == 1 && g_ns_order[0] == beta);

    // Same paths in the same slots, except one rename using the same title ID.
    renameFs("/switch/apps/alpha.nro", "/switch/apps/another.nro");
    pollTwice();
    assert(g_touch_count == 2 && g_ns_order[0] == alpha);
    assert(g_installed_record_count == 2);

    FILE* file = fopen(path, "wb");
    assert(file);
    for (size_t i = 0; i < 1024; i++) {
        assert(fputs("# comment\n", file) >= 0);
    }
    assert(fputs("beta.nro\nanother.nro\n", file) >= 0 && fclose(file) == 0);
    g_ns_order[2] = alpha;
    g_ns_order_count = 3;
    pollOnce();
    assert(g_touch_count == 2); // Ambiguous NS snapshot.
    g_ns_order_count = 2;
    pollTwice();
    assert(g_touch_count == 3 && g_ns_order[0] == beta);
    writeText(path, "enabled=off\nanother.nro\nbeta.nro\n");
    g_menu_listings = 0;
    makeNroFileFs("/switch/apps/extra.nro", "Extra", NULL);
    pollTwice();
    assert(g_installed_record_count == 3 && g_menu_listings == 2);
    assert(g_touch_count == 3);
    printf("[PASS] same-stamp edits, rename, large orders, duplicate NS and native mode\n");
}

static void testOrderDuringLaunch(void) {
    resetFixture();
    makeNroFileFs("/switch/apps/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/apps/beta.nro", "Beta", NULL);
    makeNroFileFs("/switch/top.nro", "Top", NULL);
    startCatalog();
    pollOnce();
    const uint64_t alpha = TITLE_ID_FROM_INDEX(0u);
    const uint64_t beta = TITLE_ID_FROM_INDEX(1u);
    const uint64_t top = TITLE_ID_FROM_INDEX(2u);
    const uint64_t launched[] = {top, alpha, beta, GAME_ID};
    memcpy(g_ns_order, launched, sizeof(launched));
    g_ns_order_count = 4;
    homePoll(top, true);
    assert(g_touch_count == 0); // No order.txt: leave HOME alone.

    writeText(MOUNTER_DIR "/order.txt", "enabled=off\nalpha.nro\nbeta.nro\ntop.nro\n");
    homePoll(top, true);
    pollTwice();
    assert(g_touch_count == 0);
    writeText(MOUNTER_DIR "/order.txt", "alpha.nro\nbeta.nro\ntop.nro\n");
    homePoll(top, true);
    pollTwice();
    assert(g_touch_count == 0); // Last app first is the default.
    writeText(MOUNTER_DIR "/order.txt",
              "position=before\nalpha.nro\nbeta.nro\ntop.nro\n");
    homePoll(top, true);
    const uint64_t fixed[] = {alpha, beta, top, GAME_ID};
    assert(memcmp(g_ns_order, fixed, sizeof(fixed)) == 0);
    assert(g_touch_count == 2);
    homePoll(top, true);
    pollTwice();
    assert(g_touch_count == 2);

    writeText(MOUNTER_DIR "/order.txt",
              "position=after_recent\nalpha.nro\nbeta.nro\ntop.nro\n");
    memcpy(g_ns_order, launched, sizeof(launched));
    g_touch_count = 0;
    homePoll(top, true);
    pollTwice();
    assert(g_touch_count == 0);

    // HOME promotes the new launch but leaves the previous one in second place.
    const uint64_t second[] = {beta, top, alpha, GAME_ID};
    memcpy(g_ns_order, second, sizeof(second));
    homePoll(beta, true);
    const uint64_t recent[] = {beta, alpha, top, GAME_ID};
    assert(memcmp(g_ns_order, recent, sizeof(recent)) == 0);
    g_touch_count = 0;
    pollTwice();
    assert(g_touch_count == 0);

    const uint64_t game[] = {GAME_ID, beta, alpha, top};
    memcpy(g_ns_order, game, sizeof(game));
    homePoll(GAME_ID, true);
    const uint64_t game_first[] = {GAME_ID, alpha, beta, top};
    assert(memcmp(g_ns_order, game_first, sizeof(game_first)) == 0);
    g_touch_count = 0;
    pollTwice();
    assert(g_touch_count == 0);

    // A deleted tile can linger in the NS listing for one poll.
    memcpy(g_ns_order, recent, sizeof(recent));
    homePoll(beta, true);
    consoleDelete(beta);
    pollOnce();
    assert(g_ns_order[0] == alpha && g_ns_order[1] == top);
    assert(g_touch_count == 2 && g_touch_log[0] == top && g_touch_log[1] == alpha);
    g_ns_order[2] = GAME_ID;
    g_ns_order_count = 3;
    g_touch_count = 0;
    pollOnce();
    assert(g_touch_count == 0);

    g_ns_order[0] = top;
    g_ns_order[1] = alpha;
    homePoll(top, true);
    pollOnce();
    removeFs("/switch/top.nro");
    g_ns_order[0] = GAME_ID;
    g_ns_order_count = 2;
    pollTwice();
    assert(g_installed_record_count == 1 && g_ns_order[0] == alpha);
    assert(g_touch_count == 1 && g_touch_log[0] == alpha);
    printf("[PASS] fixed and recent-first order during launch, exit and removal\n");
}

static void testOrderWithGames(void) {
    resetFixture();
    makeNroFileFs("/switch/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/beta.nro", "Beta", NULL);
    startCatalog();
    pollOnce();
    const uint64_t alpha = TITLE_ID_FROM_INDEX(0u);
    const uint64_t beta = TITLE_ID_FROM_INDEX(1u);
    const uint64_t second = GAME_ID + 0x2000u;
    const uint64_t third = GAME_ID + 0x4000u;
    const size_t registered = g_register_count;
    const uint64_t start[] = {alpha, beta, GAME_ID, second, third};
    memcpy(g_ns_order, start, sizeof(start));
    g_ns_order_count = 5;

    // A list without games leaves them alone, as before they could be listed.
    writeText(MOUNTER_DIR "/order.txt", "position=before\nbeta.nro\nalpha.nro\n");
    pollOnce();
    const uint64_t homebrews[] = {beta, alpha, GAME_ID, second, third};
    assert(memcmp(g_ns_order, homebrews, sizeof(homebrews)) == 0);

    writeText(MOUNTER_DIR "/order.txt",
              "position=before\n0100000000003000\nbeta.nro\n"
              "0100000000005000\n0100000000001000\nalpha.nro\n");
    pollOnce();
    const uint64_t mixed[] = {second, beta, third, GAME_ID, alpha};
    assert(memcmp(g_ns_order, mixed, sizeof(mixed)) == 0);
    g_touch_count = 0;
    pollTwice();
    assert(g_touch_count == 0);

    // HOME promotes the launched game, then the fixed order takes it back.
    const uint64_t launched[] = {GAME_ID, second, beta, third, alpha};
    memcpy(g_ns_order, launched, sizeof(launched));
    homePoll(GAME_ID, true);
    assert(memcmp(g_ns_order, mixed, sizeof(mixed)) == 0);
    assert(g_touch_count == 3);

    writeText(MOUNTER_DIR "/order.txt",
              "0100000000003000\nbeta.nro\n"
              "0100000000005000\n0100000000001000\nalpha.nro\n");
    memcpy(g_ns_order, launched, sizeof(launched));
    g_touch_count = 0;
    homePoll(GAME_ID, true);
    pollTwice();
    assert(g_touch_count == 0);

    // A game installed since the list was saved takes the first free place.
    const uint64_t added = GAME_ID + 0x8000u;
    const uint64_t with_new[] = {GAME_ID, second, beta, third, alpha, added};
    memcpy(g_ns_order, with_new, sizeof(with_new));
    g_ns_order_count = 6;
    pollOnce();
    const uint64_t new_second[] = {GAME_ID, added, second, beta, third, alpha};
    assert(memcmp(g_ns_order, new_second, sizeof(new_second)) == 0);

    // An uninstalled game leaves the order of the others.
    const uint64_t removed[] = {GAME_ID, added, beta, third, alpha};
    memcpy(g_ns_order, removed, sizeof(removed));
    g_ns_order_count = 5;
    g_touch_count = 0;
    pollTwice();
    assert(g_touch_count == 0);

    // Games are only moved: never installed, removed or refreshed.
    assert(g_register_count == registered && g_remove_count == 0);
    homeStop(0);
    for (size_t i = 0; i < g_retract_count; i++) {
        assert(titleIdIndexFor(MOUNTER_TITLE_ID_BASE, g_retracted[i]) >= 0);
    }
    printf("[PASS] games and homebrews follow one list\n");
}

/* Restarts the plugin as the console sees it: the homebrews leave HOME, then
 * come back in front of the games. */
static void restartOnHome(const uint64_t* after, size_t count) {
    homeStop(0);
    memcpy(g_ns_order, after, count * sizeof(after[0]));
    g_ns_order_count = count;
    g_touch_count = 0;
    assert(homeStart());
}

static void expectHome(const uint64_t* ids, size_t count) {
    assert(g_ns_order_count == count);
    assert(memcmp(g_ns_order, ids, count * sizeof(ids[0])) == 0);
}

static void testOrderAcrossRestart(void) {
    resetFixture();
    makeNroFileFs("/switch/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/beta.nro", "Beta", NULL);
    startCatalog();
    pollOnce();
    const uint64_t alpha = TITLE_ID_FROM_INDEX(0u);
    const uint64_t beta = TITLE_ID_FROM_INDEX(1u);
    const uint64_t second = GAME_ID + 0x2000u;
    const char* saved = MOUNTER_DIR "/last-order.txt";
    const char* order = MOUNTER_DIR "/order.txt";
    const uint64_t mine[] = {GAME_ID, beta, second, alpha};
    const uint64_t back[] = {alpha, beta, GAME_ID, second};
    memcpy(g_ns_order, mine, sizeof(mine));
    g_ns_order_count = 4;
    pollOnce();

    // Custom order was never used.
    restartOnHome(back, 4);
    assert(access(saved, F_OK) != 0);
    pollOnce();
    expectHome(mine, 4);
    const size_t touches = g_touch_count;
    memcpy(g_ns_order, back, sizeof(back));
    pollTwice();
    assert(g_touch_count == touches); // HOME is free again afterwards.

    // Custom order is off but keeps an old layout.
    writeText(order, "enabled=off\nbeta.nro\nalpha.nro\n");
    memcpy(g_ns_order, mine, sizeof(mine));
    restartOnHome(back, 4);
    pollOnce();
    expectHome(mine, 4);

    // Tiles can take several polls to return, and a second stop can come first.
    const uint64_t partial[] = {beta, GAME_ID, second};
    restartOnHome(partial, 3);
    pollTwice();
    assert(g_touch_count == 0);
    restartOnHome(partial, 3);
    pollOnce();
    assert(g_touch_count == 0);
    memcpy(g_ns_order, back, sizeof(back));
    g_ns_order_count = 4;
    pollOnce();
    expectHome(mine, 4);

    // A launch or an installation since the start stays in front.
    const uint64_t added = GAME_ID + 0x8000u;
    const uint64_t launched[] = {second, added, alpha, beta, GAME_ID};
    restartOnHome(launched, 5);
    homePoll(second, true);
    const uint64_t kept[] = {second, added, GAME_ID, beta, alpha};
    expectHome(kept, 5);

    // A list from version 0.4.0 still decides, and the last app stays first.
    writeText(order, "position=after_recent\nbeta.nro\nalpha.nro\n");
    memcpy(g_ns_order, mine, sizeof(mine));
    g_ns_order_count = 4;
    homePoll(GAME_ID, true);
    const uint64_t listed[] = {GAME_ID, beta, alpha, second};
    expectHome(listed, 4);
    restartOnHome(back, 4);
    pollOnce();
    expectHome(listed, 4);

    // Without a clean stop there is nothing to restore.
    homeStop(0);
    assert(access(saved, F_OK) == 0);
    writeText(saved, "not a title id\n");
    writeText(order, "enabled=off\n");
    memcpy(g_ns_order, back, sizeof(back));
    g_touch_count = 0;
    assert(homeStart());
    pollTwice();
    assert(g_touch_count == 0 && access(saved, F_OK) != 0);
    printf("[PASS] a restart keeps the order of HOME\n");
}

static void testAskUserKeepsOrder(void) {
    resetFixture();
    makeNroFileFs("/switch/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/beta.nro", "Beta", NULL);
    startCatalog();
    pollOnce();
    const uint64_t alpha = TITLE_ID_FROM_INDEX(0u);
    const uint64_t beta = TITLE_ID_FROM_INDEX(1u);
    const uint64_t second = GAME_ID + 0x2000u;
    const uint64_t mine[] = {GAME_ID, beta, second, alpha};
    memcpy(g_ns_order, mine, sizeof(mine));
    g_ns_order_count = 4;
    pollOnce();
    const size_t registered = g_register_count;
    g_register_in_front = true;

    writeText(MOUNTER_ASK_USER_PATH, "");
    pollOnce();
    assert(g_register_count == registered + 2);
    expectHome(mine, 4);
    pollTwice();
    assert(g_register_count == registered + 2);

    // The companion is a tile too: it changes after it is closed.
    assert(unlink(MOUNTER_ASK_USER_PATH) == 0);
    const uint64_t running[] = {beta, GAME_ID, second, alpha};
    memcpy(g_ns_order, running, sizeof(running));
    homePoll(beta, true);
    assert(g_register_count == registered + 3);
    expectHome(running, 4);
    pollOnce();
    assert(g_register_count == registered + 4);
    expectHome(running, 4);

    // A saved list still decides.
    writeText(MOUNTER_DIR "/order.txt",
              "position=before\nalpha.nro\nbeta.nro\n");
    writeText(MOUNTER_ASK_USER_PATH, "");
    pollOnce();
    const uint64_t listed[] = {alpha, beta, GAME_ID, second};
    expectHome(listed, 4);
    assert(unlink(MOUNTER_ASK_USER_PATH) == 0);
    printf("[PASS] asking for a user reinstalls the tiles in place\n");
}

/* Version 0.4.0 removes its tiles without saving the order. */
static void updateFromOldPlugin(const uint64_t* left, size_t count) {
    homeStop(0);
    assert(remove(MOUNTER_DIR "/last-order.txt") == 0);
    memcpy(g_ns_order, left, count * sizeof(left[0]));
    g_ns_order_count = count;
    g_touch_count = 0;
    assert(homeStart());
}

static void testUpdateFromOldPlugin(void) {
    resetFixture();
    makeNroFileFs("/switch/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/beta.nro", "Beta", NULL);
    startCatalog();
    const uint64_t alpha = TITLE_ID_FROM_INDEX(0u);
    const uint64_t beta = TITLE_ID_FROM_INDEX(1u);
    const uint64_t second = GAME_ID + 0x2000u;
    const char* order = MOUNTER_DIR "/order.txt";
    const uint64_t games[] = {GAME_ID, second};
    const uint64_t back[] = {alpha, beta, GAME_ID, second};
    const uint64_t games_first[] = {GAME_ID, second, alpha, beta};
    memcpy(g_ns_order, games, sizeof(games));
    g_ns_order_count = 2;

    // A first installation shows the new tiles in front.
    pollOnce();
    memcpy(g_ns_order, back, sizeof(back));
    g_ns_order_count = 4;
    pollTwice();
    assert(g_touch_count == 0);

    updateFromOldPlugin(games, 2);
    pollOnce();
    memcpy(g_ns_order, back, sizeof(back));
    g_ns_order_count = 4;
    pollOnce();
    expectHome(games_first, 4);
    g_touch_count = 0;
    memcpy(g_ns_order, back, sizeof(back));
    pollTwice();
    assert(g_touch_count == 0); // Only once.

    // The companion runs during its own update and stays on HOME.
    writeText(order, "enabled=off\nalpha.nro\n");
    const uint64_t running[] = {beta, GAME_ID, second};
    updateFromOldPlugin(running, 3);
    homePoll(beta, true);
    memcpy(g_ns_order, back, sizeof(back));
    g_ns_order_count = 4;
    homePoll(beta, true);
    const uint64_t companion[] = {beta, GAME_ID, second, alpha};
    expectHome(companion, 4);

    // A saved list keeps its homebrews in front, without a guessed last app.
    writeText(order, "beta.nro\nalpha.nro\n");
    updateFromOldPlugin(games, 2);
    memcpy(g_ns_order, back, sizeof(back));
    g_ns_order_count = 4;
    pollOnce();
    const uint64_t listed[] = {beta, alpha, GAME_ID, second};
    expectHome(listed, 4);

    // After a crash the tiles never left HOME.
    writeText(order, "enabled=off\n");
    updateFromOldPlugin(back, 4);
    pollTwice();
    assert(g_touch_count == 0);
    printf("[PASS] an update from 0.4.0 puts the games in front once\n");
}

/* The companion writes the order to apply, then deletes order.txt. */
static void testResetFromCompanion(void) {
    resetFixture();
    makeNroFileFs("/switch/alpha.nro", "Alpha", NULL);
    makeNroFileFs("/switch/beta.nro", "Beta", NULL);
    startCatalog();
    pollOnce();
    const uint64_t alpha = TITLE_ID_FROM_INDEX(0u);
    const uint64_t beta = TITLE_ID_FROM_INDEX(1u);
    const uint64_t mine[] = {alpha, GAME_ID, beta};
    const uint64_t played[] = {beta, GAME_ID, alpha};
    const char* order = MOUNTER_DIR "/order.txt";
    char list[64];
    (void)snprintf(list, sizeof(list), "alpha.nro\n%016llx\nbeta.nro\n",
                   (unsigned long long)GAME_ID);
    writeText(order, list);
    memcpy(g_ns_order, mine, sizeof(mine));
    g_ns_order_count = 3;
    pollOnce();

    // An active list wins until the companion has deleted it.
    assert(tileOrderSaveOnce(played, 3));
    homePoll(beta, true);
    assert(access(TILE_ORDER_ONCE_PATH, F_OK) == 0);
    assert(remove(order) == 0);
    homePoll(beta, true);
    expectHome(played, 3);
    assert(access(TILE_ORDER_ONCE_PATH, F_OK) != 0);

    // HOME is free again.
    g_touch_count = 0;
    memcpy(g_ns_order, mine, sizeof(mine));
    pollTwice();
    assert(g_touch_count == 0);

    // The plugin stops before it sees the reset.
    assert(tileOrderSaveOnce(played, 3));
    restartOnHome(mine, 3);
    pollOnce();
    expectHome(played, 3);
    printf("[PASS] a reset from the companion is applied once\n");
}

int main(void) {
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
    testListingProblems();
    testOrderOnConsole();
    testOrderUpdates();
    testOrderDuringLaunch();
    testOrderWithGames();
    testOrderAcrossRestart();
    testAskUserKeepsOrder();
    testUpdateFromOldPlugin();
    testResetFromCompanion();

    homeStop(0u);
    assert(system("rm -rf " CATALOG_TEST_ROOT) == 0);
    return 0;
}
