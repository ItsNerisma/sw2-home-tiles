#define _POSIX_C_SOURCE 200809L
#include "home.h"
#include "install.h"
#include "mounter/nro.h"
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
static bool g_visible[SLOT_COUNT];
static bool g_reserved[SLOT_COUNT];
static RegisteredTitleInfo g_published[SLOT_COUNT];
static uint64_t g_changed[SLOT_COUNT];
static size_t g_change_count;
static bool g_manage_records;
static bool g_registry_ready;
static bool g_started;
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

bool homeStart(bool manage_records) {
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
    memset(g_reserved, 0, sizeof(g_reserved));
    memset(g_published, 0, sizeof(g_published));
    g_quick_polls = 0;
    g_manage_records = manage_records;
    g_started = true;
    return true;
}

static bool snapshot(void) {
    if (!g_registry_ready) {
        g_registry_ready = registryInitialize();
        if (!g_registry_ready) {
            logLine("home: NCM/NS unavailable; deferring new IDs and HOME changes");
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
        !registryListVisible(g_title_base, g_visible)) {
        return false;
    }
    memset(g_installed, 0, sizeof(g_installed));
    for (unsigned i = 0; i < SLOT_COUNT; ++i) {
        g_reserved[i] |= report.occupied[i] || g_visible[i];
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

static bool sameInstall(const RegisteredTitleInfo* a, const RegisteredTitleInfo* b) {
    return a->valid && b->valid && a->storage_id == b->storage_id &&
           memcmp(a->content_id, b->content_id, sizeof(a->content_id)) == 0;
}

static void retract(unsigned slot, const MounterTitleRecord* record) {
    char error[128];
    if (registryCheckTitle(record->title_id, &record->info) != REGISTRY_TITLE_INSTALLED) {
        return;
    }
    if (registryRetractTile(record->title_id, error, sizeof(error))) {
        g_published[slot].valid = false;
        g_changed[g_change_count++] = record->title_id;
    } else {
        logLine("home: could not retract %016llx: %s",
                (unsigned long long)record->title_id, error);
    }
}

static void reconcile(uint64_t running_id, bool stopping) {
    static const TitleEntry* files[SLOT_COUNT];
    memset(files, 0, sizeof(files));
    const TitleEntry* entries = titlesEntries();
    for (size_t i = 0; i < titlesCount(); ++i) {
        const TitleEntry* entry = &entries[i];
        const int slot = titleIdIndexFor(g_title_base, entry->title_id);
        if (entry->has_title_id && slot >= 0) {
            files[slot] = entry;
        }
    }
    g_change_count = 0;
    for (unsigned slot = 0; slot < SLOT_COUNT; ++slot) {
        const MounterTitleRecord* record = g_installed[slot];
        if (!record || record->title_id == running_id) {
            continue;
        }
        const bool ours = sameInstall(&g_published[slot], &record->info);
        if (stopping) {
            if (ours && g_visible[slot]) {
                retract(slot, record);
            }
            continue;
        }
        if (!titlesHasNroBinding(record->title_id)) {
            continue;
        }
        const TitleEntry* file = files[slot];
        // A moved file needs a second scan before its identity can match.
        if ((!file && titlesHasUnsettledFiles()) ||
            (file && (file->state == TITLE_ENTRY_UNKNOWN || !file->title_id_persisted))) {
            continue;
        }
        const bool wanted = file && file->state == TITLE_ENTRY_PRESENT && !file->hidden;
        if (wanted == g_visible[slot]) {
            continue;
        }
        if (!wanted) {
            retract(slot, record);
        } else if (ours) {
            // A record that disappeared outside our own retract path was
            // removed by the user. Do not republish it every five seconds.
            titlesHide(record->title_id);
            g_published[slot].valid = false;
        } else if (registryPublishExisting(record)) {
            g_published[slot] = record->info;
            g_changed[g_change_count++] = record->title_id;
        }
    }
    if (g_change_count) {
        registryRefreshMenu(g_changed, g_change_count);
        logLine("home: updated %zu record(s)", g_change_count);
    }
}

uint32_t homePoll(uint64_t running_id, bool allow_nso) {
    if (!g_started) {
        return 5000;
    }
    const bool ready = snapshot();
    titlesPoll(g_reserved, ready);
    if (titlesFlush() && titlesCanReconcile() && ready) {
        if (allow_nso) {
            installPoll(running_id, g_installed);
        }
        if (g_manage_records) {
            reconcile(running_id, false);
        }
    }
    if (!titlesHasUnsettledFiles()) {
        g_quick_polls = 0;
    } else if (g_quick_polls < 10) {
        ++g_quick_polls;
        return 1000;
    }
    return 5000;
}

bool homeCanLaunch(uint64_t id, const char* path) {
    if (!g_started || !titlesCanReconcile() || !titlesHasNroBinding(id)) {
        return false;
    }
    const TitleEntry* entries = titlesEntries();
    for (size_t i = 0; i < titlesCount(); ++i) {
        const TitleEntry* file = &entries[i];
        if (!file->has_title_id || file->title_id != id) {
            continue;
        }
        char expected[NRO_TITLE_FS_PATH_MAX];
        struct stat info;
        NroMeta meta;
        return file->title_id_persisted && !file->hidden &&
               file->state == TITLE_ENTRY_PRESENT &&
               titlePathToFs(file->path, expected, sizeof(expected)) &&
               titlePathEquals(expected, path) && stat(path, &info) == 0 &&
               S_ISREG(info.st_mode) && (uint64_t)info.st_size == file->size &&
               (uint64_t)info.st_mtim.tv_sec == file->mtime_sec &&
               (uint64_t)info.st_mtim.tv_nsec == file->mtime_nsec &&
               nroReadFile(path, &meta, NULL, 0);
    }
    return false;
}

void homeStop(uint64_t running_id) {
    if (!g_started) {
        return;
    }
    if (g_manage_records && g_registry_ready && snapshot()) {
        reconcile(running_id, true);
    }
    if (g_registry_ready) {
        installStop(running_id);
        registryExit();
        g_registry_ready = false;
    } else {
        installStop(running_id);
    }
    g_started = false;
}
