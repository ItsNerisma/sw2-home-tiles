#include "log.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#if defined(__SWITCH__)

#include <stdatomic.h>
#include <switch.h>

#define LOG_LINE_BYTES 512u
#define LOG_ENTRY_BYTES 576u
/* Mirrored tail of the log for the loader's ChildReport command, which reads
 * /loader-child.txt (max 0x800 bytes including the NUL). Used to read logs
 * when the WebFileManager HTTP endpoint is unavailable. */
#define LOG_MIRROR_BYTES 1900u
#define LOG_MIRROR_PATH "/loader-child.txt"

static char g_mirror[LOG_MIRROR_BYTES + 1u];
static size_t g_mirror_len;

static atomic_flag g_logLock = ATOMIC_FLAG_INIT;
static bool g_logReady;
static bool g_logSmOpen;
static bool g_logFsOpen;
static bool g_logSdOpen;
static bool g_logTimeOpen;
static bool g_logClockOpen;
static FsFileSystem g_logSd;
static Service g_logTime;
static Service g_logClock;

typedef struct {
    unsigned year;
    unsigned month;
    unsigned day;
    unsigned hour;
    unsigned minute;
    unsigned second;
} LogDate;

static void logLock(void) {
    while (atomic_flag_test_and_set_explicit(&g_logLock,
                                             memory_order_acquire)) {
        svcSleepThread(1000000ll);
    }
}

static void logUnlock(void) {
    atomic_flag_clear_explicit(&g_logLock, memory_order_release);
}

// Civil UTC date from Unix days (Howard Hinnant's algorithm). libnx's time
// helpers need more service sessions; the log only needs this conversion.
static void logDateFromEpoch(u64 epochSeconds, LogDate* out) {
    const u64 days = epochSeconds / 86400u;
    const u64 secondsOfDay = epochSeconds % 86400u;
    out->hour = (unsigned)(secondsOfDay / 3600u);
    out->minute = (unsigned)((secondsOfDay / 60u) % 60u);
    out->second = (unsigned)(secondsOfDay % 60u);

    const u64 shifted = days + 719468u;
    const u64 era = shifted / 146097u;
    const unsigned dayOfEra = (unsigned)(shifted - era * 146097u);
    const unsigned yearOfEra =
        (dayOfEra - dayOfEra / 1460u + dayOfEra / 36524u -
         dayOfEra / 146096u) / 365u;
    const unsigned dayOfYear =
        dayOfEra - (365u * yearOfEra + yearOfEra / 4u - yearOfEra / 100u);
    const unsigned monthPrime = (5u * dayOfYear + 2u) / 153u;
    out->day = dayOfYear - (153u * monthPrime + 2u) / 5u + 1u;
    out->month = monthPrime < 10u ? monthPrime + 3u : monthPrime - 9u;
    out->year = (unsigned)(yearOfEra + era * 400u +
                           (out->month <= 2u ? 1u : 0u));
}

// time:s is declared by system NPDMs such as migration; time:u covers regular
// applications. Try both through the normal sm: session first.
static bool logOpenTimeLocked(void) {
    static const char* const candidates[] = {"time:u", "time:s"};
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        if (R_FAILED(smGetService(&g_logTime, candidates[i]))) {
            continue;
        }
        const Result rc = serviceDispatch(
            &g_logTime, 0, .out_num_objects = 1, .out_objects = &g_logClock);
        if (R_SUCCEEDED(rc)) {
            g_logTimeOpen = true;
            g_logClockOpen = true;
            return true;
        }
        serviceClose(&g_logTime);
    }

    // A CivSwitchNativeLoader child sees an sm: proxy whose master is the FS
    // process. If that master cannot see a time service, a private sm: session
    // registered under this process's own NPDM can still try both candidates
    // when its NPDM declares one; the RO child donor declares neither. Ask the
    // real sm: port directly.
    Handle smHandle = INVALID_HANDLE;
    if (R_FAILED(svcConnectToNamedPort(&smHandle, "sm:"))) {
        return false;
    }
    Service sm;
    serviceCreate(&sm, smHandle);
    u64 pidPlaceholder = 0;
    Result rc = serviceDispatchIn(&sm, 0, pidPlaceholder, .in_send_pid = true);
    bool opened = false;
    if (R_SUCCEEDED(rc)) {
        for (size_t i = 0;
             i < sizeof(candidates) / sizeof(candidates[0]) && !opened;
             i++) {
            Handle timeHandle = INVALID_HANDLE;
            SmServiceName serviceName = smEncodeName(candidates[i]);
            rc = serviceDispatchIn(
                &sm, 1, serviceName,
                .out_handle_attrs = {SfOutHandleAttr_HipcMove},
                .out_handles = &timeHandle);
            if (R_FAILED(rc)) {
                continue;
            }
            Service time;
            serviceCreate(&time, timeHandle);
            rc = serviceDispatch(&time, 0, .out_num_objects = 1,
                                 .out_objects = &g_logClock);
            if (R_SUCCEEDED(rc)) {
                g_logTime = time;
                g_logTimeOpen = true;
                g_logClockOpen = true;
                opened = true;
            } else {
                serviceClose(&time);
            }
        }
    }
    serviceClose(&sm);
    return opened;
}

static bool logOpenLocked(void) {
    if (g_logReady) {
        return true;
    }
    if (!g_logSmOpen && R_SUCCEEDED(smInitialize())) {
        g_logSmOpen = true;
    }
    if (!g_logSmOpen) {
        return false;
    }
    if (!g_logTimeOpen && !logOpenTimeLocked()) {
        return false;
    }
    if (!g_logFsOpen && R_SUCCEEDED(fsInitialize())) {
        g_logFsOpen = true;
    }
    if (!g_logFsOpen) {
        return false;
    }
    if (!g_logSdOpen && R_SUCCEEDED(fsOpenSdCardFileSystem(&g_logSd))) {
        g_logSdOpen = true;
    }
    if (!g_logSdOpen) {
        return false;
    }
    g_logReady = true;
    return true;
}

static bool logReadTimeLocked(u64* outEpoch) {
    u64 epoch = 0;
    if (R_FAILED(serviceDispatchOut(&g_logClock, 0, epoch))) {
        return false;
    }
    *outEpoch = epoch;
    return true;
}

static bool logEnsureDirectoryLocked(const char* path) {
    FsDirEntryType type = FsDirEntryType_File;
    if (R_SUCCEEDED(fsFsGetEntryType(&g_logSd, path, &type))) {
        return type == FsDirEntryType_Dir;
    }
    // Another process may create the directory between the two calls.
    if (R_FAILED(fsFsCreateDirectory(&g_logSd, path))) {
        if (R_FAILED(fsFsGetEntryType(&g_logSd, path, &type))) {
            return false;
        }
        return type == FsDirEntryType_Dir;
    }
    return true;
}

// Appends at the current file size instead of truncating: relaunching the NSO
// on the same day keeps the earlier lines. The read-then-write pair is not
// atomic across processes, so two NSO instances writing at once can overwrite
// one line.
static bool logAppendLocked(const char* path, const char* entry,
                            size_t length) {
    // Write alone only permits writes within the existing file size.
    const u32 mode = FsOpenMode_Write | FsOpenMode_Append;
    FsFile file;
    Result rc = fsFsOpenFile(&g_logSd, path, mode, &file);
    if (R_FAILED(rc)) {
        rc = fsFsCreateFile(&g_logSd, path, 0, 0);
        if (R_FAILED(rc)) {
            return false;
        }
        rc = fsFsOpenFile(&g_logSd, path, mode, &file);
        if (R_FAILED(rc)) {
            return false;
        }
    }
    s64 size = 0;
    rc = fsFileGetSize(&file, &size);
    if (R_SUCCEEDED(rc)) {
        rc = fsFileWrite(&file, size, entry, length, FsWriteOption_Flush);
    }
    fsFileClose(&file);
    if (R_FAILED(rc)) {
        return false;
    }
    return R_SUCCEEDED(fsFsCommit(&g_logSd));
}

// Keep the tail of the log in a fixed buffer and rewrite it to /loader-child.txt
// so the loader's ChildReport TCP command can return it. The file is capped by
// the loader at 0x800 bytes, so only the most recent lines survive.
static void logMirrorLocked(const char* entry, size_t length) {
    if (length >= LOG_MIRROR_BYTES) {
        entry += length - LOG_MIRROR_BYTES;
        length = LOG_MIRROR_BYTES;
    }
    if (g_mirror_len + length > LOG_MIRROR_BYTES) {
        const size_t drop = g_mirror_len + length - LOG_MIRROR_BYTES;
        memmove(g_mirror, g_mirror + drop, g_mirror_len - drop);
        g_mirror_len -= drop;
    }
    memcpy(g_mirror + g_mirror_len, entry, length);
    g_mirror_len += length;
    g_mirror[g_mirror_len] = '\0';

    const u32 mode = FsOpenMode_Write | FsOpenMode_Append;
    FsFile file;
    Result rc = fsFsOpenFile(&g_logSd, LOG_MIRROR_PATH, mode, &file);
    if (R_FAILED(rc)) {
        rc = fsFsCreateFile(&g_logSd, LOG_MIRROR_PATH, 0, 0);
        if (R_FAILED(rc)) {
            return;
        }
        rc = fsFsOpenFile(&g_logSd, LOG_MIRROR_PATH, mode, &file);
        if (R_FAILED(rc)) {
            return;
        }
    }
    (void)fsFileSetSize(&file, (s64)g_mirror_len);
    rc = fsFileWrite(&file, 0, g_mirror, g_mirror_len,
                     FsWriteOption_Flush);
    fsFileClose(&file);
    if (R_SUCCEEDED(rc)) {
        (void)fsFsCommit(&g_logSd);
    }
}

static bool logWriteLocked(const LogDate* date, const char* entry,
                           size_t length) {
    // libounce sends the full FS_MAX_PATH buffer, including bytes after the NUL.
    static const char base[FS_MAX_PATH] = "/" LOG_NSO_NAME;
    static const char logs[FS_MAX_PATH] = "/" LOG_NSO_NAME "/logs";
    char path[FS_MAX_PATH] = {0};
    const int pathLength =
        snprintf(path, sizeof(path), "%s/%04u-%02u-%02u.log",
                 logs, date->year, date->month, date->day);
    if (pathLength <= 0 || (size_t)pathLength >= sizeof(path)) {
        return false;
    }
    if (!logEnsureDirectoryLocked(base) || !logEnsureDirectoryLocked(logs)) {
        return false;
    }
    return logAppendLocked(path, entry, length);
}

void logInitialize(void) {
    logLock();
    (void)logOpenLocked();
    logUnlock();
}

void logLine(const char* format, ...) {
    if (format == NULL) {
        return;
    }
    char message[LOG_LINE_BYTES];
    va_list args;
    va_start(args, format);
    const int written = vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    if (written < 0) {
        return;
    }
    size_t messageLength =
        (size_t)written < sizeof(message) ? (size_t)written
                                          : sizeof(message) - 1u;
    while (messageLength > 0u &&
           (message[messageLength - 1u] == '\n' ||
            message[messageLength - 1u] == '\r')) {
        messageLength--;
    }
    message[messageLength] = '\0';

    logLock();
    if (!logOpenLocked()) {
        logUnlock();
        return;
    }
    u64 epochSeconds = 0;
    if (!logReadTimeLocked(&epochSeconds)) {
        logUnlock();
        return;
    }
    LogDate date;
    logDateFromEpoch(epochSeconds, &date);

    char entry[LOG_ENTRY_BYTES];
    const int entryLength = snprintf(
        entry, sizeof(entry), "[%04u-%02u-%02uT%02u:%02u:%02uZ] %s\n",
        date.year, date.month, date.day, date.hour, date.minute, date.second,
        message);
    if (entryLength <= 0) {
        logUnlock();
        return;
    }
    size_t entryUsed = (size_t)entryLength;
    if (entryUsed >= sizeof(entry)) {
        entryUsed = sizeof(entry) - 1u;
    }
    (void)logWriteLocked(&date, entry, entryUsed);
    logMirrorLocked(entry, entryUsed);
    logUnlock();
}

void logClose(void) {
    logLock();
    if (g_logClockOpen) {
        serviceClose(&g_logClock);
        g_logClockOpen = false;
    }
    if (g_logTimeOpen) {
        serviceClose(&g_logTime);
        g_logTimeOpen = false;
    }
    if (g_logSdOpen) {
        fsFsClose(&g_logSd);
        g_logSdOpen = false;
    }
    if (g_logFsOpen) {
        fsExit();
        g_logFsOpen = false;
    }
    if (g_logSmOpen) {
        smExit();
        g_logSmOpen = false;
    }
    g_logReady = false;
    logUnlock();
}

#else

// Host builds compile this module for tests and local runs; the SD log has no
// host equivalent, so the calls do nothing.
void logInitialize(void) {
}

void logLine(const char* format, ...) {
    (void)format;
}

void logClose(void) {
}

#endif
