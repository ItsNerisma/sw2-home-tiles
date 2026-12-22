/* PM application-launch hook and FS policy bit-63 patch for our forwarders.
 * The policy layout and scan constants mirror CivSwitchNativeLoader
 * src/loader/danse.c (MIT), measured on firmware 23.0.1.
 */
#include "hook.h"

#include "sw2log.h"
#include "sync.h"

#include <string.h>

#define MODULE_ROOT_VPTR_OFFSET 0x2B1420ull
#define FS_EXPHEAP_START_OFFSET 0xAD9000ull
#define FS_EXPHEAP_BYTES 0x600000ull
#define POLICY_ENTRY_VTABLE_OFFSET 0x2AAD58ull
#define POLICY_ENTRY_FIELDS_BYTES 0x40u
#define POLICY_PID_OFFSET 0x18u
#define POLICY_PROGRAM_ID_OFFSET 0x20u
#define POLICY_VALID_OFFSET 0x30u
#define POLICY_MASK_OFFSET 0x38u
#define POLICY_BLOCK_BYTES 0x4000u
#define POLICY_HINT_BLOCK_OFFSET 0xD4C000ull
#define POLICY_HINT_BLOCKS 2u
#define POLICY_FULL_PERMISSION_BIT 0x8000000000000000ull
#define POLICY_SCAN_ATTEMPTS 50u
#define POLICY_SCAN_WAIT_NS 20000000ull
#define HOOK_THREAD_STACK_BYTES 0x8000u
/* Also the pause between two attempts when PM refuses the hook. */
#define HOOK_THREAD_WAIT_NS 1000000000ull

_Static_assert(POLICY_HINT_BLOCK_OFFSET % POLICY_BLOCK_BYTES == 0u,
               "the policy hint block must be 0x4000-aligned");

typedef struct {
    u64 address;
    u64 module_offset;
    u64 mask;
} PolicyMatch;

static u8 g_policy_block[POLICY_BLOCK_BYTES];
static u64 g_policy_hint_block;

static u64 getU64(const u8* at) {
    u64 value;
    memcpy(&value, at, sizeof(value));
    return value;
}

static void putU64(u8* at, u64 value) {
    memcpy(at, &value, sizeof(value));
}

static bool serviceScanBlock(HookState* state, u64 module_base, u64 block,
                             u64 pid, u64 program_id, PolicyMatch* out,
                             u32* count_out, bool* mismatch_out) {
    *count_out = 0;
    *mismatch_out = false;
    if (!fsEndpointRead(&state->endpoint, block, POLICY_BLOCK_BYTES,
                        g_policy_block)) {
        return false;
    }
    const u64 vtable = module_base + POLICY_ENTRY_VTABLE_OFFSET;
    for (u32 offset = 0;
         offset + POLICY_ENTRY_FIELDS_BYTES <= POLICY_BLOCK_BYTES;
         offset += 8u) {
        if (getU64(g_policy_block + offset) != vtable ||
            getU64(g_policy_block + offset + POLICY_PID_OFFSET) != pid ||
            g_policy_block[offset + POLICY_VALID_OFFSET] != 1u) {
            continue;
        }
        if (getU64(g_policy_block + offset + POLICY_PROGRAM_ID_OFFSET) !=
            program_id) {
            *mismatch_out = true;
            continue;
        }
        if (*count_out == 0u) {
            out->address = block + offset;
            out->module_offset = out->address - module_base;
            out->mask = getU64(g_policy_block + offset + POLICY_MASK_OFFSET);
        }
        (*count_out)++;
    }
    return true;
}

static bool tryPolicyBlock(HookState* state, u64 module_base, u64 block,
                           u64 first_block, u64 end_block, u64 pid,
                           u64 program_id, PolicyMatch* match, bool* found) {
    *found = false;
    if (block < first_block || block >= end_block) {
        return true;
    }
    PolicyMatch candidate;
    memset(&candidate, 0, sizeof(candidate));
    u32 count = 0;
    bool mismatch = false;
    if (!serviceScanBlock(state, module_base, block, pid, program_id,
                          &candidate, &count, &mismatch)) {
        return false;
    }
    if (mismatch || count > 1u) {
        return false;
    }
    if (count == 1u) {
        *match = candidate;
        *found = true;
        g_policy_hint_block = block - module_base;
    }
    return true;
}

static bool findPolicyEntry(HookState* state, u64 pid, u64 program_id,
                            PolicyMatch* out) {
    if (pid == 0u || pid > 0x1000000ull ||
        state->endpoint.config.layoutRootVptr <= MODULE_ROOT_VPTR_OFFSET) {
        return false;
    }
    const u64 module_base =
        state->endpoint.config.layoutRootVptr - MODULE_ROOT_VPTR_OFFSET;
    if ((module_base & 0xFFFull) != 0u) {
        return false;
    }
    const u64 pool_start = module_base + FS_EXPHEAP_START_OFFSET;
    const u64 pool_end = pool_start + FS_EXPHEAP_BYTES;
    const u64 first_block =
        (pool_start + POLICY_BLOCK_BYTES - 1u) &
        ~((u64)POLICY_BLOCK_BYTES - 1u);
    const u64 end_block =
        pool_end & ~((u64)POLICY_BLOCK_BYTES - 1u);
    if (first_block >= end_block) {
        return false;
    }

    PolicyMatch candidate;
    bool found = false;
    if (g_policy_hint_block != 0u) {
        if (!tryPolicyBlock(state, module_base,
                            module_base + g_policy_hint_block, first_block,
                            end_block, pid, program_id, &candidate,
                            &found)) {
            return false;
        }
        if (found) {
            *out = candidate;
            return true;
        }
    }

    const u64 center = module_base + POLICY_HINT_BLOCK_OFFSET;
    const u64 window[5] = {
        center,
        center - POLICY_BLOCK_BYTES,
        center + POLICY_BLOCK_BYTES,
        center - (u64)POLICY_HINT_BLOCKS * POLICY_BLOCK_BYTES,
        center + (u64)POLICY_HINT_BLOCKS * POLICY_BLOCK_BYTES,
    };
    for (size_t i = 0; i < sizeof(window) / sizeof(window[0]); i++) {
        if (!tryPolicyBlock(state, module_base, window[i], first_block,
                            end_block, pid, program_id, &candidate,
                            &found)) {
            return false;
        }
        if (found) {
            *out = candidate;
            return true;
        }
    }

    for (u64 block = first_block; block < end_block;
         block += POLICY_BLOCK_BYTES) {
        if (!tryPolicyBlock(state, module_base, block, first_block,
                            end_block, pid, program_id, &candidate,
                            &found)) {
            return false;
        }
        if (found) {
            *out = candidate;
            return true;
        }
    }
    return false;
}

static bool patchPolicyBit63(HookState* state, u64 pid, u64 program_id) {
    if (!state->endpoint_ready) {
        return false;
    }
    if (!fsEndpointPark(&state->endpoint)) {
        return false;
    }
    PolicyMatch match;
    if (!findPolicyEntry(state, pid, program_id, &match)) {
        (void)fsEndpointPark(&state->endpoint);
        return false;
    }
    if ((match.mask & POLICY_FULL_PERMISSION_BIT) != 0u) {
        (void)fsEndpointPark(&state->endpoint);
        return true;
    }
    const u64 patched_mask = match.mask | POLICY_FULL_PERMISSION_BIT;
    const u64 address = match.address + POLICY_MASK_OFFSET;
    u8 expected[8];
    u8 replacement[8];
    putU64(expected, match.mask);
    putU64(replacement, patched_mask);
    bool ok = fsEndpointCompareWrite(&state->endpoint, address, expected,
                                     replacement, sizeof(expected));
    if (ok) {
        u8 readback[8];
        ok = fsEndpointRead(&state->endpoint, address, sizeof(readback),
                            readback) &&
             getU64(readback) == patched_mask;
    }
    ok = fsEndpointPark(&state->endpoint) && ok;
    return ok;
}

static bool registerHook(HookState* state) {
    if (!state->pm_ready || state->hook_active) {
        return state->hook_active;
    }
    Result rc = pmdmntHookToCreateApplicationProcess(&state->event);
    if (R_FAILED(rc)) {
        // A previous mounter killed without hookShutdown can leave pm:dmnt's
        // application hook armed with a dead event (observed as 0x80f).
        (void)pmdmntClearHook(2u);
        rc = pmdmntHookToCreateApplicationProcess(&state->event);
    }
    if (R_FAILED(rc)) {
        if (!state->register_error_logged) {
            logLine("hook: HookToCreateApplicationProcess failed: 0x%x",
                    (unsigned)rc);
            state->register_error_logged = true;
        }
        return false;
    }
    state->hook_active = true;
    state->register_error_logged = false;
    return true;
}

static bool waitApplicationProcessId(u64* out_pid) {
    for (u32 attempt = 0; attempt < POLICY_SCAN_ATTEMPTS; attempt++) {
        u64 pid = 0;
        if (R_SUCCEEDED(pmdmntGetApplicationProcessId(&pid)) && pid != 0u) {
            *out_pid = pid;
            return true;
        }
        svcSleepThread(POLICY_SCAN_WAIT_NS);
    }
    return false;
}

static void handleApplicationLaunch(HookState* state) {
    u64 pid = 0;
    if (!waitApplicationProcessId(&pid)) {
        logLine("hook: application launched but no process id appeared");
        return;
    }

    u64 program_id = 0;
    const bool have_program_id =
        R_SUCCEEDED(pmdmntGetProgramId(&program_id, pid)) &&
        program_id != 0u;
    logLine("hook: launch pid=%llu program=0x%016llx",
            (unsigned long long)pid, (unsigned long long)program_id);

    if (have_program_id && syncIsMounterTitle(program_id)) {
        if (!state->endpoint_ready) {
            logLine("hook: no FS-memory endpoint; policy not patched");
        } else if (patchPolicyBit63(state, pid, program_id)) {
            logLine("hook: FS policy bit 63 set for pid %llu",
                    (unsigned long long)pid);
        } else {
            logLine("hook: FS policy patch failed for pid %llu",
                    (unsigned long long)pid);
        }
    }

    const Result start_rc = pmdmntStartProcess(pid);
    if (R_FAILED(start_rc)) {
        logLine("hook: StartProcess(%llu) failed: 0x%x",
                (unsigned long long)pid, (unsigned)start_rc);
    }
}

bool hookInitialize(HookState* state, Handle fs_memory,
                    const u8 config[DANSE_CONFIG_BYTES]) {
    if (!state) {
        return false;
    }
    memset(state, 0, sizeof(*state));
    state->event.revent = INVALID_HANDLE;
    state->event.wevent = INVALID_HANDLE;

    if (fs_memory != INVALID_HANDLE &&
        fsEndpointInit(&state->endpoint, fs_memory, config)) {
        state->endpoint_ready = true;
    } else {
        logLine("hook: FS-memory endpoint rejected; bit 63 patch disabled");
    }

    const Result rc = pmdmntInitialize();
    if (R_FAILED(rc)) {
        logLine("hook: pmdmntInitialize failed: 0x%x", (unsigned)rc);
        return false;
    }
    state->pm_ready = true;
    return true;
}

void hookPoll(HookState* state, u64 timeout_ns) {
    if (!state || !state->pm_ready) {
        return;
    }
    if (!registerHook(state)) {
        svcSleepThread(timeout_ns);
        return;
    }

    const Result rc = eventWait(&state->event, timeout_ns);
    if (rc == KERNELRESULT(TimedOut)) {
        return;
    }
    if (R_SUCCEEDED(rc)) {
        handleApplicationLaunch(state);
        eventClose(&state->event);
        state->hook_active = false;
        return;
    }

    logLine("hook: launch event wait failed: 0x%x", (unsigned)rc);
    eventClose(&state->event);
    state->hook_active = false;
    (void)pmdmntClearHook(2u);
}

static void hookThreadMain(void* argument) {
    HookState* state = argument;
    for (;;) {
        hookPoll(state, HOOK_THREAD_WAIT_NS);
    }
}

bool hookStartThread(HookState* state) {
    if (!state || !state->pm_ready) {
        return false;
    }
    /* Arm before the caller mounts its first tile. A refusal is not final:
     * the thread keeps trying. */
    (void)registerHook(state);

    /* PM holds every launched application until this thread resumes it, so it
     * should run ahead of the mounting thread. The donor NPDM may not allow a
     * higher priority; the same one still works. */
    s32 priority = 0;
    Result rc = svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
    if (R_FAILED(rc)) {
        logLine("hook: GetThreadPriority failed: 0x%x", (unsigned)rc);
        return false;
    }
    rc = threadCreate(&state->thread, hookThreadMain, state, NULL,
                      HOOK_THREAD_STACK_BYTES, priority - 1, -2);
    if (R_FAILED(rc)) {
        rc = threadCreate(&state->thread, hookThreadMain, state, NULL,
                          HOOK_THREAD_STACK_BYTES, priority, -2);
    }
    if (R_FAILED(rc)) {
        logLine("hook: threadCreate failed: 0x%x", (unsigned)rc);
        return false;
    }
    rc = threadStart(&state->thread);
    if (R_FAILED(rc)) {
        logLine("hook: threadStart failed: 0x%x", (unsigned)rc);
        threadClose(&state->thread);
        return false;
    }
    return true;
}

void hookShutdown(HookState* state) {
    if (!state) {
        return;
    }
    if (state->hook_active) {
        eventClose(&state->event);
        state->hook_active = false;
    }
    if (state->pm_ready) {
        (void)pmdmntClearHook(2u);
        pmdmntExit();
        state->pm_ready = false;
    }
}
