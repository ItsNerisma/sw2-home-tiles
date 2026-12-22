/*
 * Generic forwarder stub embedded in every mounted NCA's ExeFS.
 *
 * Looks up the path bound to its own program id in /nro-mounter/ids.txt,
 * maps that NRO into this Application process through ldr:ro, and calls its
 * homebrew ABI entry point. The mounter sets FS policy bit 63 before
 * StartProcess so the stub can open the SD card; the NPDM donor supplies
 * ldr:ro/fsp-srv.
 */
#include "../shared/title_files.h"
#include "log.h"

#include <fcntl.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <switch/runtime/env.h>
#include <switch/runtime/hosversion.h>
#include <switch2/memory/heap.h>
#include <unistd.h>

#define PAGE_BYTES 0x1000u
#define NRO_STACK_BYTES 0x100000u
#define NRO_HEAP_RESERVE_BYTES 0x200000u
#define NRO_HEAP_STEP_BYTES 0x100000u
#define NRO_ARGV_BYTES NRO_TITLE_FS_PATH_MAX
#define STUB_HOS_VERSION MAKEHOSVERSION(23, 0, 1)

u32 __nx_applet_type = AppletType_Application;
size_t __nx_heap_size = 0; /* auto-size to the memory this Application owns */

/* The target NRO may already have sent NotifyRunning, and appletNotifyRunning
 * aborts if AM rejects a second call. Override libounce's weak default (true). */
bool __nx_applet_auto_notifyrunning = false;

/* The target NRO opens its own applet proxy; keep applet uninitialized until
 * __appExit. */
void __appInit(void) {}

/* An Application must send ISelfController Exit to AM before it dies. The NRO
 * runtime skips this because it runs as a loader NRO (envIsNso() == false) and
 * leaves that announcement to the loader. Open the applet proxy only here.
 * If appletInitialize fails the env exit function is still svcExitProcess, so
 * the process exits directly as before. */
void __appExit(void) {
    if (R_FAILED(smInitialize())) {
        return;
    }
    const Result rc = appletInitialize();
    if (R_FAILED(rc)) {
        logLine("stub: appletInitialize failed rc=0x%x", (u32)rc);
        logClose();
        smExit();
        return;
    }
    logLine("stub: exiting through AM");
    /* AM stops this process next, so close the log before appletExit(). */
    logClose();
    appletExit();
    smExit();
}

extern int nroCallEntry(const ConfigEntry* entries, u64 handle, u64 entry,
                        u64 stack_top);

static char g_argv[NRO_ARGV_BYTES];
static const char g_loader_info[] = "nro-mounter stub";

static u32 readLe32(const u8* p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) |
           ((u32)p[3] << 24);
}

static bool pageAligned(u64 size) {
    return (size & (PAGE_BYTES - 1u)) == 0u;
}

static void stubLog(const char* message) {
    logLine("stub: %s", message);
}

static const char* lookupResultName(TitleIdLookupResult result) {
    switch (result) {
    case TITLE_ID_LOOKUP_FOUND:
        return "found";
    case TITLE_ID_LOOKUP_NOT_FOUND:
        return "not found";
    case TITLE_ID_LOOKUP_UNREADABLE:
        return "unreadable";
    }
    return "unknown";
}

typedef struct {
    u32 image_size;
    u32 bss_size;
} NroLayout;

/* Same layout checks kaiHEN's RO applies: contiguous page-aligned segments
 * filling the image, flags 0 or ReadOnlyHeader, no compressed segments. */
static bool parseNroHeader(const u8 header[0x80], NroLayout* out) {
    if (readLe32(header + 0x10u) != NROHEADER_MAGIC ||
        readLe32(header + 0x14u) != 0u) {
        return false;
    }
    const u32 flags = readLe32(header + 0x1Cu);
    if (flags > 1u || readLe32(header + 0x3Cu) != 0u) {
        return false;
    }
    const u32 image_size = readLe32(header + 0x18u);
    const u32 text_offset = readLe32(header + 0x20u);
    const u32 text_size = readLe32(header + 0x24u);
    const u32 ro_offset = readLe32(header + 0x28u);
    const u32 ro_size = readLe32(header + 0x2Cu);
    const u32 data_offset = readLe32(header + 0x30u);
    const u32 data_size = readLe32(header + 0x34u);
    const u32 bss_size = readLe32(header + 0x38u);

    if (image_size == 0u || !pageAligned(image_size) ||
        !pageAligned(bss_size) || text_offset != 0u || text_size == 0u ||
        ro_size == 0u || data_size == 0u || !pageAligned(text_size) ||
        !pageAligned(ro_size) || !pageAligned(data_size)) {
        return false;
    }
    if (ro_offset != text_size ||
        (u64)data_offset != (u64)ro_offset + ro_size ||
        (u64)image_size != (u64)data_offset + data_size) {
        return false;
    }
    out->image_size = image_size;
    out->bss_size = bss_size;
    return true;
}

static bool readExact(int fd, void* buffer, size_t size) {
    u8* cursor = (u8*)buffer;
    size_t remaining = size;
    while (remaining > 0u) {
        const ssize_t got = read(fd, cursor, remaining);
        if (got <= 0) {
            return false;
        }
        cursor += got;
        remaining -= (size_t)got;
    }
    return true;
}

static u8* allocateAligned(size_t size) {
    void* pointer = memalign(PAGE_BYTES, size);
    return pointer ? (u8*)pointer : NULL;
}

static u8* allocateNroHeap(size_t* out_size) {
    const size_t free_bytes = (size_t)heapGetFreeSize();
    if (free_bytes <= NRO_HEAP_RESERVE_BYTES + NRO_HEAP_STEP_BYTES) {
        return NULL;
    }
    size_t take =
        (free_bytes - NRO_HEAP_RESERVE_BYTES) & ~(NRO_HEAP_STEP_BYTES - 1u);
    while (take >= NRO_HEAP_STEP_BYTES) {
        void* block = memalign(PAGE_BYTES, take);
        if (block) {
            *out_size = take;
            return (u8*)block;
        }
        take -= NRO_HEAP_STEP_BYTES;
    }
    return NULL;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);

    u64 program_id = 0;
    Result rc = svcGetInfo(&program_id, InfoType_ProgramId,
                           CUR_PROCESS_HANDLE, 0);
    if (R_FAILED(rc) || program_id == 0u) {
        stubLog("cannot read own program id");
        return 1;
    }
    rc = smInitialize();
    if (R_FAILED(rc)) {
        stubLog("smInitialize failed");
        return 3;
    }
    rc = fsInitialize();
    if (R_FAILED(rc)) {
        stubLog("fsInitialize failed");
        return 4;
    }
    rc = fsdevMountSdmc();
    if (R_FAILED(rc)) {
        stubLog("fsdevMountSdmc failed (FS policy bit 63 missing?)");
        return 5;
    }

    char sd_path[NRO_TITLE_PATH_MAX];
    TitleIdLookupTrace lookup_trace;
    const TitleIdLookupResult lookup = titleIdLookupPathWithFallback(
        NRO_MOUNTER_IDS_PATH, NRO_MOUNTER_IDS_TMP_PATH, program_id, sd_path,
        &lookup_trace);
    if (lookup != TITLE_ID_LOOKUP_FOUND) {
        logLine("stub: program id 0x%016llx lookup failed: %s: %s; %s: %s",
                (unsigned long long)program_id, NRO_MOUNTER_IDS_PATH,
                lookupResultName(lookup_trace.ids_result),
                NRO_MOUNTER_IDS_TMP_PATH,
                lookup_trace.tmp_read
                    ? lookupResultName(lookup_trace.tmp_result)
                    : "not read");
        return 2;
    }
    if (lookup_trace.tmp_read) {
        logLine("stub: program id 0x%016llx found in %s (%s: %s)",
                (unsigned long long)program_id, NRO_MOUNTER_IDS_TMP_PATH,
                NRO_MOUNTER_IDS_PATH,
                lookupResultName(lookup_trace.ids_result));
    }
    if (!titlePathIsNro(sd_path)) {
        logLine("stub: ids.txt path %s is not an .nro", sd_path);
        return 2;
    }
    char path[NRO_TITLE_FS_PATH_MAX];
    if (!titlePathToFs(sd_path, path, sizeof(path))) {
        logLine("stub: ids.txt path is too long");
        return 2;
    }

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        stubLog("cannot open target NRO");
        return 6;
    }
    u8 header[0x80];
    NroLayout layout;
    if (!readExact(fd, header, sizeof(header)) ||
        !parseNroHeader(header, &layout)) {
        close(fd);
        stubLog("target is not a loadable NRO0");
        return 7;
    }

    u8* image = allocateAligned(layout.image_size);
    if (!image) {
        close(fd);
        stubLog("out of memory for NRO image");
        return 8;
    }
    if (lseek(fd, 0, SEEK_SET) != 0 ||
        !readExact(fd, image, layout.image_size)) {
        close(fd);
        stubLog("cannot read NRO image");
        return 9;
    }
    close(fd);

    u8* bss = NULL;
    if (layout.bss_size > 0u) {
        bss = allocateAligned(layout.bss_size);
        if (!bss) {
            stubLog("out of memory for NRO bss");
            return 10;
        }
        memset(bss, 0, layout.bss_size);
    }
    u8* stack = allocateAligned(NRO_STACK_BYTES);
    if (!stack) {
        stubLog("out of memory for NRO stack");
        return 11;
    }
    size_t nro_heap_size = 0;
    u8* nro_heap = allocateNroHeap(&nro_heap_size);
    if (!nro_heap) {
        stubLog("out of memory for NRO heap");
        return 12;
    }

    // The log stays open through ldr:ro setup so its failures reach the SD
    // log; it is closed just before the target NRO runs.
    logLine("stub: SD mounted, target %s", path);

    rc = ldrRoInitialize();
    if (R_FAILED(rc)) {
        logLine("stub: ldr:ro unavailable (donor must declare ldr:ro) "
                "rc=0x%x", (u32)rc);
        return 13;
    }
    logLine("stub: ldr:ro initialized");
    u64 mapped = 0;
    const u64 bss_address =
        layout.bss_size > 0u ? (u64)(uintptr_t)bss : 0u;
    rc = ldrRoLoadNro(&mapped, (u64)(uintptr_t)image, layout.image_size,
                      bss_address, layout.bss_size);
    if (R_FAILED(rc) || mapped == 0u) {
        logLine("stub: NRO mapping failed rc=0x%x", (u32)rc);
        return 14;
    }
    logLine("stub: NRO mapped at 0x%llx size=0x%x bss=0x%x",
            (unsigned long long)mapped, layout.image_size,
            layout.bss_size);

    snprintf(g_argv, sizeof(g_argv), "%s", path);
    ConfigEntry entries[16];
    size_t count = 0;
    entries[count++] = (ConfigEntry){
        .Key = EntryType_MainThreadHandle,
        .Flags = 0,
        .Value = {threadGetCurHandle(), 0},
    };
    entries[count++] = (ConfigEntry){
        .Key = EntryType_ProcessHandle,
        .Flags = 0,
        .Value = {CUR_PROCESS_HANDLE, 0},
    };
    entries[count++] = (ConfigEntry){
        .Key = EntryType_AppletType,
        .Flags = 0,
        .Value = {AppletType_SystemApplication,
                  EnvAppletFlags_ApplicationOverride},
    };
    entries[count++] = (ConfigEntry){
        .Key = EntryType_OverrideHeap,
        .Flags = EntryFlag_IsMandatory,
        .Value = {(u64)(uintptr_t)nro_heap, (u64)nro_heap_size},
    };
    entries[count++] = (ConfigEntry){
        .Key = EntryType_Argv,
        .Flags = 0,
        .Value = {0, (u64)(uintptr_t)g_argv},
    };
    entries[count++] = (ConfigEntry){
        .Key = EntryType_LastLoadResult,
        .Flags = 0,
        .Value = {0, 0},
    };
    entries[count++] = (ConfigEntry){
        .Key = EntryType_SyscallAvailableHint,
        .Flags = 0,
        .Value = {UINT64_MAX, UINT64_MAX},
    };
    entries[count++] = (ConfigEntry){
        .Key = EntryType_SyscallAvailableHint2,
        .Flags = 0,
        .Value = {UINT64_MAX, 0},
    };
    entries[count++] = (ConfigEntry){
        .Key = EntryType_RandomSeed,
        .Flags = 0,
        .Value = {randomGet64(), randomGet64()},
    };
    entries[count++] = (ConfigEntry){
        .Key = EntryType_HosVersion,
        .Flags = 0,
        .Value = {STUB_HOS_VERSION, 0},
    };
    // The target's libnx initializes its own sm: connection in __appInit.
    // A second RegisterClient for this PID fails, so pass the stub's live sm:
    // session as an override: libnx's smInitialize uses it directly and skips
    // RegisterClient, and leaves the handle open on exit.
    entries[count++] = (ConfigEntry){
        .Key = EntryType_OverrideService,
        .Flags = 0,
        .Value = {
            smServiceNameToU64(smEncodeName("sm:")),
            (u64)smGetServiceSession()->session,
        },
    };
    // The RO server binds one session per PID and refuses a second Initialize
    // on that session, so the target gets this already-initialized session as
    // an override instead of opening ldr:ro again. Both processes share the
    // handle table; owning the original handle is the stub's job.
    entries[count++] = (ConfigEntry){
        .Key = EntryType_OverrideService,
        .Flags = 0,
        .Value = {
            smServiceNameToU64(smEncodeName("ldr:ro")),
            (u64)ldrRoGetServiceSession()->session,
        },
    };
    entries[count++] = (ConfigEntry){
        .Key = EntryType_EndOfList,
        .Flags = 0,
        .Value = {(u64)(uintptr_t)g_loader_info, sizeof(g_loader_info)},
    };

    const u64 stack_top =
        ((u64)(uintptr_t)(stack + NRO_STACK_BYTES)) & ~0xFull;
    logLine("stub: entering NRO at 0x%llx",
            (unsigned long long)mapped);

    fsdevUnmountAll();
    fsExit();
    logClose();

    const int result =
        nroCallEntry(entries, ~0ull, mapped, stack_top);
    logLine("stub: NRO returned %d", result);
    logClose();
    return result;
}
