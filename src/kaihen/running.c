#include "running.h"

#include <switch.h>

/* HEN also names the running application, but only if it opened a kaiHEN
 * session, which most games do not. The process manager knows them all. */
static bool readApplication(uint64_t* program_id) {
    *program_id = 0;
    if (R_FAILED(pmdmntInitialize())) {
        return false;
    }
    u64 process_id = 0;
    const Result rc = pmdmntGetApplicationProcessId(&process_id);
    const bool running = R_SUCCEEDED(rc) && process_id != 0;
    if (running && R_FAILED(pmdmntGetProgramId(program_id, process_id))) {
        *program_id = 0;
    }
    pmdmntExit();
    return running;
}

uint64_t runningApplicationId(void) {
    uint64_t program_id;
    (void)readApplication(&program_id);
    return program_id;
}

bool applicationIsRunning(void) {
    uint64_t program_id;
    return readApplication(&program_id);
}
