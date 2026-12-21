#include "sync.h"

#include "log.h"
#include "nca.h"
#include "nro.h"
#include "nso.h"
#include "registry.h"
#include "stub_blob.h"
#include "../shared/nro_path.h"
#include "../shared/title_id.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define SYNC_NAME_BYTES 256u
#define SYNC_TITLE_NAME_BYTES 0x200u
#define SYNC_FALLBACK_NAME_BYTES 64u
#define SYNC_ICON_BYTES NRO_MAX_ICON_BYTES
#define SYNC_FILE_SIZE_UNKNOWN UINT64_MAX

typedef struct {
    char name[SYNC_NAME_BYTES];
    char fallback_name[SYNC_FALLBACK_NAME_BYTES];
    uint64_t size;
    uint64_t title_id;
    bool has_title_id;
    bool is_nso;
} CurrentFile;

typedef struct {
    uint64_t title_id;
    uint64_t file_size;
    bool has_registration;
    RegisteredTitleInfo registration;
} MountedEntry;

static DonorNpdm g_donor;
static uint64_t g_title_base;
static bool g_initialized;
static MountedEntry g_entries[NRO_MOUNTER_TITLE_ID_COUNT];
static MounterTitleRecord g_installed[NRO_MOUNTER_TITLE_ID_COUNT * 2u];
static size_t g_entry_count;
static CurrentFile g_current[NRO_MOUNTER_TITLE_ID_COUNT];
static size_t g_current_count;
static uint8_t g_icon_buffer[SYNC_ICON_BYTES];
static bool g_shutting_down;

static bool inSdCard(const char* path) {
    char full[NRO_MOUNTER_PATH_CAP + SYNC_NAME_BYTES];
    const int written = snprintf(full, sizeof(full), NRO_MOUNTER_DIR "/%s",
                                 path);
    if (written <= 0 || (size_t)written >= sizeof(full)) {
        return false;
    }
    struct stat info;
    return stat(full, &info) == 0 && S_ISREG(info.st_mode);
}

static uint64_t fileSizeAt(const char* name) {
    char full[NRO_MOUNTER_PATH_CAP + SYNC_NAME_BYTES];
    const int written = snprintf(full, sizeof(full), NRO_MOUNTER_DIR "/%s",
                                 name);
    if (written <= 0 || (size_t)written >= sizeof(full)) {
        return 0;
    }
    struct stat info;
    if (stat(full, &info) != 0 || !S_ISREG(info.st_mode)) {
        return 0;
    }
    return (uint64_t)info.st_size;
}

static bool fullPathForName(const char* name, char* out, size_t cap) {
    const int written = snprintf(out, cap, NRO_MOUNTER_DIR "/%s", name);
    return written > 0 && (size_t)written < cap;
}

static void fallbackStem(const char* name, char* out, size_t cap) {
    uint64_t parsed = 0;
    if (nroFileNameToTitleId(name, &parsed) ||
        nsoFileNameToTitleId(name, &parsed)) {
        snprintf(out, cap, "Homebrew");
        return;
    }
    size_t length = strlen(name);
    if (length > 4u &&
        (nroFileNameEndsWithNro(name) || nroFileNameEndsWithNso(name))) {
        length -= 4u;
    }
    if (length >= cap) {
        length = cap - 1u;
    }
    memcpy(out, name, length);
    out[length] = '\0';
    for (size_t i = 0; i < length; i++) {
        if ((unsigned char)out[i] < 0x20u) {
            out[i] = '_';
        }
    }
    if (length == 0u) {
        snprintf(out, cap, "Homebrew");
    }
}

static bool titleIdIsMountable(uint64_t title_id) {
    if (title_id < g_title_base) {
        return false;
    }
    const uint64_t delta = title_id - g_title_base;
    if ((delta % NRO_MOUNTER_TITLE_ID_STRIDE) != 0u) {
        return false;
    }
    const uint64_t index = delta / NRO_MOUNTER_TITLE_ID_STRIDE;
    return index < NRO_MOUNTER_TITLE_ID_COUNT &&
           donorAllowsTitleId(&g_donor, title_id);
}

static int compareCurrentFile(const void* left, const void* right) {
    const CurrentFile* a = (const CurrentFile*)left;
    const CurrentFile* b = (const CurrentFile*)right;
    return strcmp(a->name, b->name);
}

static bool collectDirectory(void) {
    g_current_count = 0;
    DIR* directory = opendir(NRO_MOUNTER_DIR);
    if (!directory) {
        return false;
    }
    struct dirent* entry;
    while ((entry = readdir(directory)) != NULL) {
        if (entry->d_name[0] == '.') {
            continue;
        }
        if (g_current_count >= NRO_MOUNTER_TITLE_ID_COUNT) {
            logLine("sync: too many files in %s; extras ignored",
                    NRO_MOUNTER_DIR);
            break;
        }
        const bool is_nso = nroFileNameEndsWithNso(entry->d_name);
        if ((!is_nso && !nroFileNameEndsWithNro(entry->d_name)) ||
            strlen(entry->d_name) >= SYNC_NAME_BYTES) {
            continue;
        }
        if (!inSdCard(entry->d_name)) {
            continue;
        }
        CurrentFile* current = &g_current[g_current_count];
        memset(current, 0, sizeof(*current));
        strcpy(current->name, entry->d_name);
        current->size = fileSizeAt(entry->d_name);
        current->is_nso = is_nso;
        const bool has_title_id =
            is_nso ? nsoFileNameToTitleId(entry->d_name, &current->title_id)
                   : nroFileNameToTitleId(entry->d_name, &current->title_id);
        current->has_title_id =
            has_title_id && titleIdIsMountable(current->title_id);
        fallbackStem(entry->d_name, current->fallback_name,
                     sizeof(current->fallback_name));
        g_current_count++;
    }
    closedir(directory);
    if (g_current_count > 1u) {
        qsort(g_current, g_current_count, sizeof(g_current[0]),
              compareCurrentFile);
    }
    return true;
}

static bool entryUsedTitleId(uint64_t title_id) {
    for (size_t i = 0; i < g_entry_count; i++) {
        if (g_entries[i].title_id == title_id) {
            return true;
        }
    }
    return false;
}

static bool currentUsedTitleId(uint64_t title_id, size_t before_index) {
    for (size_t i = 0; i < g_current_count; i++) {
        if (i != before_index && g_current[i].has_title_id &&
            g_current[i].title_id == title_id) {
            return true;
        }
    }
    return false;
}

/* Renames an unnumbered NRO or NSO to <title-id>.<ext>. The stub needs the
 * NRO name to match its program id; NSOs keep the name for stable title ids
 * and display fallbacks. */
static void assignTitleIds(void) {
    const uint64_t range_end =
        g_title_base +
        (uint64_t)NRO_MOUNTER_TITLE_ID_COUNT * NRO_MOUNTER_TITLE_ID_STRIDE;
    for (size_t i = 0; i < g_current_count; i++) {
        CurrentFile* current = &g_current[i];
        if (current->has_title_id) {
            continue;
        }
        uint64_t parsed_id = 0;
        const bool has_preassigned =
            current->is_nso
                ? nsoFileNameToTitleId(current->name, &parsed_id)
                : nroFileNameToTitleId(current->name, &parsed_id);
        /* Pre-0x2000 names inside the mounter's range are treated as
         * unnumbered so they get a fresh stride-aligned id and rename. */
        const bool legacy_id =
            has_preassigned && parsed_id >= g_title_base &&
            parsed_id < range_end &&
            (parsed_id % NRO_MOUNTER_TITLE_ID_STRIDE) != 0u;
        if (has_preassigned && !legacy_id) {
            current->title_id = parsed_id;
            current->has_title_id = false;
            logLine("sync: %s has a title id outside the donor range; skipped",
                    current->name);
            continue;
        }
        if (legacy_id) {
            current->title_id = parsed_id;
        }

        bool assigned = false;
        for (unsigned index = 0; index < NRO_MOUNTER_TITLE_ID_COUNT;
             index++) {
            const uint64_t title_id =
                titleIdForIndex(g_title_base, index);
            if (!donorAllowsTitleId(&g_donor, title_id) ||
                entryUsedTitleId(title_id) ||
                currentUsedTitleId(title_id, i)) {
                continue;
            }
            char new_name[SYNC_NAME_BYTES];
            char hex[17];
            titleIdFormat(title_id, hex);
            snprintf(new_name, sizeof(new_name), "%s.%s", hex,
                     current->is_nso ? "nso" : "nro");
            char old_path[NRO_MOUNTER_PATH_CAP + SYNC_NAME_BYTES];
            char new_path[NRO_MOUNTER_PATH_CAP + SYNC_NAME_BYTES];
            if (!fullPathForName(current->name, old_path,
                                 sizeof(old_path)) ||
                !fullPathForName(new_name, new_path,
                                 sizeof(new_path))) {
                continue;
            }
            if (rename(old_path, new_path) != 0) {
                logLine("sync: cannot rename %s to %s", current->name,
                        new_name);
                continue;
            }
            if (legacy_id) {
                logLine("sync: %s uses a pre-0x2000 title id; renamed to %s",
                        current->name, new_name);
            } else {
                logLine("sync: %s -> %s", current->name, new_name);
            }
            current->title_id = title_id;
            current->has_title_id = true;
            current->size = fileSizeAt(new_name);
            /* Keep the original stem for the NACP fallback, but the file
             * name must now match the assigned title id. */
            strcpy(current->name, new_name);
            assigned = true;
            break;
        }
        if (!assigned) {
            logLine("sync: no free title id for %s", current->name);
        }
    }
}

static CurrentFile* findCurrent(uint64_t title_id) {
    for (size_t i = 0; i < g_current_count; i++) {
        if (g_current[i].has_title_id &&
            g_current[i].title_id == title_id) {
            return &g_current[i];
        }
    }
    return NULL;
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
    logLine("sync: removed 0x%016llx", (unsigned long long)title_id);
    return true;
}

static void reconcileRemovals(void) {
    for (size_t i = g_entry_count; i > 0u; i--) {
        MountedEntry* entry = &g_entries[i - 1u];
        if (findCurrent(entry->title_id)) {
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
                          const CurrentFile* current, NcaTitleSet* out_set,
                          char out_name[SYNC_TITLE_NAME_BYTES]) {
    char full_path[NRO_MOUNTER_PATH_CAP + SYNC_NAME_BYTES];
    if (!fullPathForName(current->name, full_path, sizeof(full_path))) {
        return false;
    }

    NroMeta meta;
    NcaTitleInput input;
    memset(&input, 0, sizeof(input));
    uint8_t* nso_bytes = NULL;
    const char* name = current->fallback_name;
    if (current->is_nso) {
        size_t nso_size = 0;
        if (!nsoReadFile(full_path, &nso_bytes, &nso_size)) {
            logLine("sync: cannot read NSO0 image from %s", current->name);
            return false;
        }
        if (name[0] == '\0') {
            name = "Homebrew";
        }
        input.main_nso = nso_bytes;
        input.main_nso_len = nso_size;
        input.author = "Homebrew";
        input.version = "1.0.0";
    } else {
        if (!g_donor.info.has_ro_service) {
            logLine("sync: donor lacks ldr:ro; cannot mount NRO %s",
                    current->name);
            return false;
        }
        if (!nroReadFile(full_path, &meta, g_icon_buffer,
                         sizeof(g_icon_buffer))) {
            logLine("sync: cannot read NRO metadata from %s", current->name);
            return false;
        }
        if (meta.has_name) {
            name = meta.name;
        }
        if (name[0] == '\0') {
            name = "Homebrew";
        }
        input.main_nso = stub_nso_start;
        input.main_nso_len = (size_t)(stub_nso_end - stub_nso_start);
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

/* Builds the NCA set for the current file, then either re-registers an
 * identical set in place, or replaces a changed registration. An adopted
 * entry with unknown size goes through here so its ids can be compared. */
static bool rebuildEntry(MountedEntry* entry, const CurrentFile* current) {
    NcaTitleSet set;
    char name[SYNC_TITLE_NAME_BYTES];
    if (!buildEntrySet(entry, current, &set, name)) {
        return false;
    }
    char err[256];
    if (entry->has_registration &&
        registrationMatchesSet(&entry->registration, &set)) {
        logLine("sync: 0x%016llx unchanged",
                (unsigned long long)entry->title_id);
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
        entry->registration = registration;
        entry->has_registration = true;
        entry->file_size = current->size;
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
    entry->registration = registration;
    entry->has_registration = true;
    entry->file_size = current->size;
    logLine("sync: mounted 0x%016llx \"%s\" (storage %u)",
            (unsigned long long)entry->title_id, name,
            (unsigned)registration.storage_id);
    return true;
}

static bool reconcileAdditions(void) {
    for (size_t i = 0; i < g_current_count; i++) {
        CurrentFile* current = &g_current[i];
        if (!current->has_title_id) {
            continue;
        }
        MountedEntry* entry = findEntry(current->title_id, NULL);
        if (!entry) {
            if (g_entry_count >= NRO_MOUNTER_TITLE_ID_COUNT) {
                logLine("sync: too many mounted titles; %s ignored",
                        current->name);
                continue;
            }
            entry = &g_entries[g_entry_count++];
            memset(entry, 0, sizeof(*entry));
            entry->title_id = current->title_id;
            entry->file_size = SYNC_FILE_SIZE_UNKNOWN;
            entry->has_registration = false;
            (void)rebuildEntry(entry, current);
            continue;
        }
        if (entry->has_registration && entry->file_size == current->size) {
            continue;
        }
        (void)rebuildEntry(entry, current);
    }
    return true;
}

void syncAdoptInstalled(void) {
    if (!g_initialized || g_shutting_down) {
        return;
    }
    const uint64_t id_min = g_title_base;
    const uint64_t id_max =
        g_title_base +
        (uint64_t)NRO_MOUNTER_TITLE_ID_COUNT * NRO_MOUNTER_TITLE_ID_STRIDE;
    const size_t capacity = sizeof(g_installed) / sizeof(g_installed[0]);
    const size_t found =
        registryListMounterTitles(id_min, id_max, g_installed, capacity);
    for (size_t i = 0; i < found; i++) {
        const MounterTitleRecord* record = &g_installed[i];
        if (record->title_id < id_min || record->title_id >= id_max) {
            logLine("sync: ignoring 0x%016llx outside the title range",
                    (unsigned long long)record->title_id);
            continue;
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
        if (g_entry_count >= NRO_MOUNTER_TITLE_ID_COUNT) {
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
        logLine("sync: adopted 0x%016llx (storage %u)",
                (unsigned long long)entry->title_id,
                (unsigned)entry->registration.storage_id);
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
    g_entry_count = 0;
    memset(g_entries, 0, sizeof(g_entries));
    g_shutting_down = false;
    g_initialized = true;
    return true;
}

void syncPoll(void) {
    if (!g_initialized || g_shutting_down) {
        return;
    }
    static bool directory_error_logged;
    if (!collectDirectory()) {
        if (!directory_error_logged) {
            logLine("sync: cannot list %s", NRO_MOUNTER_DIR);
            directory_error_logged = true;
        }
        return;
    }
    directory_error_logged = false;
    assignTitleIds();
    reconcileRemovals();
    reconcileAdditions();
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
        if (!removeRegistration(entry->title_id, entry)) {
            continue;
        }
        removeEntryAt(i - 1u);
        unmounted++;
    }
    logLine("sync: shutdown unmounted %zu of %zu title(s)", unmounted,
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
