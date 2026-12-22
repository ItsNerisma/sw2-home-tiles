#include "boot.h"
#include "../shared/title_files.h"
#include "donor.h"
#include "fs_patch.h"
#include "hook.h"
#include "installed_donor.h"
#include "log.h"
#include "power.h"
#include "registry.h"
#include "sync.h"

#include <string.h>
#include <switch.h>

/* The mounter is a background sysmodule child of the loader. Its heap holds
 * a mounted NSO image plus the in-memory NCA build copies (about three times
 * the NSO size at peak), so keep a bounded 32 MiB instead of claiming the
 * console's free memory. */
u32 __nx_applet_type = AppletType_None;
size_t __nx_heap_size = 0x2000000;

void __appInit(void) {}
void __appExit(void) {}

#define HOOK_WAIT_NS 1000000000ull
#define SYNC_POLL_EVERY_LOOPS 5u

static u64 elapsedMs(u64 from, u64 to) {
    return armTicksToNs(to - from) / 1000000ull;
}

static void logDonor(const DonorNpdm* donor) {
    logLine("mounter: donor %s range 0x%016llx..0x%016llx host 0x%016llx",
            donor->path, (unsigned long long)donor->info.program_id_min,
            (unsigned long long)donor->info.program_id_max,
            (unsigned long long)donor->info.host_program_id);
}

int main(void) {
    const u64 t_start = armGetSystemTick();
    BootContext boot;
    if (!bootStart(&boot)) {
        return 1;
    }
    const u64 t_boot = armGetSystemTick();

    const Handle fs_memory =
        boot.attach.hasFs ? boot.attach.fsMemory : INVALID_HANDLE;
    if (!boot.attach.hasFsProcess ||
        boot.attach.fsProcess == INVALID_HANDLE) {
        logLine("mounter: loader did not provide the FS process handle");
        bootStop(&boot);
        return 5;
    }
    /* Patch FS before donor discovery: reading a keyed NCA's code_info needs
     * RegisterExternalKey (fsp-srv cmd 607), whose policy gate only opens for
     * RO once the externalkey patch is in place. */
    if (!fsPatchApply(boot.attach.fsProcess)) {
        logLine("mounter: FS patches failed");
        bootStop(&boot);
        return 5;
    }
    const u64 t_patch = armGetSystemTick();

    /* Static: the RO donor NPDM stack is 0x5000 bytes and a DonorNpdm local
     * alone is 0x43e8, which overflows before the handshake registers ro:1. */
    static DonorNpdm donor;
    /* donorWriteSd() saves every extracted donor next to codeinfo.bin; reuse
     * it before touching ES/tickets/CodeFS again. */
    bool have_donor = donorLoadCached("sdmc:", &donor);
    if (have_donor && !donor.has_code_info) {
        logLine("mounter: cached SD donor has no signed code_info; "
                "ignoring it");
        have_donor = false;
    }
    if (have_donor) {
        logLine("mounter: donor loaded from SD cache");
    } else {
        have_donor = donorFindInstalled(fs_memory, boot.attach.fsProcess,
                                        boot.attach.fsConfig, &donor);
    }
    if (!have_donor) {
        logLine("mounter: trying donor main.npdm on SD");
        have_donor = donorScan("sdmc:", &donor);
    }
    if (!have_donor) {
        logLine("mounter: no usable donor: no installed Application and no "
                "main.npdm at sdmc:/nro-mounter/donor.npdm");
        bootStop(&boot);
        return 2;
    }
    logDonor(&donor);
    if (!donor.has_code_info) {
        logLine("mounter: donor has no signed code_info; cannot mark NCA");
        bootStop(&boot);
        return 3;
    }
    if (strncmp(donor.path, "installed:", 10u) == 0 &&
        !donorWriteSd("sdmc:", &donor)) {
        logLine("mounter: could not save donor.npdm to SD");
    }
    const u64 t_donor = armGetSystemTick();

    if (!syncInitialize(&donor)) {
        logLine("mounter: donor ACID has no usable title id range");
        bootStop(&boot);
        return 3;
    }
    if (!registryInitialize()) {
        logLine("mounter: ncm/ns initialization failed");
        bootStop(&boot);
        return 4;
    }
    syncAdoptInstalled();
    const u64 t_init = armGetSystemTick();

    logLine("mounter: SD mounted, reading %s", NRO_MOUNTER_TITLES_PATH);
    syncPoll();
    const size_t mounted = syncMountedCount();
    logLine("mounter: %zu title(s) registered", mounted);
    const u64 t_sync = armGetSystemTick();

    HookState hook;
    const bool hook_ready =
        hookInitialize(&hook, fs_memory, boot.attach.fsConfig);
    const u64 t_hook = armGetSystemTick();
    logLine("mounter: startup timing boot=%llums patch=%llums donor=%llums "
            "init=%llums sync=%llums hook=%llums total=%llums",
            (unsigned long long)elapsedMs(t_start, t_boot),
            (unsigned long long)elapsedMs(t_boot, t_patch),
            (unsigned long long)elapsedMs(t_patch, t_donor),
            (unsigned long long)elapsedMs(t_donor, t_init),
            (unsigned long long)elapsedMs(t_init, t_sync),
            (unsigned long long)elapsedMs(t_sync, t_hook),
            (unsigned long long)elapsedMs(t_start, t_hook));
    if (!powerInitialize()) {
        logLine("mounter: PSC shutdown notifications unavailable");
    }
    if (!hook_ready) {
        logLine("mounter: PM hook unavailable; sync still runs");
        u32 ticks = 0;
        for (;;) {
            (void)powerPoll(syncUnmountAll);
            svcSleepThread(250000000ull);
            if (++ticks >= 20u) {
                ticks = 0;
                syncPoll();
            }
        }
    }

    u32 loops = 0;
    for (;;) {
        (void)powerPoll(syncUnmountAll);
        hookPoll(&hook, HOOK_WAIT_NS);
        (void)powerPoll(syncUnmountAll);
        if (++loops >= SYNC_POLL_EVERY_LOOPS) {
            loops = 0;
            syncPoll();
        }
    }
}
