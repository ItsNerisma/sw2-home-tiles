#include "fs_patch_code.h"

#include <string.h>

#define ARM_B 0x14000000u
#define ARM_BL 0x94000000u
#define ARM_NOP 0xd503201fu
#define ARM_RET 0xd65f03c0u

enum { OP_RAW, OP_C19, OP_TB_AND1, OP_TB_C19, OP_B, OP_BL, OP_BACK };

typedef struct {
    uint32_t word;
    uint8_t kind;
    uint8_t target;
} PatchOp;

#define CI_DONE 31u
#define CI_MAX_OPS 32u
#define READER_OK 28u
#define READER_FAIL 30u
#define READER_DONE 31u
#define READER_CONT 36u
#define READER_MAX_OPS 38u
#define HDRCRYPTO_MAX_OPS 21u
#define HDRCRYPTO_PLAIN 19u
#define PATCH_MAX_OPS 40u
#define PATCH_MAX_CAVES 16u
#define PATCH_MAX_SLOTS 4u

/* The cave program checks the IWasHere mark and copies place/size/hash into
 * the FS code-info structure. Registers on entry: x19 = output+0xdc,
 * x20 = output, x21 = NCA header. The first op must stay the original
 * `str xzr, [x20, #252]!` so an unmarked header behaves as before. */
static const PatchOp g_codeInfoOps[CI_MAX_OPS] = {
    {0xf80fce9fu, OP_RAW, 0}, /* str xzr, [x20, #252]! */
    {0xf94002a9u, OP_RAW, 0}, /* ldr x9, [x21] */
    {0xd28ae92au, OP_RAW, 0}, /* movz x10, #0x5749 */
    {0xf2ae6c2au, OP_RAW, 0}, /* movk x10, #0x7361, lsl 16 */
    {0xf2cca90au, OP_RAW, 0}, /* movk x10, #0x6548, lsl 32 */
    {0xf2ecae4au, OP_RAW, 0}, /* movk x10, #0x6572, lsl 48 */
    {0xeb0a013fu, OP_RAW, 0}, /* cmp x9, x10 */
    {0x54000001u, OP_C19, CI_DONE},
    {0xa9412aa9u, OP_RAW, 0},
    {0xa940326bu, OP_RAW, 0},
    {0xca0b0129u, OP_RAW, 0},
    {0xca0c014au, OP_RAW, 0},
    {0xaa0a0129u, OP_RAW, 0},
    {0xa9422eaau, OP_RAW, 0},
    {0xa941366cu, OP_RAW, 0},
    {0xca0c014au, OP_RAW, 0},
    {0xca0d016bu, OP_RAW, 0},
    {0xaa0b014au, OP_RAW, 0},
    {0xaa0a0129u, OP_RAW, 0},
    {0xb5000009u, OP_C19, CI_DONE},
    {0x29412aa9u, OP_RAW, 0}, /* ldp w9, w10, [x21, #8] */
    {0x7106015fu, OP_RAW, 0}, /* cmp w10, #0x180 */
    {0x54000008u, OP_C19, CI_DONE},
    {0x8b0a012bu, OP_RAW, 0}, /* add x11, x9, x10 */
    {0xf130017fu, OP_RAW, 0}, /* cmp x11, #0xc00 */
    {0x54000008u, OP_C19, CI_DONE},
    {0xa94332abu, OP_RAW, 0},
    {0xa9443aadu, OP_RAW, 0},
    {0xa900326bu, OP_RAW, 0},
    {0xa9013a6du, OP_RAW, 0},
    {0x293f2a69u, OP_RAW, 0}, /* stp w9, w10, [x19, #-8] */
    {ARM_RET, OP_RAW, 0},
};

/* SeedSwap's "NCA reader" wrapper (plugin/source/sig.c READER) around
 * FUN_0002de60: call the original with the requested mode; if it fails, the
 * mode byte is 1 and the output object exists, retry with the mode byte
 * cleared (mode 0 -> FUN_002dfe0, whose hdr1/hdr2 checks skip only Home
 * Tiles) and mark the object's byte 3 on success. Stock titles rely on this
 * fallback too. Ops 36-37 are the trampoline used by the two BLs: it re-runs
 * the original pacibsp and jumps back to site+4. */
static const PatchOp g_readerOps[READER_MAX_OPS] = {
    {0xa9bc7bfdu, OP_RAW, 0}, /* stp x29, x30, [sp, #-0x40]! */
    {0x910003fdu, OP_RAW, 0}, /* mov x29, sp */
    {0xa90153f3u, OP_RAW, 0}, /* stp x19, x20, [sp, #0x10] */
    {0xa9025bf5u, OP_RAW, 0}, /* stp x21, x22, [sp, #0x20] */
    {0xa90363f7u, OP_RAW, 0}, /* stp x23, x24, [sp, #0x30] */
    {0xaa0003f3u, OP_RAW, 0}, /* mov x19, x0 */
    {0xaa0103f4u, OP_RAW, 0}, /* mov x20, x1 */
    {0xaa0203f5u, OP_RAW, 0}, /* mov x21, x2 */
    {0xaa0303f6u, OP_RAW, 0}, /* mov x22, x3 */
    {0x2a0403f7u, OP_RAW, 0}, /* mov w23, w4 */
    {0x94000000u, OP_BL, READER_CONT},
    {0x34000000u, OP_C19, READER_DONE},
    {0x12001ee8u, OP_RAW, 0}, /* and w8, w23, #0xff */
    {0x7100051fu, OP_RAW, 0}, /* cmp w8, #1 */
    {0x54000001u, OP_C19, READER_DONE},
    {0xb4000013u, OP_C19, READER_DONE}, /* cbz x19, done */
    {0x2a0003f8u, OP_RAW, 0}, /* mov w24, w0 */
    {0xaa1303e0u, OP_RAW, 0}, /* mov x0, x19 */
    {0xaa1403e1u, OP_RAW, 0}, /* mov x1, x20 */
    {0xaa1503e2u, OP_RAW, 0}, /* mov x2, x21 */
    {0xaa1603e3u, OP_RAW, 0}, /* mov x3, x22 */
    {0x12185ee4u, OP_RAW, 0}, /* and w4, w23, #0xffffff00 */
    {0x94000000u, OP_BL, READER_CONT},
    {0x35000000u, OP_C19, READER_FAIL},
    {0xf9400268u, OP_RAW, 0}, /* ldr x8, [x19] */
    {0xb4000008u, OP_C19, READER_OK},
    {0x52800029u, OP_RAW, 0}, /* mov w9, #1 */
    {0x39000d09u, OP_RAW, 0}, /* strb w9, [x8, #3] */
    {0x2a1f03e0u, OP_RAW, 0}, /* mov w0, wzr */
    {0x14000000u, OP_B, READER_DONE},
    {0x2a1803e0u, OP_RAW, 0}, /* mov w0, w24 */
    {0xa94363f7u, OP_RAW, 0}, /* ldp x23, x24, [sp, #0x30] */
    {0xa9425bf5u, OP_RAW, 0}, /* ldp x21, x22, [sp, #0x20] */
    {0xa94153f3u, OP_RAW, 0}, /* ldp x19, x20, [sp, #0x10] */
    {0xa8c47bfdu, OP_RAW, 0}, /* ldp x29, x30, [sp], #0x40 */
    {ARM_RET, OP_RAW, 0},
    {0xd503237fu, OP_RAW, 0}, /* pacibsp (original first instruction) */
    {0x14000000u, OP_BACK, 0},
};

/* The XTS header transform receives a block in x1 and the current tweak in
 * x3. Only Home Tiles data skips the transform: after the header checks the
 * storage wrapper's tweak base is stamped with HDRCHECK_MAGIC, and before
 * that stamp the header blocks carry the IWasHere mark or the Home Tiles
 * title ID. Every other title keeps the stock decryption path, including
 * partial blocks whose zeroed prefix looks like plaintext. */
static const PatchOp g_headerCryptoOps[HDRCRYPTO_MAX_OPS] = {
    {0xf9400069u, OP_RAW, 0}, /* ldr x9, [x3] (tweak base low qword) */
    {0xd288e92au, OP_RAW, 0}, /* movz x10, #0x4749 */
    {0xf2a9a82au, OP_RAW, 0}, /* movk x10, #0x4d41, lsl 16 */
    {0xf2ca6aeau, OP_RAW, 0}, /* movk x10, #0x5357, lsl 32 */
    {0xeb0a013fu, OP_RAW, 0}, /* cmp x9, x10 */
    {0x54000000u, OP_C19, HDRCRYPTO_PLAIN}, /* b.eq plaintext */
    {0xb9400029u, OP_RAW, 0}, /* ldr w9, [x1] */
    {0x528ae92au, OP_RAW, 0}, /* movz w10, #0x5749 */
    {0x72ae6c2au, OP_RAW, 0}, /* movk w10, #0x7361, lsl 16 */
    {0x6b0a013fu, OP_RAW, 0}, /* cmp w9, w10 */
    {0x54000000u, OP_C19, HDRCRYPTO_PLAIN}, /* b.eq plaintext */
    {0xf9400829u, OP_RAW, 0}, /* ldr x9, [x1, #0x10] */
    {0xd355fd29u, OP_RAW, 0}, /* lsr x9, x9, #21 */
    {0xd2c0040au, OP_RAW, 0}, /* movz x10, #0x20, lsl #32 */
    {0xf2a0f00au, OP_RAW, 0}, /* movk x10, #0x780, lsl #16 */
    {0xeb0a013fu, OP_RAW, 0}, /* cmp x9, x10 */
    {0x54000000u, OP_C19, HDRCRYPTO_PLAIN}, /* b.eq plaintext */
    {0xd10283ffu, OP_RAW, 0}, /* sub sp, sp, #0xa0 */
    {0x14000000u, OP_BACK, 0}, /* b site+4 */
    {0x2a1f03e0u, OP_RAW, 0}, /* mov w0, wzr */
    {0xd65f0fffu, OP_RAW, 0}, /* retab */
};

/* The header-check branches reject unsigned NCAs. Home Tiles skip them and
 * stamp the magic tweak base into the storage wrapper (x24) so later reads of
 * this NCA also bypass XTS; all other titles replay the stock TBZ/TBNZ. */
static const PatchOp g_headerCheckOps[] = {
    {0xf94123e9u, OP_RAW, 0}, /* ldr x9, [sp, #0x240] */
    {0xd355fd29u, OP_RAW, 0}, /* lsr x9, x9, #21 */
    {0xd2c0040au, OP_RAW, 0}, /* movz x10, #0x20, lsl #32 */
    {0xf2a0f00au, OP_RAW, 0}, /* movk x10, #0x780, lsl #16 */
    {0xeb0a013fu, OP_RAW, 0}, /* cmp x9, x10 */
    {0x54000000u, OP_C19, 9u}, /* b.eq home */
    {0u, OP_TB_AND1, 0},
    {0u, OP_TB_C19, 0},
    {0x14000000u, OP_BACK, 0}, /* stock path returns to site+4 */
    {0xd288e92au, OP_RAW, 0}, /* movz x10, #0x4749 */
    {0xf2a9a82au, OP_RAW, 0}, /* movk x10, #0x4d41, lsl 16 */
    {0xf2ca6aeau, OP_RAW, 0}, /* movk x10, #0x5357, lsl 32 */
    {0xf9000f0au, OP_RAW, 0}, /* str x10, [x24, #0x18] */
    {0x14000000u, OP_BACK, 0}, /* home path returns to site+4 */
};

static bool opIsTerminal(const PatchOp* op) {
    if (op->kind == OP_B || op->kind == OP_BACK) {
        return true;
    }
    return op->word == ARM_RET || op->word == 0xd65f0fffu ||
           op->word == 0xd65f0bffu ||
           (op->word & 0xfc000000u) == ARM_B ||
           (op->word & 0xfffffc1fu) == 0xd61f0000u;
}

static int placeOps(const PatchOp* ops, size_t len, int max_caves,
                    int cave[PATCH_MAX_OPS], int slot[PATCH_MAX_OPS],
                    bool link[PATCH_MAX_CAVES]) {
    int cave_index = -1;
    int slot_index = 0;
    memset(link, 0, sizeof(bool) * PATCH_MAX_CAVES);
    for (size_t i = 0; i < len; i++) {
        if (slot_index == 3 && i != len - 1u && !opIsTerminal(&ops[i])) {
            if (cave_index >= 0 && cave_index < max_caves) {
                link[cave_index] = true;
            }
            cave_index++;
            slot_index = 0;
        }
        if (cave_index < 0) {
            cave_index = 0;
        }
        if (cave_index >= max_caves) {
            return -1;
        }
        cave[i] = cave_index;
        slot[i] = slot_index;
        if (++slot_index == PATCH_MAX_SLOTS) {
            cave_index++;
            slot_index = 0;
        }
    }
    return slot_index != 0 ? cave_index + 1 : cave_index;
}

static void putLe32(uint8_t* out, uint32_t value) {
    out[0] = (uint8_t)(value & 0xffu);
    out[1] = (uint8_t)((value >> 8) & 0xffu);
    out[2] = (uint8_t)((value >> 16) & 0xffu);
    out[3] = (uint8_t)((value >> 24) & 0xffu);
}

static bool relativeDelta(uint64_t from, uint64_t to, int64_t* delta) {
    if (!delta) {
        return false;
    }
    if (to >= from) {
        const uint64_t distance = to - from;
        if (distance > (uint64_t)INT64_MAX) {
            return false;
        }
        *delta = (int64_t)distance;
    } else {
        const uint64_t distance = from - to;
        if (distance > (uint64_t)INT64_MAX) {
            return false;
        }
        *delta = -(int64_t)distance;
    }
    return true;
}

static int64_t signExtend(uint32_t value, unsigned bits) {
    const uint32_t sign = 1u << (bits - 1u);
    const uint32_t mask = (1u << bits) - 1u;
    value &= mask;
    return (value & sign) ? -(int64_t)((1u << bits) - value)
                          : (int64_t)value;
}

static bool addRelative(uint64_t from, int64_t delta, uint64_t* to) {
    if (!to) {
        return false;
    }
    if (delta >= 0) {
        if ((uint64_t)delta > UINT64_MAX - from) {
            return false;
        }
        *to = from + (uint64_t)delta;
    } else {
        const uint64_t distance = (uint64_t)(-delta);
        if (distance > from) {
            return false;
        }
        *to = from - distance;
    }
    return true;
}

bool fsPatchMakeBranch(uint32_t opcode, uint64_t from, uint64_t to,
                       uint32_t* out) {
    int64_t delta = 0;
    if (!out || (opcode != ARM_B && opcode != ARM_BL) ||
        (from & 3u) != 0u || (to & 3u) != 0u ||
        !relativeDelta(from, to, &delta) ||
        delta < -((int64_t)1 << 27) || delta >= ((int64_t)1 << 27)) {
        return false;
    }
    *out = opcode | (((uint32_t)(delta / 4)) & 0x03ffffffu);
    return true;
}

static bool makeCondBranch19(uint32_t opcode, uint64_t from, uint64_t to,
                             uint32_t* out) {
    int64_t delta = 0;
    if (!out || (from & 3u) != 0u || (to & 3u) != 0u ||
        !relativeDelta(from, to, &delta) ||
        delta < -((int64_t)1 << 20) || delta >= ((int64_t)1 << 20)) {
        return false;
    }
    *out = opcode | ((((uint32_t)(delta / 4)) & 0x7ffffu) << 5);
    return true;
}

static bool decodeBranch(uint32_t word, uint64_t from, unsigned bits,
                         unsigned shift, uint64_t* target) {
    if (!target || (from & 3u) != 0u) {
        return false;
    }
    const uint32_t immediate = (word >> shift) & ((1u << bits) - 1u);
    const int64_t delta = signExtend(immediate, bits) * 4;
    return addRelative(from, delta, target);
}

bool fsPatchDecodeBranchTarget(uint32_t branch, uint64_t site,
                               uint64_t* target) {
    if ((branch & 0x7c000000u) != ARM_B) {
        return false;
    }
    return decodeBranch(branch, site, 26u, 0u, target);
}

static bool decodeTestTarget(uint32_t word, uint64_t site,
                             uint64_t* target) {
    const uint32_t type = word & 0x7f000000u;
    if ((type != 0x36000000u && type != 0x37000000u) ||
        (word & 0x00f80000u) != 0u || (site & 3u) != 0u) {
        return false;
    }
    return decodeBranch(word, site, 14u, 5u, target);
}

static bool buildProgram(const PatchOp* ops, size_t len, uint64_t site,
                         const uint64_t* caves, size_t cave_count,
                         uint8_t* out) {
    if (!ops || !caves || !out || len == 0u || len > PATCH_MAX_OPS ||
        cave_count == 0u || cave_count > PATCH_MAX_CAVES) {
        return false;
    }
    for (size_t i = 0; i < cave_count; i++) {
        if ((caves[i] & 15u) != 0u) {
            return false;
        }
        for (size_t j = 0; j < i; j++) {
            if (caves[j] == caves[i]) {
                return false;
            }
        }
    }
    int cave[PATCH_MAX_OPS];
    int slot[PATCH_MAX_OPS];
    bool link[PATCH_MAX_CAVES];
    const int needed = placeOps(ops, len, (int)cave_count, cave, slot, link);
    if (needed <= 0 || needed > (int)cave_count) {
        return false;
    }

    memset(out, 0, cave_count * FS_PATCH_CODE_CAVE_BYTES);
    uint64_t at[PATCH_MAX_OPS];
    for (size_t i = 0; i < len; i++) {
        at[i] = caves[cave[i]] + (uint64_t)slot[i] * 4u;
    }
    for (size_t i = 0; i < len; i++) {
        const PatchOp* op = &ops[i];
        uint32_t word = op->word;
        switch (op->kind) {
        case OP_C19:
            if (op->target >= len ||
                !makeCondBranch19(op->word, at[i], at[op->target], &word)) {
                return false;
            }
            break;
        case OP_TB_AND1: {
            if ((op->word & 0x00f80000u) != 0u ||
                (op->word & 0x80000000u) != 0u ||
                ((op->word & 0x7f000000u) != 0x36000000u &&
                 (op->word & 0x7f000000u) != 0x37000000u)) {
                return false;
            }
            word = 0x12000009u | ((op->word & 0x1fu) << 5);
            break;
        }
        case OP_TB_C19: {
            const uint32_t base = (op->word & 0x01000000u) != 0u
                                      ? 0x35000009u
                                      : 0x34000009u;
            uint64_t target = 0;
            if (!decodeTestTarget(op->word, site, &target) ||
                !makeCondBranch19(base, at[i], target, &word)) {
                return false;
            }
            break;
        }
        case OP_B:
            if (!fsPatchMakeBranch(ARM_B, at[i], at[op->target], &word)) {
                return false;
            }
            break;
        case OP_BL:
            if (!fsPatchMakeBranch(ARM_BL, at[i], at[op->target], &word)) {
                return false;
            }
            break;
        case OP_BACK:
            if (!fsPatchMakeBranch(ARM_B, at[i], site + 4u, &word)) {
                return false;
            }
            break;
        default:
            break;
        }
        putLe32(out + cave[i] * FS_PATCH_CODE_CAVE_BYTES +
                    (size_t)slot[i] * 4u,
                word);
    }
    for (size_t c = 0; c + 1u < (size_t)needed; c++) {
        if (!link[c]) {
            continue;
        }
        uint32_t branch = 0;
        if (!fsPatchMakeBranch(ARM_B,
                               caves[c] + FS_PATCH_CODE_CAVE_BYTES - 4u,
                               caves[c + 1u], &branch)) {
            return false;
        }
        putLe32(out + c * FS_PATCH_CODE_CAVE_BYTES +
                    FS_PATCH_CODE_CAVE_BYTES - 4u,
                branch);
    }
    return true;
}

bool fsPatchBuildCodeInfo(const uint64_t caves[FS_PATCH_CODE_CAVES],
                          uint64_t site,
                          uint8_t out[FS_PATCH_CODE_CAVES]
                                    [FS_PATCH_CODE_CAVE_BYTES]) {
    return buildProgram(g_codeInfoOps, CI_MAX_OPS, site, caves,
                        FS_PATCH_CODE_CAVES, &out[0][0]);
}

bool fsPatchBuildReader(const uint64_t caves[FS_PATCH_READER_CAVES],
                        uint64_t site,
                        uint8_t out[FS_PATCH_READER_CAVES]
                                  [FS_PATCH_CODE_CAVE_BYTES]) {
    return buildProgram(g_readerOps, READER_MAX_OPS, site, caves,
                        FS_PATCH_READER_CAVES, &out[0][0]);
}

bool fsPatchBuildHeaderCrypto(
    const uint64_t caves[FS_PATCH_HDRCRYPTO_CAVES], uint64_t site,
    uint8_t out[FS_PATCH_HDRCRYPTO_CAVES][FS_PATCH_CODE_CAVE_BYTES]) {
    return buildProgram(g_headerCryptoOps, HDRCRYPTO_MAX_OPS, site, caves,
                        FS_PATCH_HDRCRYPTO_CAVES, &out[0][0]);
}

bool fsPatchBuildHeaderCheck(const uint64_t caves[FS_PATCH_HDRCHECK_CAVES],
                             uint64_t site, uint32_t stock_branch,
                             uint8_t out[FS_PATCH_HDRCHECK_CAVES]
                                       [FS_PATCH_CODE_CAVE_BYTES]) {
    const uint32_t type = stock_branch & 0x7f000000u;
    if ((type != 0x36000000u && type != 0x37000000u) ||
        (stock_branch & 0x00f80000u) != 0u) {
        return false;
    }
    PatchOp ops[sizeof(g_headerCheckOps) / sizeof(g_headerCheckOps[0])];
    memcpy(ops, g_headerCheckOps, sizeof(ops));
    ops[6].word = stock_branch;
    ops[7].word = stock_branch;
    return buildProgram(ops, sizeof(ops) / sizeof(ops[0]), site, caves,
                        FS_PATCH_HDRCHECK_CAVES, &out[0][0]);
}
