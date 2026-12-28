#include "fs_patch.h"
#include "heap.h"
#include "home.h"
#include "install.h"
#include "menu.h"
#include "mounter/power.h"
#include "running.h"
#include "shared/title_files.h"
#include "sw2log.h"

#include <kaihen/plugin.h>
#include <string.h>

u32 __nx_applet_type = AppletType_None;
/* heap.c replaces __libnx_initheap to try the legacy mounter's 32 MiB and
 * smaller budgets when the shared system pool refuses it. */
void __appInit(void) {}
void __appExit(void) {}

_Static_assert(sizeof(TileReply) <= KAIHEN_PLUGIN_MESSAGE_SIZE, "reply too large");

static bool g_active;
static bool g_shutdown;
static uint64_t g_running_id;
static Mutex g_lock;
static TileRouter g_router;

static Result dispatch(u32 command, const void* input, size_t input_size,
                       void* output, size_t* output_size, void* context) {
    (void)context;
    if (command != TILE_ROUTE_COMMAND || input_size < sizeof(TileRequest)) {
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    TileRequest request;
    TileReply reply = {0};
    memcpy(&request, input, sizeof(request));
    mutexLock(&g_lock);
    const bool ok = g_shutdown || !g_active || tileRoute(&g_router, &request, &reply);
    if (ok && !request.offset) {
        if (reply.action == TILE_LAUNCH_NRO &&
            !homeCanLaunch(request.program_id, g_router.path)) {
            // Never hand the launcher a file mid-upload or a remapped ID
            // until the scanner has accepted the new binding.
            g_router.next_offset = 0;
            reply = (TileReply){0};
        }
        logLine("launcher: title=%016llx pid=%llu action=%u",
                (unsigned long long)request.program_id,
                (unsigned long long)request.pid, (unsigned)reply.action);
    }
    mutexUnlock(&g_lock);
    if (!ok) {
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    memcpy(output, &reply, sizeof(reply));
    *output_size = sizeof(reply);
    return 0;
}

static void shutdownMenu(void) {
    mutexLock(&g_lock);
    g_shutdown = true;
    homeStop(g_running_id);
    if (g_active) {
        if (menuRestore()) {
            logLine("plugin: restored original hbmenu");
            g_active = false;
        } else {
            logLine("plugin: restore failed; check " TILE_ORIGINAL_MENU);
        }
    }
    mutexUnlock(&g_lock);
}

#define DONOR_FETCH_TIMEOUT_MS 15000ull

static uint64_t nowMs(void) {
    return armTicksToNs(armGetSystemTick()) / 1000000ull;
}

static Result runService(Handle ready, Handle control) {
    static PluginService service;
    mutexInit(&g_lock);
    Result rc = pluginServiceStart(&service, control, dispatch, NULL);
    if (R_FAILED(rc)) {
        return rc;
    }
    Handle exit_event;
    rc = pluginServiceAcceptExit(&service, &exit_event);
    if (R_SUCCEEDED(rc)) {
        rc = svcSignalEvent(ready);
    }
    if (R_SUCCEEDED(rc)) {
        const bool power = powerInitialize();
        bool scanning = false;
        bool nso = false;
        bool catalog_started = false;
        bool donor_pending = false;
        bool fs_started = false;
        bool fs_ready = false;
        uint64_t donor_deadline_ms = 0;

        mutexLock(&g_lock);
        if (!menuActivate(&g_active)) {
            logLine("plugin: proxy activation failed; check menu and backup files");
        }
        if (homePrepareDirectories()) {
            if (installStart(MOUNTER_SD_PREFIX)) {
                scanning = homeStart(g_active);
                nso = scanning && installAvailable();
                catalog_started = true;
            } else {
                /* Without a cached donor, start the catalog only after the
                 * FS patches are ready and the installed-title search ran,
                 * so every tile uses the donor's title-id range. */
                donor_pending = true;
            }
        }
        mutexUnlock(&g_lock);
        if (catalog_started && nso) {
            fsPatchStart();
            fs_started = true;
        } else if (donor_pending) {
            fsPatchStart();
            fs_started = true;
            donor_deadline_ms = nowMs() + DONOR_FETCH_TIMEOUT_MS;
        }
        logLine("plugin: ready, proxy=%d PSC=%d scan=%d nso=%d pending=%d "
                "heap=%uKiB",
                g_active, power, scanning, nso, donor_pending,
                (unsigned)(pluginHeapBytes() / 1024u));
        uint64_t next_poll_ms = 0;
        while (!g_shutdown) {
            if (fs_started && !fs_ready && !fsPatchFailed() && fsPatchPoll()) {
                fs_ready = true;
                if (catalog_started) {
                    /* Run the catalog immediately so NSO titles can be
                     * mounted without waiting for the five-second poll. */
                    next_poll_ms = 0;
                }
            }
            if (donor_pending) {
                const bool timed_out = nowMs() >= donor_deadline_ms;
                const bool fs_failed = fsPatchFailed();
                if (fs_ready || timed_out || fs_failed) {
                    donor_pending = false;
                    if (fs_ready) {
                        logLine("plugin: searching installed applications "
                                "for a donor");
                        const bool fetched =
                            installAcquire(MOUNTER_SD_PREFIX);
                        logLine("plugin: donor %s",
                                fetched ? "acquired" : "unavailable");
                        if (!fetched) {
                            fsPatchStop();
                            fs_started = false;
                            fs_ready = false;
                        }
                    } else {
                        logLine("plugin: donor search skipped (%s)",
                                fs_failed ? "FS patches failed" : "timeout");
                        fsPatchStop();
                        fs_started = false;
                        fs_ready = false;
                    }
                    mutexLock(&g_lock);
                    scanning = homeStart(g_active);
                    nso = scanning && installAvailable();
                    catalog_started = true;
                    mutexUnlock(&g_lock);
                    logLine("plugin: catalog ready, scan=%d nso=%d", scanning,
                            nso);
                    next_poll_ms = 0;
                }
            }
            const uint64_t now_ms = nowMs();
            if (catalog_started && now_ms >= next_poll_ms) {
                const uint64_t running_id = runningApplicationId();
                mutexLock(&g_lock);
                g_running_id = running_id;
                const uint32_t delay_ms = homePoll(running_id,
                                                   nso && fs_ready);
                mutexUnlock(&g_lock);
                next_poll_ms = nowMs() + delay_ms;
            }
            rc = waitSingleHandle(exit_event, 200000000ull);
            if (rc != KERNELRESULT(TimedOut)) {
                break;
            }
            rc = 0;
            if (power) {
                powerPoll(shutdownMenu);
            }
        }
        fsPatchStop();
        if (!g_shutdown) {
            shutdownMenu();
        }
        powerExit();
    }
    const Result stop = pluginServiceStop(&service);
    return R_FAILED(rc) ? rc : stop;
}

int main(void) {
    Handle ready, control;
    Result rc = pluginRuntimeInitializeWithService(&ready, &control);
    if (R_FAILED(rc)) {
        return 1;
    }
    rc = fsInitialize();
    if (R_SUCCEEDED(rc)) {
        rc = fsdevMountSdmc();
        if (R_SUCCEEDED(rc)) {
            logSetComponent("plugin");
            rc = runService(ready, control);
            logLine("plugin: stopped rc=0x%x", (unsigned)rc);
            logClose();
            fsdevUnmountDevice("sdmc");
        }
        fsExit();
    }
    pluginRuntimeExit();
    return R_SUCCEEDED(rc) ? 0 : 2;
}
