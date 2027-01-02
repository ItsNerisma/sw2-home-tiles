#define _POSIX_C_SOURCE 200809L
#include "home.h"
#include "home_order.h"
#include "install.h"
#include "mounter/nso.h"
#include "mounter/registry.h"
#include "mounter/titles.h"
#include "sw2log.h"

#include <errno.h>
#include <string.h>
#include <sys/stat.h>

#define SLOT_COUNT MOUNTER_TITLE_ID_COUNT

// Keep the full NCM listing off the plugin's main stack. A slot can have one
// record per storage. Never choose between conflicting installations.
static MounterTitleRecord g_records[2 * SLOT_COUNT];
static const MounterTitleRecord* g_installed[SLOT_COUNT];
static RegistryMenu g_menu;
static bool g_reserved[SLOT_COUNT];
static bool g_registry_ready;
static bool g_started;
static bool g_start_checked;
static unsigned g_quick_polls;
static uint64_t g_title_base = MOUNTER_TITLE_ID_BASE;

static bool catalogId(uint64_t id) {
    return titleIdIndexFor(g_title_base, id) >= 0;
}

/* kaiHEN has no TCP loader for sys-module NSOs; only standalone
 * Application NSOs become tiles. */
static NsoKind classifyNso(const char* path) {
    const NsoKind kind = nsoClassifyFile(path);
    return kind == NSO_KIND_SYS ? NSO_KIND_EXCLUDED : kind;
}

static bool ensureDirectory(const char* path) {
    if (mkdir(path, 0777) == 0) {
        return true;
    }
    struct stat info;
    return errno == EEXIST && stat(path, &info) == 0 && S_ISDIR(info.st_mode);
}

bool homePrepareDirectories(void) {
    return ensureDirectory(MOUNTER_SCAN_DIR) &&
           ensureDirectory(MOUNTER_SD_PREFIX MOUNTER_HOME_PATH) &&
           ensureDirectory(MOUNTER_DIR);
}

bool homeStart(void) {
    if (g_started || !homePrepareDirectories()) {
        return false;
    }
    const bool with_nso = installAvailable() ||
                          installStart(MOUNTER_SD_PREFIX);
    g_title_base = with_nso ? installTitleBase() : MOUNTER_TITLE_ID_BASE;
    if (g_title_base == 0u ||
        !titlesInitialize(g_title_base,
                          with_nso ? installAllowsTitleId : catalogId,
                          with_nso ? classifyNso : NULL)) {
        return false;
    }
    homeOrderStart();
    g_start_checked = false;
    memset(g_reserved, 0, sizeof(g_reserved));
    g_quick_polls = 0;
    g_started = true;
    return true;
}

static bool snapshot(void) {
    if (!g_registry_ready) {
        g_registry_ready = registryInitialize();
        if (!g_registry_ready) {
            logLine("home: NCM/NS unavailable; deferring new IDs and tiles");
            return false;
        }
    }
    RegistryListReport report = {0};
    const uint64_t end =
        g_title_base + (uint64_t)SLOT_COUNT * MOUNTER_TITLE_ID_STRIDE;
    const size_t count = registryListMounterTitles(
        g_title_base, end, g_records, 2 * SLOT_COUNT, &report);
    const uint8_t required =
        (uint8_t)(1u << REGISTRY_STORAGE_BUILTIN_USER);
    if ((report.opened_mask & required) != required || report.incomplete ||
        !registryListMenu(g_title_base, &g_menu)) {
        return false;
    }
    memset(g_installed, 0, sizeof(g_installed));
    for (unsigned i = 0; i < SLOT_COUNT; ++i) {
        g_reserved[i] |= report.occupied[i] || g_menu.position[i] != 0;
    }
    for (size_t i = 0; i < count; ++i) {
        const MounterTitleRecord* record = &g_records[i];
        const int slot = titleIdIndexFor(g_title_base, record->title_id);
        if (slot < 0 || !record->info.valid || report.unreadable[slot]) {
            continue;
        }
        g_reserved[slot] = true;
        if (g_installed[slot]) {
            report.unreadable[slot] = true;
            g_installed[slot] = NULL;
        } else {
            g_installed[slot] = record;
        }
    }
    return true;
}

uint32_t homePoll(uint64_t running_id, bool allow_install) {
    if (!g_started) {
        return 5000;
    }
    homeOrderObserve(running_id);
    const bool ready = snapshot();
    if (ready && !g_start_checked) {
        homeOrderCheckStart(&g_menu, g_installed);
        g_start_checked = true;
    }
    titlesPoll(g_reserved, ready);
    if (titlesFlush() && titlesCanReconcile() && ready && allow_install) {
        if (installReadSettings(running_id)) {
            homeOrderKeep(&g_menu, g_title_base);
        }
        const bool changed = installPoll(running_id, g_installed);
        homeOrderPoll(&g_menu, changed);
    }
    if (!titlesHasUnsettledFiles()) {
        g_quick_polls = 0;
    } else if (g_quick_polls < 10) {
        ++g_quick_polls;
        return 1000;
    }
    return 5000;
}

void homeStop(uint64_t running_id) {
    if (!g_started) {
        return;
    }
    homeOrderSave(g_title_base);
    installStop(running_id);
    homeOrderStop();
    if (g_registry_ready) {
        registryExit();
        g_registry_ready = false;
    }
    g_started = false;
}
