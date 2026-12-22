#include "boot.h"

#include "sw2log.h"
#include "../shared/title_files.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static bool directoryExists(const char* path) {
    struct stat info;
    return stat(path, &info) == 0 && S_ISDIR(info.st_mode);
}

static void logFsProcess(const ChildSmAttachResult* attach) {
    if (!attach->hasFsProcess || attach->fsProcess == INVALID_HANDLE) {
        logLine("mounter: loader handshake has no FS process handle");
        return;
    }
    u64 pid = 0;
    u64 program_id = 0;
    const Result pidRc = svcGetProcessId(&pid, attach->fsProcess);
    const Result progRc = svcGetInfo(&program_id, InfoType_ProgramId,
                                     attach->fsProcess, 0);
    if (R_FAILED(pidRc) || R_FAILED(progRc)) {
        logLine("mounter: FS process handle query failed (pid 0x%x, program 0x%x)",
                (unsigned)pidRc, (unsigned)progRc);
        return;
    }
    logLine("mounter: FS process pid=%llu program=0x%016llx",
            (unsigned long long)pid,
            (unsigned long long)program_id);
}

bool bootStart(BootContext* out) {
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->attach.proxy = INVALID_HANDLE;
    out->attach.fsMemory = INVALID_HANDLE;
    out->attach.fsProcess = INVALID_HANDLE;

    Result rc = smInitialize();
    if (R_FAILED(rc)) {
        printf("mounter: smInitialize failed: 0x%x\n", (unsigned)rc);
        return false;
    }

    out->attach = childSmAttachProxy();
    if (R_FAILED(out->attach.rc)) {
        printf("mounter: loader handshake failed: stage=%u rc=0x%x\n",
               (unsigned)out->attach.stage, (unsigned)out->attach.rc);
        return false;
    }
    if (!out->attach.hasFs) {
        printf("mounter: loader handshake has no FS-memory endpoint\n");
    }

    rc = fsInitialize();
    if (R_FAILED(rc)) {
        printf("mounter: fsInitialize failed: 0x%x\n", (unsigned)rc);
        return false;
    }
    out->fs_ready = true;

    rc = fsdevMountSdmc();
    if (R_FAILED(rc)) {
        printf("mounter: fsdevMountSdmc failed: 0x%x\n", (unsigned)rc);
        return false;
    }
    out->sd_mounted = true;

    /* Fails harmlessly when a folder exists; the check below decides. */
    (void)mkdir(MOUNTER_SCAN_DIR, 0777);
    (void)mkdir(MOUNTER_SD_PREFIX MOUNTER_HOME_PATH, 0777);
    if (!directoryExists(MOUNTER_DIR)) {
        if (mkdir(MOUNTER_DIR, 0777) != 0 &&
            !directoryExists(MOUNTER_DIR)) {
            printf("mounter: cannot create %s\n", MOUNTER_DIR);
            return false;
        }
    }
    logInitialize();
    logFsProcess(&out->attach);
    return true;
}

void bootStop(BootContext* context) {
    if (!context) {
        return;
    }
    logClose();
    if (context->sd_mounted) {
        fsdevUnmountAll();
        context->sd_mounted = false;
    }
    if (context->fs_ready) {
        fsExit();
        context->fs_ready = false;
    }
    if (context->attach.fsProcess != INVALID_HANDLE) {
        svcCloseHandle(context->attach.fsProcess);
        context->attach.fsProcess = INVALID_HANDLE;
    }
    if (context->attach.fsMemory != INVALID_HANDLE) {
        svcCloseHandle(context->attach.fsMemory);
        context->attach.fsMemory = INVALID_HANDLE;
    }
    smExit();
}
