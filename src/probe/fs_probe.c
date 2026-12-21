/*
 * Diagnostic child: applies the FS patch set through the loader handshake
 * (no ES session, no NCM writes), then rewrites one error site at a time to a
 * nearby result description and asks NS for the Homebrew control data after a
 * global I-cache sync. This identifies which FS verification path refuses our
 * Control NCA on an already-booted console.
 */
#include "../mounter/boot.h"
#include "../mounter/fs_patch.h"
#include "../mounter/registry.h"
#include "../log.h"

#include <stdio.h>
#include <switch.h>

u32 __nx_applet_type = AppletType_None;
size_t __nx_heap_size = 0x2000000;

void __appInit(void) {}
void __appExit(void) {}

typedef struct {
    uint32_t offset;
    uint32_t expected;
    uint32_t replacement;
    const char* name;
} MarkerSite;

/* All sites that build module 2, description 4518 (0x234c02), which FS maps
 * to the public 4058 (0x1fb402). Each replacement changes 0x4c02 to 0x4c03
 * (description 4519), unmapped by the conversion table. */
static const MarkerSite g_markerSites[] = {
    {0x2ee64u, 0x52898040u, 0x52898060u, "mode0_err"},
    {0x2fce4u, 0x52918049u, 0x52918069u, "mode1_early"},
    {0x306c8u, 0x52898040u, 0x52898060u, "mode1_err"},
    {0x307e4u, 0x52898048u, 0x52898068u, "mode1_log1"},
    {0x3081cu, 0x52898048u, 0x52898068u, "mode1_log2"},
    /* Error branches inside FUN_002dfe0 (mode 0); NOP skips the check. */
    {0x2e604u, 0x35009b28u, 0xd503201fu, "skip_byte21"},
    {0x2e5fcu, 0x54009ac1u, 0xd503201fu, "skip_magic_ne"},
    {0x2e83cu, 0xb4002fcau, 0xd503201fu, "skip_table_zero"},
    {0x2e848u, 0x54002f60u, 0xd503201fu, "skip_size_zero"},
    {0x2e8e0u, 0xb4002aa8u, 0xd503201fu, "skip_count_zero"},
};

static const MarkerSite g_skipTableGroup[] = {
    {0x2e798u, 0x540034e8u, 0xd503201fu, "t_len"},
    {0x2e83cu, 0xb4002fcau, 0xd503201fu, "t_words"},
    {0x2e848u, 0x54002f60u, 0xd503201fu, "t_size"},
    {0x2e8e0u, 0xb4002aa8u, 0xd503201fu, "t_count"},
};

static const MarkerSite g_skipMagicGroup[] = {
    {0x2e5fcu, 0x54009ac1u, 0xd503201fu, "m_ne"},
    {0x2e604u, 0x35009b28u, 0xd503201fu, "m_byte21"},
};

/* Producers of internal 4517 (0x234a02), mapped to 4057; changing mov
 * w0,#0x4a02 to #0x4c02 yields description 4518 (0x234c02) instead. */
static const MarkerSite g_err4517Sites[] = {
    {0x30b90u, 0x52894040u, 0x52898040u, "err4517_30b90"},
    {0x1e8b78u, 0x52894040u, 0x52898040u, "err4517_1e8b78"},
    {0x1e8e50u, 0x52894040u, 0x52898040u, "err4517_1e8e50"},
};

static NsApplicationControlData g_control;

static Result probeControlData(u32 source) {
    u64 actual = 0;
    return nsGetApplicationControlData((NsApplicationControlSource)source,
                                       0x0400f00000000000ull, &g_control,
                                       sizeof(g_control), &actual);
}

static void probeGroup(Handle fsProcess, u64 base, const char* name,
                       const MarkerSite* sites, size_t count) {
    size_t applied = 0;
    for (; applied < count; applied++) {
        if (!fsPatchWriteWord(fsProcess, base + sites[applied].offset,
                              sites[applied].expected,
                              sites[applied].replacement)) {
            logLine("probe_fs: group %s site %s patch failed", name,
                    sites[applied].name);
            break;
        }
    }
    fsPatchSyncIcache();
    const Result rc = probeControlData(NsApplicationControlSource_StorageOnly);
    logLine("probe_fs: group %s (%zu/%zu) rc=0x%x", name, applied, count,
            (unsigned)rc);
    for (size_t i = applied; i > 0u; i--) {
        (void)fsPatchWriteWord(fsProcess, base + sites[i - 1u].offset,
                               sites[i - 1u].replacement,
                               sites[i - 1u].expected);
    }
    fsPatchSyncIcache();
}

static void probeMarkers(Handle fsProcess) {
    u64 base = 0;
    u64 size = 0;
    if (!fsPatchReadText(fsProcess, &base, &size)) {
        logLine("probe_fs: text range read failed");
        return;
    }
    logLine("probe_fs: text base=0x%llx size=0x%llx",
            (unsigned long long)base, (unsigned long long)size);
    logLine("probe_fs: baseline storage rc=0x%x",
            (unsigned)probeControlData(NsApplicationControlSource_Storage));
    logLine("probe_fs: baseline storage-only rc=0x%x",
            (unsigned)probeControlData(
                NsApplicationControlSource_StorageOnly));
    for (size_t i = 0; i < sizeof(g_markerSites) / sizeof(g_markerSites[0]);
         i++) {
        const MarkerSite* site = &g_markerSites[i];
        if (!fsPatchWriteWord(fsProcess, base + site->offset, site->expected,
                              site->replacement)) {
            logLine("probe_fs: marker %s @0x%x patch failed", site->name,
                    (unsigned)site->offset);
            continue;
        }
        fsPatchSyncIcache();
        const Result rc = probeControlData(
            NsApplicationControlSource_StorageOnly);
        logLine("probe_fs: marker %s @0x%x rc=0x%x", site->name,
                (unsigned)site->offset, (unsigned)rc);
        if (!fsPatchWriteWord(fsProcess, base + site->offset,
                              site->replacement, site->expected)) {
            logLine("probe_fs: marker %s restore failed", site->name);
        }
        fsPatchSyncIcache();
    }
    probeGroup(fsProcess, base, "table_chain", g_skipTableGroup,
               sizeof(g_skipTableGroup) / sizeof(g_skipTableGroup[0]));
    probeGroup(fsProcess, base, "magic_chain", g_skipMagicGroup,
               sizeof(g_skipMagicGroup) / sizeof(g_skipMagicGroup[0]));
    for (size_t i = 0;
         i < sizeof(g_err4517Sites) / sizeof(g_err4517Sites[0]); i++) {
        const MarkerSite* site = &g_err4517Sites[i];
        bool ok = true;
        for (size_t j = 0;
             j < sizeof(g_skipMagicGroup) / sizeof(g_skipMagicGroup[0]);
             j++) {
            ok = ok && fsPatchWriteWord(fsProcess,
                                        base + g_skipMagicGroup[j].offset,
                                        g_skipMagicGroup[j].expected,
                                        g_skipMagicGroup[j].replacement);
        }
        ok = ok && fsPatchWriteWord(fsProcess, base + site->offset,
                                    site->expected, site->replacement);
        fsPatchSyncIcache();
        const Result rc = probeControlData(
            NsApplicationControlSource_StorageOnly);
        logLine("probe_fs: magic+%s rc=0x%x", site->name, (unsigned)rc);
        (void)fsPatchWriteWord(fsProcess, base + site->offset,
                               site->replacement, site->expected);
        for (size_t j = sizeof(g_skipMagicGroup) /
                         sizeof(g_skipMagicGroup[0]);
             j > 0u; j--) {
            (void)fsPatchWriteWord(
                fsProcess, base + g_skipMagicGroup[j - 1u].offset,
                g_skipMagicGroup[j - 1u].replacement,
                g_skipMagicGroup[j - 1u].expected);
        }
        fsPatchSyncIcache();
    }
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);

    BootContext boot;
    if (!bootStart(&boot)) {
        return 1;
    }
    if (!boot.attach.hasFsProcess ||
        boot.attach.fsProcess == INVALID_HANDLE) {
        logLine("probe_fs: loader did not provide the FS process handle");
        bootStop(&boot);
        return 5;
    }
    if (!fsPatchApply(boot.attach.fsProcess)) {
        logLine("probe_fs: FS patches failed");
        bootStop(&boot);
        return 5;
    }
    if (!registryInitialize()) {
        logLine("probe_fs: ncm/ns initialization failed");
        bootStop(&boot);
        return 4;
    }
    probeMarkers(boot.attach.fsProcess);
    registryProbeTitle(0x0400f00000000000ull, 4u);
    registryProbeTitle(0x0400c3f00006e000ull, 4u);
    registryExit();
    logLine("probe_fs: done");
    bootStop(&boot);
    return 0;
}
