#include "manager/plugin_restart.h"

#include <kaihen.h>
#include <stdio.h>
#include <switch.h>

#define POLL_NS 100000000ll
/* kaiHEN waits 5 seconds for the old plugin and 5 for the new one. */
#define MAX_POLLS 300
#define MAX_ATTEMPTS 3

static Result waitForAction(Service* hen, HenPluginActionStatus* out) {
    for (int i = 0; i < MAX_POLLS; i++) {
        const Result rc = henGetPluginActionStatus(hen, out);
        if (R_FAILED(rc) || out->phase == HenPluginActionPhase_Finished) {
            return rc;
        }
        svcSleepThread(POLL_NS);
    }
    return MAKERESULT(Module_Libnx, LibnxError_Timeout);
}

static Result restartOnce(Service* hen, HenPluginActionStatus* status) {
    const HenPluginName name = {PLUGIN_NAME};
    Result rc = henRunPluginAction(hen, &name, HenPluginAction_Restart);
    if (R_SUCCEEDED(rc)) {
        rc = waitForAction(hen, status);
    }
    return R_SUCCEEDED(rc) ? status->result : rc;
}

bool pluginRestart(char* error, size_t error_cap) {
    Service ro;
    Service hen;
    Result rc = kaihenGetRoSession(&ro);
    if (R_SUCCEEDED(rc)) {
        rc = kaihenOpenHomebrewSession(&ro, &hen);
    }
    if (R_FAILED(rc)) {
        (void)snprintf(error, error_cap, "kaiHEN is not available (0x%x)",
                       (unsigned)rc);
        return false;
    }
    HenPluginActionStatus status = {0};
    rc = restartOnce(&hen, &status);
    /* The old plugin can take longer than kaiHEN waits to remove its tiles.
     * Asking again waits for it. */
    for (int i = 1; i < MAX_ATTEMPTS &&
                    rc == KAIHEN_RESULT_PLUGIN_STILL_RUNNING;
         i++) {
        rc = restartOnce(&hen, &status);
    }
    serviceClose(&hen);
    if (R_FAILED(rc)) {
        (void)snprintf(error, error_cap, "kaiHEN could not restart it (0x%x)",
                       (unsigned)rc);
        return false;
    }
    if (status.outcome == HenPluginOutcome_NotReady) {
        (void)snprintf(error, error_cap, "the new plugin does not answer");
        return false;
    }
    return true;
}
