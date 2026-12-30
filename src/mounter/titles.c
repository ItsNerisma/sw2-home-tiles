#define _POSIX_C_SOURCE 200809L

#include "titles.h"

#include "sw2log.h"
#include "nro.h"
#include "../shared/title_id.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__SWITCH__)
#include <switch.h>
#endif

#define TITLES_PROBLEM_MAX 512u
#define TITLES_MESSAGE_BYTES 384u
#define IDS_HEADER \
    "# Managed by sw2-home-tiles. Edit a path on its line to force that " \
    "title id.\n"

typedef enum {
    IDS_SOURCE_MISSING = 0,
    IDS_SOURCE_IDS,
    IDS_SOURCE_TMP,
} IdsSource;

typedef struct {
    bool valid;
    uint64_t size;
    uint64_t mtime_sec;
    uint64_t mtime_nsec;
} FileStamp;

static bool (*g_allows_id)(uint64_t);
static NsoKind (*g_classify_nso)(const char*);
static bool g_scan_complete;
static uint64_t g_title_base;
static TitleEntry g_entries[MOUNTER_TITLE_ID_COUNT];
static size_t g_entry_count;
static uint64_t g_path_revision;
/* Candidate buffers keep the previous state intact until a complete read
 * succeeds; they are static because they are too large for the stack. */
static TitleEntry g_candidate_entries[MOUNTER_TITLE_ID_COUNT];
static size_t g_candidate_entry_count;
static TitleIdRecord g_ids[MOUNTER_TITLE_ID_COUNT];
static bool g_id_present[MOUNTER_TITLE_ID_COUNT];
static bool g_id_persisted[MOUNTER_TITLE_ID_COUNT];
static TitleIdRecord g_candidate_ids[MOUNTER_TITLE_ID_COUNT];
static bool g_candidate_id_present[MOUNTER_TITLE_ID_COUNT];
static bool g_ids_dirty;
static bool g_ids_reliable;
static bool g_ids_recovery_pending;
static IdsSource g_ids_source = IDS_SOURCE_MISSING;
static FileStamp g_ids_stamp;
static bool g_hidden[MOUNTER_TITLE_ID_COUNT];
static bool g_hide_failed[MOUNTER_TITLE_ID_COUNT];
static bool g_titles_startup;
static bool g_unsettled_files;
static bool g_ids_write_error_reported;

static uint64_t g_prev_problems[TITLES_PROBLEM_MAX];
static size_t g_prev_problem_count;
static uint64_t g_next_problems[TITLES_PROBLEM_MAX];
static size_t g_next_problem_count;

static uint64_t hashText(const char* text) {
    uint64_t hash = 1469598103934665603ull;
    for (; *text != '\0'; text++) {
        hash ^= (uint8_t)*text;
        hash *= 1099511628211ull;
    }
    return hash;
}

static bool hashIn(const uint64_t* hashes, size_t count, uint64_t hash) {
    for (size_t i = 0; i < count; i++) {
        if (hashes[i] == hash) {
            return true;
        }
    }
    return false;
}

static void reportProblem(const char* format, ...) {
    char message[TITLES_MESSAGE_BYTES];
    va_list args;
    va_start(args, format);
    const int written = vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    if (written <= 0) {
        return;
    }
    const uint64_t hash = hashText(message);
    const bool already_next =
        hashIn(g_next_problems, g_next_problem_count, hash);
    if (!already_next && g_next_problem_count < TITLES_PROBLEM_MAX) {
        g_next_problems[g_next_problem_count++] = hash;
    }
    if (already_next ||
        hashIn(g_prev_problems, g_prev_problem_count, hash)) {
        return;
    }
    logLine("sync: %s", message);
}

static void finishProblems(void) {
    memcpy(g_prev_problems, g_next_problems,
           g_next_problem_count * sizeof(g_prev_problems[0]));
    g_prev_problem_count = g_next_problem_count;
    g_next_problem_count = 0u;
}

static void reportWriteError(const char* format, ...) {
    if (g_ids_write_error_reported) {
        return;
    }
    g_ids_write_error_reported = true;
    char message[TITLES_MESSAGE_BYTES];
    va_list args;
    va_start(args, format);
    const int written = vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    if (written > 0) {
        logLine("%s", message);
    }
}

static void stampFromStat(const struct stat* info, FileStamp* out) {
    out->valid = true;
    out->size = (uint64_t)info->st_size;
    out->mtime_sec = (uint64_t)info->st_mtim.tv_sec;
    out->mtime_nsec = (uint64_t)info->st_mtim.tv_nsec;
}

static bool statAnyPath(const char* path, FileStamp* out) {
    struct stat info;
    if (stat(path, &info) != 0) {
        out->valid = false;
        return false;
    }
    stampFromStat(&info, out);
    return true;
}

static bool stampForFile(FILE* file, FileStamp* out) {
    const int fd = fileno(file);
    struct stat info;
    if (fd < 0 || fstat(fd, &info) != 0) {
        out->valid = false;
        return false;
    }
    stampFromStat(&info, out);
    return true;
}

static bool stampsEqual(const FileStamp* left, const FileStamp* right) {
    return left->valid && right->valid && left->size == right->size &&
           left->mtime_sec == right->mtime_sec &&
           left->mtime_nsec == right->mtime_nsec;
}

static bool idsChangesAllowed(void) {
    return g_ids_reliable && !g_ids_recovery_pending;
}

static int findIdByPath(const char* path) {
    for (unsigned i = 0; i < MOUNTER_TITLE_ID_COUNT; i++) {
        if (g_id_present[i] && titlePathEquals(g_ids[i].path, path)) {
            return (int)i;
        }
    }
    return -1;
}

static bool candidatePathBound(const char* path) {
    for (unsigned i = 0; i < MOUNTER_TITLE_ID_COUNT; i++) {
        if (g_candidate_id_present[i] &&
            titlePathEquals(g_candidate_ids[i].path, path)) {
            return true;
        }
    }
    return false;
}

static void clearIds(void) {
    memset(g_ids, 0, sizeof(g_ids));
    memset(g_id_present, 0, sizeof(g_id_present));
    memset(g_id_persisted, 0, sizeof(g_id_persisted));
}

static void applyCandidateIds(void) {
    memset(g_ids, 0, sizeof(g_ids));
    memcpy(g_ids, g_candidate_ids, sizeof(g_ids));
    memcpy(g_id_present, g_candidate_id_present, sizeof(g_id_present));
    for (unsigned i = 0; i < MOUNTER_TITLE_ID_COUNT; i++) {
        g_id_persisted[i] = true;
    }
    g_ids_dirty = false;
    g_ids_reliable = true;
}

static bool parseIdsStream(FILE* file, char* reason, size_t reason_cap) {
    memset(g_candidate_ids, 0, sizeof(g_candidate_ids));
    memset(g_candidate_id_present, 0, sizeof(g_candidate_id_present));
    char line[NRO_TITLE_LINE_MAX];
    size_t length = 0u;
    unsigned line_number = 0u;
    unsigned record_count = 0u;
    for (;;) {
        const TitleReadResult read =
            titleFileReadLine(file, line, sizeof(line), &length);
        if (read == TITLE_READ_EOF) {
            break;
        }
        line_number++;
        if (read == TITLE_READ_ERROR) {
            snprintf(reason, reason_cap, "read error");
            return false;
        }
        if (read == TITLE_READ_OVERLONG) {
            snprintf(reason, reason_cap, "line %u too long", line_number);
            return false;
        }
        TitleIdRecord record;
        const TitleIdLineResult parsed =
            titleIdRecordParseLine(line, length, &record);
        if (parsed == TITLE_ID_LINE_SKIP) {
            continue;
        }
        if (parsed != TITLE_ID_LINE_OK) {
            snprintf(reason, reason_cap, "line %u malformed", line_number);
            return false;
        }
        if (record.title_id < g_title_base) {
            snprintf(reason, reason_cap,
                     "line %u title id 0x%016llx out of range", line_number,
                     (unsigned long long)record.title_id);
            return false;
        }
        const uint64_t delta = record.title_id - g_title_base;
        if ((delta % MOUNTER_TITLE_ID_STRIDE) != 0u) {
            snprintf(reason, reason_cap,
                     "line %u title id 0x%016llx not aligned to stride",
                     line_number, (unsigned long long)record.title_id);
            return false;
        }
        const uint64_t index = delta / MOUNTER_TITLE_ID_STRIDE;
        if (index >= MOUNTER_TITLE_ID_COUNT) {
            snprintf(reason, reason_cap,
                     "line %u title id 0x%016llx out of range", line_number,
                     (unsigned long long)record.title_id);
            return false;
        }
        if (!g_allows_id(record.title_id)) {
            snprintf(reason, reason_cap,
                     "line %u title id 0x%016llx not allowed",
                     line_number, (unsigned long long)record.title_id);
            return false;
        }
        if (g_candidate_id_present[index]) {
            snprintf(reason, reason_cap,
                     "line %u duplicate title id 0x%016llx", line_number,
                     (unsigned long long)record.title_id);
            return false;
        }
        if (candidatePathBound(record.path)) {
            snprintf(reason, reason_cap, "line %u duplicate path %s",
                     line_number, record.path);
            return false;
        }
        g_candidate_ids[index] = record;
        g_candidate_id_present[index] = true;
        record_count++;
    }
    if (record_count == 0u) {
        snprintf(reason, reason_cap, "no association lines");
        return false;
    }
    return true;
}

static void removeStaleTmp(void) {
    struct stat info;
    if (stat(MOUNTER_IDS_TMP_PATH, &info) != 0) {
        return;
    }
    if (remove(MOUNTER_IDS_TMP_PATH) == 0) {
        logLine("ids: removed stale ids.txt.tmp; ids.txt takes precedence");
    } else if (errno != ENOENT) {
        logLine("ids: cannot remove stale ids.txt.tmp (errno %d)", errno);
    }
}

static bool idsCommitSd(void) {
#if defined(__SWITCH__)
    return R_SUCCEEDED(fsdevCommitDevice("sdmc"));
#else
    return true;
#endif
}

static bool readIdsCandidate(FILE* file, const char* path, char* reason,
                             size_t reason_cap, FileStamp* out_stamp) {
    FileStamp before;
    bool have_before = stampForFile(file, &before);
    if (!have_before) {
        have_before = statAnyPath(path, &before);
    }
    bool ok = parseIdsStream(file, reason, reason_cap);
    FileStamp after;
    bool have_after = stampForFile(file, &after);
    if (!have_after) {
        have_after = statAnyPath(path, &after);
    }
    if (!ok) {
        *out_stamp = have_after ? after : before;
        return false;
    }
    if (!have_before || !have_after || !stampsEqual(&before, &after)) {
        snprintf(reason, reason_cap, "file changed during read");
        *out_stamp = have_after ? after : before;
        return false;
    }
    *out_stamp = after;
    return true;
}

static void logIdsUnreliable(const char* label, const char* reason) {
    logLine("ids: %s is not reliable (%s); keeping in-memory associations, "
            "no new or moved title ids, and leaving ids.txt untouched; fix "
            "ids.txt", label, reason);
}

static void loadIds(void) {
    g_ids_recovery_pending = false;
    FILE* ids_file = fopen(MOUNTER_IDS_PATH, "rb");
    if (ids_file) {
        removeStaleTmp();
        char reason[384];
        reason[0] = '\0';
        FileStamp stamp;
        const bool ok =
            readIdsCandidate(ids_file, MOUNTER_IDS_PATH, reason,
                             sizeof(reason), &stamp);
        if (fclose(ids_file) != 0 && ok) {
            snprintf(reason, sizeof(reason), "close error");
            // The parsed data is ignored when the close fails.
            g_ids_source = IDS_SOURCE_IDS;
            g_ids_stamp = stamp;
            g_ids_reliable = false;
            logIdsUnreliable("ids.txt", reason);
            return;
        }
        g_ids_source = IDS_SOURCE_IDS;
        g_ids_stamp = stamp;
        if (ok) {
            applyCandidateIds();
        } else {
            g_ids_reliable = false;
            logIdsUnreliable("ids.txt", reason);
        }
        return;
    }
    const int ids_errno = errno;
    if (ids_errno != ENOENT) {
        g_ids_source = IDS_SOURCE_IDS;
        g_ids_reliable = false;
        (void)statAnyPath(MOUNTER_IDS_PATH, &g_ids_stamp);
        logLine("ids: cannot open ids.txt (errno %d); keeping in-memory "
                "associations, no new or moved title ids, and leaving "
                "ids.txt untouched; fix ids.txt", ids_errno);
        return;
    }

    FILE* tmp_file = fopen(MOUNTER_IDS_TMP_PATH, "rb");
    if (tmp_file) {
        char reason[384];
        reason[0] = '\0';
        FileStamp stamp;
        bool ok = readIdsCandidate(tmp_file, MOUNTER_IDS_TMP_PATH,
                                   reason, sizeof(reason), &stamp);
        if (fclose(tmp_file) != 0 && ok) {
            snprintf(reason, sizeof(reason), "close error");
            ok = false;
        }
        if (ok) {
            applyCandidateIds();
            logLine("ids: ids.txt missing; using ids.txt.tmp");
            if (rename(MOUNTER_IDS_TMP_PATH, MOUNTER_IDS_PATH) == 0) {
                logLine("ids: recovered ids.txt from ids.txt.tmp");
                if (!idsCommitSd()) {
                    logLine("ids: commit after ids.txt recovery failed");
                }
                g_ids_source = IDS_SOURCE_IDS;
                if (!statAnyPath(MOUNTER_IDS_PATH, &g_ids_stamp)) {
                    g_ids_stamp.valid = false;
                }
            } else {
                logLine("ids: cannot rename ids.txt.tmp to ids.txt (errno "
                        "%d); freezing writes and new title ids until the "
                        "rename succeeds", errno);
                g_ids_source = IDS_SOURCE_TMP;
                g_ids_recovery_pending = true;
                g_ids_stamp = stamp;
            }
        } else {
            g_ids_source = IDS_SOURCE_TMP;
            g_ids_stamp = stamp;
            g_ids_reliable = false;
            logIdsUnreliable("ids.txt.tmp", reason);
        }
        return;
    }
    const int tmp_errno = errno;
    if (tmp_errno != ENOENT) {
        g_ids_source = IDS_SOURCE_TMP;
        g_ids_reliable = false;
        (void)statAnyPath(MOUNTER_IDS_TMP_PATH, &g_ids_stamp);
        logLine("ids: cannot open ids.txt.tmp (errno %d); keeping in-memory "
                "associations, no new or moved title ids, and leaving "
                "ids.txt untouched; fix ids.txt", tmp_errno);
        return;
    }

    clearIds();
    g_ids_dirty = false;
    g_ids_reliable = true;
    g_ids_recovery_pending = false;
    g_ids_source = IDS_SOURCE_MISSING;
    g_ids_stamp.valid = false;
    logLine("ids: no ids.txt; no title id associations loaded");
}

static void reloadIdsIfChanged(void) {
    FileStamp ids_stamp;
    FileStamp tmp_stamp;
    const bool ids_exists = statAnyPath(MOUNTER_IDS_PATH, &ids_stamp);
    const int ids_errno = ids_exists ? 0 : errno;
    const bool tmp_exists = statAnyPath(MOUNTER_IDS_TMP_PATH, &tmp_stamp);
    const int tmp_errno = tmp_exists ? 0 : errno;

    if (g_ids_source == IDS_SOURCE_TMP && g_ids_recovery_pending) {
        if (ids_exists) {
            loadIds();
            return;
        }
        if (tmp_exists) {
            if (g_ids_stamp.valid &&
                !stampsEqual(&g_ids_stamp, &tmp_stamp)) {
                loadIds();
                return;
            }
            if (rename(MOUNTER_IDS_TMP_PATH, MOUNTER_IDS_PATH) == 0) {
                logLine("ids: recovered ids.txt from ids.txt.tmp");
                if (!idsCommitSd()) {
                    logLine("ids: commit after ids.txt recovery failed");
                }
                g_ids_source = IDS_SOURCE_IDS;
                g_ids_recovery_pending = false;
                if (!statAnyPath(MOUNTER_IDS_PATH, &g_ids_stamp)) {
                    g_ids_stamp.valid = false;
                }
            }
            return;
        }
        if (tmp_errno == ENOENT || tmp_errno == ENOTDIR) {
            loadIds();
            return;
        }
        return;
    }

    if (ids_exists) {
        if (g_ids_source == IDS_SOURCE_IDS && g_ids_stamp.valid &&
            stampsEqual(&g_ids_stamp, &ids_stamp)) {
            return;
        }
        loadIds();
        return;
    }
    if (ids_errno != ENOENT && ids_errno != ENOTDIR) {
        if (g_ids_source == IDS_SOURCE_IDS && !g_ids_stamp.valid) {
            return;
        }
        loadIds();
        return;
    }
    if (tmp_exists) {
        if (g_ids_source == IDS_SOURCE_TMP && g_ids_stamp.valid &&
            stampsEqual(&g_ids_stamp, &tmp_stamp)) {
            return;
        }
        loadIds();
        return;
    }
    if (tmp_errno != ENOENT && tmp_errno != ENOTDIR) {
        if (g_ids_source == IDS_SOURCE_TMP && !g_ids_stamp.valid) {
            return;
        }
        loadIds();
        return;
    }
    if (g_ids_source != IDS_SOURCE_MISSING) {
        loadIds();
    }
}

static bool stampUnchanged(const TitleEntry* left, const TitleEntry* right) {
    return left->size == right->size && left->mtime_sec == right->mtime_sec &&
           left->mtime_nsec == right->mtime_nsec;
}

static int compareEntryPath(const void* key, const void* item) {
    return strcasecmp(key, ((const TitleEntry*)item)->path);
}

static const TitleEntry* previousEntry(const char* path) {
    // scanFiles keeps this array in path order until the next scan is complete.
    return bsearch(path, g_entries, g_entry_count, sizeof(g_entries[0]),
                   compareEntryPath);
}

static TitleEntry* appendCandidate(const char* path) {
    if (g_candidate_entry_count >= MOUNTER_TITLE_ID_COUNT) {
        g_scan_complete = false;
        reportProblem("more than %u files in /switch; %s ignored",
                      (unsigned)MOUNTER_TITLE_ID_COUNT, path);
        return NULL;
    }
    TitleEntry* entry = &g_candidate_entries[g_candidate_entry_count++];
    memset(entry, 0, sizeof(*entry));
    snprintf(entry->path, sizeof(entry->path), "%s", path);
    entry->is_nso = titlePathIsNso(path);
    return entry;
}

/* Keeps what was known about a file, or a folder's files when path ends with
 * '/', that could not be examined: nothing is unmounted or rebuilt. */
static void carryPrevious(const char* path) {
    const size_t length = strlen(path);
    const bool folder = length > 0u && path[length - 1u] == '/';
    for (size_t i = 0; i < g_entry_count; i++) {
        const TitleEntry* old = &g_entries[i];
        if (folder ? strncmp(old->path, path, length) != 0
                   : !titlePathEquals(old->path, path)) {
            continue;
        }
        TitleEntry* entry = appendCandidate(old->path);
        if (entry) {
            *entry = *old;
            entry->state = TITLE_ENTRY_UNKNOWN;
            entry->has_title_id = false;
        }
    }
}

static void addFile(const char* path, const struct stat* info) {
    TitleEntry* entry = appendCandidate(path);
    if (!entry) {
        return;
    }
    entry->size = (uint64_t)info->st_size;
    entry->mtime_sec = (uint64_t)info->st_mtim.tv_sec;
    entry->mtime_nsec = (uint64_t)info->st_mtim.tv_nsec;
    const TitleEntry* old = previousEntry(path);
    if (old && old->has_title_id) {
        // A hint only: assignTitleIds checks it against the current ids.txt.
        entry->title_id = old->title_id;
    }
    const bool same = old && stampUnchanged(old, entry);
    /* A file still being written changes between two polls. */
    if (!same && !g_titles_startup) {
        entry->state = TITLE_ENTRY_UNKNOWN;
        g_unsettled_files = true;
        return;
    }
    entry->state = TITLE_ENTRY_PRESENT;
    if (!entry->is_nso) {
        return;
    }
    if (same && old->nso_kind != NSO_KIND_UNREADABLE) {
        entry->nso_kind = old->nso_kind;
    } else {
        char full_path[NRO_TITLE_FS_PATH_MAX];
        entry->nso_kind = titlePathToFs(path, full_path, sizeof(full_path))
                              ? g_classify_nso(full_path)
                              : NSO_KIND_UNREADABLE;
    }
    if (entry->nso_kind == NSO_KIND_UNREADABLE) {
        entry->state = TITLE_ENTRY_UNKNOWN;
        reportProblem("cannot read NSO %s", path);
    } else if (entry->nso_kind == NSO_KIND_INVALID) {
        reportProblem("%s is not an NSO0 image; ignored", path);
    }
}

/* Scans /switch (folder is "") or one of its direct subfolders. Returns false
 * when the directory cannot be listed. */
static bool scanDirectory(const char* folder) {
    /* One buffer set per depth: they are too large for the stack. */
    static char dir_paths[2][NRO_TITLE_FS_PATH_MAX];
    static char full_paths[2][NRO_TITLE_FS_PATH_MAX];
    static char sd_paths[2][NRO_TITLE_FS_PATH_MAX];
    const unsigned depth = folder[0] == '\0' ? 0u : 1u;
    snprintf(dir_paths[depth], NRO_TITLE_FS_PATH_MAX, "%s%s%s",
             MOUNTER_SCAN_DIR, depth ? "/" : "", folder);
    DIR* dir = opendir(dir_paths[depth]);
    if (!dir) {
        g_scan_complete = false;
        if (errno == ENOENT || errno == ENOTDIR) {
            return true;
        }
        reportProblem("cannot open %s (errno %d); keeping previous entries",
                      dir_paths[depth], errno);
        return false;
    }
    bool ok = true;
    for (;;) {
        errno = 0;
        const struct dirent* item = readdir(dir);
        if (!item) {
            if (errno != 0) {
                reportProblem("cannot list %s (errno %d); keeping previous "
                              "entries", dir_paths[depth], errno);
                ok = false;
            }
            break;
        }
        const char* name = item->d_name;
        /* Dot files include macOS "._" copies, which are not executables. */
        if (name[0] == '.') {
            continue;
        }
        const bool launchable = titlePathIsNro(name) ||
                                (g_classify_nso && titlePathIsNso(name));
        // Below /switch we never descend again, so other entries need no stat.
        if (depth && !launchable) {
            continue;
        }
        const int sd_length =
            snprintf(sd_paths[depth], NRO_TITLE_FS_PATH_MAX, "/switch/%s%s%s",
                     folder, depth ? "/" : "", name);
        const int full_length =
            snprintf(full_paths[depth], NRO_TITLE_FS_PATH_MAX, "%s/%s",
                     dir_paths[depth], name);
        if (sd_length < 0 || sd_length >= (int)NRO_TITLE_PATH_MAX ||
            full_length < 0 || full_length >= (int)NRO_TITLE_FS_PATH_MAX ||
            strpbrk(name, "\t\r\n")) {
            if (launchable) {
                reportProblem("unusable path for %s in /switch; ignored", name);
            }
            continue;
        }
        struct stat info;
        if (stat(full_paths[depth], &info) != 0) {
            if (errno != ENOENT && errno != ENOTDIR) {
                reportProblem("cannot stat %s (errno %d); keeping previous "
                              "state", sd_paths[depth], errno);
                g_scan_complete = false;
                carryPrevious(sd_paths[depth]);
            }
            continue;
        }
        if (S_ISDIR(info.st_mode)) {
            if (depth == 0u && !scanDirectory(name)) {
                g_scan_complete = false;
                const size_t length = strlen(sd_paths[0]);
                sd_paths[0][length] = '/';
                sd_paths[0][length + 1u] = '\0';
                carryPrevious(sd_paths[0]);
            }
            continue;
        }
        if (launchable && S_ISREG(info.st_mode)) {
            addFile(sd_paths[depth], &info);
        }
    }
    closedir(dir);
    return ok;
}

static int comparePaths(const void* left, const void* right) {
    return strcasecmp(((const TitleEntry*)left)->path,
                      ((const TitleEntry*)right)->path);
}

static void scanFiles(void) {
    g_candidate_entry_count = 0u;
    g_scan_complete = true;
    if (!scanDirectory("")) {
        g_scan_complete = false;
        return;
    }
    /* Directory order is arbitrary; new ids follow path order. */
    qsort(g_candidate_entries, g_candidate_entry_count,
          sizeof(g_candidate_entries[0]), comparePaths);
    if (g_entry_count != g_candidate_entry_count) {
        g_path_revision++;
    } else {
        for (size_t i = 0; i < g_entry_count; i++) {
            if (strcmp(g_entries[i].path, g_candidate_entries[i].path) != 0) {
                g_path_revision++;
                break;
            }
        }
    }
    memcpy(g_entries, g_candidate_entries,
           g_candidate_entry_count * sizeof(g_entries[0]));
    g_entry_count = g_candidate_entry_count;
}

static const char* pathBaseName(const char* path) {
    const char* slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static void markNameHidden(bool found[MOUNTER_TITLE_ID_COUNT],
                           const char* name) {
    for (size_t i = 0; i < g_entry_count; i++) {
        const TitleEntry* entry = &g_entries[i];
        if (!entry->has_title_id ||
            strcasecmp(name, pathBaseName(entry->path)) != 0) {
            continue;
        }
        const int index = titleIdIndexFor(g_title_base, entry->title_id);
        if (index >= 0) {
            found[index] = true;
        }
    }
}

static bool loadHiddenDirectory(bool found[MOUNTER_TITLE_ID_COUNT]) {
    DIR* dir = opendir(MOUNTER_HIDDEN_DIR);
    if (!dir) {
        if (errno == ENOENT) {
            return true;
        }
        reportProblem("cannot open hidden/ (errno %d); keeping previous "
                      "state", errno);
        return false;
    }
    for (;;) {
        errno = 0;
        const struct dirent* item = readdir(dir);
        if (!item) {
            break;
        }
        /* A marker is named with the 16-digit title id or with the
         * homebrew's file name. A name marker hides every matching file,
         * including one in a subfolder. */
        uint64_t title_id = 0;
        if (titleIdParse16(item->d_name, strlen(item->d_name), &title_id)) {
            const int index = titleIdIndexFor(g_title_base, title_id);
            if (index >= 0) {
                found[index] = true;
            }
            continue;
        }
        markNameHidden(found, item->d_name);
    }
    const bool complete = errno == 0;
    closedir(dir);
    return complete;
}

static bool loadHiddenList(bool found[MOUNTER_TITLE_ID_COUNT]) {
    FILE* file = fopen(MOUNTER_HIDDEN_LIST_PATH, "rb");
    if (!file) {
        if (errno == ENOENT) {
            return true;
        }
        reportProblem("cannot open hidden.txt (errno %d); keeping previous "
                      "state", errno);
        return false;
    }
    char line[NRO_TITLE_PATH_MAX];
    size_t length = 0u;
    unsigned line_number = 0u;
    bool complete = true;
    for (;;) {
        const TitleReadResult read =
            titleFileReadLine(file, line, sizeof(line), &length);
        if (read == TITLE_READ_EOF) {
            break;
        }
        line_number++;
        if (read != TITLE_READ_OK) {
            reportProblem("hidden.txt line %u unreadable or too long",
                          line_number);
            complete = false;
            break;
        }
        const char* name =
            titleHiddenLineName(line, length, line_number == 1u);
        if (name) {
            markNameHidden(found, name);
        }
    }
    if (fclose(file) != 0) {
        reportProblem("hidden.txt close failed (errno %d)", errno);
        complete = false;
    }
    return complete;
}

static void loadHidden(void) {
    bool found[MOUNTER_TITLE_ID_COUNT];
    memset(found, 0, sizeof(found));
    bool complete = loadHiddenDirectory(found);
    if (!loadHiddenList(found)) {
        complete = false;
    }
    if (complete) {
        memcpy(g_hidden, found, sizeof(g_hidden));
    } else {
        g_scan_complete = false;
    }
}

static void applyHidden(void) {
    for (size_t i = 0; i < g_entry_count; i++) {
        TitleEntry* entry = &g_entries[i];
        const int index = entry->has_title_id
                              ? titleIdIndexFor(g_title_base, entry->title_id)
                              : -1;
        entry->hidden =
            index >= 0 && (g_hidden[index] || g_hide_failed[index]);
    }
}

void titlesHide(uint64_t title_id) {
    const int index = titleIdIndexFor(g_title_base, title_id);
    if (index < 0) {
        return;
    }
    char hex[17];
    titleIdFormat(title_id, hex);
    char path[NRO_TITLE_FS_PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", MOUNTER_HIDDEN_DIR, hex);
    bool ok = mkdir(MOUNTER_DIR, 0777) == 0 || errno == EEXIST;
    ok = ok && (mkdir(MOUNTER_HIDDEN_DIR, 0777) == 0 || errno == EEXIST);
    FILE* file = ok ? fopen(path, "wb") : NULL;
    ok = file != NULL;
    if (file) {
        /* The path is only there to tell the user which title this is. */
        ok = fprintf(file, "%s\n",
                     g_id_present[index] ? g_ids[index].path : "") > 0;
        ok = fclose(file) == 0 && ok;
    }
    ok = ok && idsCommitSd();
    g_hidden[index] = true;
    g_hide_failed[index] = !ok;
    /* The current poll may still read the catalog; without this it would
     * reinstall the title it just hid. */
    applyHidden();
    if (!ok) {
        logLine("titles: cannot write %s; hidden until restart", path);
    }
}

static void copyIdentity(char* name, size_t name_cap, char* author,
                         size_t author_cap, const char* input_name,
                         const char* input_author) {
    snprintf(name, name_cap, "%s", input_name ? input_name : "");
    snprintf(author, author_cap, "%s", input_author ? input_author : "");
    titleIdentitySanitize(name);
    titleIdentitySanitize(author);
}

static bool entryIdentity(const TitleEntry* entry, char* name, size_t name_cap,
                          char* author, size_t author_cap) {
    if (entry->is_nso) {
        char stem[NRO_TITLE_PATH_MAX];
        titlePathNsoName(entry->path, stem);
        copyIdentity(name, name_cap, author, author_cap, stem, "");
        return true;
    }
    if (titlePathIsNro(entry->path) &&
        entry->state == TITLE_ENTRY_PRESENT) {
        char full_path[NRO_TITLE_FS_PATH_MAX];
        if (!titlePathToFs(entry->path, full_path, sizeof(full_path))) {
            return false;
        }
        NroMeta meta;
        if (!nroReadFile(full_path, &meta, NULL, 0u)) {
            reportProblem("cannot read NRO metadata from %s", entry->path);
            return false;
        }
        if (meta.has_name && meta.name[0] != '\0') {
            copyIdentity(name, name_cap, author, author_cap, meta.name,
                         meta.author);
        } else {
            char stem[NRO_TITLE_PATH_MAX];
            titlePathStem(entry->path, stem);
            copyIdentity(name, name_cap, author, author_cap, stem, "");
        }
        return true;
    }
    return false;
}

static bool entryIgnored(const TitleEntry* entry) {
    return entry->nso_kind == NSO_KIND_INVALID ||
           entry->nso_kind == NSO_KIND_EXCLUDED;
}

static void updateNsoIdentities(void) {
    for (size_t i = 0; i < g_entry_count; i++) {
        TitleEntry* entry = &g_entries[i];
        if (!entry->has_title_id || !entry->is_nso) {
            continue;
        }
        const int index = titleIdIndexFor(g_title_base, entry->title_id);
        if (index < 0 || !g_id_present[index]) {
            continue;
        }
        char stem[NRO_TITLE_PATH_MAX];
        char name[NRO_TITLE_NAME_MAX];
        char author[NRO_TITLE_AUTHOR_MAX];
        titlePathNsoName(entry->path, stem);
        copyIdentity(name, sizeof(name), author, sizeof(author), stem, "");
        if (strcmp(g_ids[index].name, name) != 0 ||
            strcmp(g_ids[index].author, author) != 0) {
            memcpy(g_ids[index].name, name, sizeof(g_ids[index].name));
            memcpy(g_ids[index].author, author, sizeof(g_ids[index].author));
            g_ids_dirty = true;
        }
    }
}

static void assignTitleIds(const bool adopted_ids[MOUNTER_TITLE_ID_COUNT],
                           bool new_ids_allowed) {
    bool used[MOUNTER_TITLE_ID_COUNT];
    memset(used, 0, sizeof(used));

    /* Paths already bound in ids.txt keep their title id even if the file
     * changed or its NACP name moved. */
    for (size_t i = 0; i < g_entry_count; i++) {
        TitleEntry* entry = &g_entries[i];
        int index = titleIdIndexFor(g_title_base, entry->title_id);
        if (index < 0 || !g_id_present[index] ||
            !titlePathEquals(g_ids[index].path, entry->path)) {
            index = findIdByPath(entry->path);
        }
        if (entryIgnored(entry) || index < 0 || used[index]) {
            continue;
        }
        entry->title_id = titleIdForIndex(g_title_base, (unsigned)index);
        entry->has_title_id = true;
        entry->title_id_persisted = g_id_persisted[index];
        used[index] = true;
    }

    if (!idsChangesAllowed()) {
        return;
    }

    for (size_t i = 0; i < g_entry_count; i++) {
        TitleEntry* entry = &g_entries[i];
        if (entryIgnored(entry) || entry->has_title_id ||
            entry->state != TITLE_ENTRY_PRESENT) {
            continue;
        }
        char name[NRO_TITLE_NAME_MAX];
        char author[NRO_TITLE_AUTHOR_MAX];
        if (!entryIdentity(entry, name, sizeof(name), author,
                           sizeof(author))) {
            continue;
        }

        int match = -1;
        if (name[0] != '\0') {
            for (unsigned index = 0; index < MOUNTER_TITLE_ID_COUNT;
                 index++) {
                if (!g_id_present[index] || used[index] ||
                    (!g_classify_nso && !titlePathIsNro(g_ids[index].path))) {
                    continue;
                }
                if (strcmp(g_ids[index].name, name) == 0 &&
                    strcmp(g_ids[index].author, author) == 0) {
                    match = (int)index;
                    break;
                }
            }
        }
        if (match >= 0) {
            const uint64_t title_id =
                titleIdForIndex(g_title_base, (unsigned)match);
            entry->title_id = title_id;
            entry->has_title_id = true;
            used[match] = true;
            if (strcmp(g_ids[match].path, entry->path) != 0) {
                memcpy(g_ids[match].path, entry->path,
                       sizeof(g_ids[match].path));
                g_id_persisted[match] = false;
                g_ids_dirty = true;
                entry->title_id_persisted = false;
                logLine("ids: 0x%016llx moved to %s",
                        (unsigned long long)title_id, entry->path);
            } else {
                entry->title_id_persisted = g_id_persisted[match];
            }
            continue;
        }

        if (!new_ids_allowed) {
            continue;
        }
        int free_index = -1;
        for (unsigned index = 0; index < MOUNTER_TITLE_ID_COUNT;
             index++) {
            const uint64_t title_id =
                titleIdForIndex(g_title_base, index);
            if (!g_allows_id(title_id)) {
                continue;
            }
            if (g_id_present[index] || used[index] ||
                (adopted_ids && adopted_ids[index])) {
                continue;
            }
            free_index = (int)index;
            break;
        }
        if (free_index < 0) {
            reportProblem("no free title id for %s; entry ignored",
                          entry->path);
            continue;
        }
        const uint64_t title_id =
            titleIdForIndex(g_title_base, (unsigned)free_index);
        entry->title_id = title_id;
        entry->has_title_id = true;
        entry->title_id_persisted = false;
        used[free_index] = true;
        TitleIdRecord* record = &g_ids[free_index];
        memset(record, 0, sizeof(*record));
        record->title_id = title_id;
        memcpy(record->path, entry->path, sizeof(record->path));
        memcpy(record->name, name, sizeof(record->name));
        memcpy(record->author, author, sizeof(record->author));
        g_id_present[free_index] = true;
        g_id_persisted[free_index] = false;
        g_ids_dirty = true;
        logLine("ids: 0x%016llx new for %s",
                (unsigned long long)title_id, entry->path);
    }
    updateNsoIdentities();
}

bool titlesCanReconcile(void) {
    return g_scan_complete && idsChangesAllowed() && !g_ids_dirty;
}

bool titlesHasNroBinding(uint64_t title_id) {
    const int index = titleIdIndexFor(g_title_base, title_id);
    return index >= 0 && g_id_present[index] && g_id_persisted[index] &&
           titlePathIsNro(g_ids[index].path);
}

bool titlesHasNsoBinding(uint64_t title_id) {
    const int index = titleIdIndexFor(g_title_base, title_id);
    return index >= 0 && g_id_present[index] && g_id_persisted[index] &&
           titlePathIsNso(g_ids[index].path);
}

bool titlesInitialize(uint64_t title_base, bool (*allows_id)(uint64_t),
                      NsoKind (*classify_nso)(const char*)) {
    if (!allows_id || title_base == 0u) {
        return false;
    }
    g_allows_id = allows_id;
    g_classify_nso = classify_nso;
    g_scan_complete = false;
    g_title_base = title_base;
    memset(g_entries, 0, sizeof(g_entries));
    g_entry_count = 0u;
    memset(g_candidate_entries, 0, sizeof(g_candidate_entries));
    g_candidate_entry_count = 0u;
    memset(g_candidate_ids, 0, sizeof(g_candidate_ids));
    memset(g_candidate_id_present, 0, sizeof(g_candidate_id_present));
    clearIds();
    g_ids_dirty = false;
    g_ids_reliable = true;
    g_ids_recovery_pending = false;
    g_ids_source = IDS_SOURCE_MISSING;
    g_ids_stamp.valid = false;
    g_ids_write_error_reported = false;
    memset(g_hidden, 0, sizeof(g_hidden));
    memset(g_hide_failed, 0, sizeof(g_hide_failed));
    g_titles_startup = true;
    g_unsettled_files = false;
    g_prev_problem_count = 0u;
    g_next_problem_count = 0u;
    loadIds();
    return true;
}

void titlesPoll(const bool adopted_ids[MOUNTER_TITLE_ID_COUNT],
                bool new_ids_allowed) {
    g_next_problem_count = 0u;
    g_unsettled_files = false;
    reloadIdsIfChanged();
    scanFiles();
    if (g_scan_complete || g_classify_nso) {
        assignTitleIds(adopted_ids, new_ids_allowed);
    }
    loadHidden();
    applyHidden();
    g_titles_startup = false;
    finishProblems();
}

bool titlesHasUnsettledFiles(void) {
    return g_unsettled_files;
}

uint64_t titlesPathRevision(void) {
    return g_path_revision;
}

size_t titlesCount(void) {
    return g_entry_count;
}

const TitleEntry* titlesEntries(void) {
    return g_entries;
}

void titlesSetIdentity(uint64_t title_id, const char* name,
                       const char* author) {
    if (!idsChangesAllowed()) {
        return;
    }
    const int index = titleIdIndexFor(g_title_base, title_id);
    if (index < 0 || !g_id_present[index]) {
        return;
    }
    char clean_name[NRO_TITLE_NAME_MAX];
    char clean_author[NRO_TITLE_AUTHOR_MAX];
    copyIdentity(clean_name, sizeof(clean_name), clean_author,
                 sizeof(clean_author), name, author);
    if (strcmp(g_ids[index].name, clean_name) == 0 &&
        strcmp(g_ids[index].author, clean_author) == 0) {
        return;
    }
    memcpy(g_ids[index].name, clean_name, sizeof(g_ids[index].name));
    memcpy(g_ids[index].author, clean_author, sizeof(g_ids[index].author));
    g_ids_dirty = true;
}

static void markIdsPersisted(void) {
    for (unsigned i = 0; i < MOUNTER_TITLE_ID_COUNT; i++) {
        g_id_persisted[i] = true;
    }
    for (size_t i = 0; i < g_entry_count; i++) {
        if (g_entries[i].has_title_id) {
            g_entries[i].title_id_persisted = true;
        }
    }
}

static bool writeIdsFile(void) {
    if (!idsChangesAllowed()) {
        return false;
    }
    FILE* file = fopen(MOUNTER_IDS_TMP_PATH, "wb");
    if (!file) {
        reportWriteError("ids: cannot open ids.txt.tmp for writing (errno "
                         "%d); keeping associations in memory; will retry",
                         errno);
        return false;
    }
    bool ok = fputs(IDS_HEADER, file) >= 0;
    char line[NRO_TITLE_LINE_MAX];
    for (unsigned i = 0; i < MOUNTER_TITLE_ID_COUNT && ok; i++) {
        if (!g_id_present[i]) {
            continue;
        }
        if (!titleIdRecordFormatLine(&g_ids[i], line, sizeof(line))) {
            ok = false;
            break;
        }
        const size_t length = strlen(line);
        if (fwrite(line, 1u, length, file) != length) {
            ok = false;
        }
    }
    if (ok && fflush(file) != 0) {
        ok = false;
    }
    if (ok) {
        const int fd = fileno(file);
        if (fd < 0 || fsync(fd) != 0) {
            ok = false;
        }
    }
    if (fclose(file) != 0) {
        ok = false;
    }
    if (ok && !idsCommitSd()) {
        ok = false;
    }
    if (!ok) {
        reportWriteError("ids: write of ids.txt.tmp failed; keeping "
                         "associations in memory; will retry");
        (void)remove(MOUNTER_IDS_TMP_PATH);
        return false;
    }
    if (remove(MOUNTER_IDS_PATH) != 0 && errno != ENOENT) {
        const int remove_errno = errno;
        reportWriteError("ids: cannot remove old ids.txt (errno %d); keeping "
                         "ids.txt; will retry", remove_errno);
        (void)remove(MOUNTER_IDS_TMP_PATH);
        return false;
    }
    if (rename(MOUNTER_IDS_TMP_PATH, MOUNTER_IDS_PATH) != 0) {
        const int rename_errno = errno;
        reportWriteError("ids: cannot rename ids.txt.tmp to ids.txt (errno "
                         "%d); will retry", rename_errno);
        return false;
    }
    g_ids_source = IDS_SOURCE_IDS;
    g_ids_recovery_pending = false;
    if (!statAnyPath(MOUNTER_IDS_PATH, &g_ids_stamp)) {
        g_ids_stamp.valid = false;
    }
    if (!idsCommitSd()) {
        reportWriteError("ids: commit of ids.txt failed; will retry");
        return false;
    }
    g_ids_write_error_reported = false;
    g_ids_dirty = false;
    markIdsPersisted();
    return true;
}

bool titlesFlush(void) {
    if (!g_ids_dirty) {
        return true;
    }
    return writeIdsFile();
}
