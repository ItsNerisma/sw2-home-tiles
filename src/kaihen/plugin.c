#include "donor_fetch.h"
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
#define DONOR_POLL_MS 5000ull
/* After a failure that the next poll would only repeat. */
#define DONOR_RETRY_MS 60000ull

static uint64_t nowMs(void) {
    return armTicksToNs(armGetSystemTick()) / 1000000ull;
}

typedef enum {
    DONOR_READY,
    DONOR_WAITING,   /* None yet. Looks for a new file, game or card. */
    DONOR_SEARCHING, /* Waits for the FS patches to read installed titles. */
    DONOR_GIVEN_UP,  /* This firmware cannot be patched. */
} DonorState;

typedef struct {
    DonorState donor;
    uint64_t donor_next_ms;
    uint64_t donor_deadline_ms;
    uint64_t donor_tried; /* Fingerprint of the last titles searched. */
    bool catalog_started;
    bool nso;
    bool fs_ready;
    uint64_t next_poll_ms;
} PluginState;

static PluginState g_state = {.donor = DONOR_WAITING};

/* The title ids depend on the donor: once one is found, a catalog that runs
 * without it must be stopped and started again. */
static void startCatalog(void) {
    const bool scanning = homeStart();
    g_state.nso = scanning && installAvailable();
    g_state.catalog_started = true;
    g_state.next_poll_ms = 0;
    logLine("plugin: catalog ready, scan=%d nso=%d", scanning, g_state.nso);
}

static void stopSearch(DonorState next, uint64_t delay_ms) {
    fsPatchStop(true);
    g_state.fs_ready = false;
    g_state.donor = next;
    g_state.donor_next_ms = nowMs() + delay_ms;
}

static void searchInstalled(void) {
    const bool failed = fsPatchFailed();
    if (!g_state.fs_ready && !failed &&
        nowMs() < g_state.donor_deadline_ms) {
        return;
    }
    if (!g_state.fs_ready) {
        logLine("plugin: donor search skipped (%s)",
                failed ? "FS patches failed" : "timeout");
        g_state.donor_tried = 0;
        stopSearch(failed ? DONOR_GIVEN_UP : DONOR_WAITING, DONOR_RETRY_MS);
    } else {
        logLine("plugin: searching installed applications for a donor");
        homeStop(0);
        g_state.catalog_started = false;
        const bool found = installAcquire(MOUNTER_SD_PREFIX);
        logLine("plugin: donor %s", found ? "acquired" : "unavailable");
        if (found) {
            g_state.donor = DONOR_READY;
        } else {
            stopSearch(DONOR_WAITING, DONOR_POLL_MS);
        }
    }
    if (!g_state.catalog_started) {
        startCatalog();
    }
}

static void lookForDonor(void) {
    if (nowMs() < g_state.donor_next_ms) {
        return;
    }
    g_state.donor_next_ms = nowMs() + DONOR_POLL_MS;
    /* The search asks ES for licenses, which a running game also uses. */
    if (!applicationIsRunning()) {
        if (installDonorOnSd(MOUNTER_SD_PREFIX)) {
            homeStop(0);
            startCatalog();
            if (installAvailable()) {
                logLine("plugin: donor found on the SD card");
                g_state.donor = DONOR_READY;
                fsPatchStart();
            } else {
                g_state.donor_next_ms = nowMs() + DONOR_RETRY_MS;
            }
            return;
        }
        const uint64_t titles = donorInstalledFingerprint();
        if (titles != 0 && titles != g_state.donor_tried) {
            g_state.donor_tried = titles;
            g_state.donor_deadline_ms = nowMs() + DONOR_FETCH_TIMEOUT_MS;
            g_state.donor = DONOR_SEARCHING;
            fsPatchStart();
            return;
        }
        donorLogSkipped();
    }
    if (!g_state.catalog_started) {
        logLine("plugin: no donor yet, looking for one every %u s",
                (unsigned)(DONOR_POLL_MS / 1000u));
        startCatalog();
    }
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
        const bool directories = homePrepareDirectories();
        if (directories && installStart(MOUNTER_SD_PREFIX)) {
            g_state.donor = DONOR_READY;
            startCatalog();
            fsPatchStart();
        }
        logLine("plugin: ready, PSC=%d sd=%d donor=%d heap=%uKiB", power,
                directories, g_state.donor == DONOR_READY,
                (unsigned)(pluginHeapBytes() / 1024u));
        while (!g_shutdown) {
            if (!g_state.fs_ready && !fsPatchFailed() && fsPatchPoll()) {
                g_state.fs_ready = true;
                g_state.next_poll_ms = 0; // Tiles can be installed now.
            }
            if (directories && g_state.donor == DONOR_WAITING) {
                lookForDonor();
            } else if (g_state.donor == DONOR_SEARCHING) {
                searchInstalled();
            }
            if (g_state.catalog_started && nowMs() >= g_state.next_poll_ms) {
                g_running_id = runningApplicationId();
                const uint32_t delay_ms = homePoll(
                    g_running_id, g_state.nso && g_state.fs_ready);
                g_state.next_poll_ms = nowMs() + delay_ms;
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

/* kaiHEN 1.0.0 starts plugins on an 8 KiB main stack, too small for the FS
 * patch and catalog scans. pluginRunWithStack moves them to its worker stack. */
static int pluginMain(void* context) {
    (void)context;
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

int main(void) {
    return pluginRunWithStack(pluginMain, NULL, 0);
}
