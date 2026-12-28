#include "router.h"

#include <kaihen.h>
#include <switch.h>

static bool exchange(void* context, const TileRequest* request, TileReply* reply) {
    Service* plugin = context;
    return R_SUCCEEDED(serviceDispatchInOut(plugin, TILE_ROUTE_COMMAND, *request, *reply));
}

int main(void) {
    TileRequest request = {.version = TILE_PROTOCOL_VERSION};
    if (!envHasNextLoad() ||
        R_FAILED(svcGetProcessId(&request.pid, CUR_PROCESS_HANDLE)) ||
        R_FAILED(svcGetInfo(&request.program_id, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0))) {
        return 1;
    }

    Service ro = {0};
    Service hen = {0};
    Service plugin = {0};
    const HenPluginName name = {.name = TILE_PLUGIN_NAME};
    // The loader lends us RO. Only the two sessions opened here are ours.
    Result rc = kaihenGetRoSession(&ro);
    if (R_SUCCEEDED(rc)) {
        rc = kaihenOpenHomebrewSession(&ro, &hen);
    }
    if (R_SUCCEEDED(rc)) {
        rc = henOpenPlugin(&hen, &name, &plugin);
        serviceClose(&hen);
    }
    if (R_FAILED(rc)) {
        return 2;
    }
    TileLaunch launch;
    const bool ok = tileRequestLaunch(exchange, &plugin, request, &launch);
    serviceClose(&plugin);
    if (!ok) {
        return 3;
    }
    // A default-menu invocation with no NextLoad request ends hbloader's
    // loop. The Application belongs to hbloader; do not terminate it here.
    if (launch.action == TILE_EXIT) {
        return 0;
    }
    return R_SUCCEEDED(envSetNextLoad(launch.path, launch.argv)) ? 0 : 4;
}
