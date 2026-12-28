#include "running.h"

#include <kaihen.h>
#include <switch.h>

uint64_t runningApplicationId(void) {
    Service ro;
    Result rc = smGetService(&ro, "ldr:ro");
    if (R_FAILED(rc)) {
        return 0;
    }
    uint64_t program_id = 0;
    if (R_SUCCEEDED(kaihenAttachProcess(&ro))) {
        Service hen;
        if (R_SUCCEEDED(kaihenOpenHomebrewSession(&ro, &hen))) {
            Handle process = INVALID_HANDLE;
            if (R_SUCCEEDED(
                    henGetCurrentGameProcessHandle(&hen, &process))) {
                (void)svcGetInfo(&program_id, InfoType_ProgramId, process,
                                 0);
                svcCloseHandle(process);
            }
            serviceClose(&hen);
        }
    }
    serviceClose(&ro);
    return program_id;
}
