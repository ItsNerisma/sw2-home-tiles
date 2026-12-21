/*
 * Startup-pattern probe: mirrors the mounter's pre-handshake sequence
 * (32 MiB heap, setvbuf(stdout) before bootStart) to find which difference
 * from the working 2 MiB probes stops the ro:1 registration.
 */
#include "../mounter/boot.h"
#include "../log.h"

#include <stdio.h>
#include <switch.h>

u32 __nx_applet_type = AppletType_None;
size_t __nx_heap_size = 0x2000000;

void __appInit(void) {}
void __appExit(void) {}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);

    BootContext boot;
    if (!bootStart(&boot)) {
        return 1;
    }
    u64 total = 0;
    u64 used = 0;
    (void)svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    (void)svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    logLine("startup: handshake ok total=0x%llx used=0x%llx",
            (unsigned long long)total, (unsigned long long)used);
    bootStop(&boot);
    return 0;
}
