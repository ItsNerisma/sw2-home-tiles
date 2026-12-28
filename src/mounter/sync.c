#include "sync.h"

#include "sw2log.h"
#include "nca.h"
#include "nro.h"
#include "nso.h"
#include "registry.h"
#include "nro_host_blob.h"
#include "titles.h"
#include "../shared/title_files.h"
#include "../shared/title_id.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(__SWITCH__)
#include <switch.h>
#endif

#define SYNC_TITLE_NAME_BYTES 0x200u
#define SYNC_ICON_BYTES NRO_MAX_ICON_BYTES
#define SYNC_FILE_SIZE_UNKNOWN UINT64_MAX
#define SYNC_POLL_DELAY_MS 5000u
#define SYNC_SETTLING_POLL_DELAY_MS 1000u
/* A long upload keeps changing its file: after this many quick polls, go back
 * to the normal pace until every file has settled. */
#define SYNC_SETTLING_POLL_MAX 10u

typedef struct {
    uint64_t title_id;
    uint64_t file_size;
    uint64_t file_mtime_sec;
    uint64_t file_mtime_nsec;
    bool has_registration;
    /* This process pushed the registration, so its NS record is known good.
     * Adopted titles are registered again once to refresh theirs. */
    bool registered_here;
    /* Adopted with missing contents, as an interrupted removal leaves them.
     * The title must be rebuilt, not treated as deleted by the user. */
    bool needs_repair;
    RegisteredTitleInfo registration;
    /* Failed mounts in a row for the file described by failed_*. */
    unsigned failures;
    uint64_t retry_at_ms;
    uint64_t failed_size;
    uint64_t failed_mtime_sec;
    uint64_t failed_mtime_nsec;
} MountedEntry;

static const uint32_t g_retry_delays_ms[] = {5000u, 30000u, 300000u};

static DonorNpdm g_donor;
static uint64_t g_title_base;
static bool g_initialized;
static MountedEntry g_entries[MOUNTER_TITLE_ID_COUNT];
static MounterTitleRecord g_installed[MOUNTER_TITLE_ID_COUNT * 2u];
static size_t g_entry_count;
static uint8_t g_icon_buffer[SYNC_ICON_BYTES];
static bool g_shutting_down;
static bool g_protected_ids[MOUNTER_TITLE_ID_COUNT];
static bool g_new_ids_disabled;
static bool g_adoption_problem_logged;
static unsigned g_settling_polls;

/* Host tests have no system tick; durations read as zero there. */
static uint64_t elapsedMsSince(uint64_t start_tick) {
#if defined(__SWITCH__)
    return armTicksToNs(armGetSystemTick() - start_tick) / 1000000ull;
#else
    (void)start_tick;
    return 0u;
#endif
}

static uint64_t currentTick(void) {
#if defined(__SWITCH__)
    return armGetSystemTick();
#else
    return 0u;
#endif
}

/* Title ids whose tile changed during the current poll. Registration pushes
 * the NS record (qlaunch sees the tile); the control-data cache is refreshed
 * once from here at the end of the poll, so the menu redraws a single time. */
static uint64_t g_menu_dirty_ids[MOUNTER_TITLE_ID_COUNT];
static size_t g_menu_dirty_count;

static void markMenuDirty(uint64_t title_id) {
    for (size_t i = 0; i < g_menu_dirty_count; i++) {
        if (g_menu_dirty_ids[i] == title_id) {
            return;
        }
    }
    const size_t capacity =
        sizeof(g_menu_dirty_ids) / sizeof(g_menu_dirty_ids[0]);
    if (g_menu_dirty_count < capacity) {
        g_menu_dirty_ids[g_menu_dirty_count++] = title_id;
    }
}

static bool titleIdIsMountable(uint64_t title_id) {
    return titleIdIndexFor(g_title_base, title_id) >= 0 &&
           donorAllowsTitleId(&g_donor, title_id);
}

static MountedEntry* findEntry(uint64_t title_id, size_t* index_out) {
    for (size_t i = 0; i < g_entry_count; i++) {
        if (g_entries[i].title_id == title_id) {
            if (index_out) {
                *index_out = i;
            }
            return &g_entries[i];
        }
    }
    return NULL;
}

/* An unknown stat state keeps an existing registration untouched, and an
 * unpersisted association never justifies one. */
static const TitleEntry* findListedPresent(uint64_t title_id) {
    const TitleEntry* entries = titlesEntries();
    const size_t count = titlesCount();
    for (size_t i = 0; i < count; i++) {
        const TitleEntry* entry = &entries[i];
        if (!entry->has_title_id || !entry->title_id_persisted ||
            entry->title_id != title_id || entry->hidden) {
            continue;
        }
        if (entry->state == TITLE_ENTRY_PRESENT ||
            entry->state == TITLE_ENTRY_UNKNOWN) {
            return entry;
        }
    }
    return NULL;
}

static void removeEntryAt(size_t index) {
    if (index >= g_entry_count) {
        return;
    }
    g_entry_count--;
    if (index != g_entry_count) {
        g_entries[index] = g_entries[g_entry_count];
    }
    memset(&g_entries[g_entry_count], 0, sizeof(g_entries[0]));
}

static bool removeRegistration(uint64_t title_id, MountedEntry* entry) {
    char err[256];
    if (!registryRemoveTitle(title_id, &entry->registration, err,
                             sizeof(err))) {
        logLine("sync: removal of 0x%016llx failed: %s",
                (unsigned long long)title_id, err);
        return false;
    }
    entry->has_registration = false;
    markMenuDirty(title_id);
    logLine("sync: removed 0x%016llx", (unsigned long long)title_id);
    return true;
}

/* Shutdown retract: drop the Home Menu record but keep the installed
 * contents, so the next boot re-registers the tile without rebuilding. */
static bool retractTile(uint64_t title_id, MountedEntry* entry) {
    char err[256];
    if (!registryRetractTile(title_id, err, sizeof(err))) {
        logLine("sync: retract of 0x%016llx failed: %s",
                (unsigned long long)title_id, err);
        return false;
    }
    entry->has_registration = false;
    logLine("sync: retracted 0x%016llx (contents kept)",
            (unsigned long long)title_id);
    return true;
}

static void reconcileRemovals(void) {
    for (size_t i = g_entry_count; i > 0u; i--) {
        MountedEntry* entry = &g_entries[i - 1u];
        if (findListedPresent(entry->title_id)) {
            continue;
        }
        const uint64_t title_id = entry->title_id;
        if (entry->has_registration) {
            logLine("sync: removing orphan 0x%016llx",
                    (unsigned long long)title_id);
            if (!removeRegistration(title_id, entry)) {
                continue;
            }
        }
        removeEntryAt(i - 1u);
        logLine("sync: title 0x%016llx disappeared",
                (unsigned long long)title_id);
    }
}

static bool buildEntrySet(const MountedEntry* entry,
                          const TitleEntry* current, NcaTitleSet* out_set,
                          char out_name[SYNC_TITLE_NAME_BYTES]) {
    char full_path[NRO_TITLE_FS_PATH_MAX];
    if (!titlePathToFs(current->path, full_path, sizeof(full_path))) {
        logLine("sync: path too long for %s", current->path);
        return false;
    }

    char stem[NRO_TITLE_PATH_MAX];
    if (current->is_nso) {
        titlePathNsoName(current->path, stem);
    } else {
        titlePathStem(current->path, stem);
    }
    const char* fallback_name = stem[0] != '\0' ? stem : "Homebrew";

    NroMeta meta;
    NcaTitleInput input;
    memset(&input, 0, sizeof(input));
    uint8_t* nso_bytes = NULL;
    const char* name = fallback_name;
    if (current->is_nso && current->nso_kind == NSO_KIND_SYS) {
        if (!g_donor.info.has_bsd_service) {
            logLine("sync: donor lacks bsd:u; cannot mount sys module %s",
                    current->path);
            return false;
        }
        titlesSetIdentity(entry->title_id, stem, "");
        input.main_nso = nro_host_nso_start;
        input.main_nso_len = (size_t)(nro_host_nso_end - nro_host_nso_start);
        input.author = "Homebrew";
        input.version = "1.0.0";
    } else if (current->is_nso) {
        size_t nso_size = 0;
        if (!nsoReadFile(full_path, &nso_bytes, &nso_size)) {
            logLine("sync: cannot read NSO0 image from %s", current->path);
            return false;
        }
        titlesSetIdentity(entry->title_id, stem, "");
        input.main_nso = nso_bytes;
        input.main_nso_len = nso_size;
        input.author = "Homebrew";
        input.version = "1.0.0";
    } else {
        if (!g_donor.info.has_ro_service) {
            logLine("sync: donor lacks ldr:ro; cannot mount NRO %s",
                    current->path);
            return false;
        }
        if (!nroReadFile(full_path, &meta, g_icon_buffer,
                         sizeof(g_icon_buffer))) {
            logLine("sync: cannot read NRO metadata from %s", current->path);
            return false;
        }
        if (meta.has_name && meta.name[0] != '\0') {
            name = meta.name;
            titlesSetIdentity(entry->title_id, meta.name, meta.author);
        } else {
            name = fallback_name;
            titlesSetIdentity(entry->title_id, stem, "");
        }
        input.main_nso = nro_host_nso_start;
        input.main_nso_len = (size_t)(nro_host_nso_end - nro_host_nso_start);
        input.author = meta.author;
        input.version = meta.version;
        input.icon_jpeg = meta.has_icon ? g_icon_buffer : NULL;
        input.icon_jpeg_len = meta.has_icon ? meta.icon_size : 0u;
    }
    input.donor_npdm = g_donor.npdm;
    input.donor_npdm_len = g_donor.npdm_size;
    input.donor_code_info = g_donor.code_info;
    input.donor_code_info_len = NCA_CODE_INFO_BYTES;
    input.title_id = entry->title_id;
    input.name = name;
    snprintf(out_name, SYNC_TITLE_NAME_BYTES, "%s", name);

    char err[256];
    const bool built = ncaBuildTitleSet(&input, out_set, err, sizeof(err));
    free(nso_bytes);
    if (!built) {
        logLine("sync: NCA build for 0x%016llx failed: %s",
                (unsigned long long)entry->title_id, err);
        return false;
    }
    return true;
}

static bool registrationMatchesSet(const RegisteredTitleInfo* registration,
                                   const NcaTitleSet* set) {
    if (!registration->valid) {
        return false;
    }
    for (size_t i = 0; i < NCA_COUNT; i++) {
        if (memcmp(registration->content_id[i], set->content_id[i], 16u) !=
            0) {
            return false;
        }
    }
    return true;
}

static void rememberFileStat(MountedEntry* entry,
                             const TitleEntry* current) {
    entry->file_size = current->size;
    entry->file_mtime_sec = current->mtime_sec;
    entry->file_mtime_nsec = current->mtime_nsec;
}

static void rememberRegistration(MountedEntry* entry,
                                 const RegisteredTitleInfo* registration,
                                 const TitleEntry* current) {
    entry->registration = *registration;
    entry->has_registration = true;
    entry->registered_here = true;
    entry->needs_repair = false;
    rememberFileStat(entry, current);
    markMenuDirty(entry->title_id);
}

/* Builds the NCA set for the current file. An identical set registered by this
 * process is kept as is: an NRO update that leaves its name, author, version
 * and icon alone does not touch the tile. An identical adopted set is
 * registered again in place, and a changed one replaces the registration. */
static bool rebuildEntry(MountedEntry* entry, const TitleEntry* current) {
    NcaTitleSet set;
    char name[SYNC_TITLE_NAME_BYTES];
    const uint64_t build_start = currentTick();
    if (!buildEntrySet(entry, current, &set, name)) {
        return false;
    }
    const uint64_t build_ms = elapsedMsSince(build_start);
    char err[256];
    if (entry->has_registration &&
        registrationMatchesSet(&entry->registration, &set)) {
        if (entry->registered_here) {
            ncaTitleSetFree(&set);
            rememberFileStat(entry, current);
            logLine("sync: 0x%016llx file changed, tile kept",
                    (unsigned long long)entry->title_id);
            return true;
        }
        logLine("sync: 0x%016llx %s (build %llums)",
                (unsigned long long)entry->title_id,
                entry->needs_repair ? "repairing" : "unchanged",
                (unsigned long long)build_ms);
        RegisteredTitleInfo registration;
        const bool ok = registryRegisterTitle(entry->title_id, &set,
                                              &registration, err,
                                              sizeof(err));
        ncaTitleSetFree(&set);
        if (!ok) {
            logLine("sync: registration of 0x%016llx failed: %s",
                    (unsigned long long)entry->title_id, err);
            return false;
        }
        rememberRegistration(entry, &registration, current);
        return true;
    }
    if (entry->has_registration) {
        logLine("sync: replacing 0x%016llx (content changed)",
                (unsigned long long)entry->title_id);
        if (!removeRegistration(entry->title_id, entry)) {
            ncaTitleSetFree(&set);
            return false;
        }
    }
    RegisteredTitleInfo registration;
    const bool ok = registryRegisterTitle(entry->title_id, &set,
                                          &registration, err, sizeof(err));
    ncaTitleSetFree(&set);
    if (!ok) {
        logLine("sync: registration of 0x%016llx failed: %s",
                (unsigned long long)entry->title_id, err);
        return false;
    }
    rememberRegistration(entry, &registration, current);
    logLine("sync: mounted 0x%016llx \"%s\" (storage %u, build %llums)",
            (unsigned long long)entry->title_id, name,
            (unsigned)registration.storage_id,
            (unsigned long long)build_ms);
    return true;
}

static bool fileStatChanged(const MountedEntry* entry,
                            const TitleEntry* current) {
    return entry->file_size != current->size ||
           entry->file_mtime_sec != current->mtime_sec ||
           entry->file_mtime_nsec != current->mtime_nsec;
}

static bool failedStatChanged(const MountedEntry* entry,
                              const TitleEntry* current) {
    return entry->failed_size != current->size ||
           entry->failed_mtime_sec != current->mtime_sec ||
           entry->failed_mtime_nsec != current->mtime_nsec;
}

/* Rebuilds now, or waits when this same file already failed: a broken file or
 * a full storage must not cost a complete rebuild on every poll. */
static void tryRebuildEntry(MountedEntry* entry, const TitleEntry* current,
                            uint64_t now_ms) {
    if (entry->failures > 0u && failedStatChanged(entry, current)) {
        entry->failures = 0u;
    }
    if (entry->failures > 0u && now_ms < entry->retry_at_ms) {
        return;
    }
    if (rebuildEntry(entry, current)) {
        entry->failures = 0u;
        return;
    }
    const size_t last =
        sizeof(g_retry_delays_ms) / sizeof(g_retry_delays_ms[0]) - 1u;
    const uint32_t delay_ms =
        g_retry_delays_ms[entry->failures < last ? entry->failures : last];
    if (entry->failures <= last) {
        entry->failures++;
    }
    entry->retry_at_ms = now_ms + delay_ms;
    entry->failed_size = current->size;
    entry->failed_mtime_sec = current->mtime_sec;
    entry->failed_mtime_nsec = current->mtime_nsec;
    logLine("sync: next attempt for 0x%016llx in %us",
            (unsigned long long)entry->title_id,
            (unsigned)(delay_ms / 1000u));
}

static void reconcileAdditions(uint64_t now_ms) {
    const TitleEntry* entries = titlesEntries();
    const size_t count = titlesCount();
    for (size_t i = 0; i < count; i++) {
        const TitleEntry* current = &entries[i];
        if (current->state != TITLE_ENTRY_PRESENT ||
            !current->has_title_id || !current->title_id_persisted ||
            current->hidden) {
            continue;
        }
        MountedEntry* entry = findEntry(current->title_id, NULL);
        if (!entry) {
            if (g_entry_count >= MOUNTER_TITLE_ID_COUNT) {
                logLine("sync: too many mounted titles; %s ignored",
                        current->path);
                continue;
            }
            entry = &g_entries[g_entry_count++];
            memset(entry, 0, sizeof(*entry));
            entry->title_id = current->title_id;
            entry->file_size = SYNC_FILE_SIZE_UNKNOWN;
            tryRebuildEntry(entry, current, now_ms);
            continue;
        }
        if (entry->has_registration &&
            !fileStatChanged(entry, current)) {
            continue;
        }
        tryRebuildEntry(entry, current, now_ms);
    }
}

void syncAdoptInstalled(void) {
    if (!g_initialized || g_shutting_down) {
        return;
    }
    const uint64_t id_min = g_title_base;
    const uint64_t id_max =
        g_title_base +
        (uint64_t)MOUNTER_TITLE_ID_COUNT * MOUNTER_TITLE_ID_STRIDE;
    const size_t capacity = sizeof(g_installed) / sizeof(g_installed[0]);
    RegistryListReport report;
    memset(&report, 0, sizeof(report));
    const size_t found = registryListMounterTitles(
        id_min, id_max, g_installed, capacity, &report);
    for (size_t i = 0; i < found; i++) {
        const MounterTitleRecord* record = &g_installed[i];
        if (record->title_id < id_min || record->title_id >= id_max) {
            logLine("sync: ignoring 0x%016llx outside the title range",
                    (unsigned long long)record->title_id);
            continue;
        }
        const int index = titleIdIndexFor(id_min, record->title_id);
        if (index >= 0) {
            g_protected_ids[index] = true;
        }
        if (findEntry(record->title_id, NULL)) {
            logLine("sync: removing duplicate 0x%016llx on storage %u",
                    (unsigned long long)record->title_id,
                    (unsigned)record->info.storage_id);
            char err[256];
            if (!registryRemoveTitle(record->title_id, &record->info, err,
                                     sizeof(err))) {
                logLine("sync: removal of duplicate 0x%016llx failed: %s",
                        (unsigned long long)record->title_id, err);
            } else {
                logLine("sync: removed duplicate 0x%016llx on storage %u",
                        (unsigned long long)record->title_id,
                        (unsigned)record->info.storage_id);
            }
            continue;
        }
        if (g_entry_count >= MOUNTER_TITLE_ID_COUNT) {
            logLine("sync: too many installed titles; 0x%016llx ignored",
                    (unsigned long long)record->title_id);
            continue;
        }
        MountedEntry* entry = &g_entries[g_entry_count++];
        memset(entry, 0, sizeof(*entry));
        entry->title_id = record->title_id;
        entry->file_size = SYNC_FILE_SIZE_UNKNOWN;
        entry->has_registration = true;
        entry->registration = record->info;
        /* The listing just read this meta, so "deleted" can only mean that a
         * content is missing. */
        entry->needs_repair =
            registryCheckTitle(entry->title_id, &entry->registration) ==
            REGISTRY_TITLE_DELETED;
        logLine("sync: adopted 0x%016llx (storage %u%s)",
                (unsigned long long)entry->title_id,
                (unsigned)entry->registration.storage_id,
                entry->needs_repair ? ", contents missing" : "");
    }

    bool adoption_problem = report.incomplete;
    for (unsigned i = 0; i < MOUNTER_TITLE_ID_COUNT; i++) {
        if (report.unreadable[i]) {
            g_protected_ids[i] = true;
            adoption_problem = true;
        }
    }
    if (adoption_problem) {
        g_new_ids_disabled = true;
        if (!g_adoption_problem_logged) {
            g_adoption_problem_logged = true;
            logLine("sync: adoption incomplete; new title ids disabled for "
                    "this session");
        }
    }
}

bool syncInitialize(const DonorNpdm* donor) {
    if (!donor || !npdmIsDonorApplication(&donor->info) ||
        !donor->has_code_info) {
        return false;
    }
    memcpy(&g_donor, donor, sizeof(g_donor));
    g_title_base = donorTitleBase(&g_donor);
    if (g_title_base == 0u) {
        return false;
    }
    g_entry_count = 0u;
    memset(g_entries, 0, sizeof(g_entries));
    memset(g_protected_ids, 0, sizeof(g_protected_ids));
    g_new_ids_disabled = false;
    g_adoption_problem_logged = false;
    g_shutting_down = false;
    g_settling_polls = 0u;
    g_menu_dirty_count = 0u;
    if (!titlesInitialize(g_title_base, titleIdIsMountable, nsoClassifyFile)) {
        return false;
    }
    g_initialized = true;
    return true;
}

/* A registration that vanished without the mounter removing it was deleted
 * by the user from the Home Menu: hide the title so it stays away. */
static void hideDeletedTitles(void) {
    for (size_t i = g_entry_count; i > 0u; i--) {
        MountedEntry* entry = &g_entries[i - 1u];
        if (!entry->has_registration || entry->needs_repair ||
            registryCheckTitle(entry->title_id, &entry->registration) !=
                REGISTRY_TITLE_DELETED) {
            continue;
        }
        logLine("sync: 0x%016llx deleted from the console; hiding it",
                (unsigned long long)entry->title_id);
        titlesHide(entry->title_id);
        /* Clears the leftover record and contents, best effort. */
        (void)removeRegistration(entry->title_id, entry);
        removeEntryAt(i - 1u);
    }
}

void syncPoll(uint64_t now_ms) {
    if (!g_initialized || g_shutting_down) {
        return;
    }
    /* Attribution runs before persistence and reconciliation: a new or moved
     * association is mounted only after it reached ids.txt. If an external
     * ids.txt edit drops an unpersisted association on reload, that entry was
     * never registered in NCM, so there is nothing to clean up. */
    g_menu_dirty_count = 0u;
    hideDeletedTitles();
    titlesPoll(g_protected_ids, !g_new_ids_disabled);
    (void)titlesFlush();
    reconcileRemovals();
    reconcileAdditions(now_ms);
    if (g_menu_dirty_count > 0u) {
        registryRefreshMenu(g_menu_dirty_ids, g_menu_dirty_count);
    }
    if (!titlesHasUnsettledFiles()) {
        g_settling_polls = 0u;
    } else if (g_settling_polls <= SYNC_SETTLING_POLL_MAX) {
        g_settling_polls++;
    }
}

uint32_t syncPollDelayMs(void) {
    return g_settling_polls > 0u && g_settling_polls <= SYNC_SETTLING_POLL_MAX
               ? SYNC_SETTLING_POLL_DELAY_MS
               : SYNC_POLL_DELAY_MS;
}

void syncUnmountAll(void) {
    if (!g_initialized || g_shutting_down) {
        return;
    }
    g_shutting_down = true;
    const size_t initial = g_entry_count;
    size_t unmounted = 0;
    for (size_t i = g_entry_count; i > 0u; i--) {
        MountedEntry* entry = &g_entries[i - 1u];
        if (!entry->has_registration) {
            removeEntryAt(i - 1u);
            unmounted++;
            continue;
        }
        if (!retractTile(entry->title_id, entry)) {
            continue;
        }
        removeEntryAt(i - 1u);
        unmounted++;
    }
    logLine("sync: shutdown retracted %zu of %zu title(s)", unmounted,
            initial);
}

size_t syncMountedCount(void) {
    size_t count = 0;
    for (size_t i = 0; i < g_entry_count; i++) {
        if (g_entries[i].has_registration) {
            count++;
        }
    }
    return count;
}

bool syncMountedInfo(size_t index, uint64_t* out_title_id,
                     uint8_t* out_storage_id) {
    if (!out_title_id || !out_storage_id) {
        return false;
    }
    size_t seen = 0;
    for (size_t i = 0; i < g_entry_count; i++) {
        if (!g_entries[i].has_registration) {
            continue;
        }
        if (seen == index) {
            *out_title_id = g_entries[i].title_id;
            *out_storage_id = g_entries[i].registration.storage_id;
            return true;
        }
        seen++;
    }
    return false;
}

bool syncIsMounterTitle(uint64_t title_id) {
    return g_initialized && titleIdIsMountable(title_id);
}
