#define _POSIX_C_SOURCE 200809L

#include "titles.h"

#include "log.h"
#include "nro.h"
#include "../shared/title_id.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__SWITCH__)
#include <switch.h>
#endif

#define TITLES_PROBLEM_MAX 512u
#define TITLES_MESSAGE_BYTES 384u
#define IDS_HEADER \
    "# Managed by sw2-nro-mounter. Edit a path on its line to force that " \
    "title id.\n"

typedef enum {
    IDS_SOURCE_MISSING = 0,
    IDS_SOURCE_IDS,
    IDS_SOURCE_TMP,
} IdsSource;

typedef enum {
    TITLES_STAT_OK = 0,
    TITLES_STAT_MISSING,
    TITLES_STAT_NOT_REGULAR,
    TITLES_STAT_ERROR,
} TitlesStatStatus;

typedef enum {
    TITLES_READ_OK = 0,
    TITLES_READ_MISSING,
    TITLES_READ_ERROR,
} TitlesReadStatus;

typedef struct {
    bool valid;
    uint64_t size;
    uint64_t mtime_sec;
    uint64_t mtime_nsec;
} FileStamp;

static const DonorNpdm* g_donor;
static uint64_t g_title_base;
static TitleEntry g_entries[NRO_MOUNTER_TITLE_ID_COUNT];
static size_t g_entry_count;
/* Candidate buffers keep the previous state intact until a complete read
 * succeeds; they are static because the child stack is 0x5000 bytes. */
static TitleEntry g_candidate_entries[NRO_MOUNTER_TITLE_ID_COUNT];
static size_t g_candidate_entry_count;
static TitleIdRecord g_ids[NRO_MOUNTER_TITLE_ID_COUNT];
static bool g_id_present[NRO_MOUNTER_TITLE_ID_COUNT];
static bool g_id_persisted[NRO_MOUNTER_TITLE_ID_COUNT];
static TitleIdRecord g_candidate_ids[NRO_MOUNTER_TITLE_ID_COUNT];
static bool g_candidate_id_present[NRO_MOUNTER_TITLE_ID_COUNT];
static bool g_ids_dirty;
static bool g_ids_reliable;
static bool g_ids_recovery_pending;
static IdsSource g_ids_source = IDS_SOURCE_MISSING;
static FileStamp g_ids_stamp;
static FileStamp g_titles_seen;
static bool g_titles_startup;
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
    for (unsigned i = 0; i < NRO_MOUNTER_TITLE_ID_COUNT; i++) {
        if (g_id_present[i] && titlePathEquals(g_ids[i].path, path)) {
            return (int)i;
        }
    }
    return -1;
}

static bool candidatePathBound(const char* path) {
    for (unsigned i = 0; i < NRO_MOUNTER_TITLE_ID_COUNT; i++) {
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
    for (unsigned i = 0; i < NRO_MOUNTER_TITLE_ID_COUNT; i++) {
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
        if ((delta % NRO_MOUNTER_TITLE_ID_STRIDE) != 0u) {
            snprintf(reason, reason_cap,
                     "line %u title id 0x%016llx not aligned to stride",
                     line_number, (unsigned long long)record.title_id);
            return false;
        }
        const uint64_t index = delta / NRO_MOUNTER_TITLE_ID_STRIDE;
        if (index >= NRO_MOUNTER_TITLE_ID_COUNT) {
            snprintf(reason, reason_cap,
                     "line %u title id 0x%016llx out of range", line_number,
                     (unsigned long long)record.title_id);
            return false;
        }
        if (!donorAllowsTitleId(g_donor, record.title_id)) {
            snprintf(reason, reason_cap,
                     "line %u title id 0x%016llx not allowed by donor",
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
    if (stat(NRO_MOUNTER_IDS_TMP_PATH, &info) != 0) {
        return;
    }
    if (remove(NRO_MOUNTER_IDS_TMP_PATH) == 0) {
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
    FILE* ids_file = fopen(NRO_MOUNTER_IDS_PATH, "rb");
    if (ids_file) {
        removeStaleTmp();
        char reason[384];
        reason[0] = '\0';
        FileStamp stamp;
        const bool ok =
            readIdsCandidate(ids_file, NRO_MOUNTER_IDS_PATH, reason,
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
        (void)statAnyPath(NRO_MOUNTER_IDS_PATH, &g_ids_stamp);
        logLine("ids: cannot open ids.txt (errno %d); keeping in-memory "
                "associations, no new or moved title ids, and leaving "
                "ids.txt untouched; fix ids.txt", ids_errno);
        return;
    }

    FILE* tmp_file = fopen(NRO_MOUNTER_IDS_TMP_PATH, "rb");
    if (tmp_file) {
        char reason[384];
        reason[0] = '\0';
        FileStamp stamp;
        bool ok = readIdsCandidate(tmp_file, NRO_MOUNTER_IDS_TMP_PATH,
                                   reason, sizeof(reason), &stamp);
        if (fclose(tmp_file) != 0 && ok) {
            snprintf(reason, sizeof(reason), "close error");
            ok = false;
        }
        if (ok) {
            applyCandidateIds();
            logLine("ids: ids.txt missing; using ids.txt.tmp");
            if (rename(NRO_MOUNTER_IDS_TMP_PATH, NRO_MOUNTER_IDS_PATH) == 0) {
                logLine("ids: recovered ids.txt from ids.txt.tmp");
                if (!idsCommitSd()) {
                    logLine("ids: commit after ids.txt recovery failed");
                }
                g_ids_source = IDS_SOURCE_IDS;
                if (!statAnyPath(NRO_MOUNTER_IDS_PATH, &g_ids_stamp)) {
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
        (void)statAnyPath(NRO_MOUNTER_IDS_TMP_PATH, &g_ids_stamp);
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
    const bool ids_exists = statAnyPath(NRO_MOUNTER_IDS_PATH, &ids_stamp);
    const int ids_errno = ids_exists ? 0 : errno;
    const bool tmp_exists = statAnyPath(NRO_MOUNTER_IDS_TMP_PATH, &tmp_stamp);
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
            if (rename(NRO_MOUNTER_IDS_TMP_PATH, NRO_MOUNTER_IDS_PATH) == 0) {
                logLine("ids: recovered ids.txt from ids.txt.tmp");
                if (!idsCommitSd()) {
                    logLine("ids: commit after ids.txt recovery failed");
                }
                g_ids_source = IDS_SOURCE_IDS;
                g_ids_recovery_pending = false;
                if (!statAnyPath(NRO_MOUNTER_IDS_PATH, &g_ids_stamp)) {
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

static TitlesStatStatus statTitlesFile(FileStamp* out, int* out_errno) {
    struct stat info;
    if (stat(NRO_MOUNTER_TITLES_PATH, &info) != 0) {
        if (errno == ENOENT || errno == ENOTDIR) {
            out->valid = false;
            return TITLES_STAT_MISSING;
        }
        if (out_errno) {
            *out_errno = errno;
        }
        out->valid = false;
        return TITLES_STAT_ERROR;
    }
    if (!S_ISREG(info.st_mode)) {
        out->valid = false;
        return TITLES_STAT_NOT_REGULAR;
    }
    stampFromStat(&info, out);
    return TITLES_STAT_OK;
}

static void readTitlesFile(TitleEntry* out, size_t* out_count,
                           TitlesReadStatus* out_status) {
    *out_count = 0u;
    FILE* file = fopen(NRO_MOUNTER_TITLES_PATH, "rb");
    if (!file) {
        if (errno == ENOENT || errno == ENOTDIR) {
            *out_status = TITLES_READ_MISSING;
            return;
        }
        reportProblem("cannot open titles.txt (errno %d); keeping previous "
                      "entries", errno);
        *out_status = TITLES_READ_ERROR;
        return;
    }
    char line[NRO_TITLE_LINE_MAX];
    size_t length = 0u;
    unsigned line_number = 0u;
    for (;;) {
        const TitleReadResult read =
            titleFileReadLine(file, line, sizeof(line), &length);
        if (read == TITLE_READ_EOF) {
            break;
        }
        if (read == TITLE_READ_ERROR) {
            reportProblem("cannot read titles.txt; keeping previous entries");
            (void)fclose(file);
            *out_status = TITLES_READ_ERROR;
            return;
        }
        line_number++;
        if (read == TITLE_READ_OVERLONG) {
            reportProblem("titles.txt line %u too long; ignored",
                          line_number);
            continue;
        }
        if (line_number == 1u && length >= 3u &&
            (uint8_t)line[0] == 0xEFu && (uint8_t)line[1] == 0xBBu &&
            (uint8_t)line[2] == 0xBFu) {
            memmove(line, line + 3u, length - 3u);
            length -= 3u;
            line[length] = '\0';
        }
        char path[NRO_TITLE_PATH_MAX];
        const TitleEntryResult parsed =
            titleEntryParseLine(line, length, path);
        if (parsed == TITLE_LINE_SKIP) {
            continue;
        }
        if (parsed == TITLE_LINE_RELATIVE) {
            reportProblem("titles.txt line %u is not an absolute path; "
                          "ignored", line_number);
            continue;
        }
        if (parsed == TITLE_LINE_TAB) {
            reportProblem("titles.txt line %u contains a tab; ignored",
                          line_number);
            continue;
        }
        if (parsed == TITLE_LINE_TOO_LONG) {
            reportProblem("titles.txt line %u is too long; ignored",
                          line_number);
            continue;
        }
        if (parsed == TITLE_LINE_EXTENSION) {
            reportProblem("titles.txt line %u does not end in .nro or .nso; "
                          "ignored", line_number);
            continue;
        }
        if (parsed == TITLE_LINE_CONTROL) {
            reportProblem("titles.txt line %u contains a control character; "
                          "ignored", line_number);
            continue;
        }

        bool duplicate = false;
        for (size_t i = 0; i < *out_count; i++) {
            if (titlePathEquals(out[i].path, path)) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) {
            reportProblem("titles.txt line %u duplicate path %s; ignored",
                          line_number, path);
            continue;
        }
        if (*out_count >= NRO_MOUNTER_TITLE_ID_COUNT) {
            reportProblem("titles.txt line %u exceeds %u entries; %s "
                          "ignored", line_number,
                          (unsigned)NRO_MOUNTER_TITLE_ID_COUNT, path);
            continue;
        }
        TitleEntry* entry = &out[(*out_count)++];
        memset(entry, 0, sizeof(*entry));
        memcpy(entry->path, path, sizeof(entry->path));
        entry->is_nso = titlePathIsNso(path);
        char full_path[NRO_TITLE_FS_PATH_MAX];
        struct stat info;
        if (!titlePathToFs(path, full_path, sizeof(full_path))) {
            entry->state = TITLE_ENTRY_ABSENT;
            reportProblem("listed file not found: %s", path);
            continue;
        }
        if (stat(full_path, &info) == 0) {
            if (S_ISREG(info.st_mode)) {
                entry->state = TITLE_ENTRY_PRESENT;
                entry->size = (uint64_t)info.st_size;
                entry->mtime_sec = (uint64_t)info.st_mtim.tv_sec;
                entry->mtime_nsec = (uint64_t)info.st_mtim.tv_nsec;
            } else {
                entry->state = TITLE_ENTRY_ABSENT;
                reportProblem("listed file not found: %s", path);
            }
        } else if (errno == ENOENT || errno == ENOTDIR) {
            entry->state = TITLE_ENTRY_ABSENT;
            reportProblem("listed file not found: %s", path);
        } else {
            const int stat_errno = errno;
            entry->state = TITLE_ENTRY_UNKNOWN;
            reportProblem("cannot stat listed file %s (errno %d); keeping "
                          "previous state", path, stat_errno);
        }
    }
    if (ferror(file)) {
        reportProblem("cannot read titles.txt; keeping previous entries");
        (void)fclose(file);
        *out_status = TITLES_READ_ERROR;
        return;
    }
    if (fclose(file) != 0) {
        reportProblem("cannot read titles.txt; keeping previous entries");
        *out_status = TITLES_READ_ERROR;
        return;
    }
    *out_status = TITLES_READ_OK;
}

/* Applies titles.txt only after its (size, mtime) matches the previous poll
 * and did not change between the stat before and after reading. The first
 * poll after startup applies immediately when both stats match. */
static void pollTitlesFile(void) {
    FileStamp before;
    int stat_errno = 0;
    const TitlesStatStatus status = statTitlesFile(&before, &stat_errno);
    if (status == TITLES_STAT_MISSING) {
        reportProblem("titles.txt missing; no entries");
        g_entry_count = 0u;
        g_titles_seen.valid = false;
        return;
    }
    if (status != TITLES_STAT_OK) {
        if (status == TITLES_STAT_NOT_REGULAR) {
            reportProblem("titles.txt is not a regular file; keeping "
                          "previous entries");
        } else {
            reportProblem("cannot stat titles.txt (errno %d); keeping "
                          "previous entries", stat_errno);
        }
        return;
    }
    const bool have_previous = g_titles_seen.valid;
    const bool same_as_previous =
        have_previous && stampsEqual(&g_titles_seen, &before);
    const bool startup_first = !have_previous && g_titles_startup;
    if (!same_as_previous && !startup_first) {
        /* A changed stat is only a candidate; wait for the next poll to see
         * the same size and mtime before applying it. */
        g_titles_seen = before;
        return;
    }

    TitlesReadStatus read_status = TITLES_READ_OK;
    readTitlesFile(g_candidate_entries, &g_candidate_entry_count,
                   &read_status);
    FileStamp after;
    int after_errno = 0;
    const TitlesStatStatus after_status =
        statTitlesFile(&after, &after_errno);
    if (read_status == TITLES_READ_MISSING ||
        after_status == TITLES_STAT_MISSING) {
        reportProblem("titles.txt missing; no entries");
        g_entry_count = 0u;
        g_titles_seen.valid = false;
        return;
    }
    if (read_status != TITLES_READ_OK) {
        if (after_status == TITLES_STAT_OK) {
            g_titles_seen = after;
        }
        return;
    }
    if (after_status != TITLES_STAT_OK ||
        !stampsEqual(&before, &after)) {
        if (after_status == TITLES_STAT_OK) {
            g_titles_seen = after;
        } else {
            g_titles_seen.valid = false;
        }
        return;
    }
    const size_t bytes =
        g_candidate_entry_count * sizeof(g_candidate_entries[0]);
    if (bytes > 0u) {
        memcpy(g_entries, g_candidate_entries, bytes);
    }
    g_entry_count = g_candidate_entry_count;
    g_titles_seen = before;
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
        titlePathStem(entry->path, stem);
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
        titlePathStem(entry->path, stem);
        copyIdentity(name, sizeof(name), author, sizeof(author), stem, "");
        if (strcmp(g_ids[index].name, name) != 0 ||
            strcmp(g_ids[index].author, author) != 0) {
            memcpy(g_ids[index].name, name, sizeof(g_ids[index].name));
            memcpy(g_ids[index].author, author, sizeof(g_ids[index].author));
            g_ids_dirty = true;
        }
    }
}

static void assignTitleIds(const bool adopted_ids[NRO_MOUNTER_TITLE_ID_COUNT],
                           bool new_ids_allowed) {
    bool used[NRO_MOUNTER_TITLE_ID_COUNT];
    memset(used, 0, sizeof(used));

    /* Paths already bound in ids.txt keep their title id even if the file
     * changed or its NACP name moved. */
    for (size_t i = 0; i < g_entry_count; i++) {
        TitleEntry* entry = &g_entries[i];
        const int index = findIdByPath(entry->path);
        if (index < 0 || used[index]) {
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
        if (entry->has_title_id ||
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
            for (unsigned index = 0; index < NRO_MOUNTER_TITLE_ID_COUNT;
                 index++) {
                if (!g_id_present[index] || used[index]) {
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
        for (unsigned index = 0; index < NRO_MOUNTER_TITLE_ID_COUNT;
             index++) {
            const uint64_t title_id =
                titleIdForIndex(g_title_base, index);
            if (!donorAllowsTitleId(g_donor, title_id)) {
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

bool titlesInitialize(const DonorNpdm* donor, uint64_t title_base) {
    if (!donor || title_base == 0u) {
        return false;
    }
    g_donor = donor;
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
    g_titles_seen.valid = false;
    g_titles_startup = true;
    g_prev_problem_count = 0u;
    g_next_problem_count = 0u;
    loadIds();
    return true;
}

void titlesPoll(const bool adopted_ids[NRO_MOUNTER_TITLE_ID_COUNT],
                bool new_ids_allowed) {
    g_next_problem_count = 0u;
    reloadIdsIfChanged();
    pollTitlesFile();
    assignTitleIds(adopted_ids, new_ids_allowed);
    g_titles_startup = false;
    finishProblems();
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
    for (unsigned i = 0; i < NRO_MOUNTER_TITLE_ID_COUNT; i++) {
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
    FILE* file = fopen(NRO_MOUNTER_IDS_TMP_PATH, "wb");
    if (!file) {
        reportWriteError("ids: cannot open ids.txt.tmp for writing (errno "
                         "%d); keeping associations in memory; will retry",
                         errno);
        return false;
    }
    bool ok = fputs(IDS_HEADER, file) >= 0;
    char line[NRO_TITLE_LINE_MAX];
    for (unsigned i = 0; i < NRO_MOUNTER_TITLE_ID_COUNT && ok; i++) {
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
        (void)remove(NRO_MOUNTER_IDS_TMP_PATH);
        return false;
    }
    if (remove(NRO_MOUNTER_IDS_PATH) != 0 && errno != ENOENT) {
        const int remove_errno = errno;
        reportWriteError("ids: cannot remove old ids.txt (errno %d); keeping "
                         "ids.txt; will retry", remove_errno);
        (void)remove(NRO_MOUNTER_IDS_TMP_PATH);
        return false;
    }
    if (rename(NRO_MOUNTER_IDS_TMP_PATH, NRO_MOUNTER_IDS_PATH) != 0) {
        const int rename_errno = errno;
        reportWriteError("ids: cannot rename ids.txt.tmp to ids.txt (errno "
                         "%d); will retry", rename_errno);
        return false;
    }
    g_ids_source = IDS_SOURCE_IDS;
    g_ids_recovery_pending = false;
    if (!statAnyPath(NRO_MOUNTER_IDS_PATH, &g_ids_stamp)) {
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
