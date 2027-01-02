#include "fs_patch.h"

#include "mounter/fs_patch_code.h"
#include "sw2log.h"

#include <kaihen.h>
#include <kaihen/patch.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch/kernel/virtmem.h>

/* The mode-0 NCA3 reader FUN_002dfe0 decrypts the NCA storage through an
 * XTS wrapper keyed with the console header key, then checks the two
 * signature results. Stock titles keep that XTS decryption and those checks;
 * only Home Tiles NCAs, whose contents are plaintext and unsigned, bypass
 * them. FUN_00035aa0 is the XTS transform (vtable 0x2ac198) called by
 * FUN_00008ac0. It is replaced by a B to a cave at its second instruction:
 * Home Tiles blocks return 0 without transforming (header blocks match the
 * IWasHere mark or title ID, later reads match the magic tweak base stamped
 * by the hdr1/hdr2 cave); every other block replays `sub sp, sp, #0xa0` and
 * the stock XTS function. */
#define FS_PATCH_HDR1_OFFSET 0x2edd8u
#define FS_PATCH_HDR2_OFFSET 0x2f2e0u
#define FS_PATCH_HDRCRYPTO_OFFSET 0x35aa4u
#define FS_PATCH_HDRCRYPTO_RETURN_OFFSET 0x35aa8u
#define FS_PATCH_VERIFYHDR_OFFSET 0x200e48u
#define FS_PATCH_READER_OFFSET 0x2de60u
#define FS_PATCH_CODEINFO_OFFSET 0x1e8b34u
/* FUN_00101eb0 is the real OpenSdCardFileSystem handler. Its gate 0x11 at
 * 0x101f04 returns 3 because the migration NPDM mask lacks bits 63/62/21;
 * the b.ne at 0x101f0c rejects the request. Force the success path. */
#define FS_PATCH_GATE_OFFSET 0x101f0cu
/* RegisterExternalKey (fsp-srv cmd 607, FUN_0011bf90) tests the caller's
 * FS policy for permission 0x24. The migration NPDM lacks that bit, so
 * drop the `tbz` at 0x11bfe4 and let donor acquisition register external
 * keys through its own FS session. */
#define FS_PATCH_EXTERNALKEY_OFFSET 0x11bfe4u
/* The mount registry's existing-entry check (0x1632d8) and release path
 * (0x1623ac) are shared by every filesystem, not just the ticket save E1.
 * Patching them globally breaks updated game-card launches that mount the
 * card and update storage together, so these sites must stay stock. They
 * are still checked below to reject an old patched FS until the next reboot. */
#define FS_PATCH_BYPASS_OFFSET 0x1632d8u
#define FS_PATCH_KEEP_OFFSET 0x1623acu

typedef struct {
    const char* name;
    u64 hdr1;
    u64 hdr2;
    u64 hdrcrypto;
    u64 hdrcrypto_ret;
    u64 verifyhdr;
    u64 reader;
    u64 codeinfo;
    u64 gate;
    u64 externalkey;
    u64 bypass;
    u64 keep;
} FsOffsets;

static const FsOffsets g_offsets_23_0_1_b = {
    .name = "23.0.1 (B)",
    .hdr1 = FS_PATCH_HDR1_OFFSET,
    .hdr2 = FS_PATCH_HDR2_OFFSET,
    .hdrcrypto = FS_PATCH_HDRCRYPTO_OFFSET,
    .hdrcrypto_ret = FS_PATCH_HDRCRYPTO_RETURN_OFFSET,
    .verifyhdr = FS_PATCH_VERIFYHDR_OFFSET,
    .reader = FS_PATCH_READER_OFFSET,
    .codeinfo = FS_PATCH_CODEINFO_OFFSET,
    .gate = FS_PATCH_GATE_OFFSET,
    .externalkey = FS_PATCH_EXTERNALKEY_OFFSET,
    .bypass = FS_PATCH_BYPASS_OFFSET,
    .keep = FS_PATCH_KEEP_OFFSET,
};

/* Pre-microSD Express 23.0.1 (A) FS text layout: lower sites match (B),
 * gate is shifted by -0xff20, and upper sites are shifted by -0xff60. */
static const FsOffsets g_offsets_23_0_1_a = {
    .name = "23.0.1 (A)",
    .hdr1 = 0x2edd8u,
    .hdr2 = 0x2f2e0u,
    .hdrcrypto = 0x35aa4u,
    .hdrcrypto_ret = 0x35aa8u,
    .verifyhdr = 0x1f0ee8u,
    .reader = 0x2de60u,
    .codeinfo = 0x1d8bd4u,
    .gate = 0x0f1fecu,
    .externalkey = 0x10c084u,
    .bypass = 0x153378u,
    .keep = 0x15244cu,
};

#define FS_PATCH_HDR1_STOCK 0x360002a0u
#define FS_PATCH_HDR2_STOCK 0x360034fau
#define FS_PATCH_HDRCRYPTO_STOCK 0xd10283ffu
#define FS_PATCH_HDRCRYPTO_RETURN_STOCK 0xa9067bfdu
#define FS_PATCH_HDRCRYPTO_BYPASS 0x2a1f03e0u
#define FS_PATCH_HDRCRYPTO_RET 0xd65f0fffu
#define FS_PATCH_VERIFYHDR_STOCK 0x2a1403e0u
#define FS_PATCH_VERIFYHDR_BYPASS 0x52800020u
#define FS_PATCH_READER_STOCK 0xd503237fu
#define FS_PATCH_CODEINFO_STOCK 0xf80fce9fu
#define FS_PATCH_GATE_STOCK 0x54000181u
#define FS_PATCH_EXTERNALKEY_STOCK 0x36000120u
#define FS_PATCH_BYPASS_STOCK 0x37001668u
#define FS_PATCH_KEEP_STOCK 0x370004c8u

#define ARM_NOP 0xd503201fu
#define ARM_B 0x14000000u
#define ARM_BL 0x94000000u

#define FS_PATCH_PAGE_BYTES 0x1000u
#define FS_PATCH_TEXT_QUERY_LIMIT 4096u
#define FS_PATCH_CAVE_REACH 0x80000ull
#define FS_PATCH_CAVE_BEFORE 16u
#define FS_PATCH_CAVE_CHUNK 0x40000u
#define FS_PATCH_CAVE_SCAN_BYTES \
    (FS_PATCH_CAVE_CHUNK + FS_PATCH_CAVE_BEFORE)
#define FS_PATCH_MAX_APPLIED 64u

typedef struct {
    OuncehenCodePatch patch;
} AppliedPatch;

typedef struct {
    Service ro;
    Service dmnt;
    bool ro_open;
    bool dmnt_open;
    Handle fs_process;
    bool have_fs;
    bool started;
    bool ready;
    bool applied;
    bool gave_up;
    unsigned attempts;
    uint64_t next_attempt_ms;
    uint64_t text_base;
    uint64_t text_size;
    AppliedPatch applied_patches[FS_PATCH_MAX_APPLIED];
    size_t applied_count;
} FsPatchState;

typedef enum {
    APPLY_OK = 0,
    APPLY_RETRY,
    APPLY_FATAL,
} ApplyOutcome;

typedef enum {
    SITE_OK = 0,
    SITE_MISMATCH,
    SITE_ERROR,
} SiteOutcome;

static FsPatchState g_state;
static _Alignas(16) u8 g_cave_scan[FS_PATCH_CAVE_SCAN_BYTES];

#if defined(__SWITCH__)
static uint64_t nowMs(void) {
    return armTicksToNs(armGetSystemTick()) / 1000000ull;
}
#else
static uint64_t nowMs(void) {
    return 0;
}
#endif

static void closeServices(void) {
    if (g_state.have_fs) {
        svcCloseHandle(g_state.fs_process);
        g_state.fs_process = INVALID_HANDLE;
        g_state.have_fs = false;
    }
    if (g_state.dmnt_open) {
        serviceClose(&g_state.dmnt);
        g_state.dmnt_open = false;
    }
    if (g_state.ro_open) {
        serviceClose(&g_state.ro);
        g_state.ro_open = false;
    }
}

static void scheduleRetry(const char* message, Result rc) {
    const uint64_t now = nowMs();
    g_state.attempts++;
    if (g_state.attempts <= 5u || (g_state.attempts % 20u) == 0u) {
        if (rc != 0) {
            logLine("fs: %s (attempt %u, rc=0x%x)", message,
                    g_state.attempts, (unsigned)rc);
        } else {
            logLine("fs: %s (attempt %u)", message, g_state.attempts);
        }
    }
    const uint64_t delay = g_state.attempts < 10u ? 1000u : 5000u;
    g_state.next_attempt_ms = now + delay;
}

static void failPermanent(const char* message) {
    g_state.gave_up = true;
    logLine("fs: %s", message);
}

static bool ensureServices(void) {
    if (!g_state.ro_open) {
        Result rc = smGetService(&g_state.ro, "ldr:ro");
        if (R_FAILED(rc)) {
            scheduleRetry("ldr:ro unavailable", rc);
            return false;
        }
        g_state.ro_open = true;
        rc = kaihenAttachProcess(&g_state.ro);
        if (R_FAILED(rc)) {
            serviceClose(&g_state.ro);
            g_state.ro_open = false;
            scheduleRetry("ldr:ro attach failed", rc);
            return false;
        }
    }
    if (!g_state.dmnt_open) {
        Result rc = ouncehenOpenCodePatchService(&g_state.dmnt);
        if (R_FAILED(rc)) {
            scheduleRetry("ro:dmnt unavailable", rc);
            return false;
        }
        g_state.dmnt_open = true;
    }
    if (!g_state.have_fs) {
        Service hen;
        Result rc = kaihenOpenHomebrewSession(&g_state.ro, &hen);
        if (R_FAILED(rc)) {
            scheduleRetry("HEN homebrew session unavailable", rc);
            return false;
        }
        Handle fs = INVALID_HANDLE;
        rc = henGetFilesystemProcess(&hen, &fs);
        serviceClose(&hen);
        if (R_FAILED(rc) || fs == INVALID_HANDLE) {
            scheduleRetry("HEN filesystem handle not ready",
                          R_FAILED(rc) ? rc : 0);
            return false;
        }
        g_state.fs_process = fs;
        g_state.have_fs = true;
    }
    return true;
}

static u32 getLe32(const u8* at) {
    return (u32)at[0] | ((u32)at[1] << 8) | ((u32)at[2] << 16) |
           ((u32)at[3] << 24);
}

static Result readCode(u64 address, void* output, size_t size) {
    return ouncehenReadFsCode(&g_state.dmnt, g_state.fs_process, address,
                              output, size);
}

static Result readWord(u64 address, u32* out) {
    u8 bytes[4];
    const Result rc = readCode(address, bytes, sizeof(bytes));
    if (R_SUCCEEDED(rc)) {
        *out = getLe32(bytes);
    }
    return rc;
}

static Result findFsText(u64* base, u64* size) {
    u64 address = 0;
    for (u32 i = 0; i < FS_PATCH_TEXT_QUERY_LIMIT; i++) {
        MemoryInfo info;
        memset(&info, 0, sizeof(info));
        Result rc = ouncehenQueryFsMemory(&g_state.dmnt, g_state.fs_process,
                                          address, &info);
        if (R_FAILED(rc)) {
            return rc;
        }
        if (info.size == 0u || info.addr > UINT64_MAX - info.size) {
            break;
        }
        if (info.type == MemType_CodeStatic && (info.perm & Perm_X) != 0u) {
            u64 text_size = info.size;
            MemoryInfo tail;
            memset(&tail, 0, sizeof(tail));
            if (info.perm == Perm_X && info.addr <= UINT64_MAX - info.size &&
                R_SUCCEEDED(ouncehenQueryFsMemory(
                    &g_state.dmnt, g_state.fs_process,
                    info.addr + info.size, &tail)) &&
                tail.type == MemType_CodeStatic &&
                tail.perm == Perm_Rx &&
                tail.size == FS_PATCH_PAGE_BYTES) {
                text_size += FS_PATCH_PAGE_BYTES;
            }
            *base = info.addr;
            *size = text_size;
            return 0;
        }
        const u64 next = info.addr + info.size;
        if (next <= address) {
            break;
        }
        address = next;
    }
    return MAKERESULT(Module_Libnx, LibnxError_NotFound);
}

static bool isBranchInText(u32 word, u64 site, u64 base, u64 size) {
    if ((word & 0xFC000000u) != ARM_BL &&
        (word & 0xFC000000u) != ARM_B) {
        return false;
    }
    u32 raw = word & 0x03FFFFFFu;
    if ((raw & 0x02000000u) != 0u) {
        raw |= 0xFC000000u;
    }
    const s64 delta = (s64)(s32)raw * 4;
    const u64 target = site + (u64)delta;
    return target >= base && target < base + size;
}

static bool isCaveTerminator(u32 word) {
    return word == 0u || word == 0xd65f03c0u || word == 0xd65f0fffu ||
           word == 0xd65f0bffu || (word & 0xfc000000u) == ARM_B ||
           (word & 0xfffffc1fu) == 0xd61f0000u;
}

static u64 distanceTo(u64 a, u64 b) {
    return a > b ? a - b : b - a;
}

/* Finds zero 16-byte blocks preceded by a function/branch terminator. The
 * last page of FS text is reserved by LayeredFS and is never a cave. Reads
 * stay inside the main executable region so ro:dmnt accepts each range. */
static Result findCaves(u64 base, u64 size, u64 site_addr, u64* caves,
                        size_t count, const u64* avoid, size_t avoid_count) {
    if (!caves || count == 0u || count > 16u ||
        site_addr < base || size < 2u * FS_PATCH_PAGE_BYTES ||
        site_addr - base >= size) {
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    const u64 site = site_addr - base;
    const u64 main_end = size - FS_PATCH_PAGE_BYTES;
    const u64 lo = site > FS_PATCH_CAVE_REACH + 0x10000ull
                       ? (site - FS_PATCH_CAVE_REACH) & ~(u64)15u
                       : 0x10000ull;
    const u64 hi = site + FS_PATCH_CAVE_REACH < main_end
                       ? (site + FS_PATCH_CAVE_REACH) & ~(u64)15u
                       : main_end;
    if (hi <= lo) {
        return MAKERESULT(Module_Libnx, LibnxError_NotFound);
    }

    u64 best[16];
    size_t got = 0;
    for (u64 off = lo; off < hi; off += FS_PATCH_CAVE_CHUNK) {
        const u64 end = off + FS_PATCH_CAVE_CHUNK < hi
                            ? off + FS_PATCH_CAVE_CHUNK
                            : hi;
        const u64 read_start = off - FS_PATCH_CAVE_BEFORE;
        const u64 read_end = end;
        if (read_end <= read_start ||
            read_end - read_start > sizeof(g_cave_scan)) {
            return MAKERESULT(Module_Libnx, LibnxError_BadInput);
        }
        const Result rc = readCode(base + read_start, g_cave_scan,
                                   (size_t)(read_end - read_start));
        if (R_FAILED(rc)) {
            return rc;
        }
        for (u64 o = off; o + 16u <= end; o += 16u) {
            const u8* at = g_cave_scan + FS_PATCH_CAVE_BEFORE + (o - off);
            if (!isCaveTerminator(getLe32(at - 4u))) {
                continue;
            }
            bool all_zero = true;
            for (u32 i = 0; i < 16u; i++) {
                if (at[i] != 0u) {
                    all_zero = false;
                    break;
                }
            }
            if (!all_zero) {
                continue;
            }
            bool excluded = false;
            for (size_t i = 0; i < avoid_count; i++) {
                if (avoid[i] == base + o) {
                    excluded = true;
                    break;
                }
            }
            if (excluded) {
                continue;
            }
            const u64 dist = distanceTo(o, site);
            if (dist >= FS_PATCH_CAVE_REACH) {
                continue;
            }
            if (got < count) {
                best[got++] = o;
            } else {
                size_t far = 0;
                for (size_t i = 1; i < got; i++) {
                    if (distanceTo(best[i], site) >
                        distanceTo(best[far], site)) {
                        far = i;
                    }
                }
                if (dist < distanceTo(best[far], site)) {
                    best[far] = o;
                }
            }
        }
    }
    if (got != count) {
        return MAKERESULT(Module_Libnx, LibnxError_NotFound);
    }
    for (size_t i = 1; i < got; i++) {
        const u64 value = best[i];
        size_t j = i;
        while (j > 0u && best[j - 1u] > value) {
            best[j] = best[j - 1u];
            j--;
        }
        best[j] = value;
    }
    for (size_t i = 0; i < got; i++) {
        caves[i] = base + best[i];
    }
    return 0;
}

static SiteOutcome installOne(u64 address, const void* expected,
                              const void* replacement, size_t size,
                              AppliedPatch* applied, size_t* applied_count,
                              Result* out_rc) {
    *out_rc = 0;
    u8 current[16];
    if (size != 4u && size != 16u) {
        *out_rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
        return SITE_ERROR;
    }
    Result rc = readCode(address, current, size);
    if (R_FAILED(rc)) {
        *out_rc = rc;
        return SITE_ERROR;
    }
    if (memcmp(current, replacement, size) == 0) {
        /* A previous run or another installer already wrote this span. */
        return SITE_OK;
    }
    if (memcmp(current, expected, size) != 0) {
        return SITE_MISMATCH;
    }
    OuncehenCodePatch record;
    memset(&record, 0, sizeof(record));
    rc = ouncehenInstallFsStagingPatch(&g_state.dmnt, g_state.fs_process,
                                       address, expected, replacement, size,
                                       &record);
    if (record.active) {
        if (*applied_count < FS_PATCH_MAX_APPLIED) {
            applied[*applied_count].patch = record;
            (*applied_count)++;
        } else {
            /* Unreachable with the current patch set; never leak ownership. */
            if (!R_FAILED(rc)) {
                (void)ouncehenRemoveFsCodePatch(&g_state.dmnt, &record);
            }
            *out_rc = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
            return SITE_ERROR;
        }
    }
    if (R_FAILED(rc)) {
        *out_rc = rc;
        return SITE_ERROR;
    }
    if (!record.active) {
        *out_rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
        return SITE_ERROR;
    }
    return SITE_OK;
}

static void rollbackApplied(AppliedPatch* applied, size_t count) {
    for (size_t i = count; i > 0u; i--) {
        OuncehenCodePatch* patch = &applied[i - 1u].patch;
        if (!patch->active) {
            continue;
        }
        const Result rc = ouncehenRemoveFsCodePatch(&g_state.dmnt, patch);
        if (R_FAILED(rc)) {
            logLine("fs: rollback at 0x%llx failed: 0x%x",
                    (unsigned long long)patch->range.address, (unsigned)rc);
        }
    }
}

static ApplyOutcome siteFailure(const char* what, u64 address,
                                SiteOutcome outcome, Result rc,
                                AppliedPatch* applied, size_t applied_count) {
    if (outcome == SITE_MISMATCH) {
        logLine("fs: %s site at 0x%llx does not match firmware 23.0.1; "
                "refusing to patch", what, (unsigned long long)address);
        rollbackApplied(applied, applied_count);
        failPermanent("FS code does not match firmware 23.0.1");
        return APPLY_FATAL;
    }
    logLine("fs: %s patch at 0x%llx failed: 0x%x",
            what, (unsigned long long)address, (unsigned)rc);
    rollbackApplied(applied, applied_count);
    return APPLY_RETRY;
}

/* SeedSwap's NCA reader fallback belongs to every NCA, not only to Home
 * Tiles: stock and Switch 1 titles rely on mode 1 -> mode 0 too. Keep the
 * wrapper's original semantics and only validate its cave before keeping an
 * already-patched FS. */
static bool verifyReaderCave(u64 base, u64 size, u64 site, u32 word) {
    if ((word & 0xfc000000u) != ARM_B || size < FS_PATCH_PAGE_BYTES ||
        base > UINT64_MAX - size) {
        return false;
    }
    u64 first = 0;
    if (!fsPatchDecodeBranchTarget(word, site, &first)) {
        return false;
    }
    const u64 main_end = base + size - FS_PATCH_PAGE_BYTES;
    u64 caves[FS_PATCH_READER_CAVES];
    caves[0] = first;
    for (size_t i = 0; i < FS_PATCH_READER_CAVES; i++) {
        if (caves[i] < base || caves[i] >= main_end ||
            main_end - caves[i] < FS_PATCH_CODE_CAVE_BYTES ||
            (caves[i] & 15u) != 0u) {
            return false;
        }
        if (i + 1u == FS_PATCH_READER_CAVES) {
            continue;
        }
        u8 block[FS_PATCH_CODE_CAVE_BYTES];
        if (R_FAILED(readCode(caves[i], block, sizeof(block)))) {
            return false;
        }
        const u32 link = getLe32(block + FS_PATCH_CODE_CAVE_BYTES - 4u);
        if ((link & 0xfc000000u) != ARM_B) {
            return false;
        }
        u64 next = 0;
        if (!fsPatchDecodeBranchTarget(
                link, caves[i] + FS_PATCH_CODE_CAVE_BYTES - 4u, &next) ||
            next < base || next >= main_end ||
            main_end - next < FS_PATCH_CODE_CAVE_BYTES ||
            (next & 15u) != 0u) {
            return false;
        }
        caves[i + 1u] = next;
    }
    u8 expected[FS_PATCH_READER_CAVES][FS_PATCH_CODE_CAVE_BYTES];
    if (!fsPatchBuildReader(caves, site, expected)) {
        return false;
    }
    for (size_t i = 0; i < FS_PATCH_READER_CAVES; i++) {
        u8 actual[FS_PATCH_CODE_CAVE_BYTES];
        if (R_FAILED(readCode(caves[i], actual, sizeof(actual))) ||
            memcmp(actual, expected[i], sizeof(actual)) != 0) {
            return false;
        }
    }
    return true;
}

static bool addAvoidCaves(u64* avoid, size_t capacity, size_t* count,
                          const u64* caves, size_t cave_count) {
    if (!avoid || !count || !caves || *count > capacity ||
        cave_count > capacity - *count) {
        return false;
    }
    memcpy(avoid + *count, caves, cave_count * sizeof(*caves));
    *count += cave_count;
    return true;
}

static ApplyOutcome applyAll(void) {
    u64 base = 0;
    u64 size = 0;
    Result rc = findFsText(&base, &size);
    if (R_FAILED(rc)) {
        logLine("fs: text region lookup failed: 0x%x", (unsigned)rc);
        return APPLY_RETRY;
    }
    logLine("fs: text base=0x%llx size=0x%llx",
            (unsigned long long)base, (unsigned long long)size);

    const FsOffsets* off = &g_offsets_23_0_1_b;
    u32 b_bypass = 0, b_keep = 0;
    const bool b_match =
        g_offsets_23_0_1_b.bypass + 4u <= size &&
        g_offsets_23_0_1_b.keep + 4u <= size &&
        R_SUCCEEDED(readWord(base + g_offsets_23_0_1_b.bypass, &b_bypass)) &&
        R_SUCCEEDED(readWord(base + g_offsets_23_0_1_b.keep, &b_keep)) &&
        b_bypass == FS_PATCH_BYPASS_STOCK &&
        b_keep == FS_PATCH_KEEP_STOCK;
    if (!b_match &&
        g_offsets_23_0_1_a.bypass + 4u <= size &&
        g_offsets_23_0_1_a.keep + 4u <= size) {
        u32 a_bypass = 0, a_keep = 0;
        if (R_SUCCEEDED(readWord(base + g_offsets_23_0_1_a.bypass, &a_bypass)) &&
            R_SUCCEEDED(readWord(base + g_offsets_23_0_1_a.keep, &a_keep)) &&
            a_bypass == FS_PATCH_BYPASS_STOCK &&
            a_keep == FS_PATCH_KEEP_STOCK) {
            off = &g_offsets_23_0_1_a;
        }
    }
    logLine("fs: using layout %s", off->name);

    const u64 hdr1 = base + off->hdr1;
    const u64 hdr2 = base + off->hdr2;
    const u64 hdrcrypto = base + off->hdrcrypto;
    const u64 hdrcrypto_ret = base + off->hdrcrypto_ret;
    const u64 verifyhdr = base + off->verifyhdr;
    const u64 reader = base + off->reader;
    const u64 codeinfo = base + off->codeinfo;
    const u64 gate = base + off->gate;
    const u64 externalkey = base + off->externalkey;
    const u64 bypass = base + off->bypass;
    const u64 keep = base + off->keep;
    const u64 site_offsets[] = {
        off->hdr1,       off->hdr2,
        off->hdrcrypto,  off->hdrcrypto_ret,
        off->verifyhdr,  off->reader,
        off->codeinfo,   off->gate,
        off->externalkey, off->bypass,
        off->keep,
    };
    for (size_t i = 0; i < sizeof(site_offsets) / sizeof(site_offsets[0]);
         i++) {
        if (site_offsets[i] + 4u > size) {
            logLine("fs: text size 0x%llx too small for the 23.0.1 sites",
                    (unsigned long long)size);
            failPermanent("FS text layout is not supported");
            return APPLY_FATAL;
        }
    }

    u32 hdr1_word = 0, hdr2_word = 0;
    u32 hc_word = 0, hc_ret_word = 0;
    u32 verify_word = 0, reader_word = 0, codeinfo_word = 0, gate_word = 0;
    u32 externalkey_word = 0, bypass_word = 0, keep_word = 0;
    if (R_FAILED(readWord(hdr1, &hdr1_word)) ||
        R_FAILED(readWord(hdr2, &hdr2_word)) ||
        R_FAILED(readWord(hdrcrypto, &hc_word)) ||
        R_FAILED(readWord(hdrcrypto_ret, &hc_ret_word)) ||
        R_FAILED(readWord(verifyhdr, &verify_word)) ||
        R_FAILED(readWord(reader, &reader_word)) ||
        R_FAILED(readWord(codeinfo, &codeinfo_word)) ||
        R_FAILED(readWord(gate, &gate_word)) ||
        R_FAILED(readWord(externalkey, &externalkey_word)) ||
        R_FAILED(readWord(bypass, &bypass_word)) ||
        R_FAILED(readWord(keep, &keep_word))) {
        logLine("fs: patch site read failed");
        return APPLY_RETRY;
    }
    logLine("fs: sites hdr1=%08x hdr2=%08x hc=%08x/%08x verify=%08x "
            "reader=%08x codeinfo=%08x gate=%08x ext=%08x bypass=%08x "
            "keep=%08x",
            (unsigned)hdr1_word, (unsigned)hdr2_word, (unsigned)hc_word,
            (unsigned)hc_ret_word, (unsigned)verify_word,
            (unsigned)reader_word, (unsigned)codeinfo_word,
            (unsigned)gate_word, (unsigned)externalkey_word,
            (unsigned)bypass_word, (unsigned)keep_word);

    const bool hdr1_stock = hdr1_word == FS_PATCH_HDR1_STOCK;
    const bool hdr2_stock = hdr2_word == FS_PATCH_HDR2_STOCK;
    const bool hc_stock = hc_word == FS_PATCH_HDRCRYPTO_STOCK &&
                          hc_ret_word == FS_PATCH_HDRCRYPTO_RETURN_STOCK;
    const bool verify_stock = verify_word == FS_PATCH_VERIFYHDR_STOCK;
    const bool reader_stock = reader_word == FS_PATCH_READER_STOCK;
    const bool codeinfo_stock = codeinfo_word == FS_PATCH_CODEINFO_STOCK;
    const bool gate_stock = gate_word == FS_PATCH_GATE_STOCK;
    const bool ext_stock = externalkey_word == FS_PATCH_EXTERNALKEY_STOCK;
    const bool bypass_stock = bypass_word == FS_PATCH_BYPASS_STOCK;
    const bool keep_stock = keep_word == FS_PATCH_KEEP_STOCK;

    const bool hdr1_patched = isBranchInText(hdr1_word, hdr1, base, size);
    const bool hdr2_patched = isBranchInText(hdr2_word, hdr2, base, size);
    const bool hc_patched = isBranchInText(hc_word, hdrcrypto, base, size) &&
                            hc_ret_word == FS_PATCH_HDRCRYPTO_RETURN_STOCK;
    const bool codeinfo_patched =
        isBranchInText(codeinfo_word, codeinfo, base, size);
    const bool reader_branch =
        isBranchInText(reader_word, reader, base, size);
    const bool gate_patched = gate_word == ARM_NOP;
    const bool ext_patched = externalkey_word == ARM_NOP;

    const bool legacy_nop_hdr = hdr1_word == ARM_NOP || hdr2_word == ARM_NOP;
    const bool legacy_hc = hc_word == FS_PATCH_HDRCRYPTO_BYPASS &&
                           hc_ret_word == FS_PATCH_HDRCRYPTO_RET;
    const bool legacy_verify = verify_word == FS_PATCH_VERIFYHDR_BYPASS;
    const bool legacy_mount_patches =
        bypass_word != FS_PATCH_BYPASS_STOCK ||
        keep_word != FS_PATCH_KEEP_STOCK;
    if (legacy_nop_hdr || legacy_hc || legacy_verify ||
        legacy_mount_patches) {
        failPermanent("reboot required to replace legacy FS patches");
        return APPLY_FATAL;
    }
    logLine("fs: mount registry left stock (bypass=%08x keep=%08x)",
            (unsigned)bypass_word, (unsigned)keep_word);

    const bool all_stock = hdr1_stock && hdr2_stock && hc_stock &&
                           verify_stock && reader_stock && codeinfo_stock &&
                           gate_stock && ext_stock && bypass_stock &&
                           keep_stock;
    if (all_stock) {
        static const u64 zero16[4] = {0, 0, 0, 0};
        u64 codeinfo_caves[FS_PATCH_CODE_CAVES] = {0};
        u64 reader_caves[FS_PATCH_READER_CAVES] = {0};
        u64 hc_caves[FS_PATCH_HDRCRYPTO_CAVES] = {0};
        u64 hdr1_caves[FS_PATCH_HDRCHECK_CAVES] = {0};
        u64 hdr2_caves[FS_PATCH_HDRCHECK_CAVES] = {0};
        u64 avoid[64] = {0};
        size_t avoid_count = 0;
        u8 codeinfo_code[FS_PATCH_CODE_CAVES][FS_PATCH_CODE_CAVE_BYTES];
        u8 reader_code[FS_PATCH_READER_CAVES][FS_PATCH_CODE_CAVE_BYTES];
        u8 hc_code[FS_PATCH_HDRCRYPTO_CAVES][FS_PATCH_CODE_CAVE_BYTES];
        u8 hdr1_code[FS_PATCH_HDRCHECK_CAVES][FS_PATCH_CODE_CAVE_BYTES];
        u8 hdr2_code[FS_PATCH_HDRCHECK_CAVES][FS_PATCH_CODE_CAVE_BYTES];
        u32 codeinfo_branch = 0, reader_branch_word = 0, hc_branch = 0;
        u32 hdr1_branch = 0, hdr2_branch = 0;

        rc = findCaves(base, size, codeinfo, codeinfo_caves,
                       FS_PATCH_CODE_CAVES, NULL, 0u);
        if (R_FAILED(rc) ||
            !fsPatchBuildCodeInfo(codeinfo_caves, codeinfo, codeinfo_code) ||
            !fsPatchMakeBranch(ARM_BL, codeinfo, codeinfo_caves[0],
                               &codeinfo_branch) ||
            !addAvoidCaves(avoid, sizeof(avoid) / sizeof(avoid[0]),
                           &avoid_count, codeinfo_caves,
                           FS_PATCH_CODE_CAVES)) {
            logLine("fs: code-info cave build failed: 0x%x", (unsigned)rc);
            failPermanent("code-info cave program build failed");
            return APPLY_FATAL;
        }
        rc = findCaves(base, size, reader, reader_caves,
                       FS_PATCH_READER_CAVES, avoid, avoid_count);
        if (R_FAILED(rc) ||
            !fsPatchBuildReader(reader_caves, reader, reader_code) ||
            !fsPatchMakeBranch(ARM_B, reader, reader_caves[0],
                               &reader_branch_word) ||
            !addAvoidCaves(avoid, sizeof(avoid) / sizeof(avoid[0]),
                           &avoid_count, reader_caves,
                           FS_PATCH_READER_CAVES)) {
            logLine("fs: reader cave build failed: 0x%x", (unsigned)rc);
            failPermanent("reader cave program build failed");
            return APPLY_FATAL;
        }
        rc = findCaves(base, size, hdrcrypto, hc_caves,
                       FS_PATCH_HDRCRYPTO_CAVES, avoid, avoid_count);
        if (R_FAILED(rc) ||
            !fsPatchBuildHeaderCrypto(hc_caves, hdrcrypto, hc_code) ||
            !fsPatchMakeBranch(ARM_B, hdrcrypto, hc_caves[0], &hc_branch) ||
            !addAvoidCaves(avoid, sizeof(avoid) / sizeof(avoid[0]),
                           &avoid_count, hc_caves,
                           FS_PATCH_HDRCRYPTO_CAVES)) {
            logLine("fs: header-crypto cave build failed: 0x%x", (unsigned)rc);
            failPermanent("header-crypto cave program build failed");
            return APPLY_FATAL;
        }
        rc = findCaves(base, size, hdr1, hdr1_caves,
                       FS_PATCH_HDRCHECK_CAVES, avoid, avoid_count);
        if (R_FAILED(rc) ||
            !fsPatchBuildHeaderCheck(hdr1_caves, hdr1,
                                     FS_PATCH_HDR1_STOCK, hdr1_code) ||
            !fsPatchMakeBranch(ARM_B, hdr1, hdr1_caves[0], &hdr1_branch) ||
            !addAvoidCaves(avoid, sizeof(avoid) / sizeof(avoid[0]),
                           &avoid_count, hdr1_caves,
                           FS_PATCH_HDRCHECK_CAVES)) {
            logLine("fs: hdr1 cave build failed: 0x%x", (unsigned)rc);
            failPermanent("hdr1 cave program build failed");
            return APPLY_FATAL;
        }
        rc = findCaves(base, size, hdr2, hdr2_caves,
                       FS_PATCH_HDRCHECK_CAVES, avoid, avoid_count);
        if (R_FAILED(rc) ||
            !fsPatchBuildHeaderCheck(hdr2_caves, hdr2,
                                     FS_PATCH_HDR2_STOCK, hdr2_code) ||
            !fsPatchMakeBranch(ARM_B, hdr2, hdr2_caves[0], &hdr2_branch) ||
            !addAvoidCaves(avoid, sizeof(avoid) / sizeof(avoid[0]),
                           &avoid_count, hdr2_caves,
                           FS_PATCH_HDRCHECK_CAVES)) {
            logLine("fs: hdr2 cave build failed: 0x%x", (unsigned)rc);
            failPermanent("hdr2 cave program build failed");
            return APPLY_FATAL;
        }

        AppliedPatch applied[FS_PATCH_MAX_APPLIED];
        size_t applied_count = 0;
        const u8* zero = (const u8*)zero16;
        struct {
            const char* what;
            const u64* caves;
            const u8 (*code)[FS_PATCH_CODE_CAVE_BYTES];
            size_t count;
        } sets[] = {
            {"code-info cave", codeinfo_caves, codeinfo_code,
             FS_PATCH_CODE_CAVES},
            {"reader cave", reader_caves, reader_code,
             FS_PATCH_READER_CAVES},
            {"header-crypto cave", hc_caves, hc_code,
             FS_PATCH_HDRCRYPTO_CAVES},
            {"hdr1 cave", hdr1_caves, hdr1_code,
             FS_PATCH_HDRCHECK_CAVES},
            {"hdr2 cave", hdr2_caves, hdr2_code,
             FS_PATCH_HDRCHECK_CAVES},
        };
        for (size_t s = 0; s < sizeof(sets) / sizeof(sets[0]); s++) {
            for (size_t i = 0; i < sets[s].count; i++) {
                Result erc = 0;
                const SiteOutcome out = installOne(
                    sets[s].caves[i], zero, sets[s].code[i],
                    FS_PATCH_CODE_CAVE_BYTES, applied, &applied_count, &erc);
                if (out != SITE_OK) {
                    return siteFailure(sets[s].what, sets[s].caves[i], out,
                                       erc, applied, applied_count);
                }
            }
        }

        struct {
            const char* what;
            u64 address;
            u32 original;
            u32 replacement;
        } words[] = {
            {"hdr1", hdr1, FS_PATCH_HDR1_STOCK, hdr1_branch},
            {"hdr2", hdr2, FS_PATCH_HDR2_STOCK, hdr2_branch},
            {"header-crypto", hdrcrypto, FS_PATCH_HDRCRYPTO_STOCK,
             hc_branch},
            {"code-info", codeinfo, FS_PATCH_CODEINFO_STOCK,
             codeinfo_branch},
            {"reader", reader, FS_PATCH_READER_STOCK, reader_branch_word},
            {"SD gate", gate, FS_PATCH_GATE_STOCK, ARM_NOP},
            {"external-key gate", externalkey, FS_PATCH_EXTERNALKEY_STOCK,
             ARM_NOP},
        };
        for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
            Result erc = 0;
            const SiteOutcome out = installOne(
                words[i].address, &words[i].original, &words[i].replacement,
                4u, applied, &applied_count, &erc);
            if (out != SITE_OK) {
                return siteFailure(words[i].what, words[i].address, out, erc,
                                   applied, applied_count);
            }
        }
        g_state.text_base = base;
        g_state.text_size = size;
        memcpy(g_state.applied_patches, applied,
               applied_count * sizeof(applied[0]));
        g_state.applied_count = applied_count;
        logLine("fs: patches applied (codeinfo=0x%llx reader=0x%llx "
                "hdrcrypto=0x%llx hdr1=0x%llx hdr2=0x%llx)",
                (unsigned long long)codeinfo_caves[0],
                (unsigned long long)reader_caves[0],
                (unsigned long long)hc_caves[0],
                (unsigned long long)hdr1_caves[0],
                (unsigned long long)hdr2_caves[0]);
        return APPLY_OK;
    }

    const bool reader_patched =
        reader_branch &&
        verifyReaderCave(base, size, reader, reader_word);
    const bool all_patched = hdr1_patched && hdr2_patched && hc_patched &&
                             verify_stock && reader_patched &&
                             codeinfo_patched && gate_patched &&
                             ext_patched && bypass_stock && keep_stock;
    if (all_patched) {
        g_state.text_base = base;
        g_state.text_size = size;
        logLine("fs: already patched by an earlier run; keeping it");
        return APPLY_OK;
    }

    logLine("fs: FS patch state is mixed or unknown; reboot required");
    failPermanent("FS code does not match firmware 23.0.1");
    return APPLY_FATAL;
}
/* Changes execute permission on one page of our own heap mapped through RO.
 * kaiHEN's RO service calls svcSetProcessMemoryPermission on our process,
 * which makes the kernel invalidate every core's instruction cache. This
 * avoids touching FS's execution permissions, which LayeredFS shares. */
static bool flushIcacheWithJit(void) {
    const size_t page = FS_PATCH_PAGE_BYTES;
    u8* backing = malloc(page * 2u);
    if (!backing) {
        return false;
    }
    u8* source = (u8*)(((uintptr_t)backing + page - 1u) &
                       ~(uintptr_t)(page - 1u));
    if ((uintptr_t)source + page > (uintptr_t)backing + page * 2u) {
        free(backing);
        return false;
    }
    memset(source, 0, page);

    bool ok = false;
    bool keep_backing = false;
    virtmemLock();
    void* destination = virtmemFindCodeMemory(page, 0);
    if (destination) {
        KaihenJitImageRange range = {0, page, Perm_Rx, 0};
        const struct {
            u64 pid_placeholder;
            u64 destination;
            u64 source;
            u64 size;
            u64 count;
        } in = {0, (u64)destination, (u64)source, page, 1};
        Result rc = serviceDispatchIn(&g_state.ro,
                                      KaihenRoCommand_MapJitImage, in,
            .buffer_attrs = {SfBufferAttr_HipcMapAlias |
                             SfBufferAttr_In},
            .buffers = {{&range, sizeof(range)}},
            .in_send_pid = true);
        if (R_SUCCEEDED(rc)) {
            const struct {
                u64 pid_placeholder;
                u64 destination;
                u64 source;
                u64 size;
            } out = {0, (u64)destination, (u64)source, page};
            const Result unmap = serviceDispatchIn(
                &g_state.ro, KaihenRoCommand_UnmapJitCode, out,
                .in_send_pid = true);
            if (R_SUCCEEDED(unmap)) {
                ok = true;
            } else {
                /* The source pages may still be mapped in the plugin. Leak
                 * the backing rather than let malloc reuse mapped pages. */
                keep_backing = true;
                logLine("fs: JIT flush unmap failed: 0x%x",
                        (unsigned)unmap);
            }
        } else {
            logLine("fs: JIT flush map failed: 0x%x", (unsigned)rc);
        }
    } else {
        logLine("fs: no free code page for JIT flush");
    }
    virtmemUnlock();
    if (!keep_backing) {
        free(backing);
    }
    return ok;
}

/* Fallback when RO cannot map a JIT page for us: toggling a stock FS text
 * tail page between Perm_X and Perm_Rx also forces a global I-cache
 * invalidate. Only used while the whole planned text is still Perm_X; a
 * LayeredFS tail (Perm_Rx) is left untouched. */
static bool flushIcacheByTailPermission(void) {
    if (!g_state.text_base || g_state.text_size < FS_PATCH_PAGE_BYTES) {
        return false;
    }
    const u64 tail =
        g_state.text_base + g_state.text_size - FS_PATCH_PAGE_BYTES;
    MemoryInfo info;
    memset(&info, 0, sizeof(info));
    Result rc = ouncehenQueryFsMemory(&g_state.dmnt, g_state.fs_process,
                                      tail, &info);
    if (R_FAILED(rc) || info.type != MemType_CodeStatic) {
        return false;
    }
    /* Stock/Kernel text is one Perm_X region; RO splits off the tail page
     * and makes it Perm_Rx on the first call. A Perm_Rx tail belongs to
     * LayeredFS: toggling it would briefly remove read access while its
     * resident code and data share that page, so leave it alone. */
    if (info.perm != Perm_X) {
        return false;
    }
    rc = ouncehenSetFsTextTailPermission(
        &g_state.dmnt, g_state.fs_process, tail, Perm_Rx);
    if (R_SUCCEEDED(rc)) {
        rc = ouncehenSetFsTextTailPermission(
            &g_state.dmnt, g_state.fs_process, tail, Perm_X);
    }
    if (R_FAILED(rc)) {
        logLine("fs: tail permission flush failed: 0x%x", (unsigned)rc);
        return false;
    }
    return true;
}

static bool flushIcache(void) {
    if (flushIcacheWithJit()) {
        logLine("fs: instruction cache flush done (JIT permission)");
        return true;
    }
    if (flushIcacheByTailPermission()) {
        logLine("fs: instruction cache flush done (FS tail permission)");
        return true;
    }
    return false;
}

void fsPatchStart(void) {
    memset(&g_state, 0, sizeof(g_state));
    g_state.fs_process = INVALID_HANDLE;
    g_state.started = true;
}

bool fsPatchReady(void) {
    return g_state.ready;
}

bool fsPatchPoll(void) {
    if (!g_state.started || g_state.ready || g_state.gave_up) {
        return g_state.ready;
    }
    const uint64_t now = nowMs();
    if (g_state.next_attempt_ms != 0u && now < g_state.next_attempt_ms) {
        return false;
    }
    if (!ensureServices()) {
        return false;
    }
    if (!g_state.applied) {
        const ApplyOutcome outcome = applyAll();
        if (outcome == APPLY_FATAL) {
            closeServices();
            return false;
        }
        if (outcome == APPLY_RETRY) {
            scheduleRetry("FS patch attempt failed", 0);
            return false;
        }
        g_state.applied = true;
    }
    if (!flushIcache()) {
        scheduleRetry("FS instruction-cache flush failed", 0);
        return false;
    }
    g_state.ready = true;
    logLine("fs: ready (text=0x%llx size=0x%llx)",
            (unsigned long long)g_state.text_base,
            (unsigned long long)g_state.text_size);
    /* Keep the RO session open: only the session that installed a retained
     * patch can restore it, so fsPatchStop needs this session to unpatch. */
    return true;
}

static bool removeAppliedPatches(void) {
    if (g_state.applied_count == 0u) {
        return true;
    }
    if (!g_state.dmnt_open) {
        logLine("fs: cannot remove patches: RO session is closed");
        return false;
    }
    bool ok = true;
    /* Restore entry branches first so no new FS call enters a cave while its
     * instructions are being restored. */
    for (size_t i = g_state.applied_count; i > 0u; i--) {
        OuncehenCodePatch* patch = &g_state.applied_patches[i - 1u].patch;
        if (!patch->active || patch->range.size != 4u) {
            continue;
        }
        const Result rc = ouncehenRemoveFsCodePatch(&g_state.dmnt, patch);
        if (R_FAILED(rc)) {
            logLine("fs: restoring site at 0x%llx failed: 0x%x",
                    (unsigned long long)patch->range.address,
                    (unsigned)rc);
            ok = false;
        }
    }
    if (!ok) {
        logLine("fs: entry patches remain active; reboot required");
        return false;
    }
    /* FS has no quiescence call here; give a thread that entered a cave
     * before its branch was restored time to branch back to stock code. */
#if defined(__SWITCH__)
    svcSleepThread(100000000ull);
#endif
    for (size_t i = g_state.applied_count; i > 0u; i--) {
        OuncehenCodePatch* patch = &g_state.applied_patches[i - 1u].patch;
        if (!patch->active || patch->range.size != 16u) {
            continue;
        }
        const Result rc = ouncehenRemoveFsCodePatch(&g_state.dmnt, patch);
        if (R_FAILED(rc)) {
            logLine("fs: restoring cave at 0x%llx failed: 0x%x",
                    (unsigned long long)patch->range.address,
                    (unsigned)rc);
            ok = false;
        }
    }
    if (ok) {
        g_state.applied_count = 0u;
        logLine("fs: patches removed");
    } else {
        logLine("fs: some cave patches remain; reboot required");
    }
    return ok;
}

void fsPatchStop(bool remove_patches) {
    if (!g_state.started) {
        return;
    }
    if (remove_patches && g_state.applied_count > 0u) {
        (void)removeAppliedPatches();
    }
    closeServices();
    g_state.started = false;
    g_state.ready = false;
    g_state.applied = false;
}

bool fsPatchFailed(void) {
    return g_state.gave_up;
}
