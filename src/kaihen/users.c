#include "users.h"

#include "sw2log.h"

#include <switch.h>

bool usersReadSingle(bool* single) {
    static Result last_rc;
    static s32 last_count = -1;
    s32 count = 0;
    Result rc = accountInitialize(AccountServiceType_System);
    if (R_SUCCEEDED(rc)) {
        rc = accountGetUserCount(&count);
        accountExit();
    }
    /* Runs at every poll: only log what changed. */
    if (rc != last_rc || count != last_count) {
        logLine("users: profiles=%d rc=0x%x", (int)count, (unsigned)rc);
        last_rc = rc;
        last_count = count;
    }
    if (R_FAILED(rc)) {
        return false;
    }
    *single = count == 1;
    return true;
}
