#define _POSIX_C_SOURCE 200809L
#include "kaihen/menu.h"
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

static void expectImage(const char* path, char tag) {
    FILE* file = fopen(path, "rb");
    assert(file && fseek(file, -1, SEEK_END) == 0);
    assert(fgetc(file) == tag);
    assert(fclose(file) == 0);
}

static void testMenu(void) {
    bool active = true;
    image(TILE_MENU, 'M');
    image(TILE_LAUNCHER, 'P');
    assert(menuActivate(&active) && !active);
    expectImage(TILE_MENU, 'M');
    assert(access(TILE_ORIGINAL_MENU, F_OK) != 0);

    writeBytes(TILE_ENABLE_PROXY, "", 0);
    assert(truncate(TILE_LAUNCHER, 128) == 0);
    assert(!menuActivate(&active) && !active);
    expectImage(TILE_MENU, 'M');
    image(TILE_LAUNCHER, 'P');
    image(TILE_ORIGINAL_MENU, 'B');
    assert(!menuActivate(&active) && !active);
    expectImage(TILE_ORIGINAL_MENU, 'B');
    expectImage(TILE_MENU, 'M');
    assert(unlink(TILE_ORIGINAL_MENU) == 0);

    assert(menuActivate(&active) && active);
    expectImage(TILE_MENU, 'P');
    expectImage(TILE_ORIGINAL_MENU, 'M');
    expectImage(TILE_LAUNCHER, 'P');
    assert(menuActivate(&active) && active);
    assert(menuRestore() && menuRestore());
    expectImage(TILE_MENU, 'M');

    // Interrupted between the two renames, then disabled after a forced stop.
    assert(rename(TILE_MENU, TILE_ORIGINAL_MENU) == 0);
    image(TILE_STAGING, 'P');
    assert(menuActivate(&active) && active);
    assert(unlink(TILE_ENABLE_PROXY) == 0);
    assert(menuActivate(&active) && !active);
    expectImage(TILE_MENU, 'M');
    assert(access(TILE_STAGING, F_OK) != 0);

    // An update with the same file size must survive shutdown and restart.
    writeBytes(TILE_ENABLE_PROXY, "", 0);
    assert(menuActivate(&active) && active);
    image(TILE_MENU, 'U');
    assert(!menuRestore());
    assert(!menuActivate(&active) && !active);
    expectImage(TILE_MENU, 'U');
    expectImage(TILE_ORIGINAL_MENU, 'M');
    assert(unlink(TILE_MENU) == 0);
    assert(unlink(TILE_ORIGINAL_MENU) == 0);
    assert(unlink(TILE_LAUNCHER) == 0);
    assert(unlink(TILE_ENABLE_PROXY) == 0);
}

static void bindPath(const char* path) {
    FILE* file = fopen(MOUNTER_IDS_PATH, "w");
    assert(file && fprintf(file, "0400f00000002000\t%s\tExample\tAuthor\n", path) > 0);
    assert(fclose(file) == 0);
}

static void testRouting(void) {
    image(TILE_ORIGINAL_MENU, 'M');
    TileRouter router = {0};
    TileRequest request = {.pid = 20, .program_id = APP_ID, .version = TILE_PROTOCOL_VERSION};
    TileReply reply;
    char target[NRO_TITLE_PATH_MAX];
    memset(target, 'x', sizeof(target));
    memcpy(target, "/switch/an app ", sizeof("/switch/an app ") - 1);
    memcpy(target + sizeof(target) - 5, ".nro", 5);
    char file[NRO_TITLE_FS_PATH_MAX];
    assert(titlePathToFs(target, file, sizeof(file)));
    image(file, 'A');
    bindPath(target);
    assert(tileRoute(&router, &request, &reply) && reply.action == TILE_LAUNCH_NRO);
    char path[NRO_TITLE_FS_PATH_MAX] = {0};
    assert(tileAppendReply(&reply, 0, path, sizeof(path), &request.offset));
    assert(request.offset == sizeof(reply.bytes));
    TileRequest invalid = request;
    invalid.pid++;
    assert(!tileRoute(&router, &invalid, &reply));
    invalid = request;
    invalid.offset++;
    assert(!tileRoute(&router, &invalid, &reply));
    // All chunks must come from the same selection despite an intervening edit.
    bindPath("/switch/missing.nro");
    do {
        assert(tileRoute(&router, &request, &reply));
        assert(tileAppendReply(&reply, request.offset, path, sizeof(path), &request.offset));
    } while (request.offset < reply.length);
    assert(!strcmp(path, file));
    assert(!tileRoute(&router, &request, &reply));
    request.offset = 0;
    bindPath(target);
    assert(tileRoute(&router, &request, &reply) && reply.action == TILE_EXIT);
    assert(tileRoute(&router, &request, &reply) && reply.action == TILE_EXIT);
    request.pid++;
    assert(rename(MOUNTER_IDS_PATH, MOUNTER_IDS_TMP_PATH) == 0);
    assert(tileRoute(&router, &request, &reply) && reply.action == TILE_LAUNCH_NRO);
    assert(rename(MOUNTER_IDS_TMP_PATH, MOUNTER_IDS_PATH) == 0);
    writeBytes(HIDDEN, "", 0);
    request.pid++;
    assert(tileRoute(&router, &request, &reply) && reply.action == TILE_EXIT);
    assert(unlink(HIDDEN) == 0);
    assert(unlink(file) == 0);
    request.pid++;
    assert(tileRoute(&router, &request, &reply) && reply.action == TILE_EXIT);
    bindPath("/switch/../kaihen/plugins/sw2-home-tiles/hbmenu-original.nro");
    request.pid++;
    assert(tileRoute(&router, &request, &reply) && reply.action == TILE_EXIT);
    image("./switch/test.nso", 'S');
    bindPath("/switch/test.nso");
    request.pid++;
    assert(tileRoute(&router, &request, &reply) && reply.action == TILE_EXIT);
    assert(unlink("./switch/test.nso") == 0);
    request.pid++;
    request.program_id++;
    assert(tileRoute(&router, &request, &reply) && reply.action == TILE_LAUNCH_MENU);
    assert(tileRoute(&router, &request, &reply) && reply.action == TILE_EXIT);
    assert(unlink(TILE_ORIGINAL_MENU) == 0);
    request.pid++;
    assert(tileRoute(&router, &request, &reply) && reply.action == TILE_EXIT);
    request.version++;
    assert(!tileRoute(&router, &request, &reply));
    request.version--;
    request.pid = 0;
    assert(!tileRoute(&router, &request, &reply));
    assert(unlink(MOUNTER_IDS_PATH) == 0);
}

static bool exchange(void* context, const TileRequest* request, TileReply* reply) {
    return tileRoute(context, request, reply);
}

static bool interrupted(void* context, const TileRequest* request, TileReply* reply) {
    return !request->offset && exchange(context, request, reply);
}

static void testLaunchCycle(void) {
    const char target[] = "/switch/long path for an application with a multi-part reply.nro";
    char path[NRO_TITLE_FS_PATH_MAX];
    assert(titlePathToFs(target, path, sizeof(path)));
    image(path, 'A');
    image(TILE_ORIGINAL_MENU, 'M');
    bindPath(target);
    TileRouter router = {0};
    TileLaunch launch;
    TileRequest request = {.pid = 42, .program_id = APP_ID, .version = TILE_PROTOCOL_VERSION};
    assert(tileRequestLaunch(exchange, &router, request, &launch));
    assert(launch.action == TILE_LAUNCH_NRO && !strcmp(launch.path, path));
    assert(launch.argv[0] == '"' && !strncmp(launch.argv + 1, path, strlen(path)));
    assert(!strcmp(launch.argv + 1 + strlen(path), "\""));
    assert(tileRequestLaunch(exchange, &router, request, &launch));
    assert(launch.action == TILE_EXIT && !launch.path[0] && !launch.argv[0]);
    request.pid++;
    assert(!tileRequestLaunch(interrupted, &router, request, &launch));
    assert(tileRequestLaunch(exchange, &router, request, &launch));
    assert(launch.action == TILE_EXIT);
    request.pid++;
    assert(tileRequestLaunch(exchange, &router, request, &launch));
    assert(launch.action == TILE_LAUNCH_NRO);
    request.program_id++;
    assert(!tileRequestLaunch(exchange, &router, request, &launch));
    request.pid++;
    assert(tileRequestLaunch(exchange, &router, request, &launch));
    assert(launch.action == TILE_LAUNCH_MENU && !strcmp(launch.path, TILE_ORIGINAL_MENU));
    assert(tileRequestLaunch(exchange, &router, request, &launch));
    assert(launch.action == TILE_EXIT);
    assert(unlink(path) == 0 && unlink(TILE_ORIGINAL_MENU) == 0);
    assert(unlink(MOUNTER_IDS_PATH) == 0);
}

static bool visible;
static unsigned published, retracted, refreshed;
static uint8_t open_mask = (uint8_t)((1u << 4) | (1u << 5));
static bool duplicate, incomplete, ns_failed;
static const MounterTitleRecord installed = {
    .title_id = APP_ID, .info = {.valid = true, .storage_id = 1},
};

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

bool registryListVisible(uint64_t base, bool records[MOUNTER_TITLE_ID_COUNT]) {
    assert(base == MOUNTER_TITLE_ID_BASE);
    memset(records, 0, MOUNTER_TITLE_ID_COUNT * sizeof(*records));
    records[1] = visible;
    return !ns_failed;
}

RegistryPresence registryCheckTitle(uint64_t id, const RegisteredTitleInfo* info) {
    assert(id == APP_ID && info->storage_id == 1);
    return REGISTRY_TITLE_INSTALLED;
}

bool registryPublishExisting(const MounterTitleRecord* record) {
    assert(record->title_id == APP_ID && !visible);
    ++published;
    visible = true;
    return true;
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
    (void)err;
    (void)cap;
    assert(id == APP_ID && visible);
    ++retracted;
    visible = false;
    return true;
}

void registryRefreshMenu(const uint64_t* ids, size_t count) {
    assert(count == 1 && ids[0] == APP_ID);
    ++refreshed;
}

static void testHome(void) {
    const char path[] = "./switch/Example.nro";
    const char moved[] = "./switch/apps/Example.nro";
    const char other[] = "./switch/New.nro";
    image(path, 'A');
    image("./switch/Other.nso", 'S');
    // A header-only NRO has no NACP author. Moves match both name and author.
    const char binding[] = "0400f00000002000\t/switch/Example.nro\tExample\t\n";
    writeBytes(MOUNTER_IDS_PATH, binding, sizeof(binding) - 1);
    assert(homeStart(false));
    homePoll(0, true);
    assert(!visible && titlesCount() == 1);
    image(other, 'N');
    assert(homePoll(0, true) == 1000);
    open_mask = (uint8_t)(1u << 5);
    homePoll(0, true);
    assert(!titlesEntries()[1].has_title_id);
    open_mask = (uint8_t)(1u << 4);
    homePoll(0, true);
    assert(titlesEntries()[1].title_id == titleIdForIndex(MOUNTER_TITLE_ID_BASE, 2));
    assert(titlesEntries()[1].title_id_persisted && !published);
    homeStop(0);
    assert(homeStart(true));
    duplicate = true;
    homePoll(0, true);
    duplicate = false;
    incomplete = true;
    homePoll(0, true);
    incomplete = false;
    ns_failed = true;
    homePoll(0, true);
    ns_failed = false;
    homePoll(APP_ID, true);
    assert(!published);
    homePoll(0, true);
    homePoll(0, true);
    assert(visible && published == 1 && homeCanLaunch(APP_ID, path));
    assert(!homeCanLaunch(APP_ID, other));
    assert(truncate(path, 256) == 0);
    assert(!homeCanLaunch(APP_ID, path));
    assert(homePoll(0, true) == 1000 && visible);
    image(path, 'B');
    homePoll(0, true);
    homePoll(0, true);
    assert(homeCanLaunch(APP_ID, path));
    assert(mkdir("./switch/apps", 0700) == 0 && rename(path, moved) == 0);
    assert(homePoll(0, true) == 1000 && visible);
    homePoll(0, true);
    assert(visible && !retracted && homeCanLaunch(APP_ID, moved));
    writeBytes(HIDDEN, "", 0);
    homePoll(APP_ID, true);
    assert(visible && !homeCanLaunch(APP_ID, moved));
    homePoll(0, true);
    assert(!visible && retracted == 1);
    assert(unlink(HIDDEN) == 0);
    homePoll(0, true);
    assert(visible && published == 2);
    visible = false;
    homePoll(0, true);
    assert(!visible && unlink(HIDDEN) == 0);
    homePoll(0, true);
    assert(visible && published == 3);
    assert(unlink(moved) == 0);
    homePoll(0, true);
    assert(!visible && retracted == 2);
    image(moved, 'A');
    assert(homePoll(0, true) == 1000 && !visible);
    homePoll(0, true);
    assert(visible && published == 4);
    homeStop(0);
    assert(!visible && retracted == 3 && refreshed == published + retracted);
    visible = true;
    assert(homeStart(true));
    homePoll(0, true);
    homeStop(0);
    assert(visible && retracted == 3); // Never owned this pre-existing record.
    assert(unlink(moved) == 0 && rmdir("./switch/apps") == 0);
    assert(unlink(other) == 0 && unlink("./switch/Other.nso") == 0);
    assert(unlink(MOUNTER_IDS_PATH) == 0);
}

static void testInvalidReplies(void) {
    char path[8];
    uint32_t offset = 0;
    TileReply reply = {.action = TILE_LAUNCH_NRO, .length = 8, .bytes = "abcdefgh"};
    assert(!tileAppendReply(&reply, 0, path, sizeof(path), &offset));
    reply.length = 5;
    reply.bytes[1] = '\0';
    assert(!tileAppendReply(&reply, 0, path, sizeof(path), &offset));
    assert(!tileAppendReply(&reply, 5, path, sizeof(path), &offset));
    reply.action = 123;
    assert(!tileAppendReply(&reply, 0, path, sizeof(path), &offset));
    assert(offset == 0);
}

int main(void) {
    char root[] = "/tmp/sw2-tiles-XXXXXX";
    assert(mkdtemp(root) && chdir(root) == 0);
    const char* dirs[] = {"kaihen", "kaihen/plugins", TILE_PLUGIN_DIR, MOUNTER_SCAN_DIR,
                          "." MOUNTER_HOME_PATH, MOUNTER_DIR, MOUNTER_HIDDEN_DIR};
    const size_t count = sizeof(dirs) / sizeof(dirs[0]);
    for (size_t i = 0; i < count; ++i) {
        assert(mkdir(dirs[i], 0700) == 0);
    }
    testMenu();
    testRouting();
    testInvalidReplies();
    testLaunchCycle();
    testHome();
    for (size_t i = count; i > 0; --i) {
        assert(rmdir(dirs[i - 1]) == 0);
    }
    assert(chdir("/") == 0 && rmdir(root) == 0);
    puts("kaiHEN: catalog, HOME records, launch cycles, IPC and menu recovery passed");
    return 0;
}
