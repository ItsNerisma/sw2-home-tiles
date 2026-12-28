#include "power.h"

#include "sw2log.h"

#include <switch.h>
#include <switch/services/psc.h>

/* PSC has no id reserved for homebrew. Other sysmodules use 123, 126 or 705;
 * 706 avoids them while staying in the range observed to register. Depending
 * on NS and FS asks PSC to notify us before those modules finish shutting
 * down, so the NS/NCM cleanup can still use them. */
#define POWER_MODULE_ID ((PscPmModuleId)706)

static PscPmModule g_module;
static bool g_ready;
static bool g_shutdown_handled;
static bool g_error_logged;
static bool g_asleep;
static Result g_sleep_error;

bool powerInitialize(void) {
    Result rc = pscmInitialize();
    if (R_FAILED(rc)) {
        logLine("power: pscmInitialize failed: 0x%x", (unsigned)rc);
        return false;
    }
    static const u32 dependencies[] = {
        PscPmModuleId_Ns,
        PscPmModuleId_Fs,
    };
    rc = pscmGetPmModule(&g_module, POWER_MODULE_ID, dependencies,
                         sizeof(dependencies) / sizeof(dependencies[0]),
                         true);
    if (R_FAILED(rc)) {
        logLine("power: GetPmModule failed: 0x%x", (unsigned)rc);
        pscmExit();
        return false;
    }
    g_ready = true;
    g_shutdown_handled = false;
    g_error_logged = false;
    g_asleep = false;
    logLine("power: PSC module registered");
    return true;
}

void powerExit(void) {
    if (g_ready) {
        (void)pscPmModuleFinalize(&g_module);
        pscPmModuleClose(&g_module);
        pscmExit();
        g_ready = false;
    }
}

/* The log is on the SD card, so an error met during sleep is reported by the
 * wake line instead. */
static void reportError(const char* step, Result rc) {
    if (g_asleep) {
        g_sleep_error = rc;
    } else {
        logLine("power: %s failed: 0x%x", step, (unsigned)rc);
    }
}

static void handleRequest(void (*on_shutdown)(void)) {
    PscPmState state = PscPmState_Awake;
    u32 flags = 0;
    Result rc = pscPmModuleGetRequest(&g_module, &state, &flags);
    if (R_FAILED(rc)) {
        if (!g_error_logged) {
            reportError("GetRequest", rc);
            g_error_logged = true;
        }
        return;
    }
    g_error_logged = false;
    if (state == PscPmState_ReadySleep && !g_asleep) {
        logLine("power: going to sleep");
        g_sleep_error = 0;
        g_asleep = true;
    } else if (state == PscPmState_ReadyShutdown) {
        g_asleep = false;
        if (!g_shutdown_handled) {
            logLine("power: shutdown requested");
            if (on_shutdown) {
                on_shutdown();
            }
            g_shutdown_handled = true;
        }
    }
    rc = pscPmModuleAcknowledge(&g_module, state);
    if (R_FAILED(rc)) {
        reportError("Acknowledge", rc);
    }
    /* NS and FS wake before the modules that depend on them, so both already
     * answer when this module receives ReadyAwaken. */
    if (g_asleep &&
        (state == PscPmState_ReadyAwaken || state == PscPmState_Awake)) {
        g_asleep = false;
        logLine("power: awake, sleep error=0x%x", (unsigned)g_sleep_error);
    }
}

/* Once ReadySleep is acknowledged, NS and FS go to sleep too. A call to either
 * could block this thread, which would then miss the next PSC request and hang
 * the console. Serve only PSC until they are awake again. */
static void serveRequest(void (*on_shutdown)(void)) {
    handleRequest(on_shutdown);
    while (g_asleep) {
        const Result rc = eventWait(&g_module.event, UINT64_MAX);
        if (R_SUCCEEDED(rc)) {
            handleRequest(on_shutdown);
        } else {
            /* Without its event, this module cannot tell when to resume. Retry
             * slowly rather than touch NS or FS. */
            g_sleep_error = rc;
            svcSleepThread(1000000000ll);
        }
    }
}

bool powerPoll(void (*on_shutdown)(void)) {
    if (!g_ready) {
        return false;
    }
    bool handled = false;
    while (R_SUCCEEDED(eventWait(&g_module.event, 0))) {
        serveRequest(on_shutdown);
        handled = true;
    }
    return handled;
}

bool powerWait(void (*on_shutdown)(void), uint64_t timeout_ns) {
    if (!g_ready) {
        svcSleepThread((s64)timeout_ns);
        return false;
    }
    const Result rc = eventWait(&g_module.event, timeout_ns);
    if (R_SUCCEEDED(rc)) {
        serveRequest(on_shutdown);
        (void)powerPoll(on_shutdown);
        return true;
    }
    if (rc != KERNELRESULT(TimedOut)) {
        /* The wait returned at once; sleep so the caller's loop cannot spin. */
        svcSleepThread((s64)timeout_ns);
    }
    return false;
}
