#include "fs_patch.h"
#include "heap.h"
#include "home.h"
#include "install.h"
#include "mounter/power.h"
#include "running.h"
#include "shared/title_files.h"
#include "shared/title_id.h"
#include "sw2log.h"

#include <kaihen/plugin.h>
#include <string.h>

u32 __nx_applet_type = AppletType_None;
/* heap.c replaces __libnx_initheap to try 32 MiB, then smaller budgets when
 * the shared system pool refuses it. */
void __appInit(void) {}
void __appExit(void) {}

static bool g_shutdown;
static uint64_t g_running_id;

// kaiHEN needs a running service to ask the plugin to stop. The plugin has no
// commands of its own.
static Result dispatch(u32 command, const void* input, size_t input_size,
                       void* output, size_t* output_size, void* context) {
    (void)command;
    (void)input;
    (void)input_size;
    (void)output;
    (void)output_size;
    (void)context;
    return MAKERESULT(Module_Libnx, LibnxError_BadInput);
}

static void removeTiles(void) {
    g_shutdown = true;
    homeStop(g_running_id);
}

#define DONOR_FETCH_TIMEOUT_MS 15000ull

static uint64_t nowMs(void) {
    return armTicksToNs(armGetSystemTick()) / 1000000ull;
}

static Result runService(Handle ready, Handle control) {
    static PluginService service;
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

        if (homePrepareDirectories()) {
            if (installStart(MOUNTER_SD_PREFIX)) {
                scanning = homeStart();
                nso = scanning && installAvailable();
                catalog_started = true;
            } else {
                /* Without a cached donor, start the catalog only after the
                 * FS patches are ready and the installed-title search ran,
                 * so every tile uses the donor's title-id range. */
                donor_pending = true;
            }
        }
        if (catalog_started && nso) {
            fsPatchStart();
            fs_started = true;
        } else if (donor_pending) {
            fsPatchStart();
            fs_started = true;
            donor_deadline_ms = nowMs() + DONOR_FETCH_TIMEOUT_MS;
        }
        logLine("plugin: ready, PSC=%d scan=%d nso=%d pending=%d "
                "heap=%uKiB",
                power, scanning, nso, donor_pending,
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
                            fsPatchStop(true);
                            fs_started = false;
                            fs_ready = false;
                        }
                    } else {
                        logLine("plugin: donor search skipped (%s)",
                                fs_failed ? "FS patches failed" : "timeout");
                        fsPatchStop(true);
                        fs_started = false;
                        fs_ready = false;
                    }
                    scanning = homeStart();
                    nso = scanning && installAvailable();
                    catalog_started = true;
                    logLine("plugin: catalog ready, scan=%d nso=%d", scanning,
                            nso);
                    next_poll_ms = 0;
                }
            }
            const uint64_t now_ms = nowMs();
            if (catalog_started && now_ms >= next_poll_ms) {
                const uint64_t running_id = runningApplicationId();
                g_running_id = running_id;
                const uint32_t delay_ms = homePoll(running_id,
                                                   nso && fs_ready);
                next_poll_ms = nowMs() + delay_ms;
            }
            rc = waitSingleHandle(exit_event, 200000000ull);
            if (rc != KERNELRESULT(TimedOut)) {
                break;
            }
            rc = 0;
            if (power) {
                powerPoll(removeTiles);
            }
        }
        const bool normal_stop = !g_shutdown;
        bool tile_running = false;
        if (normal_stop) {
            tile_running = titleIdIsMounter(runningApplicationId());
            removeTiles();
        }
        if (tile_running) {
            logLine("fs: keeping patches while a mounter title is running");
        }
        fsPatchStop(normal_stop && !tile_running);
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
