#define _POSIX_C_SOURCE 200809L
#include "kaihen/install.h"
#include "kaihen/users.h"
#include "mounter/donor.h"
#include "mounter/registry.h"
#include "mounter/titles.h"
#include "shared/nca_mark.h"
#include "shared/title_files.h"
#include "shared/title_id.h"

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

#define ROOT "/tmp/sw2-tiles-install-XXXXXX"
#define TEST_CONFIG "./switch/sw2-home-tiles/config"

static uint64_t g_registered[8];
static uint8_t g_registered_content[8][NCA_COUNT][16];
static size_t g_register_count;
static size_t g_refresh_count;
static uint64_t g_retracted[8];
static size_t g_retract_count;
static size_t g_remove_count;
static uint64_t g_deleted_id;
static bool g_fetch_succeeds;
static bool g_fetch_mounter_host;
static int g_fetch_calls;
static bool g_users_answer = true;
static bool g_users_single;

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

static size_t buildDonorLayout(uint8_t* data, uint32_t acid_body_offset,
                               uint32_t acid_size, uint32_t aci_offset,
                               uint64_t host, uint64_t id_min,
                               uint64_t id_max) {
    memset(data, 0, 0x600u);
    memcpy(data, "META", 4u);
    writeLe32(data + 0x70u, aci_offset);
    writeLe32(data + 0x74u, 0x200u);
    writeLe32(data + 0x78u, 0x80u);
    writeLe32(data + 0x7Cu, acid_size);
    memcpy(data + 0x80u + acid_body_offset, "ACID", 4u);
    writeLe32(data + 0x80u + acid_body_offset + 0x0Cu, 1u);
    writeLe64(data + 0x80u + acid_body_offset + 0x10u, id_min);
    writeLe64(data + 0x80u + acid_body_offset + 0x18u, id_max);
    memcpy(data + aci_offset, "ACI0", 4u);
    writeLe64(data + aci_offset + 0x10u, host);
    uint8_t* sac = data + aci_offset + 0x60u;
    size_t sac_size = 0;
    putService(sac, &sac_size, "fsp-srv", false);
    putService(sac, &sac_size, "ldr:ro", false);
    putService(sac, &sac_size, "bsd:u", false);
    writeLe32(data + aci_offset + 0x20u, 0x40u);
    writeLe32(data + aci_offset + 0x24u, 0x1Cu);
    writeLe32(data + aci_offset + 0x28u, 0x60u);
    writeLe32(data + aci_offset + 0x2Cu, (uint32_t)sac_size);
    return 0x600u;
}

static size_t buildDonor(uint8_t* data) {
    return buildDonorLayout(data, 0x300u, 0x340u, 0x400u,
                            0x0400E00000100000ull,
                            0x0400000000010000ull,
                            0x04FFFFFFFFFFF000ull);
}

static size_t buildDonorS1(uint8_t* data) {
    return buildDonorLayout(data, 0x200u, 0x240u, 0x300u,
                            0x0100E00000100000ull,
                            0x0100000000010000ull,
                            0x01FFFFFFFFFFF000ull);
}

static void writeBytes(const char* path, const void* data, size_t size) {
    FILE* file = fopen(path, "wb");
    assert(file && fwrite(data, 1u, size, file) == size);
    assert(fclose(file) == 0);
}

static void writeFixtureDonor(void) {
    uint8_t donor[0x600];
    const size_t donor_size = buildDonor(donor);
    writeBytes(TEST_CONFIG "/donor.npdm", donor, donor_size);
    uint8_t info[NCA_CODE_INFO_BYTES];
    memset(info, 0, sizeof(info));
    for (size_t i = 0; i < NCA_CODE_INFO_BYTES; i++) {
        info[i] = (uint8_t)(i * 17u + 5u);
    }
    info[NCA_CODE_INFO_SIGNED_OFFSET] = 1u;
    writeBytes(TEST_CONFIG "/codeinfo.bin", info, sizeof(info));
}

static void writeFixtureDonorS1Cache(void) {
    uint8_t donor[0x600];
    const size_t donor_size = buildDonorS1(donor);
    writeBytes(TEST_CONFIG "/donor-s1.npdm", donor, donor_size);
    uint8_t info[NCA_CODE_INFO_BYTES];
    memset(info, 0, sizeof(info));
    for (size_t i = 0; i < NCA_CODE_INFO_BYTES; i++) {
        info[i] = (uint8_t)(i * 19u + 3u);
    }
    memset(info + NCA_MARK_MIN_SIGNATURE_BYTES, 0,
           NCA_MARK_MAX_SIGNATURE_BYTES - NCA_MARK_MIN_SIGNATURE_BYTES);
    info[NCA_CODE_INFO_SIGNED_OFFSET] = 1u;
    writeBytes(TEST_CONFIG "/codeinfo-s1.bin", info, sizeof(info));
}

static void writeNso(const char* path) {
    uint8_t image[0x1200];
    memset(image, 0, sizeof(image));
    memcpy(image, "NSO0", 4u);
    writeLe32(image + 0x10u, 0x100u);
    writeLe32(image + 0x18u, 0x1000u);
    writeLe32(image + 0x60u, 0x1000u);
    writeLe32(image + 0x20u, 0x1100u);
    writeLe32(image + 0x28u, 0x100u);
    writeLe32(image + 0x64u, 0x100u);
    writeBytes(path, image, sizeof(image));
    const struct timespec times[2] = {
        {1700000000, 0},
        {1700000000, 0},
    };
    assert(utimensat(AT_FDCWD, path, times, 0) == 0);
}

static void writeNro(const char* path) {
    uint8_t image[0x2000];
    memset(image, 0, sizeof(image));
    memcpy(image + 0x10, "NRO0", 4u);
    const uint32_t size = (uint32_t)sizeof(image);
    image[0x18] = (uint8_t)(size & 0xFFu);
    image[0x19] = (uint8_t)((size >> 8) & 0xFFu);
    image[0x1A] = (uint8_t)((size >> 16) & 0xFFu);
    image[0x1B] = (uint8_t)((size >> 24) & 0xFFu);
    writeBytes(path, image, sizeof(image));
    const struct timespec times[2] = {
        {1700000000, 0},
        {1700000000, 0},
    };
    assert(utimensat(AT_FDCWD, path, times, 0) == 0);
}

static NsoKind classifyNso(const char* path) {
    const NsoKind kind = nsoClassifyFile(path);
    return kind == NSO_KIND_SYS ? NSO_KIND_EXCLUDED : kind;
}

bool usersReadSingle(bool* single) {
    if (g_users_answer) {
        *single = g_users_single;
    }
    return g_users_answer;
}

bool registryInitialize(void) { return true; }
void registryExit(void) {}

size_t registryListMounterTitles(uint64_t id_min, uint64_t id_max,
                                 MounterTitleRecord* out, size_t max,
                                 RegistryListReport* report) {
    (void)id_min;
    (void)id_max;
    (void)out;
    (void)max;
    if (report) {
        memset(report, 0, sizeof(*report));
        report->opened_mask = (uint8_t)((1u << 4) | (1u << 5));
    }
    return 0;
}

bool registryRegisterTitle(uint64_t title_id, const NcaTitleSet* set,
                           RegisteredTitleInfo* out_info, char* err,
                           size_t err_cap) {
    (void)err;
    (void)err_cap;
    assert(g_register_count < 8u);
    g_registered[g_register_count] = title_id;
    memset(out_info, 0, sizeof(*out_info));
    out_info->valid = true;
    out_info->storage_id = 4u;
    for (size_t i = 0; i < NCA_COUNT; i++) {
        memcpy(g_registered_content[g_register_count][i],
               set->content_id[i], 16u);
        memcpy(out_info->content_id[i], set->content_id[i], 16u);
    }
    g_register_count++;
    return true;
}

RegistryPresence registryCheckTitle(uint64_t title_id,
                                    const RegisteredTitleInfo* info) {
    assert(info && info->valid);
    return title_id == g_deleted_id ? REGISTRY_TITLE_DELETED
                                    : REGISTRY_TITLE_INSTALLED;
}

bool registryRemoveTitle(uint64_t title_id, const RegisteredTitleInfo* info,
                         char* err, size_t err_cap) {
    (void)title_id;
    (void)info;
    (void)err;
    (void)err_cap;
    g_remove_count++;
    return true;
}

void registryRefreshMenu(const uint64_t* ids, size_t count) {
    (void)ids;
    assert(count > 0u);
    g_refresh_count++;
}

bool registryRetractTile(uint64_t title_id, char* err, size_t err_cap) {
    (void)err;
    (void)err_cap;
    assert(g_retract_count < 8u);
    g_retracted[g_retract_count++] = title_id;
    return true;
}

/* The real implementation reaches NCM, ES and fsp-ldr; host tests provide
 * the donor that the installed-title search would extract. */
bool donorFetchInstalled(DonorNpdm* out) {
    g_fetch_calls++;
    if (!g_fetch_succeeds || !out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    const size_t donor_size = buildDonor(out->npdm);
    if (g_fetch_mounter_host) {
        writeLe64(out->npdm + 0x400u + 0x10u, MOUNTER_TITLE_ID_BASE);
    }
    assert(npdmInspect(out->npdm, donor_size, &out->info));
    memset(out->code_info, 0, sizeof(out->code_info));
    for (size_t i = 0; i < NCA_CODE_INFO_BYTES; i++) {
        out->code_info[i] = (uint8_t)(i * 13u + 7u);
    }
    out->code_info[NCA_CODE_INFO_SIGNED_OFFSET] = 1u;
    out->has_code_info = true;
    out->npdm_size = donor_size;
    snprintf(out->path, sizeof(out->path), "installed:0x%016llx (storage 4)",
             (unsigned long long)0x0400c3f00006e000ull);
    return true;
}

static void resetMocks(void) {
    memset(g_registered, 0, sizeof(g_registered));
    memset(g_registered_content, 0, sizeof(g_registered_content));
    memset(g_retracted, 0, sizeof(g_retracted));
    g_register_count = 0;
    g_refresh_count = 0;
    g_retract_count = 0;
    g_remove_count = 0;
    g_deleted_id = 0;
}

static void syncTitles(bool adopted[MOUNTER_TITLE_ID_COUNT]) {
    titlesPoll(adopted, true);
    assert(titlesFlush());
}

static void testFreshInstall(void) {
    resetMocks();
    bool adopted[MOUNTER_TITLE_ID_COUNT] = {false};
    writeNso("./switch/apps/tool.nso");
    assert(installStart("."));
    assert(installAvailable());
    const uint64_t base = installTitleBase();
    assert(base == MOUNTER_TITLE_ID_BASE);
    assert(titlesInitialize(base, installAllowsTitleId, classifyNso));
    syncTitles(adopted);
    assert(titlesCanReconcile());

    const MounterTitleRecord* installed[MOUNTER_TITLE_ID_COUNT] = {0};
    installPoll(0, installed);
    assert(g_register_count == 1u);
    assert(g_registered[0] == titleIdForIndex(base, 0));
    assert(g_refresh_count == 1u);
    assert(g_retract_count == 0u);

    // The same file does not rebuild or re-register on the next poll.
    syncTitles(adopted);
    installPoll(0, installed);
    assert(g_register_count == 1u);

    // A clean stop retracts the tile this run registered and keeps content.
    installStop(0);
    assert(g_retract_count == 1u && g_retracted[0] == g_registered[0]);
    assert(g_remove_count == 0u);
}

static void testAskUser(void) {
    resetMocks();
    (void)unlink(MOUNTER_IDS_PATH);
    bool adopted[MOUNTER_TITLE_ID_COUNT] = {false};
    writeNro("./switch/apps/game.nro");
    assert(installStart("."));
    const uint64_t base = installTitleBase();
    assert(titlesInitialize(base, installAllowsTitleId, classifyNso));
    syncTitles(adopted);
    const MounterTitleRecord* installed[MOUNTER_TITLE_ID_COUNT] = {0};
    installPoll(0, installed);
    assert(g_register_count == 1u);
    const uint64_t id = g_registered[0];

    // A running tile keeps its contents until it is closed.
    writeBytes(MOUNTER_ASK_USER_PATH, "", 0);
    assert(!installReadSettings(id));
    installPoll(id, installed);
    assert(g_register_count == 1u && g_remove_count == 0u);
    assert(installReadSettings(0));
    installPoll(0, installed);
    assert(g_register_count == 2u && g_remove_count == 1u);
    assert(g_registered[1] == id);
    assert(memcmp(g_registered_content[0][NCA_INDEX_CONTROL],
                  g_registered_content[1][NCA_INDEX_CONTROL], 16u) != 0);
    assert(!installReadSettings(0));
    installPoll(0, installed);
    assert(g_register_count == 2u);

    // Turning it off restores the first tile.
    assert(unlink(MOUNTER_ASK_USER_PATH) == 0);
    assert(installReadSettings(0));
    installPoll(0, installed);
    assert(g_register_count == 3u && g_remove_count == 2u);
    assert(memcmp(g_registered_content[0], g_registered_content[2],
                  sizeof(g_registered_content[0])) == 0);

    // With a single profile, HOME passes the user without a question.
    g_users_single = true;
    assert(installReadSettings(0));
    installPoll(0, installed);
    assert(g_register_count == 4u);
    assert(memcmp(g_registered_content[1], g_registered_content[3],
                  sizeof(g_registered_content[1])) == 0);
    writeBytes(MOUNTER_ASK_USER_PATH, "", 0);
    assert(!installReadSettings(0)); // The same tiles either way.
    assert(unlink(MOUNTER_ASK_USER_PATH) == 0);

    // A console that stops answering keeps the tiles as they are.
    g_users_answer = false;
    g_users_single = false;
    assert(!installReadSettings(0));
    g_users_answer = true;
    assert(installReadSettings(0));
    installPoll(0, installed);
    assert(g_register_count == 5u);

    installStop(0);
    assert(unlink("./switch/apps/game.nro") == 0);
    (void)unlink(MOUNTER_IDS_PATH);
}

static void testAdoptAndRepair(void) {
    resetMocks();
    bool adopted[MOUNTER_TITLE_ID_COUNT] = {false};
    writeNso("./switch/apps/tool.nso");
    assert(installStart("."));
    const uint64_t base = installTitleBase();
    assert(titlesInitialize(base, installAllowsTitleId, classifyNso));
    syncTitles(adopted);
    const uint64_t id = titleIdForIndex(base, 0);
    const MounterTitleRecord* installed[MOUNTER_TITLE_ID_COUNT] = {0};
    installPoll(0, installed);
    assert(g_register_count == 1u);

    // Simulate the title left installed by a previous plugin run.
    MounterTitleRecord record;
    memset(&record, 0, sizeof(record));
    record.title_id = id;
    record.info.valid = true;
    record.info.storage_id = 4u;
    for (size_t i = 0; i < NCA_COUNT; i++) {
        memcpy(record.info.content_id[i],
               g_registered_content[0][i], 16u);
    }
    resetMocks();
    assert(installStart("."));
    assert(titlesInitialize(base, installAllowsTitleId, classifyNso));
    syncTitles(adopted);
    installed[0] = &record;
    installPoll(0, installed);
    // An adopted identical set is registered once to refresh its NS record.
    assert(g_register_count == 1u && g_registered[0] == id);
    assert(g_refresh_count == 1u);

    // A missing content is rebuilt through the same path.
    record.info.content_id[0][0] ^= 0xffu;
    resetMocks();
    assert(installStart("."));
    assert(titlesInitialize(base, installAllowsTitleId, classifyNso));
    syncTitles(adopted);
    installed[0] = &record;
    g_deleted_id = id;
    installPoll(0, installed);
    // The adopted record does not match the rebuilt set, so it is replaced.
    assert(g_remove_count == 1u && g_register_count == 1u);
    assert(g_registered[0] == id);
}

static void testNroInstall(void) {
    resetMocks();
    // Start from an empty catalog so the NRO gets slot 0.
    assert(unlink("./switch/apps/tool.nso") == 0);
    (void)unlink(MOUNTER_IDS_PATH);
    bool adopted[MOUNTER_TITLE_ID_COUNT] = {false};
    writeNro("./switch/apps/game.nro");
    assert(installStart("."));
    const uint64_t base = installTitleBase();
    assert(titlesInitialize(base, installAllowsTitleId, classifyNso));
    syncTitles(adopted);
    const MounterTitleRecord* installed[MOUNTER_TITLE_ID_COUNT] = {0};
    installPoll(0, installed);
    assert(g_register_count == 1u);
    assert(g_registered[0] == titleIdForIndex(base, 0));
    assert(g_refresh_count == 1u);

    // Unchanged NRO: no second registration.
    syncTitles(adopted);
    installPoll(0, installed);
    assert(g_register_count == 1u);

    // Removing the file drops the registration but keeps installStop quiet.
    assert(unlink("./switch/apps/game.nro") == 0);
    syncTitles(adopted);
    installPoll(0, installed);
    assert(g_remove_count == 1u);
    installStop(0);
    (void)unlink(MOUNTER_IDS_PATH);
}

static void testConsoleDeletion(void) {
    resetMocks();
    (void)unlink(MOUNTER_IDS_PATH);
    bool adopted[MOUNTER_TITLE_ID_COUNT] = {false};
    writeNso("./switch/apps/tool.nso");
    assert(installStart("."));
    const uint64_t base = installTitleBase();
    assert(titlesInitialize(base, installAllowsTitleId, classifyNso));
    syncTitles(adopted);
    const MounterTitleRecord* installed[MOUNTER_TITLE_ID_COUNT] = {0};
    installPoll(0, installed);
    assert(g_register_count == 1u);
    const uint64_t id = g_registered[0];

    // The poll that detects the deletion must not reinstall the tile.
    syncTitles(adopted);
    g_deleted_id = id;
    installPoll(0, installed);
    assert(g_register_count == 1u);
    char hex[17];
    titleIdFormat(id, hex);
    char marker[256];
    snprintf(marker, sizeof(marker), "%s/%s", MOUNTER_HIDDEN_DIR, hex);
    assert(access(marker, F_OK) == 0);

    // The marker keeps the tile hidden after a restart.
    installStop(0);
    g_deleted_id = 0;
    assert(installStart("."));
    assert(titlesInitialize(base, installAllowsTitleId, classifyNso));
    syncTitles(adopted);
    installPoll(0, installed);
    assert(g_register_count == 1u);

    // Deleting the marker brings the tile back.
    assert(unlink(marker) == 0);
    syncTitles(adopted);
    installPoll(0, installed);
    assert(g_register_count == 2u && g_registered[1] == id);
    installStop(0);
}

static void testSwitch1DonorIgnored(void) {
    resetMocks();
    (void)unlink(MOUNTER_IDS_PATH);
    writeNso("./switch/apps/tool.nso");
    (void)remove(TEST_CONFIG "/donor.npdm");
    (void)remove(TEST_CONFIG "/codeinfo.bin");
    writeFixtureDonorS1Cache();
    /* A Switch 1 donor on SD never stands in for a Switch 2 donor. */
    assert(!installStart("."));
    assert(!installAvailable());
    g_fetch_succeeds = false;
    assert(!installAcquire("."));
    assert(!installAvailable());
    assert(access(TEST_CONFIG "/donor.npdm", F_OK) != 0);
    assert(access(TEST_CONFIG "/codeinfo.bin", F_OK) != 0);
    assert(access(TEST_CONFIG "/donor-s1.npdm", F_OK) == 0);
    installStop(0);
    (void)remove(TEST_CONFIG "/donor-s1.npdm");
    (void)remove(TEST_CONFIG "/codeinfo-s1.bin");
    (void)unlink(MOUNTER_IDS_PATH);
    writeFixtureDonor();
}

static void testNoDonor(void) {
    resetMocks();
    assert(remove(TEST_CONFIG "/donor.npdm") == 0);
    assert(remove(TEST_CONFIG "/codeinfo.bin") == 0);
    (void)remove(TEST_CONFIG "/donor-s1.npdm");
    (void)remove(TEST_CONFIG "/codeinfo-s1.bin");
    assert(!installStart("."));
    assert(!installAvailable());
    assert(installTitleBase() == 0u);
    assert(!installAllowsTitleId(MOUNTER_TITLE_ID_BASE));
    g_fetch_succeeds = false;
    g_fetch_calls = 0;
    assert(!installAcquire("."));
    assert(g_fetch_calls == 1);
    assert(!installAvailable());
    writeFixtureDonor();
}

static void testAcquireFromInstalled(void) {
    resetMocks();
    g_fetch_succeeds = true;
    g_fetch_calls = 0;
    assert(installAcquire("."));
    assert(g_fetch_calls == 1);
    assert(installAvailable());
    assert(installTitleBase() == MOUNTER_TITLE_ID_BASE);
    struct stat info;
    assert(stat(TEST_CONFIG "/donor.npdm", &info) == 0 &&
           info.st_size == 0x600);
    assert(stat(TEST_CONFIG "/codeinfo.bin", &info) == 0 &&
           info.st_size == (off_t)NCA_CODE_INFO_BYTES);
    g_fetch_succeeds = false;
    installStop(0);
    // The saved donor is reused on the next start without another search.
    assert(installStart("."));
    assert(installAvailable());
    installStop(0);
}

static void testRecoveredFromInstalledThenCached(void) {
    resetMocks();
    (void)remove(TEST_CONFIG "/donor.npdm");
    (void)remove(TEST_CONFIG "/codeinfo.bin");
    /* Without cache or installed donor, start waits for the acquisition. */
    assert(!installStart("."));
    assert(!installAvailable());
    g_fetch_succeeds = true;
    g_fetch_calls = 0;
    assert(installAcquire("."));
    assert(g_fetch_calls == 1);
    assert(installTitleBase() == MOUNTER_TITLE_ID_BASE);
    assert(access(TEST_CONFIG "/donor.npdm", F_OK) == 0);
    assert(access(TEST_CONFIG "/codeinfo.bin", F_OK) == 0);
    g_fetch_succeeds = false;
    installStop(0);
    /* Once saved, the donor is reused without the installed application. */
    g_fetch_calls = 0;
    assert(installStart("."));
    assert(g_fetch_calls == 0);
    assert(installAvailable());
    assert(installTitleBase() == MOUNTER_TITLE_ID_BASE);
    installStop(0);
    writeFixtureDonor();
}

/* A donor file dropped on the SD card while the plugin runs is found by the
 * poll, then cached so that the file itself can be deleted. */
static void testDonorFileFoundThenCached(void) {
    resetMocks();
    (void)remove(TEST_CONFIG "/donor.npdm");
    (void)remove(TEST_CONFIG "/codeinfo.bin");
    assert(!installStart("."));
    assert(!installDonorOnSd("."));
    writeFixtureDonor();
    assert(rename(TEST_CONFIG "/donor.npdm", "switch/main.npdm") == 0);
    assert(!installDonorOnSd(".")); // Its code_info is missing.
    assert(rename(TEST_CONFIG "/codeinfo.bin", "switch/codeinfo.bin") == 0);
    assert(installDonorOnSd("."));
    g_fetch_calls = 0;
    assert(installStart("."));
    installStop(0);
    assert(remove("switch/main.npdm") == 0);
    assert(remove("switch/codeinfo.bin") == 0);
    assert(installStart("."));
    assert(g_fetch_calls == 0);
    installStop(0);
}

static void testMounterHostDonorNormalized(void) {
    resetMocks();
    (void)remove(TEST_CONFIG "/donor.npdm");
    (void)remove(TEST_CONFIG "/codeinfo.bin");
    g_fetch_succeeds = true;
    g_fetch_mounter_host = true;
    assert(!installStart("."));
    assert(installAcquire("."));
    assert(installTitleBase() == MOUNTER_TITLE_ID_BASE);
    assert(installAllowsTitleId(MOUNTER_TITLE_ID_BASE));
    struct stat info;
    assert(stat(TEST_CONFIG "/donor.npdm", &info) == 0 && info.st_size == 0x600);
    g_fetch_succeeds = false;
    g_fetch_mounter_host = false;
    installStop(0);
    assert(installStart("."));
    assert(installTitleBase() == MOUNTER_TITLE_ID_BASE);
    installStop(0);
}

int main(void) {
    char root[] = ROOT;
    assert(mkdtemp(root) != NULL);
    assert(chdir(root) == 0);
    assert(mkdir("switch", 0700) == 0);
    assert(mkdir("switch/apps", 0700) == 0);
    assert(mkdir("switch/sw2-home-tiles", 0700) == 0);
    assert(mkdir(TEST_CONFIG, 0700) == 0);
    assert(mkdir(MOUNTER_HIDDEN_DIR, 0700) == 0);
    writeFixtureDonor();

    testFreshInstall();
    testNroInstall();
    testAskUser();
    testAdoptAndRepair();
    testConsoleDeletion();
    testSwitch1DonorIgnored();
    testNoDonor();
    testAcquireFromInstalled();
    testRecoveredFromInstalledThenCached();
    testMounterHostDonorNormalized();
    testDonorFileFoundThenCached();
    puts("kaiHEN: NSO/NRO install, adoption, repair, deletion and donor tests passed");
    return 0;
}
