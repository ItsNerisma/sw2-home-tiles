/* Runs power.c against a scripted PSC. The headers in tests/power_stub replace
 * the SDK's. */
#include "mounter/power.h"

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>
#include <switch/services/psc.h>

#define FAILED_REQUEST 100u

static const uint32_t* g_script;
static size_t g_script_count;
static size_t g_next;
static size_t g_ack_count;
static size_t g_shutdown_count;
static bool g_fs_asleep;
static char g_log[1024];

/* Any log line written while FS sleeps would block on a console. */
void logLine(const char* format, ...) {
    assert(!g_fs_asleep);
    const size_t used = strlen(g_log);
    va_list args;
    va_start(args, format);
    (void)vsnprintf(g_log + used, sizeof(g_log) - used, format, args);
    va_end(args);
}

Result pscmInitialize(void) {
    return 0;
}

void pscmExit(void) {}

Result pscmGetPmModule(PscPmModule* out, PscPmModuleId module_id,
                       const u32* dependencies, size_t dependency_count,
                       bool autoclear) {
    (void)out;
    (void)module_id;
    (void)dependencies;
    (void)dependency_count;
    assert(autoclear);
    return 0;
}

Result pscPmModuleFinalize(PscPmModule* module) {
    (void)module;
    return 0;
}

void pscPmModuleClose(PscPmModule* module) {
    (void)module;
}

Result eventWait(Event* event, u64 timeout) {
    (void)event;
    /* The next request comes later during sleep, so only a caller that waits
     * for it gets it. */
    const bool too_early = g_fs_asleep && timeout != UINT64_MAX;
    if (g_next < g_script_count && !too_early) {
        return 0;
    }
    /* An endless wait here means that the module missed the wake. */
    assert(timeout != UINT64_MAX);
    return KERNELRESULT(TimedOut);
}

Result pscPmModuleGetRequest(PscPmModule* module, PscPmState* out_state,
                             u32* out_flags) {
    (void)module;
    const uint32_t state = g_script[g_next++];
    if (state == FAILED_REQUEST) {
        return 0x123;
    }
    /* FS wakes before this module is told, and sleeps after its answer. */
    if (state == PscPmState_ReadyAwaken || state == PscPmState_Awake) {
        g_fs_asleep = false;
    }
    *out_state = (PscPmState)state;
    *out_flags = 0;
    return 0;
}

Result pscPmModuleAcknowledge(PscPmModule* module, PscPmState state) {
    (void)module;
    g_ack_count++;
    if (state == PscPmState_ReadySleep) {
        g_fs_asleep = true;
    }
    return 0;
}

void svcSleepThread(s64 nanoseconds) {
    (void)nanoseconds;
}

static void onShutdown(void) {
    assert(!g_fs_asleep);
    g_shutdown_count++;
}

static void start(const uint32_t* script, size_t count) {
    g_script = script;
    g_script_count = count;
    g_next = 0;
    g_ack_count = 0;
    g_shutdown_count = 0;
    g_fs_asleep = false;
    g_log[0] = '\0';
    assert(powerInitialize());
}

static void testSleepBlocksCallerUntilWake(void) {
    static const uint32_t script[] = {
        PscPmState_ReadySleep,          PscPmState_ReadySleepCritical,
        PscPmState_ReadyAwakenCritical, PscPmState_ReadyAwaken,
        PscPmState_Awake,
    };
    start(script, 5);
    assert(powerPoll(onShutdown));
    assert(g_ack_count == 5 && !g_fs_asleep && g_shutdown_count == 0);
    assert(strstr(g_log, "going to sleep"));
    assert(strstr(g_log, "awake, sleep error=0x0"));
    assert(!powerPoll(onShutdown));
    powerExit();
}

static void testSleepErrorIsLoggedAfterWake(void) {
    static const uint32_t script[] = {
        PscPmState_ReadySleep,
        FAILED_REQUEST,
        PscPmState_ReadyAwaken,
    };
    start(script, 3);
    assert(powerWait(onShutdown, 1));
    assert(g_ack_count == 2);
    assert(strstr(g_log, "awake, sleep error=0x123"));
    powerExit();
}

static void testShutdownRunsCallbackOnce(void) {
    static const uint32_t script[] = {
        PscPmState_ReadyShutdown,
        PscPmState_ReadyShutdown,
    };
    start(script, 2);
    assert(powerPoll(onShutdown));
    assert(g_ack_count == 2 && g_shutdown_count == 1);
    powerExit();
}

int main(void) {
    testSleepBlocksCallerUntilWake();
    testSleepErrorIsLoggedAfterWake();
    testShutdownRunsCallbackOnce();
    puts("[PASS] power sleep, wake and shutdown requests");
    return 0;
}
