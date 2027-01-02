#define _POSIX_C_SOURCE 200809L
#include "kaihen/users.h"
#include "kaihen/home.h"
#include "mounter/donor.h"
#include "mounter/registry.h"
#include "mounter/titles.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define APP_ID UINT64_C(0x0400f00000002000)
#define HIDDEN MOUNTER_HIDDEN_DIR "/0400f00000002000"

static void writeBytes(const char* path, const void* bytes, size_t count) {
    FILE* file = fopen(path, "wb");
    assert(file && fwrite(bytes, 1, count, file) == count);
    assert(fclose(file) == 0);
}

static void image(const char* path, char tag) {
    char data[8192] = {0};
    memcpy(data + 0x10, "NRO0", 4);
    data[0x19] = 0x20;
    data[sizeof(data) - 1] = tag;
    writeBytes(path, data, sizeof(data));
}

static uint8_t open_mask = (uint8_t)((1u << 4) | (1u << 5));
static bool duplicate, incomplete, ns_failed;
static const MounterTitleRecord installed = {
    .title_id = APP_ID, .info = {.valid = true, .storage_id = 1},
};

bool usersReadSingle(bool* single) {
    *single = false;
    return true;
}

bool registryInitialize(void) { return true; }
void registryExit(void) {}

bool donorFetchInstalled(DonorNpdm* out) {
    (void)out;
    return false;
}

size_t registryListMounterTitles(uint64_t min, uint64_t max, MounterTitleRecord* out,
                                 size_t capacity, RegistryListReport* report) {
    assert(min == MOUNTER_TITLE_ID_BASE && max > APP_ID && capacity >= 2);
    report->opened_mask = open_mask;
    report->incomplete = incomplete;
    report->occupied[0] = true; // An unrelated installation must keep its ID.
    out[0] = installed;
    out[1] = installed;
    out[1].info.storage_id++;
    return duplicate ? 2 : 1;
}

bool registryListMenu(uint64_t base, RegistryMenu* menu) {
    assert(base == MOUNTER_TITLE_ID_BASE);
    memset(menu, 0, sizeof(*menu));
    return !ns_failed;
}

uint32_t registryTouchApplication(uint64_t title_id) {
    (void)title_id;
    return 0;
}

RegistryPresence registryCheckTitle(uint64_t id, const RegisteredTitleInfo* info) {
    assert(id == APP_ID && info->storage_id == 1);
    return REGISTRY_TITLE_INSTALLED;
}

bool registryRegisterTitle(uint64_t id, const NcaTitleSet* set,
                           RegisteredTitleInfo* out_info, char* err,
                           size_t err_cap) {
    (void)id;
    (void)set;
    (void)out_info;
    (void)err;
    (void)err_cap;
    assert(0 && "unexpected NSO registration in catalog test");
    return false;
}

bool registryRemoveTitle(uint64_t id, const RegisteredTitleInfo* info,
                         char* err, size_t err_cap) {
    (void)id;
    (void)info;
    (void)err;
    (void)err_cap;
    assert(0 && "unexpected NSO removal in catalog test");
    return false;
}

bool registryRetractTile(uint64_t id, char* err, size_t cap) {
    (void)id;
    (void)err;
    (void)cap;
    assert(0 && "unexpected tile removal in catalog test");
    return false;
}

void registryRefreshMenu(const uint64_t* ids, size_t count) {
    (void)ids;
    (void)count;
    assert(0 && "unexpected HOME refresh in catalog test");
}

// The catalog without a donor: IDs are assigned, but nothing is installed.
static void testHome(void) {
    const char path[] = "./switch/Example.nro";
    const char moved[] = "./switch/apps/Example.nro";
    const char other[] = "./switch/New.nro";
    image(path, 'A');
    image("./switch/Other.nso", 'S');
    // A header-only NRO has no NACP author. Moves match both name and author.
    const char binding[] = "0400f00000002000\t/switch/Example.nro\tExample\t\n";
    writeBytes(MOUNTER_IDS_PATH, binding, sizeof(binding) - 1);
    assert(homeStart());
    assert(homePoll(0, true) == 5000 && titlesCount() == 1);
    image(other, 'N');
    assert(homePoll(0, true) == 1000);

    // An incomplete list of installed titles must not free any ID.
    open_mask = (uint8_t)(1u << 5);
    homePoll(0, true);
    assert(!titlesEntries()[1].has_title_id);
    open_mask = (uint8_t)(1u << 4);
    incomplete = true;
    homePoll(0, true);
    assert(!titlesEntries()[1].has_title_id);
    incomplete = false;
    ns_failed = true;
    homePoll(0, true);
    assert(!titlesEntries()[1].has_title_id);
    ns_failed = false;
    duplicate = true;
    homePoll(0, true);
    duplicate = false;
    assert(titlesEntries()[1].title_id == titleIdForIndex(MOUNTER_TITLE_ID_BASE, 2));
    assert(titlesEntries()[1].title_id_persisted);

    // Hidden and moved files keep their ID, also after a restart.
    writeBytes(HIDDEN, "", 0);
    homePoll(0, true);
    assert(titlesEntries()[0].title_id == APP_ID && titlesEntries()[0].hidden);
    assert(unlink(HIDDEN) == 0);
    homeStop(0);
    assert(homeStart());
    homePoll(0, true);
    assert(titlesEntries()[0].title_id == APP_ID && !titlesEntries()[0].hidden);
    assert(mkdir("./switch/apps", 0700) == 0 && rename(path, moved) == 0);
    assert(homePoll(0, true) == 1000);
    homePoll(0, true);
    assert(titlesEntries()[0].title_id == APP_ID);
    assert(strcmp(titlesEntries()[0].path, "/switch/apps/Example.nro") == 0);
    homeStop(0);

    assert(unlink(moved) == 0 && rmdir("./switch/apps") == 0);
    assert(unlink(other) == 0 && unlink("./switch/Other.nso") == 0);
    assert(unlink(MOUNTER_IDS_PATH) == 0);
}

int main(void) {
    char root[] = "/tmp/sw2-tiles-XXXXXX";
    assert(mkdtemp(root) && chdir(root) == 0);
    const char* dirs[] = {MOUNTER_SCAN_DIR, "." MOUNTER_HOME_PATH, MOUNTER_DIR,
                          MOUNTER_HIDDEN_DIR};
    const size_t count = sizeof(dirs) / sizeof(dirs[0]);
    for (size_t i = 0; i < count; ++i) {
        assert(mkdir(dirs[i], 0700) == 0);
    }
    testHome();
    for (size_t i = count; i > 0; --i) {
        assert(rmdir(dirs[i - 1]) == 0);
    }
    assert(chdir("/") == 0 && rmdir(root) == 0);
    puts("kaiHEN: catalog tests passed");
    return 0;
}
