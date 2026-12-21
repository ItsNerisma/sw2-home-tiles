#include "fs_patch.h"

#include "fs_patch_code.h"
#include "log.h"

#include <string.h>
#include <switch/kernel/virtmem.h>

#define FS_PATCH_HDR1_OFFSET 0x2edd8u
#define FS_PATCH_HDR2_OFFSET 0x2f2e0u
/* FUN_002dfe0 (NCA3 reader, mode 0) wraps its content storage in an AES-XTS
 * layer keyed with the console header key: FUN_00008ac0 calls the transform
 * object built at 0x2e180 (vtable 0x2ac198, method 0x35aa0). Installed NCAs
 * store the first 0xC00 bytes XTS-encrypted; our NCAs keep that header
 * plaintext, so the decrypt garbles "NCA3" before the hdr1/hdr2 bypasses.
 * Keep the pacibsp entry (PAC/BTI landing pad) and turn the body after it
 * into `mov w0, wzr; retab`: the transform reports success and leaves the
 * buffer unchanged. This vtable is used only by this header layer. */
#define FS_PATCH_HDRCRYPTO_OFFSET 0x35aa4u
#define FS_PATCH_HDRCRYPTO_EXPECTED 0xd10283ffu /* sub sp, sp, #0xa0 */
#define FS_PATCH_HDRCRYPTO_RETURN_OFFSET 0x35aa8u
#define FS_PATCH_HDRCRYPTO_RETURN_EXPECTED \
    0xa9067bfdu /* stp x29, x30, [sp, #96] */
#define FS_PATCH_HDRCRYPTO_BYPASS 0x2a1f03e0u /* mov w0, wzr */
#define FS_PATCH_HDRCRYPTO_RET 0xd65f0fffu     /* retab */
/* FUN_002007c0 verifies an NCA header with RSA/PKCS#1 v1.5 + SHA-256
 * (the epilogue returns the boolean result in w0 from w20). Its callers in
 * FUN_00200240 test bit 0 through `(result & 1) == 0`. This is the second
 * sign1 verifier in FS: the hdr1 site above only covers FUN_002dfe0, while
 * the header check reached from FUN_000fd9a0 calls FUN_002007c0 at
 * 0x200d6c. Force the boolean result to 1 by replacing the epilogue
 * `mov w0, w20` with `mov w0, #1`. */
#define FS_PATCH_VERIFYHDR_OFFSET 0x200e48u
#define FS_PATCH_VERIFYHDR_EXPECTED 0x2a1403e0u /* mov w0, w20 */
#define FS_PATCH_VERIFYHDR_PATCHED 0x52800020u  /* mov w0, #1 */
/* FUN_0002de60 dispatches the NCA reader: mode 0 -> FUN_002dfe0 (whose
 * sign1/sign2 branches hdr1/hdr2 NOP) and mode 1 -> FUN_002fac0 (strict
 * Switch 2 RSA-3072 PSS header checks, which no hdr patch covers). This is
 * SeedSwap's "NCA reader" patch (plugin/source/sig.c READER): when mode 1
 * fails it retries with mode 0 and marks the output object's byte 3. */
#define FS_PATCH_READER_OFFSET 0x2de60u
#define FS_PATCH_READER_EXPECTED 0xd503237fu /* pacibsp */
#define FS_PATCH_CODEINFO_OFFSET 0x1e8b34u
/* FUN_0011bf90 (fsp-srv cmd 607, RegisterExternalKey) calls
 * FUN_000df630(policy, 0x24), which needs the policy bits 63 and 28, then
 * `tbz w0, #0, denied`. RO's FS policy has bit 63 (loader patch) but not
 * bit 28, so turn the branch into a NOP and let cmd 607 always reach
 * FUN_000e8740. */
#define FS_PATCH_EXTERNALKEY_OFFSET 0x11bfe4u
/* FUN_001631e0 (mount registry) refuses a second mount of a save with 0xe02
 * ("resource already in use") when the existing mount object already carries
 * the flag for the requested mode. The mounter's open (mode field 1 in the
 * request struct) reaches `ldrb w8, [x22, #64]; tbnz w8, #0, refuse` at
 * 0x1632d4: the ticket save is already mounted (ES set the flag), so turn
 * the tbnz into a NOP and let the existing mount be reused. */
#define FS_PATCH_BYPASS_OFFSET 0x1632d8u
#define FS_PATCH_BYPASS_EXPECTED 0x37001668u

/* FUN_00162320 (mount release) clears the mode flag of a mount object and,
 * when both flags are clear, removes its node from the registry
 * (DAT_002b9258). Those flags are single bits shared with the save's owner
 * (ES for the ticket save), so the first client close would drop the entry
 * and the save could not be mounted again until reboot. Turn the final
 * `tbnz w8, #0, return` at 0x1623ac into `b return` so the entry is always
 * kept. */
#define FS_PATCH_KEEP_OFFSET 0x1623acu
#define FS_PATCH_KEEP_EXPECTED 0x370004c8u
#define FS_PATCH_KEEP_PATCHED 0x14000026u

/* Sites written by earlier builds on the way to this bypass: runs that still
 * carry them get the words put back to stock before the bypass is applied. */
#define FS_PATCH_LEGACY_MOUNT_OFFSET 0x1635a0u
#define FS_PATCH_LEGACY_MOUNT_EXPECTED 0x36000388u
#define FS_PATCH_LEGACY_MOUNT_WRITTEN 0x1400001cu
#define FS_PATCH_LEGACY_FRESH_OFFSET 0x1635ccu
#define FS_PATCH_LEGACY_FRESH_EXPECTED 0x36000288u
#define FS_PATCH_LEGACY_FRESH_WRITTEN 0x14000014u

#define FS_PATCH_HDR1_EXPECTED 0x360002a0u
#define FS_PATCH_HDR2_EXPECTED 0x360034fau
#define FS_PATCH_CODEINFO_EXPECTED 0xf80fce9fu
#define FS_PATCH_EXTERNALKEY_EXPECTED 0x36000120u

#define ARM_NOP 0xd503201fu
#define ARM_B 0x14000000u
#define ARM_BL 0x94000000u

#define FS_MAPPING_LIMIT 0x400000u
#define FS_PAGE_BYTES 0x1000u
#define FS_TEXT_QUERY_LIMIT 4096u

#define FS_CAVE_REACH 0x80000ull
#define FS_CAVE_SCAN_BEFORE 16u
#define FS_CAVE_SCAN_AFTER 64u
#define FS_CAVE_SCAN_CHUNK 0x40000u
#define FS_CAVE_SCAN_BYTES \
    (FS_CAVE_SCAN_CHUNK + FS_CAVE_SCAN_BEFORE + FS_CAVE_SCAN_AFTER)

typedef struct {
    u8* bytes;
    void* map;
    u64 page;
    size_t map_size;
} MappedRange;

static _Alignas(0x1000) u8 g_cave_scan[FS_CAVE_SCAN_BYTES];

static Result badInput(void) {
    return MAKERESULT(Module_Libnx, LibnxError_BadInput);
}

static u32 getLe32(const u8* at) {
    return (u32)at[0] | ((u32)at[1] << 8) | ((u32)at[2] << 16) |
           ((u32)at[3] << 24);
}

static Result mapProcessRange(Handle process, u64 address, size_t size,
                              MappedRange* out) {
    if (!out || size == 0u || size > FS_MAPPING_LIMIT ||
        address > UINT64_MAX - (u64)size) {
        return badInput();
    }
    const u64 page = address & ~((u64)FS_PAGE_BYTES - 1u);
    const size_t within = (size_t)(address - page);
    if (within > SIZE_MAX - size) {
        return badInput();
    }
    const size_t mapping_size =
        (within + size + FS_PAGE_BYTES - 1u) & ~(FS_PAGE_BYTES - 1u);
    if (mapping_size == 0u || mapping_size > FS_MAPPING_LIMIT) {
        return badInput();
    }

    virtmemLock();
    void* local = virtmemFindAslr(mapping_size, FS_PAGE_BYTES);
    if (!local) {
        virtmemUnlock();
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }
    const Result mapRc =
        svcMapProcessMemory(local, process, page, mapping_size);
    virtmemUnlock();
    if (R_FAILED(mapRc)) {
        return mapRc;
    }

    MemoryInfo alias;
    u32 aliasPage = 0;
    memset(&alias, 0, sizeof(alias));
    const Result queryRc = svcQueryMemory(&alias, &aliasPage,
                                          (u64)(uintptr_t)local);
    if (R_FAILED(queryRc) || alias.perm != Perm_Rw || alias.attr != 0u) {
        (void)svcUnmapProcessMemory(local, process, page, mapping_size);
        return R_FAILED(queryRc) ? queryRc : badInput();
    }

    out->bytes = (u8*)local + within;
    out->map = local;
    out->page = page;
    out->map_size = mapping_size;
    return 0;
}

static Result unmapProcessRange(Handle process, MappedRange* range) {
    const Result rc = svcUnmapProcessMemory(range->map, process, range->page,
                                            range->map_size);
    memset(range, 0, sizeof(*range));
    return rc;
}

static Result fsReadCode(Handle process, u64 address, void* out, size_t size) {
    if (!out || size == 0u || size > FS_MAPPING_LIMIT) {
        return badInput();
    }
    MappedRange range;
    const Result mapRc = mapProcessRange(process, address, size, &range);
    if (R_FAILED(mapRc)) {
        return mapRc;
    }
    memcpy(out, range.bytes, size);
    const Result unmapRc = unmapProcessRange(process, &range);
    return R_FAILED(unmapRc) ? unmapRc : 0;
}

static void publishCode(const void* address, size_t size) {
    const u64 start = (u64)(uintptr_t)address & ~(u64)3u;
    const u64 end = ((u64)(uintptr_t)address + size + 3u) & ~(u64)3u;
    for (u64 word = start; word < end; word += 4u) {
        __asm__ volatile("dc cvau, %0" ::"r"(word) : "memory");
    }
    __asm__ volatile("dsb ish" ::: "memory");
    for (u64 word = start; word < end; word += 4u) {
        __asm__ volatile("ic ivau, %0" ::"r"(word) : "memory");
    }
    __asm__ volatile("dsb ish" ::: "memory");
    __asm__ volatile("isb" ::: "memory");
}

static Result fsWriteCode(Handle process, u64 address, const void* expected,
                          const void* replacement, size_t size) {
    if (!replacement || (size != 4u && size != 16u) ||
        (address & 3u) != 0u ||
        (address & (FS_PAGE_BYTES - 1u)) + size > FS_PAGE_BYTES) {
        return badInput();
    }

    MemoryInfo remote;
    u32 remotePage = 0;
    memset(&remote, 0, sizeof(remote));
    Result rc = svcQueryProcessMemory(&remote, &remotePage, process, address);
    if (R_FAILED(rc)) {
        return rc;
    }
    if (remote.type != MemType_CodeStatic ||
        (remote.perm & Perm_X) == 0u || remote.attr != 0u ||
        address < remote.addr || (u64)size > remote.size ||
        address - remote.addr > remote.size - (u64)size) {
        return badInput();
    }

    MappedRange range;
    rc = mapProcessRange(process, address, size, &range);
    if (R_FAILED(rc)) {
        return rc;
    }
    if (expected && memcmp(range.bytes, expected, size) != 0) {
        rc = badInput();
    }
    if (R_SUCCEEDED(rc)) {
        for (size_t offset = 0; offset < size; offset += 4u) {
            u32 word = 0;
            memcpy(&word, (const u8*)replacement + offset, sizeof(word));
            *(volatile u32*)(range.bytes + offset) = word;
        }
        publishCode(range.bytes, size);
        if (memcmp(range.bytes, replacement, size) != 0) {
            rc = badInput();
        }
    }
    const Result unmapRc = unmapProcessRange(process, &range);
    return R_FAILED(unmapRc) ? unmapRc : rc;
}

static Result findFsText(Handle process, u64* base, u64* size) {
    u64 address = 0;
    for (u32 i = 0; i < FS_TEXT_QUERY_LIMIT; i++) {
        MemoryInfo info;
        u32 page = 0;
        memset(&info, 0, sizeof(info));
        Result rc = svcQueryProcessMemory(&info, &page, process, address);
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
            if (info.perm == Perm_X &&
                R_SUCCEEDED(svcQueryProcessMemory(
                    &tail, &page, process, info.addr + info.size)) &&
                tail.type == MemType_CodeStatic &&
                tail.perm == Perm_Rx && tail.size == FS_PAGE_BYTES) {
                text_size += FS_PAGE_BYTES;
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

static bool isCaveTerminator(u32 word) {
    return word == 0xd65f03c0u || word == 0xd65f0fffu ||
           word == 0xd65f0bffu || (word & 0xfc000000u) == ARM_B ||
           (word & 0xfffffc1fu) == 0xd61f0000u;
}

static u64 distanceTo(u64 a, u64 b) {
    return a > b ? a - b : b - a;
}

static Result findCaves(Handle process, u64 base, u64 size, u64 site_addr,
                        u64* caves, size_t count, const u64* avoid,
                        size_t avoid_count) {
    if (!caves || count == 0u || count > 16u ||
        site_addr < base || size < 2u * FS_PAGE_BYTES ||
        site_addr - base >= size) {
        return badInput();
    }
    const u64 site = site_addr - base;
    const u64 lo = site > FS_CAVE_REACH + 0x10000ull
                       ? (site - FS_CAVE_REACH) & ~(u64)15u
                       : 0x10000ull;
    const u64 hi = site + FS_CAVE_REACH < size - FS_PAGE_BYTES
                       ? site + FS_CAVE_REACH
                       : size - FS_PAGE_BYTES;
    if (hi <= lo) {
        return MAKERESULT(Module_Libnx, LibnxError_NotFound);
    }

    u64 best[16];
    size_t got = 0;
    for (u64 off = lo; off < hi; off += FS_CAVE_SCAN_CHUNK) {
        const u64 end =
            off + FS_CAVE_SCAN_CHUNK < hi ? off + FS_CAVE_SCAN_CHUNK : hi;
        const u64 read_start = off - FS_CAVE_SCAN_BEFORE;
        const u64 read_end = end + FS_CAVE_SCAN_AFTER;
        if (read_end > size || read_end - read_start > sizeof(g_cave_scan)) {
            return badInput();
        }
        const Result rc = fsReadCode(process, base + read_start, g_cave_scan,
                                     (size_t)(read_end - read_start));
        if (R_FAILED(rc)) {
            return rc;
        }
        for (u64 o = off; o + 16u <= end; o += 16u) {
            const u8* at = g_cave_scan + FS_CAVE_SCAN_BEFORE + (o - off);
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
            if (dist >= FS_CAVE_REACH) {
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

/* svcMapProcessMemory maps the target's code pages read-write without making
 * the other cores drop their instruction cache lines; a target core that
 * already ran a function keeps the old instructions. The kernel calls
 * cpu::InvalidateEntireInstructionCache() (ic ialluis + IPI to the other
 * cores) whenever a process code page changes execute permission. Toggling a
 * dedicated page of our own text Rx -> X -> Rx triggers that global flush
 * without touching the target's execution permissions. */
__attribute__((section(".text.flushpad"), used, aligned(4096)))
static const unsigned char g_icacheSyncPage[4096] = {0};

void fsPatchSyncIcache(void) {
    const u64 page = (u64)(uintptr_t)g_icacheSyncPage &
                     ~((u64)FS_PAGE_BYTES - 1u);
    const Result xRc = svcSetProcessMemoryPermission(
        CUR_PROCESS_HANDLE, page, FS_PAGE_BYTES, Perm_X);
    const Result rxRc =
        R_SUCCEEDED(xRc)
            ? svcSetProcessMemoryPermission(CUR_PROCESS_HANDLE, page,
                                            FS_PAGE_BYTES, Perm_Rx)
            : xRc;
    if (R_FAILED(xRc) || R_FAILED(rxRc)) {
        logLine("mounter: FS icache sync failed (page=0x%llx X=0x%x Rx=0x%x)",
                (unsigned long long)page, (unsigned)xRc, (unsigned)rxRc);
    } else {
        logLine("mounter: FS icache sync done (page=0x%llx)",
                (unsigned long long)page);
    }
}

/* Adds the reader wrapper to an FS image that already carries the earlier
 * patch set (runs before this build do not have it). */
static bool applyReaderPatch(Handle process, u64 base, u64 size, u64 reader,
                             bool reader_stock) {
    if (!reader_stock) {
        logLine("mounter: FS reader site does not match firmware 23.0.1; "
                "refusing to patch");
        return false;
    }
    u64 caves[FS_PATCH_READER_CAVES];
    Result rc = findCaves(process, base, size, reader, caves,
                          FS_PATCH_READER_CAVES, NULL, 0u);
    if (R_FAILED(rc)) {
        logLine("mounter: not enough zero code caves near reader: 0x%x",
                (unsigned)rc);
        return false;
    }
    u8 code[FS_PATCH_READER_CAVES][FS_PATCH_CODE_CAVE_BYTES];
    if (!fsPatchBuildReader(caves, reader, code)) {
        logLine("mounter: reader cave program build failed");
        return false;
    }
    u32 branch = 0;
    if (!fsPatchMakeBranch(ARM_B, reader, caves[0], &branch)) {
        logLine("mounter: reader branch out of range");
        return false;
    }
    u8 zero16[16];
    memset(zero16, 0, sizeof(zero16));
    size_t written = 0;
    for (; written < FS_PATCH_READER_CAVES; written++) {
        rc = fsWriteCode(process, caves[written], zero16, code[written],
                         FS_PATCH_CODE_CAVE_BYTES);
        if (R_FAILED(rc)) {
            logLine("mounter: FS reader cave write %zu at 0x%llx failed: "
                    "0x%x", written, (unsigned long long)caves[written],
                    (unsigned)rc);
            break;
        }
    }
    if (written == FS_PATCH_READER_CAVES) {
        const u32 expected = FS_PATCH_READER_EXPECTED;
        rc = fsWriteCode(process, reader, &expected, &branch, 4u);
    }
    if (written != FS_PATCH_READER_CAVES || R_FAILED(rc)) {
        for (size_t i = written; i > 0u; i--) {
            (void)fsWriteCode(process, caves[i - 1u], code[i - 1u], zero16,
                              FS_PATCH_CODE_CAVE_BYTES);
        }
        return false;
    }
    logLine("mounter: FS reader patch applied (caves=%u, first=0x%llx, "
            "branch=%08x)", (unsigned)FS_PATCH_READER_CAVES,
            (unsigned long long)caves[0], (unsigned)branch);
    return true;
}

static Result readWord(Handle process, u64 address, u32* out) {
    u8 bytes[4];
    const Result rc = fsReadCode(process, address, bytes, sizeof(bytes));
    if (R_SUCCEEDED(rc)) {
        *out = getLe32(bytes);
    }
    return rc;
}

static void restoreWord(Handle process, u64 address, const void* expected,
                        const void* original) {
    const Result rc = fsWriteCode(process, address, expected, original, 4u);
    if (R_FAILED(rc)) {
        logLine("mounter: FS patch restore at 0x%llx failed: 0x%x",
                (unsigned long long)address, (unsigned)rc);
    }
}

/* True when `word` is a B/BL whose target lands inside [base, base + size). */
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

/* Diagnostic markers written by the run that identified the 0xe02 producer
 * (0x163604 in FUN_001631e0). Restore them to stock when FS still carries
 * them. */
typedef struct {
    u32 offset;
    u32 stock_word;
} E02DiagSite;

static const E02DiagSite g_e02_diag[] = {
    {0x70e04u, 0x5281c040u},
    {0x71614u, 0x5281c040u},
    {0x125a8cu, 0x5281c040u},
    {0x163604u, 0x5281c040u},
    {0x171ed8u, 0x5281c040u},
    {0x1824acu, 0x5281c057u},
    {0x1825f4u, 0x5281c057u},
    {0x182600u, 0x5281c057u},
    {0x182768u, 0x5281c056u},
    {0x1829d4u, 0x5281c055u},
    {0x1a2758u, 0x5281c040u},
};

static void e02DiagRestore(Handle process, u64 base) {
    for (size_t i = 0; i < sizeof(g_e02_diag) / sizeof(g_e02_diag[0]);
         i++) {
        const u64 site = base + g_e02_diag[i].offset;
        u32 word = 0;
        if (R_FAILED(readWord(process, site, &word))) {
            continue;
        }
        const u32 marker = 0x52800000u |
                           ((0xe11u + (u32)i) << 5) |
                           (g_e02_diag[i].stock_word & 0x1fu);
        if (word == g_e02_diag[i].stock_word) {
            continue;
        }
        if (word != marker) {
            logLine("mounter: e02 diag site 0x%llx unexpected %08x",
                    (unsigned long long)site, (unsigned)word);
            continue;
        }
        const u32 stock = g_e02_diag[i].stock_word;
        const u32 written = marker;
        if (R_FAILED(fsWriteCode(process, site, &written, &stock, 4u))) {
            logLine("mounter: e02 diag restore at 0x%llx failed",
                    (unsigned long long)site);
        }
    }
}

static bool restoreLegacyWord(Handle process, u64 site, u32 stock,
                              u32 written) {
    u32 word = 0;
    if (R_FAILED(readWord(process, site, &word))) {
        logLine("mounter: FS legacy site 0x%llx read failed",
                (unsigned long long)site);
        return false;
    }
    if (word == written) {
        const Result rc = fsWriteCode(process, site, &written, &stock, 4u);
        if (R_FAILED(rc)) {
            logLine("mounter: FS legacy restore at 0x%llx failed: 0x%x",
                    (unsigned long long)site, (unsigned)rc);
            return false;
        }
        logLine("mounter: FS legacy patch at 0x%llx restored",
                (unsigned long long)site);
    } else if (word != stock) {
        logLine("mounter: FS legacy site 0x%llx unexpected %08x",
                (unsigned long long)site, (unsigned)word);
        return false;
    }
    return true;
}

/* Restore the TEMPORARY d802 diagnostic markers (0xd811..0xd81c at 12
 * `mov wN, #0xd802` sites) to stock. The markers already identified the
 * producer as site 11 (0xe9320 in FUN_000e9180). */
typedef struct {
    u32 offset;
    u32 stock_word;
} D802DiagSite;

static const D802DiagSite g_d802_diag[] = {
    {0x33218u, 0x529b0040u},
    {0x37934u, 0x529b0040u},
    {0x3797cu, 0x529b0040u},
    {0x37998u, 0x529b0041u},
    {0x379c8u, 0x529b0041u},
    {0x3a530u, 0x529b0040u},
    {0x3a570u, 0x529b0041u},
    {0x3a5ecu, 0x529b0040u},
    {0x3a60cu, 0x529b0041u},
    {0xe8864u, 0x529b0041u},
    {0xe9304u, 0x529b0040u},
    {0xe9320u, 0x529b0041u},
};

/* TEMPORARY: rewrite the 12 mov wN,#0xd802 sites into distinct marker
 * Result codes 0x7d811..0x7d81c so a failing CodeFS open tells which site
 * produced 0x7d802. */
static void d802DiagApply(Handle process, u64 base) {
    u32 applied = 0;
    for (size_t i = 0; i < sizeof(g_d802_diag) / sizeof(g_d802_diag[0]);
         i++) {
        const u64 site = base + g_d802_diag[i].offset;
        u32 word = 0;
        if (R_FAILED(readWord(process, site, &word))) {
            continue;
        }
        const u32 imm = 0xd811u + (u32)i;
        const u32 marker = 0x52800000u | (imm << 5) |
                           (g_d802_diag[i].stock_word & 0x1fu);
        if (word == g_d802_diag[i].stock_word) {
            const u32 stock = g_d802_diag[i].stock_word;
            if (R_SUCCEEDED(fsWriteCode(process, site, &stock, &marker, 4u))) {
                applied++;
            }
        }
    }
    if (applied > 0u) {
        logLine("mounter: d802 diag markers applied: %u", (unsigned)applied);
    }
}

static void d802DiagRestore(Handle process, u64 base) {
    u32 restored = 0;
    for (size_t i = 0; i < sizeof(g_d802_diag) / sizeof(g_d802_diag[0]);
         i++) {
        const u64 site = base + g_d802_diag[i].offset;
        u32 word = 0;
        if (R_FAILED(readWord(process, site, &word))) {
            continue;
        }
        if (word == g_d802_diag[i].stock_word) {
            continue;
        }
        const u32 imm = 0xd811u + (u32)i;
        const u32 marker = 0x52800000u | (imm << 5) |
                           (g_d802_diag[i].stock_word & 0x1fu);
        if (word != marker) {
            /* Site may have been overwritten by the key-leak diagnostic;
             * skip silently — keyLeakDiagApply handles it. */
            continue;
        }
        const u32 stock = g_d802_diag[i].stock_word;
        if (R_SUCCEEDED(fsWriteCode(process, site, &marker, &stock, 4u))) {
            restored++;
        }
    }
    if (restored > 0u) {
        logLine("mounter: d802 diag markers restored: %u", (unsigned)restored);
    }
}

/* Key-leak diagnostic: when FUN_000e9180 reaches the "not found" path,
 * return 4 bytes of the 16-byte search key (the identifier FS uses to look
 * up the external title key) as the Result code instead of 0x7d802.
 *
 * The search key is stored at [sp] in FUN_000e9180 at offset 0xe9250.
 * Three instructions are modified in the error return path:
 *   0xe9300: b.ne 0xe9310 -> NOP   (force fall-through, skip logging)
 *   0xe9304: mov w0,#0xd802 -> ldr w0,[sp,#N]  (leak 4 bytes of key)
 *   0xe9308: movk w0,#7<<16 -> NOP
 * The existing `b 0xe9338` at 0xe930c returns w0 to the caller.
 *
 * KEY_LEAK_SP_OFFSET selects which 4-byte chunk of the 16-byte key to
 * capture.  Bytes 0-3 identify the title prefix; bytes 4-7 distinguish
 * the 0x800 sale suffix; bytes 12-15 carry the key generation. */
/* KEY_LEAK_SP_OFFSET: define to enable the key-leak diagnostic.
 * Undefined = disabled (production). */
/* KEY_LEAK_SP_OFFSET disabled */
/*  Offset selects which 4-byte
 * chunk of the 16-byte search key to capture:
 *   0 = bytes 0-3 (title prefix)
 *   4 = bytes 4-7 (0x800 suffix / type)
 *   8 = bytes 8-11 (zero padding)
 *   12 = bytes 12-15 (key generation)
 * With masked keys registered, a first lookup that SUCCEEDS won't hit
 * the leak; only a SECOND lookup (different NCA/rights_id) will leak.
 */

#define KEY_LEAK_BRANCH_OFFSET  0xe9300u
#define KEY_LEAK_BRANCH_STOCK   0x54000081u  /* b.ne +0x10 */
#define KEY_LEAK_MOV_OFFSET     0xe9304u
#define KEY_LEAK_MOV_STOCK      0x529b0040u  /* mov w0, #0xd802 */
#define KEY_LEAK_MOVK_OFFSET    0xe9308u
#define KEY_LEAK_MOVK_STOCK     0x72a000e0u  /* movk w0, #7, lsl #16 */

/* Temporary diagnostic: leak x9 (last compared node + 0x20) from the
 * not-found path of FUN_000e9180. Mode 0 = low 22 bits, 1 = bits 22..43. */
#define X9_LEAK_MODE 1
static void x9LeakDiagRestore(Handle process, u64 base) {
    const u64 branch_addr = base + KEY_LEAK_BRANCH_OFFSET;
    const u64 mov_addr    = base + KEY_LEAK_MOV_OFFSET;
    const u64 movk_addr   = base + KEY_LEAK_MOVK_OFFSET;
    u32 branch_word = 0, mov_word = 0, movk_word = 0;
    if (R_FAILED(readWord(process, branch_addr, &branch_word)) ||
        R_FAILED(readWord(process, mov_addr, &mov_word)) ||
        R_FAILED(readWord(process, movk_addr, &movk_word))) {
        return;
    }
    const bool is_x9 = branch_word == ARM_NOP && movk_word == ARM_NOP &&
                       (mov_word == 0x2a0903e0u || mov_word == 0xd356fd20u);
    if (!is_x9) return;
    const u32 stock_branch = KEY_LEAK_BRANCH_STOCK;
    const u32 stock_mov    = KEY_LEAK_MOV_STOCK;
    const u32 stock_movk   = KEY_LEAK_MOVK_STOCK;
    fsWriteCode(process, movk_addr, &movk_word, &stock_movk, 4u);
    fsWriteCode(process, mov_addr, &mov_word, &stock_mov, 4u);
    fsWriteCode(process, branch_addr, &branch_word, &stock_branch, 4u);
    logLine("mounter: x9-leak diag restored to stock");
}
static void x9LeakDiagApply(Handle process, u64 base) {
    const u64 branch_addr = base + KEY_LEAK_BRANCH_OFFSET;
    const u64 mov_addr    = base + KEY_LEAK_MOV_OFFSET;
    const u64 movk_addr   = base + KEY_LEAK_MOVK_OFFSET;
    u32 branch_word = 0, mov_word = 0, movk_word = 0;
    if (R_FAILED(readWord(process, branch_addr, &branch_word)) ||
        R_FAILED(readWord(process, mov_addr, &mov_word)) ||
        R_FAILED(readWord(process, movk_addr, &movk_word))) return;
    u32 insn = 0;
#if X9_LEAK_MODE == 0
    insn = 0x2a0903e0u; /* mov w0, w9 */
#else
    insn = 0xd356fd20u; /* lsr x0, x9, #22 */
#endif
    const u32 d802_marker_10 =
        0x52800000u | (0xd81bu << 5) | (KEY_LEAK_MOV_STOCK & 0x1fu);
    if (branch_word != KEY_LEAK_BRANCH_STOCK ||
        (mov_word != KEY_LEAK_MOV_STOCK && mov_word != d802_marker_10) ||
        movk_word != KEY_LEAK_MOVK_STOCK) {
        logLine("mounter: x9-leak sites unexpected %08x %08x %08x",
                (unsigned)branch_word, (unsigned)mov_word,
                (unsigned)movk_word);
        return;
    }
    const u32 nop = ARM_NOP;
    if (R_SUCCEEDED(fsWriteCode(process, branch_addr, &branch_word, &nop, 4u)) &&
        R_SUCCEEDED(fsWriteCode(process, mov_addr, &mov_word, &insn, 4u)) &&
        R_SUCCEEDED(fsWriteCode(process, movk_addr, &movk_word, &nop, 4u))) {
        logLine("mounter: x9-leak diag applied (mode %d)", X9_LEAK_MODE);
    }
}

/* Temporary diagnostic: leak (key word at sp+OFF) >> 16, which exposes
 * bytes 2-3 or 6-7 fully (the 22-bit Result mask hides bits 22..31). */
#define KEY_SHIFT_OFFSET 4u
static void keyShiftDiagRestore(Handle process, u64 base) {
    const u64 branch_addr = base + KEY_LEAK_BRANCH_OFFSET;
    const u64 mov_addr    = base + KEY_LEAK_MOV_OFFSET;
    const u64 movk_addr   = base + KEY_LEAK_MOVK_OFFSET;
    u32 branch_word = 0, mov_word = 0, movk_word = 0;
    if (R_FAILED(readWord(process, branch_addr, &branch_word)) ||
        R_FAILED(readWord(process, mov_addr, &mov_word)) ||
        R_FAILED(readWord(process, movk_addr, &movk_word))) return;
    const bool is_shift = branch_word == ARM_NOP &&
        (mov_word & 0xffc003ffu) == 0xb94003e0u &&
        movk_word == 0x53107c00u;
    if (!is_shift) return;
    const u32 stock_branch = KEY_LEAK_BRANCH_STOCK;
    const u32 stock_mov    = KEY_LEAK_MOV_STOCK;
    const u32 stock_movk   = KEY_LEAK_MOVK_STOCK;
    fsWriteCode(process, movk_addr, &movk_word, &stock_movk, 4u);
    fsWriteCode(process, mov_addr, &mov_word, &stock_mov, 4u);
    fsWriteCode(process, branch_addr, &branch_word, &stock_branch, 4u);
    logLine("mounter: key-shift diag restored to stock");
}
static void keyShiftDiagApply(Handle process, u64 base) {
    const u64 branch_addr = base + KEY_LEAK_BRANCH_OFFSET;
    const u64 mov_addr    = base + KEY_LEAK_MOV_OFFSET;
    const u64 movk_addr   = base + KEY_LEAK_MOVK_OFFSET;
    u32 branch_word = 0, mov_word = 0, movk_word = 0;
    if (R_FAILED(readWord(process, branch_addr, &branch_word)) ||
        R_FAILED(readWord(process, mov_addr, &mov_word)) ||
        R_FAILED(readWord(process, movk_addr, &movk_word))) return;
    const u32 ldr = 0xb94003e0u | ((KEY_SHIFT_OFFSET / 4u) << 10);
    const u32 lsr = 0x53107c00u; /* lsr w0, w0, #16 */
    const u32 d802_marker_10 =
        0x52800000u | (0xd81bu << 5) | (KEY_LEAK_MOV_STOCK & 0x1fu);
    if (branch_word != KEY_LEAK_BRANCH_STOCK ||
        (mov_word != KEY_LEAK_MOV_STOCK && mov_word != d802_marker_10) ||
        movk_word != KEY_LEAK_MOVK_STOCK) {
        logLine("mounter: key-shift sites unexpected %08x %08x %08x",
                (unsigned)branch_word, (unsigned)mov_word,
                (unsigned)movk_word);
        return;
    }
    const u32 nop = ARM_NOP;
    if (R_SUCCEEDED(fsWriteCode(process, branch_addr, &branch_word, &nop, 4u)) &&
        R_SUCCEEDED(fsWriteCode(process, mov_addr, &mov_word, &ldr, 4u)) &&
        R_SUCCEEDED(fsWriteCode(process, movk_addr, &movk_word, &lsr, 4u))) {
        logLine("mounter: key-shift diag applied (sp+%u >>16)",
                (unsigned)KEY_SHIFT_OFFSET);
    }
}

/* Temporary diagnostic: compare only 8 key bytes (0xe924c mov w8,#16 -> #8)
 * to see whether the list match fails on bytes 0..7 or 8..15. */
static void cmpLenDiagRestore(Handle process, u64 base) {
    const u64 site = base + 0xe924cu;
    u32 word = 0;
    if (R_FAILED(readWord(process, site, &word))) return;
    if (word == 0x52800108u) {
        const u32 stock = 0x52800208u;
        fsWriteCode(process, site, &word, &stock, 4u);
        logLine("mounter: cmp-len diag restored");
    }
}
static void cmpLenDiagApply(Handle process, u64 base) {
    const u64 site = base + 0xe924cu;
    u32 word = 0;
    if (R_FAILED(readWord(process, site, &word))) return;
    if (word != 0x52800208u) {
        logLine("mounter: cmp-len site unexpected %08x", (unsigned)word);
        return;
    }
    const u32 stock = 0x52800208u;
    const u32 patched = 0x52800108u;
    if (R_SUCCEEDED(fsWriteCode(process, site, &stock, &patched, 4u))) {
        logLine("mounter: cmp-len diag applied (8 bytes)");
    }
}

/* TEMPORARY: force the SHA-256 comparison in FUN_0000a7e0 to succeed
 * (0xa9ec tbz w0,#0,0xaa0c -> nop) to see whether the failing hash is
 * over decrypted data and whether the open can proceed. */
#define HASH_DIAG_ENABLE 0
static void hashDiagRestore(Handle process, u64 base) {
    static const struct { u32 offset; u32 stock; u32 patched; } sites[] = {
        {0xa34cu, 0x528dc040u, 0x528d8040u},
        {0xaa10u, 0x528d8048u, 0x528d0048u},
        {0xa9ecu, 0x36000100u, 0xd503201fu},
        {0xa2e4u, 0x360002a0u, 0xd503201fu},
    };
    for (size_t i = 0; i < sizeof(sites) / sizeof(sites[0]); i++) {
        const u64 site = base + sites[i].offset;
        u32 word = 0;
        if (R_FAILED(readWord(process, site, &word))) continue;
        if (word == sites[i].patched) {
            const u32 stock = sites[i].stock;
            if (R_SUCCEEDED(fsWriteCode(process, site, &word, &stock, 4u))) {
                logLine("mounter: hash diag @0x%x restored",
                        (unsigned)sites[i].offset);
            }
        }
    }
}
static void hashDiagApply(Handle process, u64 base) {
    static const struct { u32 offset; u32 stock; } sites[] = {
        {0xa9ecu, 0x36000100u},
        {0xa2e4u, 0x360002a0u},
    };
    for (size_t i = 0; i < sizeof(sites) / sizeof(sites[0]); i++) {
        const u64 site = base + sites[i].offset;
        u32 word = 0;
        if (R_FAILED(readWord(process, site, &word))) continue;
        if (word != sites[i].stock) {
            logLine("mounter: hash bypass site 0x%x unexpected %08x",
                    (unsigned)sites[i].offset, (unsigned)word);
            continue;
        }
        const u32 patched = 0xd503201fu;
        if (R_SUCCEEDED(fsWriteCode(process, site, &word, &patched, 4u))) {
            logLine("mounter: hash bypass @0x%x applied",
                    (unsigned)sites[i].offset);
        }
    }
}

/* Temporary force-match diagnostic: make FUN_000e9180 treat the first
 * list node as a match at 0xe92a8 (cset w11,eq -> mov w11,#1). */
static void forceMatchDiagRestore(Handle process, u64 base) {
    const u64 site = base + 0xe92a8u;
    u32 word = 0;
    if (R_FAILED(readWord(process, site, &word))) return;
    if (word == 0x5280002bu) {
        const u32 stock = 0x1a9f17ebu;
        fsWriteCode(process, site, &word, &stock, 4u);
        logLine("mounter: force-match diag restored");
    }
}
static void forceMatchDiagApply(Handle process, u64 base) {
    const u64 site = base + 0xe92a8u;
    u32 word = 0;
    if (R_FAILED(readWord(process, site, &word))) return;
    if (word == 0x5280002bu) {
        logLine("mounter: force-match diag already active");
        return;
    }
    if (word != 0x1a9f17ebu) {
        logLine("mounter: force-match site unexpected %08x", (unsigned)word);
        return;
    }
    const u32 stock = 0x1a9f17ebu;
    const u32 forced = 0x5280002bu;
    if (R_SUCCEEDED(fsWriteCode(process, site, &stock, &forced, 4u))) {
        logLine("mounter: force-match diag applied");
    }
}

/* Temporary context-leak diagnostic: on FUN_000e9180's not-found path,
 * x21 = param_1 + 0x400 (the external-key list sentinel used by this
 * lookup). Replacing the error return with a chunk of x21 lets the
 * CodeFS open Result expose which context/list was actually searched.
 * CTX_LEAK_MODE: 0 = bits 0..21, 1 = bits 22..43, 2 = bits 44..63. */
#define CTX_LEAK_MODE 2
#define CTX_LEAK_DISABLED 1

static void ctxLeakDiagRestore(Handle process, u64 base) {
    const u64 branch_addr = base + KEY_LEAK_BRANCH_OFFSET;
    const u64 mov_addr    = base + KEY_LEAK_MOV_OFFSET;
    const u64 movk_addr   = base + KEY_LEAK_MOVK_OFFSET;
    u32 branch_word = 0, mov_word = 0, movk_word = 0;
    if (R_FAILED(readWord(process, branch_addr, &branch_word)) ||
        R_FAILED(readWord(process, mov_addr, &mov_word)) ||
        R_FAILED(readWord(process, movk_addr, &movk_word))) {
        return;
    }
    const bool is_ctx_leak =
        branch_word == ARM_NOP && movk_word == ARM_NOP &&
        (mov_word == 0x2a1503e0u || mov_word == 0xd356fea0u ||
         mov_word == 0xd36cfea0u);
    if (!is_ctx_leak) {
        return;
    }
    const u32 stock_branch = KEY_LEAK_BRANCH_STOCK;
    const u32 stock_mov    = KEY_LEAK_MOV_STOCK;
    const u32 stock_movk   = KEY_LEAK_MOVK_STOCK;
    fsWriteCode(process, movk_addr, &movk_word, &stock_movk, 4u);
    fsWriteCode(process, mov_addr, &mov_word, &stock_mov, 4u);
    fsWriteCode(process, branch_addr, &branch_word, &stock_branch, 4u);
    logLine("mounter: ctx-leak diag restored to stock");
}

static void ctxLeakDiagApply(Handle process, u64 base) {
    const u64 branch_addr = base + KEY_LEAK_BRANCH_OFFSET;
    const u64 mov_addr    = base + KEY_LEAK_MOV_OFFSET;
    const u64 movk_addr   = base + KEY_LEAK_MOVK_OFFSET;
    u32 branch_word = 0, mov_word = 0, movk_word = 0;
    if (R_FAILED(readWord(process, branch_addr, &branch_word)) ||
        R_FAILED(readWord(process, mov_addr, &mov_word)) ||
        R_FAILED(readWord(process, movk_addr, &movk_word))) {
        return;
    }
    u32 insn = 0;
#if CTX_LEAK_MODE == 0
    insn = 0x2a1503e0u; /* mov w0, w21 */
#elif CTX_LEAK_MODE == 1
    insn = 0xd356fea0u; /* lsr x0, x21, #22 */
#else
    insn = 0xd36cfea0u; /* lsr x0, x21, #44 */
#endif
    if (branch_word == ARM_NOP && mov_word == insn &&
        movk_word == ARM_NOP) {
        logLine("mounter: ctx-leak diag already active (mode %d)",
                CTX_LEAK_MODE);
        return;
    }
    const u32 d802_marker_10 =
        0x52800000u | (0xd81bu << 5) | (KEY_LEAK_MOV_STOCK & 0x1fu);
    if (branch_word != KEY_LEAK_BRANCH_STOCK ||
        (mov_word != KEY_LEAK_MOV_STOCK && mov_word != d802_marker_10) ||
        movk_word != KEY_LEAK_MOVK_STOCK) {
        logLine("mounter: ctx-leak sites unexpected %08x %08x %08x",
                (unsigned)branch_word, (unsigned)mov_word,
                (unsigned)movk_word);
        return;
    }
    const u32 nop = ARM_NOP;
    Result rc = fsWriteCode(process, branch_addr, &branch_word, &nop, 4u);
    if (R_FAILED(rc)) {
        return;
    }
    rc = fsWriteCode(process, mov_addr, &mov_word, &insn, 4u);
    if (R_FAILED(rc)) {
        restoreWord(process, branch_addr, &nop, &branch_word);
        return;
    }
    rc = fsWriteCode(process, movk_addr, &movk_word, &nop, 4u);
    if (R_FAILED(rc)) {
        restoreWord(process, mov_addr, &insn, &mov_word);
        restoreWord(process, branch_addr, &nop, &branch_word);
        return;
    }
    logLine("mounter: ctx-leak diag applied (mode %d)", CTX_LEAK_MODE);
}

/* Restore any active key-leak diagnostic back to stock instructions.
 * Recognises any `ldr w0, [sp, #N]` at 0xe9304 as its own work. */
static void keyLeakDiagRestore(Handle process, u64 base) {
    const u64 branch_addr = base + KEY_LEAK_BRANCH_OFFSET;
    const u64 mov_addr    = base + KEY_LEAK_MOV_OFFSET;
    const u64 movk_addr   = base + KEY_LEAK_MOVK_OFFSET;
    u32 branch_word = 0, mov_word = 0, movk_word = 0;
    if (R_FAILED(readWord(process, branch_addr, &branch_word)) ||
        R_FAILED(readWord(process, mov_addr, &mov_word)) ||
        R_FAILED(readWord(process, movk_addr, &movk_word))) {
        return;
    }
    const u32 nop = ARM_NOP;
    const bool is_leak = (branch_word == nop) &&
                         ((mov_word & 0xffc003ffu) == 0xb94003e0u) &&
                         (movk_word == nop);
    if (!is_leak) {
        return;
    }
    const u32 stock_branch = KEY_LEAK_BRANCH_STOCK;
    const u32 stock_mov    = KEY_LEAK_MOV_STOCK;
    const u32 stock_movk   = KEY_LEAK_MOVK_STOCK;
    fsWriteCode(process, movk_addr, &movk_word, &stock_movk, 4u);
    fsWriteCode(process, mov_addr, &mov_word, &stock_mov, 4u);
    fsWriteCode(process, branch_addr, &branch_word, &stock_branch, 4u);
    logLine("mounter: key-leak diag restored to stock");
}

#ifdef KEY_LEAK_SP_OFFSET
static void keyLeakDiagApply(Handle process, u64 base) {
    const u64 branch_addr = base + KEY_LEAK_BRANCH_OFFSET;
    const u64 mov_addr    = base + KEY_LEAK_MOV_OFFSET;
    const u64 movk_addr   = base + KEY_LEAK_MOVK_OFFSET;

    u32 branch_word = 0, mov_word = 0, movk_word = 0;
    if (R_FAILED(readWord(process, branch_addr, &branch_word)) ||
        R_FAILED(readWord(process, mov_addr, &mov_word)) ||
        R_FAILED(readWord(process, movk_addr, &movk_word))) {
        logLine("mounter: key-leak diag read failed");
        return;
    }

    /* ldr w0, [sp, #N]  — unsigned-offset LDR (32-bit):
     * encoding 1011 1001 01 imm12 11111 00000
     * imm12 is the byte offset divided by 4. */
    const u32 ldr_w0_sp = 0xb94003e0u | ((KEY_LEAK_SP_OFFSET / 4u) << 10);
    const u32 nop = ARM_NOP;

    /* Already applied with the same offset? */
    if (branch_word == nop && mov_word == ldr_w0_sp && movk_word == nop) {
        logLine("mounter: key-leak diag already active (sp+%u)",
                (unsigned)KEY_LEAK_SP_OFFSET);
        return;
    }

    /* Already applied with a DIFFERENT offset? Recognise any
     * `ldr w0, [sp, #N]` (base encoding 0xb94003e0, imm12 in bits 21:10). */
    const bool prev_leak = (branch_word == nop) &&
                           ((mov_word & 0xffc003ffu) == 0xb94003e0u) &&
                           (movk_word == nop);

    /* Accept stock, d802 marker, or previous leak at the mov site. */
    const u32 d802_marker_10 =
        0x52800000u | (0xd81bu << 5) | (KEY_LEAK_MOV_STOCK & 0x1fu);
    if (!prev_leak && branch_word != KEY_LEAK_BRANCH_STOCK) {
        logLine("mounter: key-leak branch site 0x%llx unexpected %08x",
                (unsigned long long)branch_addr, (unsigned)branch_word);
        return;
    }
    if (!prev_leak && mov_word != KEY_LEAK_MOV_STOCK &&
        mov_word != d802_marker_10) {
        logLine("mounter: key-leak mov site 0x%llx unexpected %08x",
                (unsigned long long)mov_addr, (unsigned)mov_word);
        return;
    }
    if (!prev_leak && movk_word != KEY_LEAK_MOVK_STOCK) {
        logLine("mounter: key-leak movk site 0x%llx unexpected %08x",
                (unsigned long long)movk_addr, (unsigned)movk_word);
        return;
    }

    Result rc;
    rc = fsWriteCode(process, branch_addr, &branch_word, &nop, 4u);
    if (R_FAILED(rc)) {
        logLine("mounter: key-leak branch NOP failed: 0x%x", (unsigned)rc);
        return;
    }
    rc = fsWriteCode(process, mov_addr, &mov_word, &ldr_w0_sp, 4u);
    if (R_FAILED(rc)) {
        logLine("mounter: key-leak ldr failed: 0x%x", (unsigned)rc);
        restoreWord(process, branch_addr, &nop, &branch_word);
        return;
    }
    rc = fsWriteCode(process, movk_addr, &movk_word, &nop, 4u);
    if (R_FAILED(rc)) {
        logLine("mounter: key-leak movk NOP failed: 0x%x", (unsigned)rc);
        restoreWord(process, mov_addr, &ldr_w0_sp, &mov_word);
        restoreWord(process, branch_addr, &nop, &branch_word);
        return;
    }
    logLine("mounter: key-leak diag applied (sp+%u) at 0x%llx",
            (unsigned)KEY_LEAK_SP_OFFSET,
            (unsigned long long)mov_addr);
}
#endif

bool fsPatchReadText(Handle fs_process, u64* base, u64* size) {
    if (!base || !size) {
        return false;
    }
    return R_SUCCEEDED(findFsText(fs_process, base, size));
}

bool fsPatchWriteWord(Handle fs_process, u64 address, u32 expected,
                      u32 replacement) {
    return R_SUCCEEDED(
        fsWriteCode(fs_process, address, &expected, &replacement, 4u));
}

bool fsPatchApply(Handle fs_process) {
    if (fs_process == INVALID_HANDLE) {
        return false;
    }
    u64 base = 0;
    u64 size = 0;
    Result rc = findFsText(fs_process, &base, &size);
    if (R_FAILED(rc)) {
        logLine("mounter: FS text region not found: 0x%x", (unsigned)rc);
        return false;
    }
    logLine("mounter: FS text base=0x%llx size=0x%llx",
            (unsigned long long)base, (unsigned long long)size);

    const u64 hdr1 = base + FS_PATCH_HDR1_OFFSET;
    const u64 hdr2 = base + FS_PATCH_HDR2_OFFSET;
    const u64 hdrcrypto = base + FS_PATCH_HDRCRYPTO_OFFSET;
    const u64 hdrcrypto_ret = base + FS_PATCH_HDRCRYPTO_RETURN_OFFSET;
    const u64 verifyhdr = base + FS_PATCH_VERIFYHDR_OFFSET;
    const u64 reader = base + FS_PATCH_READER_OFFSET;
    const u64 codeinfo = base + FS_PATCH_CODEINFO_OFFSET;
    const u64 externalkey = base + FS_PATCH_EXTERNALKEY_OFFSET;
    const u64 bypass = base + FS_PATCH_BYPASS_OFFSET;
    const u64 keep = base + FS_PATCH_KEEP_OFFSET;
    const u64 legacy_mount = base + FS_PATCH_LEGACY_MOUNT_OFFSET;
    const u64 legacy_fresh = base + FS_PATCH_LEGACY_FRESH_OFFSET;
    if (FS_PATCH_HDR1_OFFSET + 4u > size ||
        FS_PATCH_HDR2_OFFSET + 4u > size ||
        FS_PATCH_HDRCRYPTO_OFFSET + 4u > size ||
        FS_PATCH_HDRCRYPTO_RETURN_OFFSET + 4u > size ||
        FS_PATCH_VERIFYHDR_OFFSET + 4u > size ||
        FS_PATCH_READER_OFFSET + 4u > size ||
        FS_PATCH_CODEINFO_OFFSET + 4u > size ||
        FS_PATCH_EXTERNALKEY_OFFSET + 4u > size ||
        FS_PATCH_BYPASS_OFFSET + 4u > size ||
        FS_PATCH_KEEP_OFFSET + 4u > size ||
        FS_PATCH_LEGACY_MOUNT_OFFSET + 4u > size ||
        FS_PATCH_LEGACY_FRESH_OFFSET + 4u > size) {
        logLine("mounter: FS text size 0x%llx too small for the 23.0.1 sites",
                (unsigned long long)size);
        return false;
    }

    u32 hdr1_word = 0;
    u32 hdr2_word = 0;
    u32 hdrcrypto_word = 0;
    u32 hdrcrypto_ret_word = 0;
    u32 verifyhdr_word = 0;
    u32 reader_word = 0;
    u32 codeinfo_word = 0;
    u32 externalkey_word = 0;
    u32 bypass_word = 0;
    u32 keep_word = 0;
    if (R_FAILED(readWord(fs_process, hdr1, &hdr1_word)) ||
        R_FAILED(readWord(fs_process, hdr2, &hdr2_word)) ||
        R_FAILED(readWord(fs_process, hdrcrypto, &hdrcrypto_word)) ||
        R_FAILED(readWord(fs_process, hdrcrypto_ret,
                          &hdrcrypto_ret_word)) ||
        R_FAILED(readWord(fs_process, verifyhdr, &verifyhdr_word)) ||
        R_FAILED(readWord(fs_process, reader, &reader_word)) ||
        R_FAILED(readWord(fs_process, codeinfo, &codeinfo_word)) ||
        R_FAILED(readWord(fs_process, externalkey, &externalkey_word)) ||
        R_FAILED(readWord(fs_process, bypass, &bypass_word)) ||
        R_FAILED(readWord(fs_process, keep, &keep_word))) {
        logLine("mounter: FS patch site read failed");
        return false;
    }
    logLine("mounter: FS patch hdr1 @0x%llx: %08x (expected %08x)",
            (unsigned long long)hdr1, (unsigned)hdr1_word,
            (unsigned)FS_PATCH_HDR1_EXPECTED);
    logLine("mounter: FS patch hdr2 @0x%llx: %08x (expected %08x)",
            (unsigned long long)hdr2, (unsigned)hdr2_word,
            (unsigned)FS_PATCH_HDR2_EXPECTED);
    logLine("mounter: FS patch hdrcrypto @0x%llx: %08x %08x (expected "
            "%08x %08x)",
            (unsigned long long)hdrcrypto, (unsigned)hdrcrypto_word,
            (unsigned)hdrcrypto_ret_word,
            (unsigned)FS_PATCH_HDRCRYPTO_EXPECTED,
            (unsigned)FS_PATCH_HDRCRYPTO_RETURN_EXPECTED);
    logLine("mounter: FS patch verifyhdr @0x%llx: %08x (expected %08x)",
            (unsigned long long)verifyhdr, (unsigned)verifyhdr_word,
            (unsigned)FS_PATCH_VERIFYHDR_EXPECTED);
    logLine("mounter: FS patch reader @0x%llx: %08x (expected %08x)",
            (unsigned long long)reader, (unsigned)reader_word,
            (unsigned)FS_PATCH_READER_EXPECTED);
    logLine("mounter: FS patch codeinfo @0x%llx: %08x (expected %08x)",
            (unsigned long long)codeinfo, (unsigned)codeinfo_word,
            (unsigned)FS_PATCH_CODEINFO_EXPECTED);
    logLine("mounter: FS patch externalkey @0x%llx: %08x (expected %08x)",
            (unsigned long long)externalkey, (unsigned)externalkey_word,
            (unsigned)FS_PATCH_EXTERNALKEY_EXPECTED);
    logLine("mounter: FS patch bypass @0x%llx: %08x (expected %08x)",
            (unsigned long long)bypass, (unsigned)bypass_word,
            (unsigned)FS_PATCH_BYPASS_EXPECTED);
    {
        static const u32 offs[] = {0xe924c, 0xe9250, 0xe9260, 0xe9264,
                                   0xe9268, 0xe926c, 0xe9270, 0xe927c,
                                   0xe9280, 0xe9284, 0xe9288, 0xe928c,
                                   0xe9290, 0xe9294, 0xe9298, 0xe929c,
                                   0xe92a0, 0xe92a4, 0xe92a8, 0xe92ac};
        u32 w = 0;
        for (unsigned k = 0; k < 20u; k++) {
            if (R_SUCCEEDED(readWord(fs_process, base + offs[k], &w))) {
                logLine("mounter: loop[%u] @0x%x = %08x", k, (unsigned)offs[k], (unsigned)w);
            }
        }
    }
    logLine("mounter: FS patch keep @0x%llx: %08x (expected %08x)",
            (unsigned long long)keep, (unsigned)keep_word,
            (unsigned)FS_PATCH_KEEP_EXPECTED);
    /* Patches stay in FS memory until FS restarts, so a later mounter run
     * sees its own NOPs and branch. Keep what is already there and only add
     * the patches an older build did not apply. */
    const bool base_stock = hdr1_word == FS_PATCH_HDR1_EXPECTED &&
                            hdr2_word == FS_PATCH_HDR2_EXPECTED &&
                            verifyhdr_word == FS_PATCH_VERIFYHDR_EXPECTED &&
                            reader_word == FS_PATCH_READER_EXPECTED &&
                            codeinfo_word == FS_PATCH_CODEINFO_EXPECTED &&
                            externalkey_word == FS_PATCH_EXTERNALKEY_EXPECTED;
    const bool hdrcrypto_stock =
        hdrcrypto_word == FS_PATCH_HDRCRYPTO_EXPECTED &&
        hdrcrypto_ret_word == FS_PATCH_HDRCRYPTO_RETURN_EXPECTED;
    const bool hdrcrypto_patched =
        hdrcrypto_word == FS_PATCH_HDRCRYPTO_BYPASS &&
        hdrcrypto_ret_word == FS_PATCH_HDRCRYPTO_RET;
    const bool base_patched =
        hdr1_word == ARM_NOP && hdr2_word == ARM_NOP &&
        externalkey_word == ARM_NOP &&
        isBranchInText(codeinfo_word, codeinfo, base, size);
    const bool verifyhdr_stock =
        verifyhdr_word == FS_PATCH_VERIFYHDR_EXPECTED;
    const bool verifyhdr_patched =
        verifyhdr_word == FS_PATCH_VERIFYHDR_PATCHED;
    const bool reader_stock = reader_word == FS_PATCH_READER_EXPECTED;
    const bool reader_patched =
        isBranchInText(reader_word, reader, base, size);
    const bool bypass_stock = bypass_word == FS_PATCH_BYPASS_EXPECTED;
    const bool bypass_patched = bypass_word == ARM_NOP;
    const bool keep_stock = keep_word == FS_PATCH_KEEP_EXPECTED;
    const bool keep_patched = keep_word == FS_PATCH_KEEP_PATCHED;
    if (base_patched) {
        if (!restoreLegacyWord(fs_process, legacy_fresh,
                               FS_PATCH_LEGACY_FRESH_EXPECTED,
                               FS_PATCH_LEGACY_FRESH_WRITTEN) ||
            !restoreLegacyWord(fs_process, legacy_mount,
                               FS_PATCH_LEGACY_MOUNT_EXPECTED,
                               FS_PATCH_LEGACY_MOUNT_WRITTEN)) {
            return false;
        }
        e02DiagRestore(fs_process, base);
        d802DiagRestore(fs_process, base);
        if (0) d802DiagApply(fs_process, base);
        keyLeakDiagRestore(fs_process, base);
        ctxLeakDiagRestore(fs_process, base);
        if (0) ctxLeakDiagApply(fs_process, base);
        x9LeakDiagRestore(fs_process, base);
        if (0) x9LeakDiagApply(fs_process, base);
        forceMatchDiagRestore(fs_process, base);
        cmpLenDiagRestore(fs_process, base);
        if (0) cmpLenDiagApply(fs_process, base);
        keyShiftDiagRestore(fs_process, base);
        if (0) keyShiftDiagApply(fs_process, base);
        hashDiagRestore(fs_process, base);
        if (HASH_DIAG_ENABLE) hashDiagApply(fs_process, base);
#ifdef KEY_LEAK_SP_OFFSET
        keyLeakDiagApply(fs_process, base);
#endif
        if (!verifyhdr_patched) {
            if (!verifyhdr_stock) {
                logLine("mounter: FS code does not match firmware 23.0.1; "
                        "refusing to patch");
                return false;
            }
            const u32 verifyhdr_original = FS_PATCH_VERIFYHDR_EXPECTED;
            const u32 verifyhdr_replacement = FS_PATCH_VERIFYHDR_PATCHED;
            rc = fsWriteCode(fs_process, verifyhdr, &verifyhdr_original,
                             &verifyhdr_replacement, 4u);
            if (R_FAILED(rc)) {
                logLine("mounter: FS header-verify bypass failed: 0x%x",
                        (unsigned)rc);
                return false;
            }
            logLine("mounter: FS header-verify bypass added on kept patches "
                    "(verifyhdr=0x%llx)", (unsigned long long)verifyhdr);
        }
        if (!reader_patched &&
            !applyReaderPatch(fs_process, base, size, reader,
                              reader_stock)) {
            return false;
        }
        if (!hdrcrypto_patched) {
            if (!hdrcrypto_stock) {
                logLine("mounter: FS code does not match firmware 23.0.1; "
                        "refusing to patch");
                return false;
            }
            const u32 hdrcrypto_original = FS_PATCH_HDRCRYPTO_EXPECTED;
            const u32 hdrcrypto_replacement = FS_PATCH_HDRCRYPTO_BYPASS;
            rc = fsWriteCode(fs_process, hdrcrypto, &hdrcrypto_original,
                             &hdrcrypto_replacement, 4u);
            if (R_FAILED(rc)) {
                logLine("mounter: FS header-crypto bypass failed: 0x%x",
                        (unsigned)rc);
                return false;
            }
            const u32 hdrcrypto_ret_original =
                FS_PATCH_HDRCRYPTO_RETURN_EXPECTED;
            const u32 hdrcrypto_ret_replacement = FS_PATCH_HDRCRYPTO_RET;
            rc = fsWriteCode(fs_process, hdrcrypto_ret,
                             &hdrcrypto_ret_original,
                             &hdrcrypto_ret_replacement, 4u);
            if (R_FAILED(rc)) {
                restoreWord(fs_process, hdrcrypto, &hdrcrypto_replacement,
                            &hdrcrypto_original);
                logLine("mounter: FS header-crypto bypass failed: 0x%x",
                        (unsigned)rc);
                return false;
            }
            logLine("mounter: FS header-crypto bypass added on kept patches "
                    "(hdrcrypto=0x%llx)",
                    (unsigned long long)hdrcrypto);
        }
        if (bypass_patched && keep_patched) {
            logLine("mounter: FS already patched by an earlier run; keeping "
                    "it");
            fsPatchSyncIcache();
            return true;
        }
        if (!bypass_patched) {
            if (!bypass_stock) {
                logLine("mounter: FS code does not match firmware 23.0.1; "
                        "refusing to patch");
                return false;
            }
            const u32 bypass_original = FS_PATCH_BYPASS_EXPECTED;
            const u32 bypass_replacement = ARM_NOP;
            rc = fsWriteCode(fs_process, bypass, &bypass_original,
                             &bypass_replacement, 4u);
            if (R_FAILED(rc)) {
                logLine("mounter: FS mount bypass patch failed: 0x%x",
                        (unsigned)rc);
                return false;
            }
            logLine("mounter: FS mount bypass added on kept patches "
                    "(bypass=0x%llx)", (unsigned long long)bypass);
        }
        if (!keep_patched) {
            if (!keep_stock) {
                logLine("mounter: FS code does not match firmware 23.0.1; "
                        "refusing to patch");
                return false;
            }
            const u32 keep_original = FS_PATCH_KEEP_EXPECTED;
            const u32 keep_replacement = FS_PATCH_KEEP_PATCHED;
            rc = fsWriteCode(fs_process, keep, &keep_original,
                             &keep_replacement, 4u);
            if (R_FAILED(rc)) {
                logLine("mounter: FS keep-entry patch failed: 0x%x",
                        (unsigned)rc);
                return false;
            }
            logLine("mounter: FS keep-entry patch added on kept patches "
                    "(keep=0x%llx)", (unsigned long long)keep);
        }
        fsPatchSyncIcache();
        return true;
    }
    if (!base_stock || !bypass_stock || !keep_stock || !hdrcrypto_stock) {
        logLine("mounter: FS code does not match firmware 23.0.1; refusing "
                "to patch");
        return false;
    }

    u64 caves[FS_PATCH_CODE_CAVES];
    rc = findCaves(fs_process, base, size, codeinfo, caves,
                   FS_PATCH_CODE_CAVES, NULL, 0u);
    if (R_FAILED(rc)) {
        logLine("mounter: not enough zero code caves near codeinfo: 0x%x",
                (unsigned)rc);
        return false;
    }
    u8 cave_code[FS_PATCH_CODE_CAVES][FS_PATCH_CODE_CAVE_BYTES];
    if (!fsPatchBuildCodeInfo(caves, codeinfo, cave_code)) {
        logLine("mounter: codeinfo cave program build failed");
        return false;
    }
    u32 branch = 0;
    if (!fsPatchMakeBranch(ARM_BL, codeinfo, caves[0], &branch)) {
        logLine("mounter: codeinfo branch out of range");
        return false;
    }
    u64 reader_caves[FS_PATCH_READER_CAVES];
    rc = findCaves(fs_process, base, size, reader, reader_caves,
                   FS_PATCH_READER_CAVES, caves, FS_PATCH_CODE_CAVES);
    if (R_FAILED(rc)) {
        logLine("mounter: not enough zero code caves near reader: 0x%x",
                (unsigned)rc);
        return false;
    }
    u8 reader_code[FS_PATCH_READER_CAVES][FS_PATCH_CODE_CAVE_BYTES];
    if (!fsPatchBuildReader(reader_caves, reader, reader_code)) {
        logLine("mounter: reader cave program build failed");
        return false;
    }
    u32 reader_branch = 0;
    if (!fsPatchMakeBranch(ARM_B, reader, reader_caves[0],
                           &reader_branch)) {
        logLine("mounter: reader branch out of range");
        return false;
    }

    u8 zero16[16];
    memset(zero16, 0, sizeof(zero16));
    bool cave_written[FS_PATCH_CODE_CAVES];
    memset(cave_written, 0, sizeof(cave_written));
    bool hdr1_written = false;
    bool hdr2_written = false;
    bool hdrcrypto_written = false;
    bool hdrcrypto_ret_written = false;
    bool verifyhdr_written = false;
    bool reader_written = false;
    bool codeinfo_written = false;
    bool externalkey_written = false;
    bool bypass_written = false;
    bool keep_written = false;
    const u32 hdr1_original = FS_PATCH_HDR1_EXPECTED;
    const u32 hdr2_original = FS_PATCH_HDR2_EXPECTED;
    const u32 hdrcrypto_original = FS_PATCH_HDRCRYPTO_EXPECTED;
    const u32 hdrcrypto_ret_original =
        FS_PATCH_HDRCRYPTO_RETURN_EXPECTED;
    const u32 verifyhdr_original = FS_PATCH_VERIFYHDR_EXPECTED;
    const u32 verifyhdr_replacement = FS_PATCH_VERIFYHDR_PATCHED;
    const u32 reader_original = FS_PATCH_READER_EXPECTED;
    const u32 codeinfo_original = FS_PATCH_CODEINFO_EXPECTED;
    const u32 externalkey_original = FS_PATCH_EXTERNALKEY_EXPECTED;
    const u32 bypass_original = FS_PATCH_BYPASS_EXPECTED;
    const u32 keep_original = FS_PATCH_KEEP_EXPECTED;
    const u32 hdr1_nop = ARM_NOP;
    const u32 hdr2_nop = ARM_NOP;
    const u32 hdrcrypto_replacement = FS_PATCH_HDRCRYPTO_BYPASS;
    const u32 hdrcrypto_ret_replacement = FS_PATCH_HDRCRYPTO_RET;
    const u32 externalkey_nop = ARM_NOP;
    const u32 bypass_replacement = ARM_NOP;
    const u32 keep_replacement = FS_PATCH_KEEP_PATCHED;

    size_t caves_done = 0;
    size_t reader_caves_done = 0;
    for (; caves_done < FS_PATCH_CODE_CAVES; caves_done++) {
        rc = fsWriteCode(fs_process, caves[caves_done], zero16,
                         cave_code[caves_done], FS_PATCH_CODE_CAVE_BYTES);
        if (R_FAILED(rc)) {
            logLine("mounter: FS cave write %zu at 0x%llx failed: 0x%x",
                    caves_done, (unsigned long long)caves[caves_done],
                    (unsigned)rc);
            goto rollback;
        }
        cave_written[caves_done] = true;
    }
    for (; reader_caves_done < FS_PATCH_READER_CAVES; reader_caves_done++) {
        rc = fsWriteCode(fs_process, reader_caves[reader_caves_done], zero16,
                         reader_code[reader_caves_done],
                         FS_PATCH_CODE_CAVE_BYTES);
        if (R_FAILED(rc)) {
            logLine("mounter: FS reader cave write %zu at 0x%llx failed: "
                    "0x%x", reader_caves_done,
                    (unsigned long long)reader_caves[reader_caves_done],
                    (unsigned)rc);
            goto rollback;
        }
    }
    rc = fsWriteCode(fs_process, hdr1, &hdr1_original, &hdr1_nop, 4u);
    if (R_FAILED(rc)) {
        logLine("mounter: FS hdr1 patch failed: 0x%x", (unsigned)rc);
        goto rollback;
    }
    hdr1_written = true;
    rc = fsWriteCode(fs_process, hdr2, &hdr2_original, &hdr2_nop, 4u);
    if (R_FAILED(rc)) {
        logLine("mounter: FS hdr2 patch failed: 0x%x", (unsigned)rc);
        goto rollback;
    }
    hdr2_written = true;
    rc = fsWriteCode(fs_process, verifyhdr, &verifyhdr_original,
                     &verifyhdr_replacement, 4u);
    if (R_FAILED(rc)) {
        logLine("mounter: FS header-verify patch failed: 0x%x",
                (unsigned)rc);
        goto rollback;
    }
    verifyhdr_written = true;
    rc = fsWriteCode(fs_process, codeinfo, &codeinfo_original, &branch, 4u);
    if (R_FAILED(rc)) {
        logLine("mounter: FS codeinfo patch failed: 0x%x", (unsigned)rc);
        goto rollback;
    }
    codeinfo_written = true;
    rc = fsWriteCode(fs_process, externalkey, &externalkey_original,
                     &externalkey_nop, 4u);
    if (R_FAILED(rc)) {
        logLine("mounter: FS externalkey patch failed: 0x%x", (unsigned)rc);
        goto rollback;
    }
    externalkey_written = true;
    rc = fsWriteCode(fs_process, bypass, &bypass_original,
                     &bypass_replacement, 4u);
    if (R_FAILED(rc)) {
        logLine("mounter: FS mount bypass patch failed: 0x%x", (unsigned)rc);
        goto rollback;
    }
    bypass_written = true;
    rc = fsWriteCode(fs_process, keep, &keep_original, &keep_replacement,
                     4u);
    if (R_FAILED(rc)) {
        logLine("mounter: FS keep-entry patch failed: 0x%x", (unsigned)rc);
        goto rollback;
    }
    keep_written = true;
    rc = fsWriteCode(fs_process, hdrcrypto, &hdrcrypto_original,
                     &hdrcrypto_replacement, 4u);
    if (R_FAILED(rc)) {
        logLine("mounter: FS header-crypto bypass failed: 0x%x",
                (unsigned)rc);
        goto rollback;
    }
    hdrcrypto_written = true;
    rc = fsWriteCode(fs_process, hdrcrypto_ret, &hdrcrypto_ret_original,
                     &hdrcrypto_ret_replacement, 4u);
    if (R_FAILED(rc)) {
        logLine("mounter: FS header-crypto bypass failed: 0x%x",
                (unsigned)rc);
        goto rollback;
    }
    hdrcrypto_ret_written = true;
    rc = fsWriteCode(fs_process, reader, &reader_original, &reader_branch,
                     4u);
    if (R_FAILED(rc)) {
        logLine("mounter: FS reader patch failed: 0x%x", (unsigned)rc);
        goto rollback;
    }
    reader_written = true;
    d802DiagRestore(fs_process, base);
    if (0) d802DiagApply(fs_process, base);
    keyLeakDiagRestore(fs_process, base);
    ctxLeakDiagRestore(fs_process, base);
    x9LeakDiagRestore(fs_process, base);
    if (0) x9LeakDiagApply(fs_process, base);
    forceMatchDiagRestore(fs_process, base);
    if (0) forceMatchDiagApply(fs_process, base);
    cmpLenDiagRestore(fs_process, base);
    if (0) cmpLenDiagApply(fs_process, base);
    keyShiftDiagRestore(fs_process, base);
    if (0) keyShiftDiagApply(fs_process, base);
    hashDiagRestore(fs_process, base);
    if (HASH_DIAG_ENABLE) hashDiagApply(fs_process, base);
#ifdef KEY_LEAK_SP_OFFSET
    keyLeakDiagApply(fs_process, base);
#endif

    logLine("mounter: FS patches applied (caves=%u, first=0x%llx, "
            "codeinfo branch=%08x, reader=0x%llx, externalkey=0x%llx, "
            "bypass=0x%llx, keep=0x%llx, hdrcrypto=0x%llx)",
            (unsigned)FS_PATCH_CODE_CAVES,
            (unsigned long long)caves[0], (unsigned)branch,
            (unsigned long long)reader, (unsigned long long)externalkey,
            (unsigned long long)bypass, (unsigned long long)keep,
            (unsigned long long)hdrcrypto);
    fsPatchSyncIcache();
    return true;

rollback:
    if (reader_written) {
        restoreWord(fs_process, reader, &reader_branch, &reader_original);
    }
    if (hdrcrypto_ret_written) {
        restoreWord(fs_process, hdrcrypto_ret, &hdrcrypto_ret_replacement,
                    &hdrcrypto_ret_original);
    }
    if (hdrcrypto_written) {
        restoreWord(fs_process, hdrcrypto, &hdrcrypto_replacement,
                    &hdrcrypto_original);
    }
    for (size_t i = reader_caves_done; i > 0u; i--) {
        const Result restoreRc =
            fsWriteCode(fs_process, reader_caves[i - 1u],
                        reader_code[i - 1u], zero16,
                        FS_PATCH_CODE_CAVE_BYTES);
        if (R_FAILED(restoreRc)) {
            logLine("mounter: FS reader cave restore at 0x%llx failed: "
                    "0x%x",
                    (unsigned long long)reader_caves[i - 1u],
                    (unsigned)restoreRc);
        }
    }
    if (keep_written) {
        restoreWord(fs_process, keep, &keep_replacement, &keep_original);
    }
    if (bypass_written) {
        restoreWord(fs_process, bypass, &bypass_replacement, &bypass_original);
    }
    if (externalkey_written) {
        restoreWord(fs_process, externalkey, &externalkey_nop,
                    &externalkey_original);
    }
    if (codeinfo_written) {
        restoreWord(fs_process, codeinfo, &branch, &codeinfo_original);
    }
    if (verifyhdr_written) {
        restoreWord(fs_process, verifyhdr, &verifyhdr_replacement,
                    &verifyhdr_original);
    }
    if (hdr2_written) {
        restoreWord(fs_process, hdr2, &hdr2_nop, &hdr2_original);
    }
    if (hdr1_written) {
        restoreWord(fs_process, hdr1, &hdr1_nop, &hdr1_original);
    }
    for (size_t i = caves_done; i > 0u; i--) {
        if (!cave_written[i - 1u]) {
            continue;
        }
        const Result restoreRc =
            fsWriteCode(fs_process, caves[i - 1u], cave_code[i - 1u], zero16,
                        FS_PATCH_CODE_CAVE_BYTES);
        if (R_FAILED(restoreRc)) {
            logLine("mounter: FS cave restore at 0x%llx failed: 0x%x",
                    (unsigned long long)caves[i - 1u],
                    (unsigned)restoreRc);
        }
    }
    return false;
}
