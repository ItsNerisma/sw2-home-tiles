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
    logLine("power: PSC module registered");
    return true;
}

static void handleRequest(void (*on_shutdown)(void)) {
    PscPmState state = PscPmState_Awake;
    u32 flags = 0;
    Result rc = pscPmModuleGetRequest(&g_module, &state, &flags);
    if (R_FAILED(rc)) {
        if (!g_error_logged) {
            logLine("power: GetRequest failed: 0x%x", (unsigned)rc);
            g_error_logged = true;
        }
        return;
    }
    g_error_logged = false;
    if (state == PscPmState_ReadyShutdown && !g_shutdown_handled) {
        logLine("power: shutdown requested");
        if (on_shutdown) {
            on_shutdown();
        }
        g_shutdown_handled = true;
    }
    rc = pscPmModuleAcknowledge(&g_module, state);
    if (R_FAILED(rc)) {
        logLine("power: Acknowledge(%u) failed: 0x%x", (unsigned)state,
                (unsigned)rc);
    }
}

bool powerPoll(void (*on_shutdown)(void)) {
    if (!g_ready) {
        return false;
    }
    bool handled = false;
    while (R_SUCCEEDED(eventWait(&g_module.event, 0))) {
        handleRequest(on_shutdown);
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
        handleRequest(on_shutdown);
        (void)powerPoll(on_shutdown);
        return true;
    }
    if (rc != KERNELRESULT(TimedOut)) {
        /* The wait returned at once; sleep so the caller's loop cannot spin. */
        svcSleepThread((s64)timeout_ns);
    }
    return false;
}
