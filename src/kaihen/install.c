#include "install.h"

#include "donor_fetch.h"
#include "mounter/donor.h"
#include "mounter/nca.h"
#include "mounter/nro.h"
#include "mounter/nro_host_blob.h"
#include "mounter/nso.h"
#include "mounter/titles.h"
#include "sw2log.h"
#include "users.h"
#include "../shared/title_files.h"
#include "../shared/title_id.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__SWITCH__)
#include <switch.h>
#endif

#define INSTALL_TITLE_NAME_BYTES 0x200u
#define INSTALL_FILE_SIZE_UNKNOWN UINT64_MAX
#define INSTALL_SLOT_COUNT MOUNTER_TITLE_ID_COUNT

typedef struct {
    uint64_t title_id;
    bool tracked;
    bool has_registration;
    bool registered_here;
    bool needs_repair;
    bool has_file_stat;
    bool needs_user; /* As last built. Valid with has_file_stat. */
    RegisteredTitleInfo registration;
    uint64_t file_size;
    uint64_t file_mtime_sec;
    uint64_t file_mtime_nsec;
    unsigned failures;
    uint64_t retry_at_ms;
    uint64_t failed_size;
    uint64_t failed_mtime_sec;
    uint64_t failed_mtime_nsec;
} InstallEntry;

static const uint32_t g_retry_delays_ms[] = {5000u, 30000u, 300000u};

static DonorNpdm g_donor;
static uint64_t g_title_base;
static bool g_available;
static bool g_started;
static bool g_needs_user;
static InstallEntry g_entries[INSTALL_SLOT_COUNT];
static uint64_t g_menu_dirty_ids[INSTALL_SLOT_COUNT];
static size_t g_menu_dirty_count;
/* The NRO icon is copied here once per NCA build; kept static so the plugin's
 * main stack stays small. */
static uint8_t g_icon_buffer[NRO_MAX_ICON_BYTES];

#if defined(__SWITCH__)
static uint64_t nowMs(void) {
    return armTicksToNs(armGetSystemTick()) / 1000000ull;
}
#else
/* Host tests have no system tick. Advance a virtual clock so failure
 * backoff still behaves like the console. */
static uint64_t g_host_clock_ms;
static uint64_t nowMs(void) {
    g_host_clock_ms += 5000u;
    return g_host_clock_ms;
}
#endif

static uint64_t titleIdForSlot(unsigned slot) {
    return g_title_base + (uint64_t)slot * MOUNTER_TITLE_ID_STRIDE;
}

static void markMenuDirty(uint64_t title_id) {
    for (size_t i = 0; i < g_menu_dirty_count; i++) {
        if (g_menu_dirty_ids[i] == title_id) {
            return;
        }
    }
    if (g_menu_dirty_count < INSTALL_SLOT_COUNT) {
        g_menu_dirty_ids[g_menu_dirty_count++] = title_id;
    }
}

static bool configureDonor(DonorNpdm* donor) {
    if (!donor || !donor->has_code_info ||
        !npdmIsDonorApplication(&donor->info)) {
        logLine("install: donor %s is not a usable Application NPDM",
                donor && donor->path[0] ? donor->path : "(none)");
        return false;
    }
    if (!donorNormalizeHost(donor)) {
        logLine("install: donor %s host id 0x%016llx cannot leave the "
                "mounter range",
                donor->path[0] ? donor->path : "(none)",
                (unsigned long long)donor->info.host_program_id);
        return false;
    }
    const uint64_t base = donorTitleBase(donor);
    if (base == 0u) {
        logLine("install: donor range has no title ids");
        return false;
    }
    g_title_base = base;
    for (unsigned slot = 0; slot < INSTALL_SLOT_COUNT; slot++) {
        g_entries[slot].title_id = titleIdForSlot(slot);
    }
    g_available = true;
    logLine("install: donor %s base=0x%016llx", donor->path,
            (unsigned long long)g_title_base);
    return true;
}

/* Once saved, the donor outlives the game or file it came from. */
static void saveDonor(const char* sd_root) {
    if (!donorWriteSd(sd_root, &g_donor)) {
        logLine("install: could not save donor.npdm to SD");
        return;
    }
#if defined(__SWITCH__)
    const Result commit = fsdevCommitDevice("sdmc");
    if (R_FAILED(commit)) {
        logLine("install: donor SD commit failed: 0x%x", (unsigned)commit);
    }
#endif
}

bool installStart(const char* sd_root) {
    memset(&g_donor, 0, sizeof(g_donor));
    memset(g_entries, 0, sizeof(g_entries));
    g_menu_dirty_count = 0;
    g_title_base = 0;
    g_available = false;
    g_started = true;
    if (!sd_root || !*sd_root) {
        logLine("install: no SD root");
        return false;
    }
    const bool cached = donorLoadCached(sd_root, &g_donor);
    if (!cached && !donorScan(sd_root, &g_donor)) {
        /* The installed-title search runs after the FS patches are ready, so
         * it can recover a donor from an existing Switch 2 title or tile. */
        logLine("install: no cached Switch 2 donor; waiting for the "
                "installed-title search");
        return false;
    }
    if (!configureDonor(&g_donor)) {
        memset(&g_donor, 0, sizeof(g_donor));
        return false;
    }
    if (!cached) {
        saveDonor(sd_root);
    }
    return true;
}

bool installDonorOnSd(const char* sd_root) {
    return g_available || donorScan(sd_root, &g_donor);
}

bool installAcquire(const char* sd_root) {
    if (g_available) {
        return true;
    }
    if (!sd_root || !*sd_root) {
        logLine("install: no SD root; cannot save a fetched donor");
        return false;
    }
    if (!donorFetchInstalled(&g_donor)) {
        memset(&g_donor, 0, sizeof(g_donor));
        logLine("install: no installed Switch 2 donor and no usable donor "
                "on SD");
        return false;
    }
    if (!configureDonor(&g_donor)) {
        memset(&g_donor, 0, sizeof(g_donor));
        return false;
    }
    saveDonor(sd_root);
    g_started = true;
    return true;
}

bool installAvailable(void) {
    return g_available;
}

uint64_t installTitleBase(void) {
    return g_title_base;
}

bool installAllowsTitleId(uint64_t title_id) {
    return g_available && titleIdIndexFor(g_title_base, title_id) >= 0 &&
           donorAllowsTitleId(&g_donor, title_id);
}

/* Sys-module NSOs are excluded from the catalog (kaiHEN has no TCP loader for
 * them), so every present NRO and application NSO becomes an installed tile. */
static bool entryWanted(const TitleEntry* entry) {
    return entry && entry->has_title_id && entry->title_id_persisted &&
           !entry->hidden &&
           (!entry->is_nso || entry->nso_kind == NSO_KIND_APPLICATION);
}

static void markRemoved(InstallEntry* entry, uint64_t title_id) {
    entry->has_registration = false;
    entry->registered_here = false;
    entry->needs_repair = false;
    markMenuDirty(title_id);
}

static bool removeRegistration(uint64_t title_id, InstallEntry* entry) {
    char err[256];
    if (!registryRemoveTitle(title_id, &entry->registration, err,
                             sizeof(err))) {
        logLine("install: removal of 0x%016llx failed: %s",
                (unsigned long long)title_id, err);
        return false;
    }
    markRemoved(entry, title_id);
    logLine("install: removed 0x%016llx", (unsigned long long)title_id);
    return true;
}

static bool retractTile(uint64_t title_id, InstallEntry* entry) {
    char err[256];
    if (!registryRetractTile(title_id, err, sizeof(err))) {
        logLine("install: retract of 0x%016llx failed: %s",
                (unsigned long long)title_id, err);
        return false;
    }
    entry->has_registration = false;
    entry->registered_here = false;
    markMenuDirty(title_id);
    logLine("install: retracted 0x%016llx (contents kept)",
            (unsigned long long)title_id);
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

static void rememberFileStat(InstallEntry* entry, const TitleEntry* current) {
    entry->file_size = current->size;
    entry->file_mtime_sec = current->mtime_sec;
    entry->file_mtime_nsec = current->mtime_nsec;
    entry->has_file_stat = true;
    entry->needs_user = g_needs_user;
}

static void rememberRegistration(InstallEntry* entry,
                                 const RegisteredTitleInfo* registration,
                                 const TitleEntry* current) {
    entry->registration = *registration;
    entry->has_registration = true;
    entry->registered_here = true;
    entry->needs_repair = false;
    rememberFileStat(entry, current);
    markMenuDirty(entry->title_id);
}

static bool buildEntrySet(uint64_t title_id, const TitleEntry* current,
                          NcaTitleSet* out_set,
                          char name[INSTALL_TITLE_NAME_BYTES]) {
    char full_path[NRO_TITLE_FS_PATH_MAX];
    if (!titlePathToFs(current->path, full_path, sizeof(full_path))) {
        logLine("install: path too long for %s", current->path);
        return false;
    }

    char stem[NRO_TITLE_PATH_MAX];
    if (current->is_nso) {
        titlePathNsoName(current->path, stem);
    } else {
        titlePathStem(current->path, stem);
    }
    const char* fallback_name = stem[0] != '\0' ? stem : "Homebrew";

    NcaTitleInput input;
    memset(&input, 0, sizeof(input));
    uint8_t* nso_bytes = NULL;
    const char* title_name = fallback_name;
    const char* author = "Homebrew";
    const char* version = "1.0.0";

    if (current->is_nso) {
        size_t nso_size = 0;
        if (!nsoReadFile(full_path, &nso_bytes, &nso_size)) {
            logLine("install: cannot read NSO0 image from %s", current->path);
            return false;
        }
        titlesSetIdentity(title_id, fallback_name, "");
        input.main_nso = nso_bytes;
        input.main_nso_len = nso_size;
    } else {
        /* The NRO host maps the target NRO through ldr:ro, so the donor must
         * declare that service in its SAC. */
        if (!g_donor.info.has_ro_service) {
            logLine("install: donor lacks ldr:ro; cannot mount NRO %s",
                    current->path);
            return false;
        }
        NroMeta meta;
        if (!nroReadFile(full_path, &meta, g_icon_buffer,
                         sizeof(g_icon_buffer))) {
            logLine("install: cannot read NRO metadata from %s",
                    current->path);
            return false;
        }
        if (meta.has_name && meta.name[0] != '\0') {
            title_name = meta.name;
            author = meta.author;
            version = meta.version;
            titlesSetIdentity(title_id, meta.name, meta.author);
        } else {
            titlesSetIdentity(title_id, fallback_name, "");
        }
        input.main_nso = nro_host_nso_start;
        input.main_nso_len = (size_t)(nro_host_nso_end - nro_host_nso_start);
        input.icon_jpeg = meta.has_icon ? g_icon_buffer : NULL;
        input.icon_jpeg_len = meta.has_icon ? meta.icon_size : 0u;
    }

    input.donor_npdm = g_donor.npdm;
    input.donor_npdm_len = g_donor.npdm_size;
    input.donor_code_info = g_donor.code_info;
    input.donor_code_info_len = NCA_CODE_INFO_BYTES;
    input.title_id = title_id;
    input.name = title_name;
    input.author = author;
    input.version = version;
    input.needs_user = g_needs_user;
    snprintf(name, INSTALL_TITLE_NAME_BYTES, "%s", title_name);

    char err[256];
    const bool built = ncaBuildTitleSet(&input, out_set, err, sizeof(err));
    free(nso_bytes);
    if (!built) {
        logLine("install: NCA build for 0x%016llx failed: %s",
                (unsigned long long)title_id, err);
        return false;
    }
    return true;
}

static bool rebuildEntry(InstallEntry* entry, const TitleEntry* current) {
    NcaTitleSet set;
    char name[INSTALL_TITLE_NAME_BYTES];
    if (!buildEntrySet(entry->title_id, current, &set, name)) {
        return false;
    }
    char err[256];
    if (entry->has_registration &&
        registrationMatchesSet(&entry->registration, &set)) {
        if (entry->registered_here) {
            ncaTitleSetFree(&set);
            rememberFileStat(entry, current);
            logLine("install: 0x%016llx file changed, tile kept",
                    (unsigned long long)entry->title_id);
            return true;
        }
        logLine("install: 0x%016llx %s", (unsigned long long)entry->title_id,
                entry->needs_repair ? "repairing" : "unchanged");
        RegisteredTitleInfo registration;
        const bool ok = registryRegisterTitle(entry->title_id, &set,
                                              &registration, err,
                                              sizeof(err));
        ncaTitleSetFree(&set);
        if (!ok) {
            logLine("install: registration of 0x%016llx failed: %s",
                    (unsigned long long)entry->title_id, err);
            return false;
        }
        rememberRegistration(entry, &registration, current);
        return true;
    }
    if (entry->has_registration) {
        logLine("install: replacing 0x%016llx (content changed)",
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
        logLine("install: registration of 0x%016llx failed: %s",
                (unsigned long long)entry->title_id, err);
        return false;
    }
    rememberRegistration(entry, &registration, current);
    logLine("install: mounted 0x%016llx \"%s\" (storage %u)",
            (unsigned long long)entry->title_id, name,
            (unsigned)registration.storage_id);
    return true;
}

static bool statChanged(const InstallEntry* entry, const TitleEntry* current) {
    return !entry->has_file_stat || entry->file_size != current->size ||
           entry->file_mtime_sec != current->mtime_sec ||
           entry->file_mtime_nsec != current->mtime_nsec;
}

/* With a single profile, HOME passes the user on without a question, so there is
 * nothing to bypass. On an error, the last known answer stays, so that a bad
 * read does not reinstall every tile. */
static void readNeedsUser(void) {
    static bool asked;
    static bool single;
    if (access(MOUNTER_ASK_USER_PATH, F_OK) == 0) {
        asked = true;
    } else if (errno == ENOENT) {
        asked = false;
    }
    (void)usersReadSingle(&single);
    const bool needs_user = asked || single;
    if (needs_user != g_needs_user) {
        logLine("install: user selection %s",
                !needs_user ? "bypassed" : asked ? "kept" : "kept (single profile)");
        g_needs_user = needs_user;
    }
}

/* Replacing a tile deletes its contents, so a running one only takes the new
 * setting once it is closed. */
static bool settingChanged(const InstallEntry* entry, uint64_t running_id) {
    return entry->has_registration && entry->has_file_stat &&
           entry->needs_user != g_needs_user && entry->title_id != running_id;
}

bool installReadSettings(uint64_t running_id) {
    readNeedsUser();
    for (unsigned slot = 0; slot < INSTALL_SLOT_COUNT; slot++) {
        /* A failed tile waits for its next attempt. */
        if (g_entries[slot].failures == 0u &&
            settingChanged(&g_entries[slot], running_id)) {
            return true;
        }
    }
    return false;
}

static bool failedStatChanged(const InstallEntry* entry,
                              const TitleEntry* current) {
    return entry->failed_size != current->size ||
           entry->failed_mtime_sec != current->mtime_sec ||
           entry->failed_mtime_nsec != current->mtime_nsec;
}

static void tryRebuildEntry(InstallEntry* entry, const TitleEntry* current,
                            uint64_t now) {
    if (entry->failures > 0u && failedStatChanged(entry, current)) {
        entry->failures = 0u;
    }
    if (entry->failures > 0u && now < entry->retry_at_ms) {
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
    entry->retry_at_ms = now + delay_ms;
    entry->failed_size = current->size;
    entry->failed_mtime_sec = current->mtime_sec;
    entry->failed_mtime_nsec = current->mtime_nsec;
    logLine("install: next attempt for 0x%016llx in %us",
            (unsigned long long)entry->title_id,
            (unsigned)(delay_ms / 1000u));
}

static void hideDeletedTitles(const MounterTitleRecord* const installed[],
                              uint64_t running_id) {
    for (unsigned slot = 0; slot < INSTALL_SLOT_COUNT; slot++) {
        InstallEntry* entry = &g_entries[slot];
        if (!entry->has_registration || installed[slot] ||
            entry->title_id == running_id) {
            continue;
        }
        const uint64_t title_id = titleIdForSlot(slot);
        if (registryCheckTitle(title_id, &entry->registration) !=
            REGISTRY_TITLE_DELETED) {
            continue;
        }
        logLine("install: 0x%016llx deleted from the console; hiding it",
                (unsigned long long)title_id);
        titlesHide(title_id);
        char err[256];
        (void)registryRemoveTitle(title_id, &entry->registration, err,
                                  sizeof(err));
        entry->has_registration = false;
        entry->registered_here = false;
        entry->needs_repair = false;
        entry->tracked = false;
    }
}

static void adoptInstalled(const MounterTitleRecord* const installed[]) {
    for (unsigned slot = 0; slot < INSTALL_SLOT_COUNT; slot++) {
        const MounterTitleRecord* record = installed[slot];
        if (!record) {
            continue;
        }
        const uint64_t title_id = titleIdForSlot(slot);
        InstallEntry* entry = &g_entries[slot];
        if (entry->has_registration ||
            (!titlesHasNsoBinding(title_id) && !titlesHasNroBinding(title_id))) {
            continue;
        }
        entry->has_registration = true;
        entry->registered_here = false;
        entry->registration = record->info;
        entry->needs_repair =
            registryCheckTitle(title_id, &entry->registration) ==
            REGISTRY_TITLE_DELETED;
        entry->has_file_stat = false;
        entry->file_size = INSTALL_FILE_SIZE_UNKNOWN;
        entry->tracked = true;
        logLine("install: adopted 0x%016llx (storage %u%s)",
                (unsigned long long)title_id,
                (unsigned)entry->registration.storage_id,
                entry->needs_repair ? ", contents missing" : "");
    }
}

bool installPoll(uint64_t running_id,
                 const MounterTitleRecord* const installed[]) {
    if (!g_started || !g_available || !installed) {
        return false;
    }
    const uint64_t now = nowMs();
    g_menu_dirty_count = 0;
    hideDeletedTitles(installed, running_id);
    adoptInstalled(installed);

    static const TitleEntry* by_slot[INSTALL_SLOT_COUNT];
    memset(by_slot, 0, sizeof(by_slot));
    const TitleEntry* entries = titlesEntries();
    const size_t count = titlesCount();
    for (size_t i = 0; i < count; i++) {
        const TitleEntry* current = &entries[i];
        const int slot = titleIdIndexFor(g_title_base, current->title_id);
        if (!current->has_title_id || slot < 0) {
            continue;
        }
        by_slot[slot] = current;
        if (current->state != TITLE_ENTRY_PRESENT || !entryWanted(current)) {
            continue;
        }
        InstallEntry* entry = &g_entries[slot];
        entry->tracked = true;
        if (entry->has_registration && !entry->needs_repair &&
            !statChanged(entry, current) &&
            !settingChanged(entry, running_id)) {
            continue;
        }
        tryRebuildEntry(entry, current, now);
    }

    for (unsigned slot = 0; slot < INSTALL_SLOT_COUNT; slot++) {
        InstallEntry* entry = &g_entries[slot];
        if (!entry->tracked && !entry->has_registration) {
            continue;
        }
        const uint64_t title_id = titleIdForSlot(slot);
        const TitleEntry* current = by_slot[slot];
        const bool wanted = entryWanted(current) &&
                            current->state == TITLE_ENTRY_PRESENT;
        const bool unknown = current && !current->hidden &&
                             current->state == TITLE_ENTRY_UNKNOWN;
        if (wanted || unknown || title_id == running_id) {
            continue;
        }
        if (!entry->has_registration) {
            entry->tracked = false;
            continue;
        }
        logLine("install: removing orphan 0x%016llx",
                (unsigned long long)title_id);
        if (removeRegistration(title_id, entry)) {
            entry->tracked = false;
        }
    }

    if (g_menu_dirty_count > 0u) {
        registryRefreshMenu(g_menu_dirty_ids, g_menu_dirty_count);
    }
    return g_menu_dirty_count != 0;
}

void installStop(uint64_t running_id) {
    if (!g_started) {
        return;
    }
    g_menu_dirty_count = 0;
    for (unsigned slot = INSTALL_SLOT_COUNT; slot > 0u; slot--) {
        InstallEntry* entry = &g_entries[slot - 1u];
        const uint64_t title_id = titleIdForSlot(slot - 1u);
        if (!entry->has_registration || !entry->registered_here ||
            title_id == running_id) {
            continue;
        }
        (void)retractTile(title_id, entry);
    }
    if (g_menu_dirty_count > 0u) {
        registryRefreshMenu(g_menu_dirty_ids, g_menu_dirty_count);
    }
    g_started = false;
    g_available = false;
    g_title_base = 0;
}
