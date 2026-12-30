/*
 * NRO host embedded as main in the ExeFS of NRO and sys module titles.
 *
 * Looks up the path bound to its own program id in
 * /switch/sw2-home-tiles/config/ids.txt, maps an NRO into this Application process
 * through ldr:ro and calls its homebrew ABI entry point, or sends a sys module
 * NSO to the loader and exits. The mounter sets FS policy bit 63 before
 * StartProcess so the NRO host can open the SD card; the NPDM donor supplies
 * ldr:ro, bsd and fsp-srv.
 */
#include "../shared/title_files.h"
#include "sw2log.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <switch.h>
#include <switch/nro.h>
#include <switch/runtime/env.h>
#include <switch/runtime/hosversion.h>
#include <switch/services/bsd.h>
#include <unistd.h>

#define PAGE_BYTES 0x1000u
#define NRO_HOST_INNER_HEAP_BYTES (64u << 20)
#define NRO_STACK_BYTES 0x100000u
#define NRO_ARGV_BYTES 2048u
#define NRO_NEXT_PATH_BYTES 512u
#define NRO_NEXT_ARGV_BYTES 2048u
#define NRO_SAVED_TLS_OFFSET 0x100u
#define NRO_SAVED_TLS_BYTES 0x100u
#define NSO_HEADER_BYTES 0x100u
#define LOADER_PORT 6767u
#define LOADER_TIMEOUT_MS 15000
#define SEND_CHUNK_BYTES 0x10000u
#define CNL1_FRAME_BYTES 12u
#define CNL1_MAGIC 0x314C4E43u
#define NRO_HOST_HOS_VERSION MAKEHOSVERSION(20, 0, 0)
#define NRO_HOST_LOADER_MARKER UINT64_C(0x4f554e434548454e) /* OUNCEHEN */
#define KAIHEN_RO_GET_HOMEBREW_SESSION 65004u
#define KAIHEN_RO_RELEASE_JIT_CODE 65012u
#define KAIHEN_RO_RELEASE_NROS 65016u
#define HEN_GET_FILESYSTEM_ROOT 16u
#define HEN_GET_PROCESS_HANDLE 18u
#define HEN_GET_SERVICE_MANAGER 19u
#define HEN_GET_LOADER_ROOT 23u

u32 __nx_applet_type = AppletType_Application;
size_t __nx_heap_size = 0; /* the heap comes from __libnx_initheap below */

/* The NRO gets the heap from just after the loader's own memory to the top of
 * the process heap region. OunceTube shrinks its heap to release memory for
 * svcMapPhysicalMemory and only does so when that end is the region's top, as
 * hbloader passes it. */
static u8* g_heap_base;
static u64 g_heap_size;
static u8* g_staging;
static u64 g_staging_size;
static u64 g_mem_total;
static u64 g_mem_used;
static u32 g_mem_total_rc;
static u32 g_mem_used_rc;

static void resetStaging(void) {
    g_staging = g_heap_base + NRO_HOST_INNER_HEAP_BYTES;
    g_staging_size = g_heap_size - NRO_HOST_INNER_HEAP_BYTES;
}

void __libnx_initheap(void) {
    extern char* fake_heap_start;
    extern char* fake_heap_end;
    u64 total = 0;
    u64 used = 0;
    Result total_rc = svcGetInfo(&total, InfoType_TotalMemorySize,
                                 CUR_PROCESS_HANDLE, 0);
    Result used_rc = svcGetInfo(&used, InfoType_UsedMemorySize,
                                CUR_PROCESS_HANDLE, 0);
    g_mem_total = total;
    g_mem_used = used;
    g_mem_total_rc = (u32)total_rc;
    g_mem_used_rc = (u32)used_rc;
    if (R_FAILED(total_rc) || R_FAILED(used_rc) ||
        total <= used + 0x200000u) {
        return;
    }
    /* The mask must be 64-bit: ~0x1FFFFFu is only 32 bits and would cut
     * the multi-gigabyte heap to its low 32 bits. */
    const u64 size = (total - used - 0x200000u) & ~0x1FFFFFULL;
    if (size <= NRO_HOST_INNER_HEAP_BYTES) {
        return;
    }
    void* base = NULL;
    if (R_FAILED(svcSetHeapSize(&base, size))) {
        return;
    }
    g_heap_base = (u8*)base;
    g_heap_size = size;
    resetStaging();
    fake_heap_start = (char*)g_heap_base;
    fake_heap_end = (char*)(g_heap_base + NRO_HOST_INNER_HEAP_BYTES);
}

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
        logLine("nro-host: appletInitialize failed rc=0x%x", (u32)rc);
        logClose();
        smExit();
        return;
    }
    logLine("nro-host: exiting through AM");
    /* AM stops this process next, so close the log before appletExit(). */
    logClose();
    appletExit();
    smExit();
}

extern int nroCallEntry(const ConfigEntry* entries, u64 handle, u64 entry,
                        u64 stack_top);

static char g_argv[NRO_ARGV_BYTES];
static char g_next_path[NRO_NEXT_PATH_BYTES];
static char g_next_argv[NRO_NEXT_ARGV_BYTES];
static u8 g_saved_tls[NRO_SAVED_TLS_BYTES];
static const char g_loader_info[] = "sw2-home-tiles nro-host";

#define NRO_HOST_DEBUG_BSD_KEY 0x4f444247u
#define NRO_HOST_FRAME_COUNTER_KEY 0x4f465053u
#define NRO_HOST_FRAME_COUNTER_VERSION 2u
#define KAIHEN_FPS_MAGIC UINT64_C(0x3130305350464B48) /* HKFPS001 */
#define KAIHEN_FPS_VERSION 2u

/* Layout of kaiHEN's KaihenFps version 2, which Status Monitor reads from
 * the loader process. A counting library updates it through the OFPS
 * entry; the loader only resets it for each program. */
typedef struct {
    u64 magic;
    u32 version;
    u32 status;
    u32 seq;
    u32 modules;
    u32 links;
    u32 fps;
    u64 frames;
    u64 last_tick;
    u32 ticks[10];
    u32 ticks_pos;
    u32 windows;
    u32 window_fps[4];
    u32 reserved;
} KaihenFps;

_Static_assert(__builtin_offsetof(KaihenFps, reserved) == 0x70,
               "KaihenFps version 2 layout");

static volatile KaihenFps g_frame_counter __attribute__((aligned(64))) = {
    .magic = KAIHEN_FPS_MAGIC,
    .version = KAIHEN_FPS_VERSION,
};

static void resetFrameCounter(void) {
    volatile KaihenFps* const f = &g_frame_counter;
    __atomic_add_fetch(&f->seq, 1u, __ATOMIC_RELEASE);
    f->status = 0;
    f->fps = 0;
    f->frames = 0;
    f->last_tick = 0;
    for (u32 i = 0; i < 10u; i++) {
        f->ticks[i] = 0;
    }
    f->ticks_pos = 0;
    f->windows = 0;
    for (u32 i = 0; i < 4u; i++) {
        f->window_fps[i] = 0;
    }
    __atomic_add_fetch(&f->seq, 1u, __ATOMIC_RELEASE);
}

/* Syscalls that the donor policy allows, as hbloader passes them. Without
 * these hints, libnx's JIT picks the forbidden CodeMemory syscalls instead of
 * the kaiHEN code-mapping hooks. */
static const u64 g_syscall_hints[3] = {
    UINT64_C(0x007c33fffffffffe),
    0,
    UINT64_C(0x1),
};

static u32 readLe32(const u8* p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) |
           ((u32)p[3] << 24);
}

static bool pageAligned(u64 size) {
    return (size & (PAGE_BYTES - 1u)) == 0u;
}

static void nroHostLog(const char* message) {
    logLine("nro-host: %s", message);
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

static u8* takeStaging(u64 size) {
    const u64 aligned = (size + PAGE_BYTES - 1u) & ~(u64)(PAGE_BYTES - 1u);
    if (aligned > g_staging_size) {
        return NULL;
    }
    u8* const out = g_staging;
    g_staging += aligned;
    g_staging_size -= aligned;
    return out;
}

/* libnx envSetNextLoad receives the same SD paths as under hbloader:
 * "sdmc:/..." or an absolute "/..." path. */
static bool nextPathToFs(const char* requested, char* out, size_t cap) {
    if (!requested || !out || cap == 0u) {
        return false;
    }
    const size_t prefix_len = strlen(MOUNTER_SD_PREFIX);
    int written;
    if (strncmp(requested, MOUNTER_SD_PREFIX, prefix_len) == 0 &&
        requested[prefix_len] == '/') {
        written = snprintf(out, cap, "%s", requested);
    } else if (requested[0] == '/') {
        written = snprintf(out, cap, "%s%s", MOUNTER_SD_PREFIX, requested);
    } else {
        return false;
    }
    return written > 0 && (size_t)written < cap;
}

/* Matches hbloader's unload of a returned NRO before the next one runs: drop
 * the JIT mappings and every NRO of this ldr:ro session so its heap pages and
 * staging memory can be reused. */
static Result releaseNroResources(void) {
    const u64 pid_placeholder = 0;
    u64 released = 0;
    Result rc = serviceDispatchInOut(ldrRoGetServiceSession(),
                                     KAIHEN_RO_RELEASE_JIT_CODE,
                                     pid_placeholder, released,
                                     .in_send_pid = true);
    if (R_FAILED(rc)) {
        return rc;
    }
    return serviceDispatchInOut(ldrRoGetServiceSession(),
                                KAIHEN_RO_RELEASE_NROS, pid_placeholder,
                                released, .in_send_pid = true);
}

/* Opens a session of HEN's homebrew interface through the ldr:ro session
 * bound to this process. The caller owns the returned session. */
static Result openHenSession(Service* out) {
    Handle session = INVALID_HANDLE;
    const u64 pid_placeholder = 0;
    const Result rc = serviceDispatchIn(
        ldrRoGetServiceSession(), KAIHEN_RO_GET_HOMEBREW_SESSION,
        pid_placeholder, .in_send_pid = true,
        .out_handle_attrs = {SfOutHandleAttr_HipcCopy},
        .out_handles = &session);
    if (R_SUCCEEDED(rc)) {
        serviceCreate(out, session);
    }
    return rc;
}

/* Gets a copy of one of HEN's sessions: its FS proxy root, SM proxy, or
 * fsp-ldr root. The caller owns the returned handle. */
static Result henCloneHandle(Service* hen, u32 command, Handle* out) {
    return serviceDispatch(hen, command,
        .out_handle_attrs = {SfOutHandleAttr_HipcCopy},
        .out_handles = out);
}

/* A program that shrank the process heap gives the room back before the next
 * NRO gets a heap override over the same region. */
static bool restoreNroHeapRegion(void) {
    u64 current = 0;
    if (R_SUCCEEDED(svcGetInfo(&current, InfoType_HeapRegionSize,
                               CUR_PROCESS_HANDLE, 0)) &&
        current == g_heap_size) {
        return true;
    }
    void* base = NULL;
    const Result rc = svcSetHeapSize(&base, g_heap_size);
    if (R_FAILED(rc) || base != (void*)g_heap_base) {
        logLine("nro-host: cannot restore heap rc=0x%x", (u32)rc);
        return false;
    }
    return true;
}

static int enterNro(const ConfigEntry* entries, u64 mapped, u64 stack_top) {
    /* The target's runtime replaces the reent and thread pointers at the end
     * of this thread's TLS; restore the host's before using libc again. */
    u8* const tls = (u8*)armGetTls();
    memcpy(g_saved_tls, tls + NRO_SAVED_TLS_OFFSET, NRO_SAVED_TLS_BYTES);
    const int result = nroCallEntry(entries, ~0ull, mapped, stack_top);
    memcpy(tls + NRO_SAVED_TLS_OFFSET, g_saved_tls, NRO_SAVED_TLS_BYTES);
    return result;
}

// Forwarding a sys module needs smaller buffers than libounce's defaults.
static const BsdInitConfig g_bsd_config = {
    .version = 1,
    .tcp_tx_buf_size = 0x8000,
    .tcp_rx_buf_size = 0x10000,
    .tcp_tx_buf_max_size = 0x8000,
    .tcp_rx_buf_max_size = 0x10000,
    .udp_tx_buf_size = 0x2400,
    .udp_rx_buf_size = 0xA500,
    .sb_efficiency = 4,
};

/* The loader reads exactly the size described by the segment table. */
static bool nsoImageSize(const u8 header[NSO_HEADER_BYTES], u64* out) {
    if (memcmp(header, "NSO0", 4) != 0) {
        return false;
    }
    const u32 flags = readLe32(header + 0x0Cu);
    u64 end = NSO_HEADER_BYTES;
    for (u32 i = 0; i < 3u; i++) {
        const u64 offset = readLe32(header + 0x10u + i * 0x10u);
        const u64 size = (flags & (1u << i))
                             ? readLe32(header + 0x60u + i * 4u)
                             : readLe32(header + 0x18u + i * 0x10u);
        if (offset + size > end) {
            end = offset + size;
        }
    }
    *out = end;
    return end > NSO_HEADER_BYTES;
}

static bool socketReady(int fd, short events) {
    struct pollfd poll_fd = {.fd = fd, .events = events};
    return bsdPoll(&poll_fd, 1, LOADER_TIMEOUT_MS) == 1 &&
           (poll_fd.revents & events) != 0;
}

static bool sendAll(int fd, const u8* data, size_t size) {
    while (size > 0u) {
        if (!socketReady(fd, POLLOUT)) {
            return false;
        }
        const ssize_t sent = bsdSend(fd, data, size, 0);
        if (sent <= 0) {
            return false;
        }
        data += sent;
        size -= (size_t)sent;
    }
    return true;
}

static bool receiveAll(int fd, u8* data, size_t size) {
    while (size > 0u) {
        if (!socketReady(fd, POLLIN)) {
            return false;
        }
        const ssize_t got = bsdRecv(fd, data, size, 0);
        if (got <= 0) {
            return false;
        }
        data += got;
        size -= (size_t)got;
    }
    return true;
}

static bool streamFile(int socket_fd, int file_fd, u64 remaining) {
    static u8 chunk[SEND_CHUNK_BYTES];
    while (remaining > 0u) {
        const size_t want =
            remaining > sizeof(chunk) ? sizeof(chunk) : (size_t)remaining;
        if (!readExact(file_fd, chunk, want) ||
            !sendAll(socket_fd, chunk, want)) {
            return false;
        }
        remaining -= want;
    }
    return true;
}

/* Logs the CNL1 answer; status 0 means the module started. */
static bool loaderAccepted(int fd) {
    u8 frame[CNL1_FRAME_BYTES];
    if (!receiveAll(fd, frame, sizeof(frame)) ||
        readLe32(frame) != CNL1_MAGIC) {
        nroHostLog("no answer from the loader");
        return false;
    }
    const u32 status = (u32)frame[4] | ((u32)frame[5] << 8);
    char text[128];
    size_t length = readLe32(frame + 8u);
    if (length >= sizeof(text)) {
        length = sizeof(text) - 1u;
    }
    if (!receiveAll(fd, (u8*)text, length)) {
        length = 0u;
    }
    text[length] = '\0';
    logLine("nro-host: loader status %u: %s", status, text);
    return status == 0u;
}

static int launchSysModule(const char* path) {
    const int file_fd = open(path, O_RDONLY);
    if (file_fd < 0) {
        nroHostLog("cannot open target NSO");
        return 6;
    }
    u8 header[NSO_HEADER_BYTES];
    u64 size = 0;
    if (!readExact(file_fd, header, sizeof(header)) ||
        !nsoImageSize(header, &size) || lseek(file_fd, 0, SEEK_SET) != 0) {
        close(file_fd);
        nroHostLog("target is not an NSO0");
        return 7;
    }
    const Result rc = bsdInitialize(&g_bsd_config, 1u,
                                    BsdServiceType_User |
                                        BsdServiceType_System);
    if (R_FAILED(rc)) {
        close(file_fd);
        logLine("nro-host: bsd unavailable rc=0x%x", (u32)rc);
        return 15;
    }
    int result = 16;
    const int fd = bsdSocket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_len = sizeof(address);
    address.sin_family = AF_INET;
    address.sin_port = htons(LOADER_PORT);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (fd < 0 ||
        bsdConnect(fd, (struct sockaddr*)&address, sizeof(address)) != 0) {
        nroHostLog("the loader is not answering on port 6767");
    } else if (!streamFile(fd, file_fd, size)) {
        nroHostLog("cannot send the NSO to the loader");
    } else if (loaderAccepted(fd)) {
        result = 0;
    }
    if (fd >= 0) {
        bsdClose(fd);
    }
    bsdExit();
    close(file_fd);
    return result;
}

static void cleanupOwnSaveData(Handle fs_root, u64 program_id);

/* Runs the NRO path, and follows envSetNextLoad paths in this process like
 * hbloader does. The returned value is the last NRO's result. */
static int runNro(const char* initial_path, u64 program_id) {
    char target_path[NRO_TITLE_FS_PATH_MAX];
    if (snprintf(target_path, sizeof(target_path), "%s", initial_path) >=
        (int)sizeof(target_path)) {
        nroHostLog("target NRO path is too long");
        return 2;
    }
    snprintf(g_argv, sizeof(g_argv), "%s", initial_path);
    snprintf(g_next_argv, sizeof(g_next_argv), "%s", initial_path);
    g_next_path[0] = '\0';
    u64 last_result = 0;
    bool ldr_ready = false;
    bool hen_checked = false;
    bool hen_ready = false;
    bool save_cleaned = false;
    Service hen = {0};
    Handle fs_root = INVALID_HANDLE;
    Handle process_handle = INVALID_HANDLE;

    for (;;) {
        resetStaging();
        int fd = open(target_path, O_RDONLY);
        if (fd < 0) {
            logLine("nro-host: cannot open target NRO %s", target_path);
            return 6;
        }
        u8 header[0x80];
        NroLayout layout;
        if (!readExact(fd, header, sizeof(header)) ||
            !parseNroHeader(header, &layout)) {
            close(fd);
            logLine("nro-host: %s is not a loadable NRO0", target_path);
            return 7;
        }

        u8* image = takeStaging(layout.image_size);
        if (!image) {
            close(fd);
            nroHostLog("out of memory for NRO image");
            return 8;
        }
        if (lseek(fd, 0, SEEK_SET) != 0 ||
            !readExact(fd, image, layout.image_size)) {
            close(fd);
            nroHostLog("cannot read NRO image");
            return 9;
        }
        close(fd);

        u8* bss = NULL;
        if (layout.bss_size > 0u) {
            bss = takeStaging(layout.bss_size);
            if (!bss) {
                nroHostLog("out of memory for NRO bss");
                return 10;
            }
            memset(bss, 0, layout.bss_size);
        }
        u8* stack = takeStaging(NRO_STACK_BYTES);
        if (!stack) {
            nroHostLog("out of memory for NRO stack");
            return 11;
        }
        u8* const nro_heap = g_staging;
        const u64 nro_heap_size = g_staging_size;
        if (nro_heap_size < PAGE_BYTES) {
            nroHostLog("out of memory for NRO heap");
            return 12;
        }
        logLine("nro-host: heap override 0x%llx size=0x%llx (region 0x%llx size=0x%llx)",
                (unsigned long long)(uintptr_t)nro_heap,
                (unsigned long long)nro_heap_size,
                (unsigned long long)(uintptr_t)g_heap_base,
                (unsigned long long)g_heap_size);

        // The log stays open through ldr:ro setup so its failures reach the
        // SD log; it is closed just before the target NRO runs.
        logLine("nro-host: SD mounted, target %s", target_path);

        Result rc;
        if (!ldr_ready) {
            rc = ldrRoInitialize();
            if (R_FAILED(rc)) {
                logLine("nro-host: ldr:ro unavailable (donor must declare "
                        "ldr:ro) rc=0x%x", (u32)rc);
                return 13;
            }
            ldr_ready = true;
            logLine("nro-host: ldr:ro initialized");
        }
        if (!hen_checked) {
            hen_checked = true;
            rc = openHenSession(&hen);
            if (R_SUCCEEDED(rc)) {
                hen_ready = true;
                const Result root_rc =
                    henCloneHandle(&hen, HEN_GET_FILESYSTEM_ROOT, &fs_root);
                if (R_FAILED(root_rc)) {
                    fs_root = INVALID_HANDLE;
                    logLine("nro-host: HEN FS root unavailable rc=0x%x",
                            (u32)root_rc);
                }
                const Result process_rc = henCloneHandle(
                    &hen, HEN_GET_PROCESS_HANDLE, &process_handle);
                if (R_FAILED(process_rc)) {
                    process_handle = INVALID_HANDLE;
                    logLine("nro-host: HEN process handle unavailable "
                            "rc=0x%x", (u32)process_rc);
                }
            } else {
                logLine("nro-host: HEN session unavailable rc=0x%x",
                        (u32)rc);
            }
        }
        if (!save_cleaned) {
            save_cleaned = true;
            if (fs_root != INVALID_HANDLE) {
                cleanupOwnSaveData(fs_root, program_id);
            } else {
                logLine("nro-host: save cleanup skipped: HEN FS root unavailable");
            }
        }
        u64 mapped = 0;
        const u64 bss_address =
            layout.bss_size > 0u ? (u64)(uintptr_t)bss : 0u;
        rc = ldrRoLoadNro(&mapped, (u64)(uintptr_t)image, layout.image_size,
                          bss_address, layout.bss_size);
        if (R_FAILED(rc) || mapped == 0u) {
            logLine("nro-host: NRO mapping failed rc=0x%x", (u32)rc);
            return 14;
        }
        logLine("nro-host: NRO mapped at 0x%llx size=0x%x bss=0x%x",
                (unsigned long long)mapped, layout.image_size,
                layout.bss_size);

        /* ldr:ro moves the source staging pages into the NRO's code mapping,
         * so the image must be inspected at the mapped address afterwards. */
        NroOunceInfo ounce = {0};
        const bool switch2_program =
            nroGetOunceInfo((const void*)(uintptr_t)mapped,
                            layout.image_size, &ounce) &&
            ounce.platform == NroPlatform_Switch2;
        Handle sm_proxy = INVALID_HANDLE;
        Handle loader_root = INVALID_HANDLE;
        if (hen_ready) {
            const Result sm_rc =
                henCloneHandle(&hen, HEN_GET_SERVICE_MANAGER, &sm_proxy);
            if (R_FAILED(sm_rc)) {
                sm_proxy = INVALID_HANDLE;
                logLine("nro-host: HEN SM proxy unavailable rc=0x%x",
                        (u32)sm_rc);
            }
            if (switch2_program) {
                const Result ldr_rc =
                    henCloneHandle(&hen, HEN_GET_LOADER_ROOT, &loader_root);
                if (R_FAILED(ldr_rc)) {
                    loader_root = INVALID_HANDLE;
                    logLine("nro-host: HEN fsp-ldr root unavailable rc=0x%x",
                            (u32)ldr_rc);
                }
            }
        }
        logLine("nro-host: overrides fs-root=0x%x sm=0x%x fsp-ldr=0x%x switch2=%u",
                (unsigned)fs_root, (unsigned)sm_proxy,
                (unsigned)loader_root, switch2_program ? 1u : 0u);

        resetFrameCounter();
        ConfigEntry entries[20];
        size_t count = 0;
        entries[count++] = (ConfigEntry){
            .Key = EntryType_MainThreadHandle,
            .Flags = 0,
            .Value = {envGetMainThreadHandle(), 0},
        };
        entries[count++] = (ConfigEntry){
            .Key = EntryType_ProcessHandle,
            .Flags = 0,
            .Value = {process_handle != INVALID_HANDLE
                          ? (u64)process_handle
                          : (u64)CUR_PROCESS_HANDLE,
                      0},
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
            .Value = {(u64)(uintptr_t)nro_heap, nro_heap_size},
        };
        entries[count++] = (ConfigEntry){
            .Key = EntryType_Argv,
            .Flags = 0,
            .Value = {0, (u64)(uintptr_t)g_argv},
        };
        entries[count++] = (ConfigEntry){
            .Key = EntryType_NextLoadPath,
            .Flags = 0,
            .Value = {(u64)(uintptr_t)g_next_path,
                      (u64)(uintptr_t)g_next_argv},
        };
        entries[count++] = (ConfigEntry){
            .Key = EntryType_LastLoadResult,
            .Flags = 0,
            .Value = {last_result, 0},
        };
        entries[count++] = (ConfigEntry){
            .Key = EntryType_SyscallAvailableHint,
            .Flags = 0,
            .Value = {g_syscall_hints[0], g_syscall_hints[1]},
        };
        entries[count++] = (ConfigEntry){
            .Key = EntryType_SyscallAvailableHint2,
            .Flags = 0,
            .Value = {g_syscall_hints[2], 0},
        };
        entries[count++] = (ConfigEntry){
            .Key = EntryType_RandomSeed,
            .Flags = 0,
            .Value = {randomGet64(), randomGet64()},
        };
        entries[count++] = (ConfigEntry){
            .Key = EntryType_UserIdStorage,
            .Flags = 0,
            .Value = {0, 0},
        };
        entries[count++] = (ConfigEntry){
            .Key = EntryType_HosVersion,
            .Flags = 0,
            .Value = {NRO_HOST_HOS_VERSION, NRO_HOST_LOADER_MARKER},
        };
        /* hbloader keeps no debug BSD client while an NRO runs. */
        entries[count++] = (ConfigEntry){
            .Key = NRO_HOST_DEBUG_BSD_KEY,
            .Flags = 0,
            .Value = {0, UINT32_MAX},
        };
        /* HEN's FS root is already initialized, and libounce clones an
         * fsp-srv override without SetCurrentProcess. The override keeps the
         * FS process identity that can enumerate saves and open ExeFS, which
         * the donor's plain fsp-srv session cannot. */
        if (fs_root != INVALID_HANDLE) {
            entries[count++] = (ConfigEntry){
                .Key = EntryType_OverrideService,
                .Flags = 0,
                .Value = {
                    smServiceNameToU64(smEncodeName("fsp-srv")),
                    (u64)fs_root,
                },
            };
        }
        /* RO allows one initialized session per PID. The NRO runs in the
         * host's process, so it borrows the host's handle instead of
         * reopening ldr:ro. */
        entries[count++] = (ConfigEntry){
            .Key = EntryType_OverrideService,
            .Flags = 0,
            .Value = {
                smServiceNameToU64(smEncodeName("ldr:ro")),
                (u64)ldrRoGetServiceSession()->session,
            },
        };
        /* Each program gets its own session on HEN's SM proxy. Service
         * lookups then use HEN's process identity instead of the donor's
         * narrower service list, and a malformed request closes only this
         * program's session. Fall back to the host's sm: handle when HEN
         * is unavailable. */
        entries[count++] = (ConfigEntry){
            .Key = EntryType_OverrideService,
            .Flags = 0,
            .Value = {
                smServiceNameToU64(smEncodeName("sm:")),
                sm_proxy != INVALID_HANDLE
                    ? (u64)sm_proxy
                    : (u64)smGetServiceSession()->session,
            },
        };
        /* Switch 2 programs also borrow a clone of HEN's fsp-ldr root for
         * ExeFS access. libounce does not send SetCurrentProcess on this
         * override because every clone shares Loader's root object. */
        if (loader_root != INVALID_HANDLE) {
            entries[count++] = (ConfigEntry){
                .Key = EntryType_OverrideService,
                .Flags = 0,
                .Value = {
                    smServiceNameToU64(smEncodeName("fsp-ldr")),
                    (u64)loader_root,
                },
            };
        }
        entries[count++] = (ConfigEntry){
            .Key = NRO_HOST_FRAME_COUNTER_KEY,
            .Flags = 0,
            .Value = {(u64)(uintptr_t)&g_frame_counter,
                      NRO_HOST_FRAME_COUNTER_VERSION},
        };
        entries[count++] = (ConfigEntry){
            .Key = EntryType_EndOfList,
            .Flags = 0,
            .Value = {(u64)(uintptr_t)g_loader_info,
                      sizeof(g_loader_info)},
        };

        const u64 stack_top =
            ((u64)(uintptr_t)(stack + NRO_STACK_BYTES)) & ~0xFull;
        logLine("nro-host: entering NRO at 0x%llx",
                (unsigned long long)mapped);

        g_next_path[0] = '\0';
        fsdevUnmountAll();
        fsExit();
        logClose();

        const int result = enterNro(entries, mapped, stack_top);
        if (sm_proxy != INVALID_HANDLE) {
            svcCloseHandle(sm_proxy);
        }
        if (loader_root != INVALID_HANDLE) {
            svcCloseHandle(loader_root);
        }
        logLine("nro-host: NRO returned %d", result);
        last_result = (u64)(u32)result;
        logClose();

        if (g_next_path[0] == '\0') {
            return result;
        }
        const Result release_rc = releaseNroResources();
        if (R_FAILED(release_rc)) {
            logLine("nro-host: cannot release NRO rc=0x%x",
                    (u32)release_rc);
            return result;
        }
        if (!restoreNroHeapRegion()) {
            return result;
        }
        char next_fs_path[NRO_TITLE_FS_PATH_MAX];
        if (!nextPathToFs(g_next_path, next_fs_path,
                          sizeof(next_fs_path))) {
            logLine("nro-host: invalid next NRO path %s", g_next_path);
            return result;
        }
        snprintf(g_argv, sizeof(g_argv), "%s", g_next_argv);
        snprintf(target_path, sizeof(target_path), "%s", next_fs_path);
        logLine("nro-host: next NRO %s", target_path);
        rc = fsInitialize();
        if (R_FAILED(rc)) {
            logLine("nro-host: fsInitialize for next NRO failed rc=0x%x",
                    (u32)rc);
            return result;
        }
        rc = fsdevMountSdmc();
        if (R_FAILED(rc)) {
            logLine("nro-host: fsdevMountSdmc for next NRO failed rc=0x%x",
                    (u32)rc);
            return result;
        }
    }
}

/* Tiles that asked for a user got an empty Account save at launch. Tiles no
 * longer ask, but those saves can remain. The tile NACP declares a 1 MiB user
 * save and a 1 MiB journal, which gives a raw save image of 0x254000 bytes;
 * writing files does not change that size unless the NRO explicitly extends the
 * save. */
#define NRO_HOST_SAVE_IMAGE_BYTES 0x254000ull
/* FS result returned when the automatically created save has no filesystem
 * yet (seen through the save API and the WebFile Manager on firmware 23.0.1). */
#define NRO_HOST_SAVE_UNINITIALIZED_VALUE 0x21a202u

/* HEN's fsp-srv root carries the FS identity allowed to enumerate and delete
 * saves; the donor's plain fsp-srv session lacks that permission. Dispatch the
 * root commands on a borrowed handle instead of changing libnx's global FS
 * session, which also serves the log and SD mount. */
static Result fsRootOpenSaveInfoReader(Service* root,
                                       FsSaveDataInfoReader* out, u8 space,
                                       const FsSaveDataFilter* filter) {
    const struct {
        u8 save_data_space_id;
        u8 pad[7];
        FsSaveDataFilter filter;
    } in = { space, {0}, *filter };
    return serviceDispatchIn(root, 68, in,
        .out_num_objects = 1,
        .out_objects = &out->s);
}

static Result fsRootOpenReadOnlySaveData(Service* root, FsFileSystem* out,
                                         u8 space,
                                         const FsSaveDataAttribute* attr) {
    const struct {
        u8 save_data_space_id;
        u8 pad[7];
        FsSaveDataAttribute attr;
    } in = { space, {0}, *attr };
    return serviceDispatchIn(root, 53, in,
        .out_num_objects = 1,
        .out_objects = &out->s);
}

static Result fsRootDeleteSaveData(Service* root, u8 space, u64 save_id) {
    const struct {
        u8 save_data_space_id;
        u64 save_id;
    } in = { space, save_id };
    return serviceDispatchIn(root, 25, in);
}

static bool ownSaveIsEmpty(Service* fs_root, const FsSaveDataInfo* info,
                           Result* open_rc) {
    FsSaveDataAttribute attr;
    memset(&attr, 0, sizeof(attr));
    attr.application_id = info->application_id;
    attr.uid = info->uid;
    attr.save_data_type = FsSaveDataType_Account;
    attr.save_data_rank = info->save_data_rank;
    attr.save_data_index = info->save_data_index;

    FsFileSystem save_fs;
    *open_rc = fsRootOpenReadOnlySaveData(
        fs_root, &save_fs, info->save_data_space_id, &attr);
    if (R_FAILED(*open_rc)) {
        return R_VALUE((u32)*open_rc) ==
               NRO_HOST_SAVE_UNINITIALIZED_VALUE;
    }

    FsDir dir;
    Result rc = fsFsOpenDirectory(&save_fs, "/",
                                  FsDirOpenMode_ReadDirs |
                                      FsDirOpenMode_ReadFiles |
                                      FsDirOpenMode_NoFileSize,
                                  &dir);
    if (R_FAILED(rc)) {
        fsFsClose(&save_fs);
        *open_rc = rc;
        return false;
    }
    FsDirectoryEntry entry;
    s64 count = 0;
    rc = fsDirRead(&dir, &count, 1u, &entry);
    fsDirClose(&dir);
    fsFsClose(&save_fs);
    if (R_FAILED(rc)) {
        *open_rc = rc;
        return false;
    }
    return count == 0;
}

/* Removes only an empty Account save left by launching this Home Tile.
 * The filters keep other users, types and especially every other title out of
 * reach; a save containing files or with another raw size is kept. */
static void cleanupOwnSaveData(Handle fs_root, u64 program_id) {
    Service root;
    serviceCreate(&root, fs_root);
    root.own_handle = false;

    FsSaveDataFilter filter;
    memset(&filter, 0, sizeof(filter));
    filter.filter_by_application_id = true;
    filter.filter_by_save_data_type = true;
    filter.save_data_rank = FsSaveDataRank_Primary;
    filter.attr.application_id = program_id;
    filter.attr.save_data_type = FsSaveDataType_Account;

    FsSaveDataInfoReader reader;
    Result rc = fsRootOpenSaveInfoReader(
        &root, &reader, FsSaveDataSpaceId_User, &filter);
    if (R_FAILED(rc)) {
        logLine("nro-host: save cleanup reader failed rc=0x%x", (u32)rc);
        return;
    }

    unsigned scanned = 0;
    unsigned deleted = 0;
    unsigned kept = 0;
    for (;;) {
        FsSaveDataInfo batch[8];
        s64 got = 0;
        rc = fsSaveDataInfoReaderRead(&reader, batch, 8u, &got);
        if (R_FAILED(rc)) {
            logLine("nro-host: save cleanup read failed rc=0x%x", (u32)rc);
            break;
        }
        if (got <= 0) {
            break;
        }
        for (s64 i = 0; i < got; i++) {
            const FsSaveDataInfo* info = &batch[i];
            if (info->application_id != program_id ||
                info->save_data_space_id != FsSaveDataSpaceId_User ||
                info->save_data_type != FsSaveDataType_Account ||
                info->save_data_rank != FsSaveDataRank_Primary ||
                info->system_save_data_id != 0u ||
                (info->uid.uid[0] == 0 && info->uid.uid[1] == 0)) {
                continue;
            }
            scanned++;
            Result open_rc = 0;
            const bool empty = ownSaveIsEmpty(&root, info, &open_rc);
            const bool initial_size =
                (u64)info->size == NRO_HOST_SAVE_IMAGE_BYTES;
            logLine("nro-host: save id=0x%llx size=%llu initial=%u empty=%u "
                    "open=0x%x",
                    (unsigned long long)info->save_data_id,
                    (unsigned long long)info->size, initial_size ? 1u : 0u,
                    empty ? 1u : 0u, (u32)open_rc);
            if (!initial_size || !empty) {
                kept++;
                continue;
            }
            const Result del_rc = fsRootDeleteSaveData(
                &root, info->save_data_space_id, info->save_data_id);
            if (R_SUCCEEDED(del_rc)) {
                deleted++;
            } else {
                kept++;
                logLine("nro-host: save delete 0x%llx failed rc=0x%x",
                        (unsigned long long)info->save_data_id,
                        (u32)del_rc);
            }
        }
    }
    fsSaveDataInfoReaderClose(&reader);
    logLine("nro-host: own saves scanned=%u deleted=%u kept=%u", scanned,
            deleted, kept);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    // Share the mounter's log directory without appending to the same file.
    logSetComponent("nro-host");
    if (!g_heap_base) {
        logLine("nro-host: process heap unavailable total=0x%llx used=0x%llx rc=0x%x/0x%x",
                (unsigned long long)g_mem_total,
                (unsigned long long)g_mem_used, g_mem_total_rc,
                g_mem_used_rc);
        return 1;
    }
    u64 sys_total = 0;
    u64 sys_used = 0;
    svcGetInfo(&sys_total, InfoType_SystemResourceSizeTotal,
               CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&sys_used, InfoType_SystemResourceSizeUsed,
               CUR_PROCESS_HANDLE, 0);
    logLine("nro-host: memory total=0x%llx used=0x%llx sys=0x%llx/0x%llx",
            (unsigned long long)g_mem_total,
            (unsigned long long)g_mem_used,
            (unsigned long long)sys_total, (unsigned long long)sys_used);

    u64 program_id = 0;
    Result rc = svcGetInfo(&program_id, InfoType_ProgramId,
                           CUR_PROCESS_HANDLE, 0);
    if (R_FAILED(rc) || program_id == 0u) {
        nroHostLog("cannot read own program id");
        return 1;
    }
    rc = smInitialize();
    if (R_FAILED(rc)) {
        nroHostLog("smInitialize failed");
        return 3;
    }
    rc = fsInitialize();
    if (R_FAILED(rc)) {
        nroHostLog("fsInitialize failed");
        return 4;
    }
    rc = fsdevMountSdmc();
    if (R_FAILED(rc)) {
        nroHostLog("fsdevMountSdmc failed (FS policy bit 63 missing?)");
        return 5;
    }

    char sd_path[NRO_TITLE_PATH_MAX];
    TitleIdLookupTrace lookup_trace;
    const TitleIdLookupResult lookup = titleIdLookupPathWithFallback(
        MOUNTER_IDS_PATH, MOUNTER_IDS_TMP_PATH, program_id, sd_path,
        &lookup_trace);
    if (lookup != TITLE_ID_LOOKUP_FOUND) {
        logLine("nro-host: program id 0x%016llx lookup failed: %s: %s; %s: %s",
                (unsigned long long)program_id, MOUNTER_IDS_PATH,
                lookupResultName(lookup_trace.ids_result),
                MOUNTER_IDS_TMP_PATH,
                lookup_trace.tmp_read
                    ? lookupResultName(lookup_trace.tmp_result)
                    : "not read");
        return 2;
    }
    if (lookup_trace.tmp_read) {
        logLine("nro-host: program id 0x%016llx found in %s (%s: %s)",
                (unsigned long long)program_id, MOUNTER_IDS_TMP_PATH,
                MOUNTER_IDS_PATH,
                lookupResultName(lookup_trace.ids_result));
    }
    if (!titlePathIsNro(sd_path) && !titlePathIsNso(sd_path)) {
        logLine("nro-host: ids.txt path %s is not an .nro or .nso", sd_path);
        return 2;
    }
    char path[NRO_TITLE_FS_PATH_MAX];
    if (!titlePathToFs(sd_path, path, sizeof(path))) {
        logLine("nro-host: ids.txt path is too long");
        return 2;
    }

    if (titlePathIsNso(path)) {
        return launchSysModule(path);
    }
    return runNro(path, program_id);
}
