/*
 * Debug probe — launched under creport's NPDM (0x0400000000000036)
 *
 * Enumerates running processes by PID using svcDebugActiveProcess (SVC 0x60)
 * and reports each process's ProgramId and name. The goal is to confirm that
 * ForceDebug works from creport's NPDM and to discover the system Loader's
 * PID for a future ACID-bypass patch.
 *
 * This NSO is a child of CivSwitchNativeLoader. It performs the same ro:1
 * handshake as the mounter, then writes all output to SD logs and stdout.
 * It never modifies any process — read-only observation.
 */

#include "../mounter/boot.h"
#include "sw2log.h"

#include <stdio.h>
#include <string.h>
#include <switch.h>

u32 __nx_applet_type = AppletType_None;
size_t __nx_heap_size = 0x200000; /* 2 MiB is plenty for a probe */

void __appInit(void) {}
void __appExit(void) {}

/* KIP1 header magic at the start of .text lets us verify a read worked on
 * the right region, but we don't depend on it — the ProgramId from the
 * debug event is the authoritative identification. */

#define PROBE_MAX_PID 64u

/* Known S2 23.0.1 KIP program IDs for the log. */
static const char* knownName(u64 program_id) {
    switch (program_id) {
    case 0x0400000000000000ull: return "FS";
    case 0x0400000000000001ull: return "Loader";
    case 0x0400000000000002ull: return "NCM";
    case 0x0400000000000003ull: return "ProcessManager";
    case 0x0400000000000004ull: return "sm";
    case 0x0400000000000005ull: return "spl";
    case 0x0400000000000006ull: return "boot";
    case 0x040000000000000dull: return "psc";
    case 0x0400000000000010ull: return "account";
    case 0x0400000000000021ull: return "am";
    case 0x0400000000000033ull: return "es";
    case 0x0400000000000036ull: return "creport";
    case 0x0400000000000037ull: return "ro";
    case 0x040000000000003aull: return "migration";
    default:                    return NULL;
    }
}

/*
 * Attach to a process by PID with svcDebugActiveProcess, drain the initial
 * CreateProcess event to read the ProgramId and name, then detach. Returns
 * true if the attach succeeded (even if the event drain fails).
 */
static bool probeProcess(u64 pid) {
    Handle debug = INVALID_HANDLE;
    Result rc = svcDebugActiveProcess(&debug, pid);
    if (R_FAILED(rc)) {
        /* 0xF401 = InvalidProcessId, 0xE401 = ProcessNotFound — expected
         * for unused PIDs, logged at a lower priority. */
        if ((rc & 0xFFFF) != 0xF401 && (rc & 0xFFFF) != 0xE401) {
            logLine("probe: pid %2llu  attach failed 0x%08x",
                    (unsigned long long)pid, (unsigned)rc);
        }
        return false;
    }

    /* The first debug event after attach is always CreateProcess. */
    DebugEventInfo event;
    memset(&event, 0, sizeof(event));
    rc = svcGetDebugEvent(&event, debug);

    if (R_SUCCEEDED(rc) && event.type == DebugEventType_CreateProcess) {
        const u64 prog = event.info.create_process.program_id;
        /* The name field is 12 bytes, not necessarily null-terminated. */
        char name[13];
        memcpy(name, event.info.create_process.name, 12);
        name[12] = '\0';

        const char* known = knownName(prog);
        logLine("probe: pid %2llu  program 0x%016llx  name %-12s%s%s",
                (unsigned long long)pid,
                (unsigned long long)prog,
                name,
                known ? "  = " : "",
                known ? known : "");
    } else if (R_SUCCEEDED(rc)) {
        logLine("probe: pid %2llu  unexpected first event type %u",
                (unsigned long long)pid, (unsigned)event.type);
    } else {
        logLine("probe: pid %2llu  attached OK but GetDebugEvent failed 0x%08x",
                (unsigned long long)pid, (unsigned)rc);
    }

    svcCloseHandle(debug);
    return true;
}

/*
 * After identifying the Loader, do a small read of its .text to confirm
 * ReadDebugProcessMemory works. This validates the full debug pipeline
 * without writing anything.
 */
static void readLoaderProbe(u64 loader_pid) {
    Handle debug = INVALID_HANDLE;
    Result rc = svcDebugActiveProcess(&debug, loader_pid);
    if (R_FAILED(rc)) {
        logLine("probe: Loader re-attach failed 0x%08x", (unsigned)rc);
        return;
    }

    /* Drain the CreateProcess event (required before memory access). */
    DebugEventInfo event;
    svcGetDebugEvent(&event, debug);

    /* Read 16 bytes from the Loader's .text base. The base address varies
     * by ASLR, so query it from the debug event. The Loader maps .text at
     * the process base address (create_process flags bit 0 = ASLR). */
    u8 header[16];
    memset(header, 0, sizeof(header));

    /* On HOS the code base is randomized. Use MemoryInfo to find the first
     * code region, or just try the base from the event (user_exception_context
     * is near the top of the address space; the code is near the bottom). We
     * try a small set of likely bases. */
    const u64 bases[] = {
        0x7100000000ull, /* NSO default */
        0x0000008000ull, /* KIP typical */
        0x0000080000ull, /* KIP alternate */
    };
    for (unsigned i = 0; i < sizeof(bases) / sizeof(bases[0]); i++) {
        rc = svcReadDebugProcessMemory(header, debug, bases[i], sizeof(header));
        if (R_SUCCEEDED(rc)) {
            logLine("probe: Loader .text read OK at 0x%llx:"
                    " %02x %02x %02x %02x %02x %02x %02x %02x"
                    " %02x %02x %02x %02x %02x %02x %02x %02x",
                    (unsigned long long)bases[i],
                    header[0],  header[1],  header[2],  header[3],
                    header[4],  header[5],  header[6],  header[7],
                    header[8],  header[9],  header[10], header[11],
                    header[12], header[13], header[14], header[15]);
            break;
        }
        /* Log the last failure if none worked. */
        if (i == sizeof(bases) / sizeof(bases[0]) - 1) {
            logLine("probe: Loader .text read failed at all bases"
                    " (last 0x%08x)", (unsigned)rc);
        }
    }

    svcCloseHandle(debug);
}

int main(int argc, char* argv[]) {
    (void)argc;
    (void)argv;

    BootContext boot;
    if (!bootStart(&boot)) {
        /* bootStart logs the failure. Without SD + logs we still attempt
         * the probe via stdout (printf goes through newlib → FS). */
        printf("probe: boot failed, continuing with stdout only\n");
    }

    logLine("probe: === creport debug probe starting ===");
    logLine("probe: heap at %p, %zu bytes",
            (void*)envGetHeapOverrideAddr(),
            (size_t)envGetHeapOverrideSize());

    /* Report our own identity. */
    u64 self_pid = 0;
    svcGetProcessId(&self_pid, CUR_PROCESS_HANDLE);
    logLine("probe: own pid=%llu", (unsigned long long)self_pid);

    /* Enumerate all reachable PIDs. */
    u64 loader_pid = 0;
    unsigned found = 0;

    logLine("probe: enumerating PIDs 1..%u", (unsigned)PROBE_MAX_PID);
    for (u64 pid = 1; pid <= PROBE_MAX_PID; pid++) {
        if (pid == self_pid) {
            logLine("probe: pid %2llu  (self, skipped)",
                    (unsigned long long)pid);
            continue;
        }
        if (probeProcess(pid)) {
            found++;
        }
    }
    logLine("probe: enumeration done, %u processes found", found);

    /* Second pass: re-attach to the Loader (if found) and test a read. */
    /* We identified the Loader's PID during enumeration via its ProgramId.
     * Re-scan the same PIDs — cheap and avoids globals in probeProcess. */
    for (u64 pid = 1; pid <= PROBE_MAX_PID && loader_pid == 0; pid++) {
        if (pid == self_pid) continue;
        Handle debug = INVALID_HANDLE;
        if (R_FAILED(svcDebugActiveProcess(&debug, pid))) continue;
        DebugEventInfo ev;
        memset(&ev, 0, sizeof(ev));
        if (R_SUCCEEDED(svcGetDebugEvent(&ev, debug)) &&
            ev.type == DebugEventType_CreateProcess &&
            ev.info.create_process.program_id == 0x0400000000000001ull) {
            loader_pid = pid;
        }
        svcCloseHandle(debug);
    }

    if (loader_pid != 0) {
        logLine("probe: --- Loader read test (pid %llu) ---",
                (unsigned long long)loader_pid);
        readLoaderProbe(loader_pid);
    } else {
        logLine("probe: Loader (0x0400000000000001) not found in PID range");
    }

    logLine("probe: === probe complete ===");
    logClose();
    bootStop(&boot);
    return 0;
}
