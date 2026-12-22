/*
 * Child-side FS-memory endpoint and fsp-ldr context route.
 *
 * Adapted from CivSwitchNativeLoader research/probes/child_fs.c (MIT); the
 * OpenCodeFileSystem storage id is now a caller argument instead of the
 * system-storage constant the probe used.
 *
 * See child_fs.h for the contract. The wire shapes are the ones proven by the
 * JS chain (src/native-launch/cmif-context.mjs, codefs.mjs, objects.mjs) and
 * the loader dance (src/loader/danse.c): the endpoint IStorage Read/Write
 * commands, the type 4 fsp-srv SetCurrentProcess with pid header, control 0
 * ConvertCurrentObjectToDomain, and type 6 WithContext requests with the
 * context header {token, object, 0, 0} followed by SFCI version 1.
 */

#include "child_fs.h"
#include "sw2log.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define CHUNK_BYTES 0x4000u
#define DATA_OFFSET 0x4000u
#define DATA_ENTRY_OFFSET 0x90u
#define DESCRIPTOR_BYTES 0x30u
#define POINTER_MIN 0x100000000ull
#define POINTER_MAX 0x8000000000ull

#define DOMAIN_ENTRY_BYTES 0x30u
#define DOMAIN_ENTRY_OWNER_OFFSET 0x18u
#define DOMAIN_ENTRY_OBJECT_OFFSET 0x20u
#define DOMAIN_ENTRY_METADATA_OFFSET 0x28u
#define DOMAIN_ENTRY_PAIR_OFFSET 0x20u
#define DOMAIN_ENTRY_PAIR_BYTES 0x10u
#define DOMAIN_CAPACITY 0x4000u
#define DOMAIN_WRAPPER_BYTES 0x20u
#define DOMAIN_WRAPPER_VTABLE_A 0x28e0ull
#define DOMAIN_WRAPPER_VTABLE_B 0x2938ull
#define DOMAIN_MANAGER_OFFSET 0x18u
#define MANAGER_BYTES 0x20u
#define MANAGER_CAPACITY_OFFSET 0x10u
#define MANAGER_TABLE_OFFSET 0x18u
#define LOADER_ROOT_METADATA_OFFSET 0x5880ull
#define TABLE_SCAN_BYTES 0x4000u

#define CMIF_SFCI_MAGIC 0x49434653u
#define CMIF_SFCO_MAGIC 0x4f434653u
#define CMIF_CONTEXT_VERSION 1u
#define CMIF_DESCRIPTOR_MODE 1u
#define CMIF_DESCRIPTOR_MODE_LARGEDATA 0u

#define FSP_CMD_SET_CURRENT_PROCESS 1u
#define FSP_CMD_OPEN_DATA_STORAGE_CURRENT_PROCESS 200u
#define FSP_CMD_OPEN_DATA_STORAGE_WITH_PROGRAM_INDEX 205u
#define FSP_LDR_CMD_OPEN_CODE_FILE_SYSTEM 0u
#define IFS_CMD_OPEN_FILE 8u
#define IFS_CMD_OPEN_DIRECTORY 9u
#define IFILE_CMD_READ 0u
#define IFILE_CMD_GET_SIZE 4u
#define ISTORAGE_CMD_READ 0u
#define ISTORAGE_CMD_GET_SIZE 4u
#define IDIRECTORY_CMD_READ 0u
#define OPEN_MODE_READ 1u

#define CONTEXT_TOKEN_CODE_OPEN 0x00200001u
#define CONTEXT_TOKEN_OPEN_FILE 0x00140001u
#define CONTEXT_TOKEN_GET_SIZE 0x00100001u
#define CONTEXT_TOKEN_READ 0x00280001u
/* The context token is a TLS slot id in the high half; the server does not
 * validate the slot against the command, so the default from the recorded
 * chain traffic is used for the directory commands whose slot was not
 * recorded. */
#define CONTEXT_TOKEN_DEFAULT 0x00200001u

#define CODE_INPUT_BYTES 16u
#define CODE_GUARD_BYTES 16u
#define CODE_OUTPUT_BYTES \
    (CODE_GUARD_BYTES + NCA_CODE_INFO_BYTES + CODE_GUARD_BYTES)
#define CODE_GUARD_BYTE 0x5cu
#define READ_CHUNK_BYTES 0x10000u
#define MAX_CODE_FILE_BYTES 0x10000000ull
#define MAX_PATH_BYTES 0x300u

/* FS 23.0.1 policy registry layout, proven by probe-fs-policy-read.mjs:
 * moduleBase = layout.rootVptr - 0x2B1420; entries of 0x60 bytes with vtable
 * module+0x2AAD58 live in the expHeap [module+0xAD9000, module+0x10D9000). */
#define MODULE_ROOT_VPTR_OFFSET 0x2B1420ull
#define MODULE_EXPHEAP_START 0xAD9000ull
#define MODULE_EXPHEAP_BYTES 0x600000ull
#define MODULE_POLICY_ENTRY_VTABLE 0x2AAD58ull
#define POLICY_BLOCK_BYTES 0x4000u
#define POLICY_ENTRY_BYTES 0x60u
#define POLICY_ENTRY_PID_OFFSET 0x18u
#define POLICY_ENTRY_PROGRAM_OFFSET 0x20u
#define POLICY_ENTRY_VALID_OFFSET 0x30u
#define PLAUSIBLE_PID_MAX 0x1000000ull
#define ROMFS_MAX_STORAGE_BYTES 0x10000000000ull

_Static_assert(sizeof(DanseConfig) == 0xb0u,
               "DanseConfig size drifts from the handshake blob");

static const Result g_badInput = MAKERESULT(Module_Libnx, LibnxError_BadInput);

/* Page-aligned static buffers: descriptors are mapped by page on Switch 2. */
static _Alignas(0x1000) u8 g_endpointIpc[0x1000];
static _Alignas(0x1000) u8 g_endpointData[CHUNK_BYTES];
static _Alignas(0x1000) u8 g_contextPacket[0x1000];
static _Alignas(0x1000) u8 g_codeOutput[CODE_OUTPUT_BYTES];
static _Alignas(0x1000) u8 g_readBuffer[READ_CHUNK_BYTES];
static _Alignas(0x1000) u8 g_dirBuffer[CHILD_FS_MAX_DIR_ENTRIES *
                                         CHILD_FS_DIR_ENTRY_BYTES];
static _Alignas(0x1000) char g_pathBuffer[MAX_PATH_BYTES];
static _Alignas(0x1000) u8 g_policyBlock[POLICY_BLOCK_BYTES];

static u32 getU32(const u8* at) {
    u32 value;
    memcpy(&value, at, sizeof(value));
    return value;
}

static u64 getU64(const u8* at) {
    u64 value;
    memcpy(&value, at, sizeof(value));
    return value;
}

static void putU32(u8* at, u32 value) {
    memcpy(at, &value, sizeof(value));
}

static void putU64(u8* at, u64 value) {
    memcpy(at, &value, sizeof(value));
}

static u32 bufferFlags(u64 address, u64 size) {
    return 1u |
        (u32)(((address >> 36) & 7u) << 2) |
        (u32)(((size >> 32) & 0xFu) << 24) |
        (u32)(((address >> 32) & 0xFu) << 28);
}

/* ----- IStorage endpoint (two buckets) ----- */

static Result rawStorageRead(Handle storage, u64 offset, u32 size, void* out) {
    if (size == 0 || size > CHUNK_BYTES) {
        return g_badInput;
    }

    const u64 address = (u64)(uintptr_t)g_endpointData;
    memset(g_endpointIpc, 0, 0x200);
    putU32(g_endpointIpc + 0x00u, 4u | (1u << 24));
    putU32(g_endpointIpc + 0x04u, 0x0Cu);
    putU32(g_endpointIpc + 0x08u, size);
    putU32(g_endpointIpc + 0x0Cu, (u32)(address & 0xFFFFFFFFu));
    putU32(g_endpointIpc + 0x10u, bufferFlags(address, size));
    putU32(g_endpointIpc + 0x20u, CMIF_SFCI_MAGIC);
    putU32(g_endpointIpc + 0x28u, 0u);
    putU64(g_endpointIpc + 0x30u, offset);
    putU64(g_endpointIpc + 0x38u, (u64)size);

    Result rc = svcSendSyncRequestWithUserBuffer(g_endpointIpc, 0x1000,
                                                 storage);
    if (R_FAILED(rc)) {
        return rc;
    }

    const u32 first = getU32(g_endpointIpc);
    const u32 second = getU32(g_endpointIpc + 4);
    u32 at = 8;
    if ((second >> 31) != 0) {
        const u32 special = getU32(g_endpointIpc + 8);
        at = 12;
        if ((special & 1u) != 0) {
            at += 8;
        }
        at += ((special >> 1) & 15u) * 4u;
        at += ((special >> 5) & 15u) * 4u;
    }
    at += ((first >> 16) & 15u) * 8u;
    at += (((first >> 20) & 15u) + ((first >> 24) & 15u) +
           ((first >> 28) & 15u)) * 12u;
    at = (at + 15u) & ~15u;
    if (at + 16u > 0x1000u) {
        return g_badInput;
    }
    rc = (Result)getU32(g_endpointIpc + at + 8u);
    if (R_FAILED(rc)) {
        return rc;
    }
    memcpy(out, g_endpointData, size);
    return 0;
}

static Result rawStorageWrite(Handle storage, u64 offset, const u8* in,
                              u32 size) {
    if (size == 0 || size > CHUNK_BYTES) {
        return g_badInput;
    }

    memcpy(g_endpointData, in, size);
    const u64 address = (u64)(uintptr_t)g_endpointData;
    memset(g_endpointIpc, 0, 0x200);
    putU32(g_endpointIpc + 0x00u, 4u | (1u << 20));
    putU32(g_endpointIpc + 0x04u, 0x0Cu);
    putU32(g_endpointIpc + 0x08u, size);
    putU32(g_endpointIpc + 0x0Cu, (u32)(address & 0xFFFFFFFFu));
    putU32(g_endpointIpc + 0x10u, bufferFlags(address, size));
    putU32(g_endpointIpc + 0x20u, CMIF_SFCI_MAGIC);
    putU32(g_endpointIpc + 0x28u, 1u);
    putU64(g_endpointIpc + 0x30u, offset);
    putU64(g_endpointIpc + 0x38u, (u64)size);

    Result rc = svcSendSyncRequestWithUserBuffer(g_endpointIpc, 0x1000,
                                                 storage);
    if (R_FAILED(rc)) {
        return rc;
    }

    const u32 first = getU32(g_endpointIpc);
    const u32 second = getU32(g_endpointIpc + 4);
    u32 at = 8;
    if ((second >> 31) != 0) {
        const u32 special = getU32(g_endpointIpc + 8);
        at = 12;
        if ((special & 1u) != 0) {
            at += 8;
        }
        at += ((special >> 1) & 15u) * 4u;
        at += ((special >> 5) & 15u) * 4u;
    }
    at += ((first >> 16) & 15u) * 8u;
    at += (((first >> 20) & 15u) + ((first >> 24) & 15u) +
           ((first >> 28) & 15u)) * 12u;
    at = (at + 15u) & ~15u;
    if (at + 16u > 0x1000u) {
        return g_badInput;
    }
    return (Result)getU32(g_endpointIpc + at + 8u);
}

static bool isCanonicalPointer(u64 pointer) {
    return pointer >= POINTER_MIN && pointer < POINTER_MAX;
}

static void canonicalDescriptor(u8 out[DESCRIPTOR_BYTES], u64 pointer) {
    memset(out, 0, DESCRIPTOR_BYTES);
    putU64(out + 0x00u, DATA_OFFSET);
    putU64(out + 0x08u, CHUNK_BYTES);
    out[0x10] = 1;
    out[0x11] = 1;
    out[0x12] = 1;
    putU64(out + 0x20u, pointer);
    putU64(out + 0x28u, CHUNK_BYTES);
}

static bool descriptorMatches(const u8* descriptor, u64 pointer) {
    u8 expected[DESCRIPTOR_BYTES];
    if (!isCanonicalPointer(pointer)) {
        return false;
    }
    canonicalDescriptor(expected, pointer);
    return memcmp(descriptor, expected, DESCRIPTOR_BYTES) == 0;
}

static Result readDescriptor(ChildFs* fs, u8 descriptor[DESCRIPTOR_BYTES]) {
    return rawStorageRead(fs->storage, DATA_ENTRY_OFFSET, DESCRIPTOR_BYTES,
                          descriptor);
}

static Result pointEndpoint(ChildFs* fs, u64 address) {
    if (!isCanonicalPointer(address) || !fs->pointerSet) {
        return g_badInput;
    }

    u8 descriptor[DESCRIPTOR_BYTES];
    Result rc = readDescriptor(fs, descriptor);
    if (R_FAILED(rc)) {
        return rc;
    }
    if (!descriptorMatches(descriptor, fs->pointer)) {
        return g_badInput;
    }
    if (address == fs->pointer) {
        return 0;
    }

    u8 bytes[8];
    putU64(bytes, address);
    rc = rawStorageWrite(fs->storage, DATA_ENTRY_OFFSET + 0x20u, bytes, 8);
    if (R_FAILED(rc)) {
        return rc;
    }
    fs->pointer = address;
    return 0;
}

static Result fsRead(ChildFs* fs, u64 address, u32 size, void* out) {
    Result rc = pointEndpoint(fs, address);
    if (R_FAILED(rc)) {
        return rc;
    }
    return rawStorageRead(fs->storage, DATA_OFFSET, size, out);
}

static Result fsWrite(ChildFs* fs, u64 address, const u8* bytes, u32 size) {
    Result rc = pointEndpoint(fs, address);
    if (R_FAILED(rc)) {
        return rc;
    }
    return rawStorageWrite(fs->storage, DATA_OFFSET, bytes, size);
}

static Result parkEndpoint(ChildFs* fs) {
    if (!fs->ready) {
        return 0;
    }
    Result rc = pointEndpoint(fs, fs->config.array);
    if (R_FAILED(rc)) {
        return rc;
    }
    u8 descriptor[DESCRIPTOR_BYTES];
    rc = readDescriptor(fs, descriptor);
    if (R_FAILED(rc)) {
        return rc;
    }
    return descriptorMatches(descriptor, fs->pointer) ? 0 : g_badInput;
}

Result childFsPark(ChildFs* fs) {
    if (fs == NULL) {
        return g_badInput;
    }
    return parkEndpoint(fs);
}

/* ----- Generic type 4 / control send ----- */

static Result cmifSimple(Handle session, u32 type, u32 command,
                         const u8* input, u32 inputBytes, bool sendPid,
                         u8** dataOut, u32* dataOffsetOut) {
    memset(g_endpointIpc, 0, 0x200);
    const u32 words = (32u + inputBytes + 3u) / 4u;
    putU32(g_endpointIpc + 0, type);
    putU32(g_endpointIpc + 4, words | (sendPid ? 0x80000000u : 0u));

    u32 at = 8;
    if (sendPid) {
        putU32(g_endpointIpc + at, 1u);
        at += 12;
    }
    at = (at + 15u) & ~15u;
    putU32(g_endpointIpc + at, CMIF_SFCI_MAGIC);
    putU32(g_endpointIpc + at + 8, command);
    if (inputBytes != 0) {
        memcpy(g_endpointIpc + at + 16, input, inputBytes);
    }

    Result rc = svcSendSyncRequestWithUserBuffer(g_endpointIpc, 0x1000,
                                                 session);
    if (R_FAILED(rc)) {
        return rc;
    }

    const u32 first = getU32(g_endpointIpc);
    const u32 second = getU32(g_endpointIpc + 4);
    u32 cursor = 8;
    if ((second >> 31) != 0) {
        const u32 special = getU32(g_endpointIpc + 8);
        cursor = 12;
        if ((special & 1u) != 0) {
            cursor += 8;
        }
        const u32 copies = (special >> 1) & 15u;
        const u32 moves = (special >> 5) & 15u;
        cursor += copies * 4u + moves * 4u;
    }
    cursor += ((first >> 16) & 15u) * 8u;
    cursor += (((first >> 20) & 15u) + ((first >> 24) & 15u) +
               ((first >> 28) & 15u)) * 12u;
    cursor = (cursor + 15u) & ~15u;
    if (cursor + 16u > 0x1000u ||
        getU32(g_endpointIpc + cursor) != CMIF_SFCO_MAGIC) {
        return g_badInput;
    }
    const u32 rawResult = getU32(g_endpointIpc + cursor + 8u);
    if (rawResult != 0u) {
        return (Result)(rawResult & 0x3FFFFFu);
    }
    if (dataOut != NULL) {
        *dataOut = g_endpointIpc + cursor + 16u;
    }
    if (dataOffsetOut != NULL) {
        *dataOffsetOut = cursor + 16u;
    }
    return 0;
}

/* ----- Type 6 WithContext request ----- */

typedef struct {
    Result result;
    u32 added;
    u32 marker;
    u32 dataOffset;
} ContextReply;

static void writeXDesc(u8* at, u64 address, u32 size) {
    const u32 word0 = (size << 16) |
        (u32)(((address >> 36) & 7u) << 6) |
        (u32)(((address >> 32) & 0xFu) << 12);
    putU32(at, word0);
    putU32(at + 4, (u32)address);
}

static void writeBufferDesc(u8* at, u64 address, u32 size, u32 mode) {
    putU32(at, size);
    putU32(at + 4, (u32)address);
    const u64 size64 = (u64)size;
    const u32 word2 = mode |
        (u32)(((address >> 36) & 7u) << 2) |
        (u32)(((size64 >> 32) & 0xFu) << 24) |
        (u32)(((address >> 32) & 0xFu) << 28);
    putU32(at + 8, word2);
}

static void buildContextPacket(u32 command, u32 token, u32 object,
                               const u8* input, u32 inputBytes,
                               const void* xAddress, u32 xSize,
                               void* bAddress, u32 bSize, u32 bMode) {
    memset(g_contextPacket, 0, 0x200);
    const u32 xCount = xAddress != NULL ? 1u : 0u;
    const u32 bCount = bAddress != NULL ? 1u : 0u;
    const u32 word0 = 6u | (xCount << 16) | (bCount << 24);
    const u32 word1 = 12u + (inputBytes + 3u) / 4u;
    putU32(g_contextPacket + 0, word0);
    putU32(g_contextPacket + 4, word1);

    u32 at = 8;
    if (xCount != 0) {
        writeXDesc(g_contextPacket + at, (u64)(uintptr_t)xAddress, xSize);
        at += 8;
    }
    if (bCount != 0) {
        writeBufferDesc(g_contextPacket + at,
                        (u64)(uintptr_t)bAddress, bSize, bMode);
        at += 12;
    }
    const u32 contextAt = (at + 15u) & ~15u;
    putU32(g_contextPacket + contextAt, token);
    putU32(g_contextPacket + contextAt + 4, object);
    putU32(g_contextPacket + contextAt + 8, 0);
    putU32(g_contextPacket + contextAt + 12, 0);
    putU32(g_contextPacket + contextAt + 16, CMIF_SFCI_MAGIC);
    putU32(g_contextPacket + contextAt + 20, CMIF_CONTEXT_VERSION);
    putU32(g_contextPacket + contextAt + 24, command);
    putU32(g_contextPacket + contextAt + 28, 0);
    if (inputBytes != 0) {
        memcpy(g_contextPacket + contextAt + 32, input, inputBytes);
    }
}

static Result sendBuiltContextPacket(Handle session, ContextReply* reply) {
    memset(reply, 0, sizeof(*reply));
    Result rc = svcSendSyncRequestWithUserBuffer(g_contextPacket, 0x1000,
                                                 session);
    if (R_FAILED(rc)) {
        return rc;
    }

    u32 words[16];
    memcpy(words, g_contextPacket, sizeof(words));
    s32 marker = -1;
    u32 markers = 0;
    for (u32 index = 0; index < 16; index++) {
        if (words[index] == CMIF_SFCO_MAGIC) {
            markers++;
            if (marker < 0) {
                marker = (s32)index;
            }
        }
    }
    if (marker < 0 || markers != 1u || marker + 5 >= 16) {
        return g_badInput;
    }
    reply->marker = (u32)marker;
    const u32 rawResult = words[marker + 2];
    /* High result bits are trace context, not part of module+description. */
    reply->result = rawResult == 0u
                        ? 0
                        : (Result)(rawResult & 0x3FFFFFu);
    if (rawResult != 0u && reply->result == 0) {
        reply->result = (Result)rawResult;
    }
    reply->added = words[marker + 4];
    reply->dataOffset = (u32)(marker + 4) * 4u;
    return 0;
}

/* ----- Public API ----- */

Result childFsInit(ChildFs* fs, Handle storage, const DanseConfig* config) {
    if (fs == NULL || config == NULL || storage == INVALID_HANDLE) {
        return g_badInput;
    }
    memset(fs, 0, sizeof(*fs));
    fs->storage = storage;
    fs->config = *config;

    if (config->magic != DANSE_CONFIG_MAGIC ||
        config->version != DANSE_CONFIG_VERSION) {
        return g_badInput;
    }
    if (config->storageSize <= (u64)DATA_OFFSET + CHUNK_BYTES ||
        !isCanonicalPointer(config->array) ||
        !isCanonicalPointer(config->layoutRootVptr) ||
        !isCanonicalPointer(config->layoutManager) ||
        !isCanonicalPointer(config->layoutTable) ||
        !isCanonicalPointer(config->loaderDomain) ||
        !isCanonicalPointer(config->loaderRootEntry) ||
        !isCanonicalPointer(config->loaderRootObject)) {
        return g_badInput;
    }
    if (config->loaderRootId == 0 ||
        config->loaderRootId > DOMAIN_CAPACITY ||
        config->loaderRootEntry != config->layoutTable +
            (u64)(config->loaderRootId - 1u) * DOMAIN_ENTRY_BYTES) {
        return g_badInput;
    }

    u8 head[DESCRIPTOR_BYTES];
    Result rc = rawStorageRead(storage, 0, DESCRIPTOR_BYTES, head);
    if (R_FAILED(rc)) {
        return rc;
    }
    if (getU64(head + 0x00u) != 0 ||
        getU64(head + 0x08u) != CHUNK_BYTES) {
        return g_badInput;
    }

    u8 descriptor[DESCRIPTOR_BYTES];
    rc = rawStorageRead(storage, DATA_ENTRY_OFFSET, DESCRIPTOR_BYTES,
                        descriptor);
    if (R_FAILED(rc)) {
        return rc;
    }
    const u64 pointer = getU64(descriptor + 0x20u);
    if (!isCanonicalPointer(pointer) ||
        !descriptorMatches(descriptor, pointer)) {
        return g_badInput;
    }
    fs->pointer = pointer;
    fs->pointerSet = true;
    fs->ready = true;

    u8 manager[MANAGER_BYTES];
    rc = fsRead(fs, config->layoutManager, MANAGER_BYTES, manager);
    if (R_FAILED(rc)) {
        goto fail;
    }
    if (getU32(manager + MANAGER_CAPACITY_OFFSET) != DOMAIN_CAPACITY ||
        getU64(manager + MANAGER_TABLE_OFFSET) != config->layoutTable) {
        rc = g_badInput;
        goto fail;
    }

    u8 wrapper[DOMAIN_WRAPPER_BYTES];
    rc = fsRead(fs, config->layoutDomain, DOMAIN_WRAPPER_BYTES, wrapper);
    if (R_FAILED(rc)) {
        goto fail;
    }
    if (getU64(wrapper + 0x00u) !=
            config->layoutRootVptr + DOMAIN_WRAPPER_VTABLE_A ||
        getU64(wrapper + 0x08u) !=
            config->layoutRootVptr + DOMAIN_WRAPPER_VTABLE_B ||
        getU64(wrapper + DOMAIN_MANAGER_OFFSET) != config->layoutManager) {
        rc = g_badInput;
        goto fail;
    }

    u8 entry[DOMAIN_ENTRY_BYTES];
    rc = fsRead(fs, config->loaderRootEntry, DOMAIN_ENTRY_BYTES, entry);
    if (R_FAILED(rc)) {
        goto fail;
    }
    if (getU64(entry + DOMAIN_ENTRY_OWNER_OFFSET) != config->loaderDomain ||
        getU64(entry + DOMAIN_ENTRY_OBJECT_OFFSET) !=
            config->loaderRootObject ||
        getU64(entry + DOMAIN_ENTRY_METADATA_OFFSET) !=
            config->layoutRootVptr + LOADER_ROOT_METADATA_OFFSET) {
        rc = g_badInput;
        goto fail;
    }

    rc = parkEndpoint(fs);
    if (R_FAILED(rc)) {
        goto fail;
    }
    return 0;

fail:
    (void)parkEndpoint(fs);
    fs->ready = false;
    return rc;
}

static bool isPlausiblePid(u64 pid) {
    return pid != 0 && pid < PLAUSIBLE_PID_MAX;
}

/* Compare-and-write one aligned FS-memory u64, proving each step by readback. */
static Result replaceFsU64(ChildFs* fs, u64 address, u64 expected,
                           u64 replacement) {
    u8 bytes[8];
    Result rc = fsRead(fs, address, sizeof(bytes), bytes);
    if (R_FAILED(rc)) {
        return rc;
    }
    if (getU64(bytes) != expected) {
        return g_badInput;
    }
    putU64(bytes, replacement);
    rc = fsWrite(fs, address, bytes, sizeof(bytes));
    if (R_FAILED(rc)) {
        return rc;
    }
    rc = fsRead(fs, address, sizeof(bytes), bytes);
    if (R_FAILED(rc)) {
        return rc;
    }
    return getU64(bytes) == replacement ? 0 : g_badInput;
}

/* Put a swapped identity field back only if it still carries the temporary
 * value, so a field changed by someone else is never overwritten. */
static Result restoreFsU64(ChildFs* fs, u64 address, u64 changed,
                           u64 original) {
    u8 bytes[8];
    Result rc = fsRead(fs, address, sizeof(bytes), bytes);
    if (R_FAILED(rc)) {
        return rc;
    }
    const u64 current = getU64(bytes);
    if (current == original) {
        return 0;
    }
    if (current != changed) {
        return g_badInput;
    }
    putU64(bytes, original);
    rc = fsWrite(fs, address, bytes, sizeof(bytes));
    if (R_FAILED(rc)) {
        return rc;
    }
    rc = fsRead(fs, address, sizeof(bytes), bytes);
    if (R_FAILED(rc)) {
        return rc;
    }
    return getU64(bytes) == original ? 0 : g_badInput;
}

Result childFsFindProcessId(ChildFs* fs, u64 programId, u64* pidOut) {
    if (fs == NULL || !fs->ready || pidOut == NULL || programId == 0) {
        return g_badInput;
    }

    const u64 rootVptr = fs->config.layoutRootVptr;
    if (rootVptr < MODULE_ROOT_VPTR_OFFSET) {
        return g_badInput;
    }
    const u64 moduleBase = rootVptr - MODULE_ROOT_VPTR_OFFSET;
    if ((moduleBase & 0xfffu) != 0 ||
        moduleBase < POINTER_MIN ||
        moduleBase + MODULE_EXPHEAP_START + MODULE_EXPHEAP_BYTES >=
            POINTER_MAX ||
        moduleBase + MODULE_EXPHEAP_START + MODULE_EXPHEAP_BYTES <
            moduleBase) {
        return g_badInput;
    }
    const u64 poolStart = moduleBase + MODULE_EXPHEAP_START;
    const u64 poolEnd = poolStart + MODULE_EXPHEAP_BYTES;
    const u64 firstBlock = (poolStart + POLICY_BLOCK_BYTES - 1u) &
        ~(u64)(POLICY_BLOCK_BYTES - 1u);
    if (firstBlock < poolStart || firstBlock + POLICY_BLOCK_BYTES > poolEnd) {
        return g_badInput;
    }
    const u64 entryVtable = moduleBase + MODULE_POLICY_ENTRY_VTABLE;

    Result rc = 0;
    bool found = false;
    u64 bestPid = 0;
    for (u64 block = firstBlock;
         block + POLICY_BLOCK_BYTES <= poolEnd;
         block += POLICY_BLOCK_BYTES) {
        rc = fsRead(fs, block, POLICY_BLOCK_BYTES, g_policyBlock);
        if (R_FAILED(rc)) {
            break;
        }
        for (u32 at = 0;
             at + POLICY_ENTRY_BYTES <= POLICY_BLOCK_BYTES;
             at += 8u) {
            if (getU64(g_policyBlock + at) != entryVtable) {
                continue;
            }
            const u64 pid = getU64(g_policyBlock + at +
                                   POLICY_ENTRY_PID_OFFSET);
            const u64 program = getU64(g_policyBlock + at +
                                       POLICY_ENTRY_PROGRAM_OFFSET);
            const u8 valid = g_policyBlock[at + POLICY_ENTRY_VALID_OFFSET];
            if (!isPlausiblePid(pid) || valid != 1u ||
                program != programId) {
                continue;
            }
            if (!found || pid > bestPid) {
                found = true;
                bestPid = pid;
            }
        }
    }

    const Result parkRc = parkEndpoint(fs);
    if (R_SUCCEEDED(rc) && R_FAILED(parkRc)) {
        rc = parkRc;
    }
    if (R_FAILED(rc)) {
        return rc;
    }
    if (!found) {
        return MAKERESULT(Module_Libnx, LibnxError_NotFound);
    }
    *pidOut = bestPid;
    return 0;
}

Result childFsOpenRomfs(ChildFs* fs, u64 processId, u32 route,
                        ChildRomfs* out) {
    if (fs == NULL || out == NULL || !fs->ready ||
        !isPlausiblePid(processId) ||
        (route != CHILD_FS_ROMFS_ROUTE_PROGRAM_INDEX &&
         route != CHILD_FS_ROMFS_ROUTE_CURRENT_PROCESS)) {
        return g_badInput;
    }
    memset(out, 0, sizeof(*out));
    out->fs = fs;
    out->route = route;
    out->copySession = INVALID_HANDLE;

    Result rc = g_badInput;
    Handle session = INVALID_HANDLE;
    bool rootPatched = false;
    bool ncaPatched = false;
    u64 rootAddr = 0;
    u64 ncaAddr = 0;
    u64 originalRoot = 0;
    u64 originalNca = 0;

    rc = smGetServiceOriginal(&session, smEncodeName("fsp-srv"));
    if (R_FAILED(rc)) {
        goto done;
    }

    u8 reserved[8];
    memset(reserved, 0, sizeof(reserved));
    rc = cmifSimple(session, 4u, FSP_CMD_SET_CURRENT_PROCESS, reserved,
                    sizeof(reserved), true, NULL, NULL);
    if (R_FAILED(rc)) {
        goto done;
    }

    u8* controlData = NULL;
    rc = cmifSimple(session, 5u, 0u, NULL, 0, false, &controlData, NULL);
    if (R_FAILED(rc)) {
        goto done;
    }
    const u32 rootId = getU32(controlData);
    if (rootId == 0 || rootId > DOMAIN_CAPACITY) {
        rc = g_badInput;
        goto done;
    }

    const u64 copyEntry = fs->config.layoutTable +
        (u64)(rootId - 1u) * DOMAIN_ENTRY_BYTES;
    if (copyEntry < fs->config.layoutTable ||
        copyEntry + DOMAIN_ENTRY_BYTES >
            fs->config.layoutTable + TABLE_SCAN_BYTES) {
        rc = g_badInput;
        goto done;
    }

    u8 entryBytes[DOMAIN_ENTRY_BYTES];
    rc = fsRead(fs, copyEntry, DOMAIN_ENTRY_BYTES, entryBytes);
    if (R_FAILED(rc)) {
        goto done;
    }
    const u64 owner = getU64(entryBytes + DOMAIN_ENTRY_OWNER_OFFSET);
    rootAddr = getU64(entryBytes + DOMAIN_ENTRY_OBJECT_OFFSET);
    if (!isCanonicalPointer(owner) || !isCanonicalPointer(rootAddr)) {
        rc = g_badInput;
        goto done;
    }
    u8 ownerWrapper[DOMAIN_WRAPPER_BYTES];
    rc = fsRead(fs, owner, DOMAIN_WRAPPER_BYTES, ownerWrapper);
    if (R_FAILED(rc)) {
        goto done;
    }
    if (getU64(ownerWrapper + 0x00u) !=
            fs->config.layoutRootVptr + DOMAIN_WRAPPER_VTABLE_A ||
        getU64(ownerWrapper + 0x08u) !=
            fs->config.layoutRootVptr + DOMAIN_WRAPPER_VTABLE_B ||
        getU64(ownerWrapper + DOMAIN_MANAGER_OFFSET) !=
            fs->config.layoutManager) {
        rc = g_badInput;
        goto done;
    }

    /* root+0x30 is the session PID; root+0x10 points at the NCA resolver
     * whose +0x20 is a second PID copy. fsp-srv 200/205 resolve policy and
     * content through that second copy, so both are swapped for the open. */
    u8 rootBytes[0x38];
    rc = fsRead(fs, rootAddr, sizeof(rootBytes), rootBytes);
    if (R_FAILED(rc)) {
        goto done;
    }
    ncaAddr = getU64(rootBytes + 0x10u);
    originalRoot = getU64(rootBytes + 0x30u);
    if (!isCanonicalPointer(ncaAddr) || !isPlausiblePid(originalRoot)) {
        rc = g_badInput;
        goto done;
    }
    u8 ncaBytes[8];
    rc = fsRead(fs, ncaAddr + 0x20u, sizeof(ncaBytes), ncaBytes);
    if (R_FAILED(rc)) {
        goto done;
    }
    originalNca = getU64(ncaBytes);
    if (!isPlausiblePid(originalNca)) {
        rc = g_badInput;
        goto done;
    }

    rc = replaceFsU64(fs, rootAddr + 0x30u, originalRoot, processId);
    if (R_FAILED(rc)) {
        goto done;
    }
    rootPatched = true;
    rc = replaceFsU64(fs, ncaAddr + 0x20u, originalNca, processId);
    if (R_FAILED(rc)) {
        goto done;
    }
    ncaPatched = true;

    const u32 command = route == CHILD_FS_ROMFS_ROUTE_PROGRAM_INDEX ?
        FSP_CMD_OPEN_DATA_STORAGE_WITH_PROGRAM_INDEX :
        FSP_CMD_OPEN_DATA_STORAGE_CURRENT_PROCESS;
    const u8 programIndex = 0;
    buildContextPacket(command, CONTEXT_TOKEN_DEFAULT, rootId,
                       route == CHILD_FS_ROMFS_ROUTE_PROGRAM_INDEX ?
                           &programIndex : NULL,
                       route == CHILD_FS_ROMFS_ROUTE_PROGRAM_INDEX ? 1u : 0u,
                       NULL, 0, NULL, 0, 0);

    ContextReply reply;
    const Result transport = sendBuiltContextPacket(session, &reply);

    /* Restore both identities immediately after the dispatch, before any
     * other check or FS traffic. */
    Result restoreRc = 0;
    if (ncaPatched) {
        restoreRc = restoreFsU64(fs, ncaAddr + 0x20u, processId, originalNca);
        if (R_SUCCEEDED(restoreRc)) {
            ncaPatched = false;
        }
    }
    if (rootPatched) {
        const Result rootRc = restoreFsU64(fs, rootAddr + 0x30u, processId,
                                           originalRoot);
        if (R_SUCCEEDED(rootRc)) {
            rootPatched = false;
        }
        if (R_SUCCEEDED(restoreRc)) {
            restoreRc = rootRc;
        }
    }
    if (R_FAILED(restoreRc)) {
        rc = restoreRc;
        goto done;
    }
    if (R_FAILED(transport)) {
        rc = transport;
        goto done;
    }
    if (R_FAILED(reply.result)) {
        rc = reply.result;
        goto done;
    }
    if (reply.added == 0 || reply.added > DOMAIN_CAPACITY) {
        rc = g_badInput;
        goto done;
    }
    out->storageObject = reply.added;

    buildContextPacket(ISTORAGE_CMD_GET_SIZE, CONTEXT_TOKEN_DEFAULT,
                       out->storageObject, NULL, 0, NULL, 0, NULL, 0, 0);
    rc = sendBuiltContextPacket(session, &reply);
    if (R_FAILED(rc)) {
        goto done;
    }
    if (R_FAILED(reply.result)) {
        rc = reply.result;
        goto done;
    }
    u64 size = getU64(g_contextPacket + reply.dataOffset);
    if (!(size > 0 && size <= ROMFS_MAX_STORAGE_BYTES)) {
        size = getU64(g_contextPacket + reply.dataOffset + 8u);
    }
    if (!(size > 0 && size <= ROMFS_MAX_STORAGE_BYTES)) {
        rc = g_badInput;
        goto done;
    }

    out->copySession = session;
    out->copyRootId = rootId;
    out->size = size;
    out->open = true;
    session = INVALID_HANDLE;
    rc = 0;

done:
    if (ncaPatched &&
        R_SUCCEEDED(restoreFsU64(fs, ncaAddr + 0x20u, processId,
                                 originalNca))) {
        ncaPatched = false;
    }
    if (rootPatched &&
        R_SUCCEEDED(restoreFsU64(fs, rootAddr + 0x30u, processId,
                                 originalRoot))) {
        rootPatched = false;
    }
    if (ncaPatched || rootPatched) {
        rc = g_badInput;
    }
    if (session != INVALID_HANDLE) {
        svcCloseHandle(session);
    }
    if (R_FAILED(rc)) {
        memset(out, 0, sizeof(*out));
        out->fs = fs;
        out->copySession = INVALID_HANDLE;
    }
    const Result parkRc = parkEndpoint(fs);
    if (R_SUCCEEDED(rc) && R_FAILED(parkRc)) {
        rc = parkRc;
    }
    return rc;
}

void childFsCloseRomfs(ChildRomfs* romfs) {
    if (romfs == NULL) {
        return;
    }
    if (romfs->copySession != INVALID_HANDLE) {
        svcCloseHandle(romfs->copySession);
    }
    memset(romfs, 0, sizeof(*romfs));
    romfs->copySession = INVALID_HANDLE;
}

Result childFsRomfsRead(ChildRomfs* romfs, u64 offset, void* out, u32 length) {
    if (romfs == NULL || !romfs->open || romfs->fs == NULL || out == NULL ||
        length == 0 || length > READ_CHUNK_BYTES || offset > romfs->size ||
        (u64)length > romfs->size - offset) {
        return g_badInput;
    }

    u8 input[16];
    putU64(input, offset);
    putU64(input + 8u, (u64)length);
    buildContextPacket(ISTORAGE_CMD_READ, CONTEXT_TOKEN_DEFAULT,
                       romfs->storageObject, input, sizeof(input), NULL, 0,
                       g_readBuffer, length, CMIF_DESCRIPTOR_MODE);
    ContextReply reply;
    Result rc = sendBuiltContextPacket(romfs->copySession, &reply);
    if (R_SUCCEEDED(rc) && R_FAILED(reply.result)) {
        rc = reply.result;
    }
    if (R_SUCCEEDED(rc)) {
        memcpy(out, g_readBuffer, length);
    }
    return rc;
}

/* ---- External-key list splice ---- */

/* The FS external-key list lives inside the per-service FS core context B
 * at offset 0x400 (FUN_000e9180 lookup, FUN_000e8740 insert, FUN_000dfb10
 * constructor).  The CMIF service object W reaches B through two
 * indirections:
 *   A = *(W + 0x10);   B = *(A + 0x18);   sentinel = B + 0x400
 * (FUN_000ee5b0 cmd-607 wrapper -> FUN_0011bf90).  The list is circular,
 * doubly linked: sentinel/node [+0]=prev, [+8]=next; key is at node+0x10
 * (16 bytes); observed node stride is 0x160.
 *
 * RegisterExternalKey runs on the fsp-srv service object, but
 * OpenCodeFileSystem is dispatched through the Loader's fsp-ldr object.
 * If their B contexts differ, keys inserted through cmd 607 are invisible
 * to fsp-ldr.  This function moves the nodes from the fsp-srv list to the
 * fsp-ldr list so lookups there succeed. */
#define EXT_KEY_LIST_OFFSET 0x400u
#define SPLICE_PAGE_BYTES   0x1000u
#define SPLICE_MAP_LIMIT    0x100000u
#define SPLICE_MAX_NODES    256u

static Result spliceMap(Handle process, u64 address, size_t size,
                        void** localOut, void** mapOut, u64* pageOut,
                        size_t* mapSizeOut) {
    const u64 page = address & ~((u64)SPLICE_PAGE_BYTES - 1u);
    const size_t within = (size_t)(address - page);
    const size_t mapSize =
        (within + size + SPLICE_PAGE_BYTES - 1u) & ~(SPLICE_PAGE_BYTES - 1u);
    if (mapSize == 0u || mapSize > SPLICE_MAP_LIMIT) {
        return g_badInput;
    }
    virtmemLock();
    void* map = virtmemFindAslr(mapSize, SPLICE_PAGE_BYTES);
    if (!map) {
        virtmemUnlock();
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }
    Result rc = svcMapProcessMemory(map, process, page, mapSize);
    virtmemUnlock();
    if (R_FAILED(rc)) {
        return rc;
    }
    *localOut = (u8*)map + within;
    *mapOut = map;
    *pageOut = page;
    *mapSizeOut = mapSize;
    return 0;
}

static void spliceUnmap(Handle process, void* map, u64 page, size_t mapSize) {
    (void)svcUnmapProcessMemory(map, process, page, mapSize);
}

static Result spliceRead8(Handle process, u64 address, u64* out) {
    void *local, *map;
    u64 page;
    size_t mapSize;
    Result rc = spliceMap(process, address, 8, &local, &map, &page, &mapSize);
    if (R_FAILED(rc)) {
        return rc;
    }
    memcpy(out, local, 8);
    spliceUnmap(process, map, page, mapSize);
    return 0;
}

static Result spliceWrite8(Handle process, u64 address, u64 value) {
    void *local, *map;
    u64 page;
    size_t mapSize;
    Result rc = spliceMap(process, address, 8, &local, &map, &page, &mapSize);
    if (R_FAILED(rc)) {
        return rc;
    }
    memcpy(local, &value, 8);
    spliceUnmap(process, map, page, mapSize);
    return 0;
}

/* Check that S is the sentinel of a consistent circular list: empty when
 * S.prev == S.next == S; otherwise next links must return to S within
 * SPLICE_MAX_NODES and each node's prev must match its predecessor. */
static bool spliceListValid(Handle process, u64 sentinel) {
    u64 prev = 0, next = 0;
    if (R_FAILED(spliceRead8(process, sentinel, &prev)) ||
        R_FAILED(spliceRead8(process, sentinel + 8u, &next))) {
        return false;
    }
    if (prev == sentinel && next == sentinel) {
        return true;
    }
    if (!isCanonicalPointer(next) || !isCanonicalPointer(prev)) {
        return false;
    }
    u64 node = next;
    u64 expectedPrev = sentinel;
    for (unsigned i = 0; i < SPLICE_MAX_NODES; i++) {
        u64 nodePrev = 0, nodeNext = 0;
        if (R_FAILED(spliceRead8(process, node, &nodePrev)) ||
            R_FAILED(spliceRead8(process, node + 8u, &nodeNext))) {
            return false;
        }
        if (nodePrev != expectedPrev) {
            return false;
        }
        if (nodeNext == sentinel) {
            return prev == node;
        }
        if (!isCanonicalPointer(nodeNext)) {
            return false;
        }
        expectedPrev = node;
        node = nodeNext;
    }
    return false;
}

/* Resolve the FS core context B from a CMIF service object W. */
static bool spliceResolveContext(Handle process, u64 serviceObject,
                                 u64* contextOut) {
    if (!isCanonicalPointer(serviceObject)) {
        return false;
    }
    u64 a = 0;
    /* Primary path from the cmd-607 handler: W+0x10 = A, A+0x18 = B. */
    if (R_SUCCEEDED(spliceRead8(process, serviceObject + 0x10u, &a)) &&
        isCanonicalPointer(a)) {
        u64 b = 0;
        if (R_SUCCEEDED(spliceRead8(process, a + 0x18u, &b)) &&
            isCanonicalPointer(b) &&
            spliceListValid(process, b + EXT_KEY_LIST_OFFSET)) {
            *contextOut = b;
            return true;
        }
    }
    /* Fallbacks: direct pointers at W+0x18, or one hop via W+0x18. */
    u64 t = 0;
    if (R_SUCCEEDED(spliceRead8(process, serviceObject + 0x18u, &t)) &&
        isCanonicalPointer(t)) {
        if (spliceListValid(process, t + EXT_KEY_LIST_OFFSET)) {
            *contextOut = t;
            return true;
        }
        u64 b = 0;
        if (R_SUCCEEDED(spliceRead8(process, t + 0x18u, &b)) &&
            isCanonicalPointer(b) &&
            spliceListValid(process, b + EXT_KEY_LIST_OFFSET)) {
            *contextOut = b;
            return true;
        }
    }
    return false;
}

Result childFsSpliceExternalKeys(ChildFs* fs, Handle fsProcess) {
    if (fs == NULL || !fs->ready || fsProcess == INVALID_HANDLE) {
        return g_badInput;
    }

    Handle session = INVALID_HANDLE;
    Result rc = g_badInput;
    const u64 ldrService = fs->config.loaderRootObject;

    /* Open a fresh fsp-srv session, bind it to our PID, convert it to a
     * domain and read its service object from the domain entry while the
     * session is still alive (FS clears the entry object on release). */
    rc = smGetServiceOriginal(&session, smEncodeName("fsp-srv"));
    if (R_FAILED(rc)) {
        return rc;
    }
    u8 reserved[8];
    memset(reserved, 0, sizeof(reserved));
    rc = cmifSimple(session, 4u, FSP_CMD_SET_CURRENT_PROCESS, reserved,
                    sizeof(reserved), true, NULL, NULL);
    if (R_FAILED(rc)) {
        goto done;
    }
    u8* controlData = NULL;
    rc = cmifSimple(session, 5u, 0u, NULL, 0, false, &controlData, NULL);
    if (R_FAILED(rc)) {
        goto done;
    }
    const u32 rootId = getU32(controlData);
    if (rootId == 0 || rootId > DOMAIN_CAPACITY) {
        rc = g_badInput;
        goto done;
    }
    const u64 copyEntry = fs->config.layoutTable +
        (u64)(rootId - 1u) * DOMAIN_ENTRY_BYTES;
    u8 copyEntryBytes[DOMAIN_ENTRY_BYTES];
    rc = fsRead(fs, copyEntry, DOMAIN_ENTRY_BYTES, copyEntryBytes);
    if (R_FAILED(rc)) {
        goto done;
    }
    const u64 srvService =
        getU64(copyEntryBytes + DOMAIN_ENTRY_OBJECT_OFFSET);
    if (!isCanonicalPointer(srvService)) {
        rc = g_badInput;
        goto done;
    }

    /* Keep the session open while splicing, in case closing it releases
     * anything referenced by the service object. */
    u64 srvCtx = 0, ldrCtx = 0;
    const bool srvOk = spliceResolveContext(fsProcess, srvService, &srvCtx);
    const bool ldrOk = spliceResolveContext(fsProcess, ldrService, &ldrCtx);
    logLine("mounter: splice: srv W=0x%llx B=0x%llx ok=%d; "
            "ldr W=0x%llx B=0x%llx ok=%d",
            (unsigned long long)srvService, (unsigned long long)srvCtx,
            srvOk ? 1 : 0, (unsigned long long)ldrService,
            (unsigned long long)ldrCtx, ldrOk ? 1 : 0);
    if (!srvOk || !ldrOk) {
        rc = g_badInput;
        goto done;
    }
    /* Diagnostic: dump the external-key list of the shared context. */
    {
        const u64 sentinel = srvCtx + EXT_KEY_LIST_OFFSET;
        u64 first = 0;
        if (R_SUCCEEDED(spliceRead8(fsProcess, sentinel + 8u, &first))) {
            u64 node = first;
            unsigned count = 0;
            while (node != sentinel && isCanonicalPointer(node) &&
                   count < 64u) {
                u64 k0 = 0, k1 = 0, tail = 0;
                if (R_FAILED(spliceRead8(fsProcess, node + 0x10u, &k0)) ||
                    R_FAILED(spliceRead8(fsProcess, node + 0x18u, &k1))) {
                    logLine("mounter: list dump: read failed at 0x%llx",
                            (unsigned long long)node);
                    break;
                }
                (void)spliceRead8(fsProcess, node + 0x150u, &tail);
                logLine("mounter: list[%u] 0x%llx key=%016llx%016llx "
                        "type=0x%02x",
                        count, (unsigned long long)node,
                        (unsigned long long)k1, (unsigned long long)k0,
                        (unsigned)((tail >> 32) & 0xffu));
                u64 next = 0;
                if (R_FAILED(spliceRead8(fsProcess, node + 8u, &next))) {
                    break;
                }
                node = next;
                count++;
            }
            logLine("mounter: list dump: %u node(s) from 0x%llx",
                    count, (unsigned long long)sentinel);
        }
    }

    if (srvCtx == ldrCtx) {
        logLine("mounter: splice: shared FS context, nothing to move");
        rc = 0;
        goto done;
    }

    const u64 srcSentinel = srvCtx + EXT_KEY_LIST_OFFSET;
    const u64 dstSentinel = ldrCtx + EXT_KEY_LIST_OFFSET;
    u64 srcFirst = 0, srcLast = 0, dstFirst = 0;
    rc = spliceRead8(fsProcess, srcSentinel + 8u, &srcFirst);
    if (R_SUCCEEDED(rc)) {
        rc = spliceRead8(fsProcess, srcSentinel, &srcLast);
    }
    if (R_SUCCEEDED(rc)) {
        rc = spliceRead8(fsProcess, dstSentinel + 8u, &dstFirst);
    }
    if (R_FAILED(rc)) {
        goto done;
    }
    if (srcFirst == srcSentinel) {
        logLine("mounter: splice: fsp-srv key list empty");
        rc = 0;
        goto done;
    }
    if (!isCanonicalPointer(srcFirst) || !isCanonicalPointer(srcLast) ||
        !isCanonicalPointer(dstFirst)) {
        rc = g_badInput;
        goto done;
    }

    /* Splice the whole fsp-srv chain at the head of fsp-ldr's list.
     *   before: S_s <-> A .. Z ;  S_l <-> X .. Y
     *   after:  S_l <-> A .. Z <-> X .. Y ;  S_s empty
     * Writes: A.prev=S_l, Z.next=X, X.prev=Z (sets S_l.prev if empty),
     *         S_l.next=A, S_s empty. */
    rc = spliceWrite8(fsProcess, srcFirst, dstSentinel);
    if (R_SUCCEEDED(rc)) {
        rc = spliceWrite8(fsProcess, srcLast + 8u, dstFirst);
    }
    if (R_SUCCEEDED(rc)) {
        rc = spliceWrite8(fsProcess, dstFirst, srcLast);
    }
    if (R_SUCCEEDED(rc)) {
        rc = spliceWrite8(fsProcess, dstSentinel + 8u, srcFirst);
    }
    if (R_SUCCEEDED(rc)) {
        rc = spliceWrite8(fsProcess, srcSentinel, srcSentinel);
    }
    if (R_SUCCEEDED(rc)) {
        rc = spliceWrite8(fsProcess, srcSentinel + 8u, srcSentinel);
    }
    if (R_SUCCEEDED(rc)) {
        logLine("mounter: splice: moved keys 0x%llx..0x%llx from 0x%llx "
                "to 0x%llx",
                (unsigned long long)srcFirst, (unsigned long long)srcLast,
                (unsigned long long)srvCtx, (unsigned long long)ldrCtx);
    }

done:
    if (session != INVALID_HANDLE) {
        svcCloseHandle(session);
    }
    return rc;
}

Result childFsOpenCode(ChildFs* fs, u64 programId, u8 storageId,
                       u8 contentAttributes, ChildCodeFs* out,
                       ChildCodeInfo* info) {
    if (fs == NULL || out == NULL || info == NULL || !fs->ready ||
        programId == 0 || storageId == 0) {
        return g_badInput;
    }
    memset(out, 0, sizeof(*out));
    memset(info, 0, sizeof(*info));
    out->copySession = INVALID_HANDLE;
    out->fs = fs;
    Result rc = g_badInput;
    Handle session = INVALID_HANDLE;
    bool borrowed = false;
    u64 copyEntry = 0;
    u8 copyEntryBytes[DOMAIN_ENTRY_BYTES];
    u8 targetEntryBytes[DOMAIN_ENTRY_BYTES];
    u8 ownPair[DOMAIN_ENTRY_PAIR_BYTES];
    u8 targetPair[DOMAIN_ENTRY_PAIR_BYTES];

    /* Re-check the Loader root entry right before using it. */
    rc = fsRead(fs, fs->config.loaderRootEntry, DOMAIN_ENTRY_BYTES,
                targetEntryBytes);
    if (R_FAILED(rc)) {
        goto done;
    }
    if (getU64(targetEntryBytes + DOMAIN_ENTRY_OWNER_OFFSET) !=
            fs->config.loaderDomain ||
        getU64(targetEntryBytes + DOMAIN_ENTRY_OBJECT_OFFSET) !=
            fs->config.loaderRootObject ||
        getU64(targetEntryBytes + DOMAIN_ENTRY_METADATA_OFFSET) !=
            fs->config.layoutRootVptr + LOADER_ROOT_METADATA_OFFSET) {
        rc = g_badInput;
        goto done;
    }
    memcpy(targetPair, targetEntryBytes + DOMAIN_ENTRY_PAIR_OFFSET,
           DOMAIN_ENTRY_PAIR_BYTES);

    rc = smGetServiceOriginal(&session, smEncodeName("fsp-srv"));
    if (R_FAILED(rc)) {
        goto done;
    }

    u8 reserved[8];
    memset(reserved, 0, sizeof(reserved));
    rc = cmifSimple(session, 4u, FSP_CMD_SET_CURRENT_PROCESS, reserved,
                    sizeof(reserved), true, NULL, NULL);
    if (R_FAILED(rc)) {
        goto done;
    }

    u8* controlData = NULL;
    rc = cmifSimple(session, 5u, 0u, NULL, 0, false, &controlData, NULL);
    if (R_FAILED(rc)) {
        goto done;
    }
    const u32 rootId = getU32(controlData);
    if (rootId == 0 || rootId > DOMAIN_CAPACITY) {
        rc = g_badInput;
        goto done;
    }
    copyEntry = fs->config.layoutTable +
        (u64)(rootId - 1u) * DOMAIN_ENTRY_BYTES;
    if (copyEntry < fs->config.layoutTable ||
        copyEntry + DOMAIN_ENTRY_BYTES >
            fs->config.layoutTable + TABLE_SCAN_BYTES) {
        rc = g_badInput;
        goto done;
    }

    rc = fsRead(fs, copyEntry, DOMAIN_ENTRY_BYTES, copyEntryBytes);
    if (R_FAILED(rc)) {
        goto done;
    }
    const u64 owner = getU64(copyEntryBytes + DOMAIN_ENTRY_OWNER_OFFSET);
    const u64 object = getU64(copyEntryBytes + DOMAIN_ENTRY_OBJECT_OFFSET);
    if (!isCanonicalPointer(owner) || !isCanonicalPointer(object)) {
        rc = g_badInput;
        goto done;
    }
    u8 ownerWrapper[DOMAIN_WRAPPER_BYTES];
    rc = fsRead(fs, owner, DOMAIN_WRAPPER_BYTES, ownerWrapper);
    if (R_FAILED(rc)) {
        goto done;
    }
    if (getU64(ownerWrapper + 0x00u) !=
            fs->config.layoutRootVptr + DOMAIN_WRAPPER_VTABLE_A ||
        getU64(ownerWrapper + 0x08u) !=
            fs->config.layoutRootVptr + DOMAIN_WRAPPER_VTABLE_B ||
        getU64(ownerWrapper + DOMAIN_MANAGER_OFFSET) !=
            fs->config.layoutManager) {
        rc = g_badInput;
        goto done;
    }
    memcpy(ownPair, copyEntryBytes + DOMAIN_ENTRY_PAIR_OFFSET,
           DOMAIN_ENTRY_PAIR_BYTES);

    /* Stage the fsp-ldr request before the borrow window. */
    u8 codeInput[CODE_INPUT_BYTES];
    memset(codeInput, 0, sizeof(codeInput));
    codeInput[0] = contentAttributes;
    codeInput[1] = storageId;
    putU64(codeInput + 8, programId);
    memset(g_codeOutput, CODE_GUARD_BYTE, sizeof(g_codeOutput));
    buildContextPacket(FSP_LDR_CMD_OPEN_CODE_FILE_SYSTEM,
                       CONTEXT_TOKEN_CODE_OPEN, rootId,
                       codeInput, sizeof(codeInput),
                       NULL, 0,
                       g_codeOutput + CODE_GUARD_BYTES, NCA_CODE_INFO_BYTES,
                       CMIF_DESCRIPTOR_MODE_LARGEDATA);

    /* Borrow the copy-domain pair for the Loader root pair, send, restore. */
    u8 before[DOMAIN_ENTRY_PAIR_BYTES];
    rc = fsRead(fs, copyEntry + DOMAIN_ENTRY_PAIR_OFFSET,
                DOMAIN_ENTRY_PAIR_BYTES, before);
    if (R_FAILED(rc)) {
        goto done;
    }
    if (memcmp(before, ownPair, DOMAIN_ENTRY_PAIR_BYTES) != 0) {
        rc = g_badInput;
        goto done;
    }
    rc = fsWrite(fs, copyEntry + DOMAIN_ENTRY_PAIR_OFFSET, targetPair,
                 DOMAIN_ENTRY_PAIR_BYTES);
    if (R_FAILED(rc)) {
        goto done;
    }
    borrowed = true;

    ContextReply reply;
    const Result transport = sendBuiltContextPacket(session, &reply);

    /* Restore immediately, before parsing or any other FS traffic. */
    {
        u8 current[DOMAIN_ENTRY_PAIR_BYTES];
        Result restoreRc = fsRead(fs, copyEntry + DOMAIN_ENTRY_PAIR_OFFSET,
                                  DOMAIN_ENTRY_PAIR_BYTES, current);
        if (R_SUCCEEDED(restoreRc) &&
            memcmp(current, targetPair, DOMAIN_ENTRY_PAIR_BYTES) == 0) {
            restoreRc = fsWrite(fs,
                                copyEntry + DOMAIN_ENTRY_PAIR_OFFSET,
                                ownPair, DOMAIN_ENTRY_PAIR_BYTES);
            if (R_SUCCEEDED(restoreRc)) {
                borrowed = false;
            }
        } else if (R_SUCCEEDED(restoreRc)) {
            rc = g_badInput;
        }
        if (R_FAILED(restoreRc)) {
            rc = restoreRc;
            goto done;
        }
        if (borrowed) {
            rc = g_badInput;
            goto done;
        }
    }

    if (R_FAILED(transport)) {
        rc = transport;
        goto done;
    }
    if (R_FAILED(reply.result)) {
        rc = reply.result;
        goto done;
    }
    if (reply.added == 0 || reply.added > DOMAIN_CAPACITY) {
        rc = g_badInput;
        goto done;
    }

    for (u32 index = 0; index < CODE_GUARD_BYTES; index++) {
        if (g_codeOutput[index] != CODE_GUARD_BYTE ||
            g_codeOutput[CODE_GUARD_BYTES + NCA_CODE_INFO_BYTES + index] !=
                CODE_GUARD_BYTE) {
            rc = g_badInput;
            goto done;
        }
    }
    const u8* codeInfo = g_codeOutput + CODE_GUARD_BYTES;
    const u8 hasData = codeInfo[NCA_CODE_INFO_SIGNED_OFFSET];
    if (hasData > 1u) {
        rc = g_badInput;
        goto done;
    }
    info->hasData = hasData == 1u;
    memcpy(info->raw, codeInfo, sizeof(info->raw));

    out->copySession = session;
    out->copyRootId = rootId;
    out->codeObject = reply.added;
    out->open = true;
    session = INVALID_HANDLE;
    rc = 0;

done:
    if (borrowed) {
        u8 current[DOMAIN_ENTRY_PAIR_BYTES];
        if (R_SUCCEEDED(fsRead(fs, copyEntry + DOMAIN_ENTRY_PAIR_OFFSET,
                               DOMAIN_ENTRY_PAIR_BYTES, current)) &&
            memcmp(current, targetPair, DOMAIN_ENTRY_PAIR_BYTES) == 0) {
            (void)fsWrite(fs, copyEntry + DOMAIN_ENTRY_PAIR_OFFSET,
                          ownPair, DOMAIN_ENTRY_PAIR_BYTES);
        }
    }
    if (session != INVALID_HANDLE) {
        svcCloseHandle(session);
    }
    if (R_FAILED(rc)) {
        out->copySession = INVALID_HANDLE;
        out->open = false;
    }
    {
        const Result parkRc = parkEndpoint(fs);
        if (R_SUCCEEDED(rc) && R_FAILED(parkRc)) {
            rc = parkRc;
        }
    }
    return rc;
}

void childFsCloseCode(ChildCodeFs* code) {
    if (code == NULL) {
        return;
    }
    if (code->copySession != INVALID_HANDLE) {
        svcCloseHandle(code->copySession);
    }
    memset(code, 0, sizeof(*code));
    code->copySession = INVALID_HANDLE;
}

Result childFsOpenDir(ChildCodeFs* code, const char* path, u32 mode,
                      u32* dirObject) {
    if (code == NULL || !code->open || code->fs == NULL ||
        code->fs->storage == INVALID_HANDLE || path == NULL ||
        dirObject == NULL) {
        return g_badInput;
    }
    const size_t pathLength = strlen(path);
    if (pathLength == 0 || pathLength >= MAX_PATH_BYTES) {
        return g_badInput;
    }
    ChildFs* fs = code->fs;
    Result rc = g_badInput;

    if (path[0] != '/') {
        if (pathLength + 2u > MAX_PATH_BYTES) {
            return g_badInput;
        }
        g_pathBuffer[0] = '/';
        memcpy(g_pathBuffer + 1, path, pathLength + 1);
    } else {
        memcpy(g_pathBuffer, path, pathLength + 1);
    }

    u8 openInput[4];
    putU32(openInput, mode);
    ContextReply reply;
    buildContextPacket(IFS_CMD_OPEN_DIRECTORY, CONTEXT_TOKEN_DEFAULT,
                       code->codeObject, openInput, sizeof(openInput),
                       g_pathBuffer,
                       (u32)strlen(g_pathBuffer) + 1u, NULL, 0, 0);
    rc = sendBuiltContextPacket(code->copySession, &reply);
    if (R_FAILED(rc)) {
        goto done;
    }
    if (R_FAILED(reply.result)) {
        rc = reply.result;
        goto done;
    }
    if (reply.added == 0 || reply.added > DOMAIN_CAPACITY) {
        rc = g_badInput;
        goto done;
    }
    *dirObject = reply.added;
    rc = 0;

done:
    {
        const Result parkRc = parkEndpoint(fs);
        if (R_SUCCEEDED(rc) && R_FAILED(parkRc)) {
            rc = parkRc;
        }
    }
    return rc;
}

Result childFsReadDir(ChildCodeFs* code, u32 dirObject,
                      FsDirectoryEntry* entries, u32 maxEntries,
                      s64* totalOut) {
    if (code == NULL || !code->open || code->fs == NULL ||
        dirObject == 0 || entries == NULL || totalOut == NULL ||
        maxEntries == 0 || maxEntries > CHILD_FS_MAX_DIR_ENTRIES) {
        return g_badInput;
    }
    ChildFs* fs = code->fs;
    ContextReply reply;
    buildContextPacket(IDIRECTORY_CMD_READ, CONTEXT_TOKEN_DEFAULT,
                       dirObject, NULL, 0, NULL, 0,
                       g_dirBuffer,
                       maxEntries * CHILD_FS_DIR_ENTRY_BYTES,
                       CMIF_DESCRIPTOR_MODE_LARGEDATA);
    Result rc = sendBuiltContextPacket(code->copySession, &reply);
    if (R_FAILED(rc)) {
        goto done;
    }
    if (R_FAILED(reply.result)) {
        rc = reply.result;
        goto done;
    }
    const s64 total = (s64)getU64(g_contextPacket + reply.dataOffset);
    if (total < 0 || total > (s64)maxEntries) {
        rc = g_badInput;
        goto done;
    }
    if (total > 0) {
        memcpy(entries, g_dirBuffer,
               (size_t)total * CHILD_FS_DIR_ENTRY_BYTES);
    }
    *totalOut = total;
    rc = 0;

done:
    {
        const Result parkRc = parkEndpoint(fs);
        if (R_SUCCEEDED(rc) && R_FAILED(parkRc)) {
            rc = parkRc;
        }
    }
    return rc;
}

Result childFsOpenFile(ChildCodeFs* code, const char* path, u32* fileObject,
                       u64* size) {
    if (code == NULL || !code->open || code->fs == NULL ||
        code->fs->storage == INVALID_HANDLE || path == NULL ||
        fileObject == NULL || size == NULL) {
        return g_badInput;
    }
    const size_t pathLength = strlen(path);
    if (pathLength == 0 || pathLength >= MAX_PATH_BYTES) {
        return g_badInput;
    }
    ChildFs* fs = code->fs;
    Result rc = g_badInput;
    const bool needSlash = path[0] != '/';

    if (needSlash) {
        if (pathLength + 2u > MAX_PATH_BYTES) {
            return g_badInput;
        }
        g_pathBuffer[0] = '/';
        memcpy(g_pathBuffer + 1, path, pathLength + 1);
    } else {
        memcpy(g_pathBuffer, path, pathLength + 1);
    }

    const u8 openInput[4] = {OPEN_MODE_READ, 0, 0, 0};
    ContextReply reply;
    buildContextPacket(IFS_CMD_OPEN_FILE, CONTEXT_TOKEN_OPEN_FILE,
                       code->codeObject, openInput, sizeof(openInput),
                       g_pathBuffer,
                       (u32)strlen(g_pathBuffer) + 1u, NULL, 0, 0);
    rc = sendBuiltContextPacket(code->copySession, &reply);
    if (R_FAILED(rc)) {
        goto done;
    }
    if (R_FAILED(reply.result)) {
        rc = reply.result;
        goto done;
    }
    if (reply.added == 0 || reply.added > DOMAIN_CAPACITY) {
        rc = g_badInput;
        goto done;
    }
    const u32 file = reply.added;

    buildContextPacket(IFILE_CMD_GET_SIZE, CONTEXT_TOKEN_GET_SIZE, file,
                       NULL, 0, NULL, 0, NULL, 0, 0);
    rc = sendBuiltContextPacket(code->copySession, &reply);
    if (R_FAILED(rc)) {
        goto done;
    }
    if (R_FAILED(reply.result)) {
        rc = reply.result;
        goto done;
    }

    const u64 first = getU64(g_contextPacket + reply.dataOffset);
    const u64 second = getU64(g_contextPacket + reply.dataOffset + 8u);
    u64 fileSize = first;
    if (!(fileSize > 0 && fileSize <= MAX_CODE_FILE_BYTES)) {
        fileSize = second;
    }
    if (!(fileSize > 0 && fileSize <= MAX_CODE_FILE_BYTES)) {
        rc = g_badInput;
        goto done;
    }

    *fileObject = file;
    *size = fileSize;
    rc = 0;

done:
    {
        const Result parkRc = parkEndpoint(fs);
        if (R_SUCCEEDED(rc) && R_FAILED(parkRc)) {
            rc = parkRc;
        }
    }
    return rc;
}

Result childFsReadFile(ChildCodeFs* code, u32 fileObject, u64 offset,
                       void* out, u32 length, u32* readOut) {
    if (code == NULL || !code->open || code->fs == NULL ||
        out == NULL || readOut == NULL || fileObject == 0 ||
        length == 0 || length > READ_CHUNK_BYTES) {
        return g_badInput;
    }
    ChildFs* fs = code->fs;
    u8 input[24];
    memset(input, 0, 8);
    putU64(input + 8, offset);
    putU64(input + 16, (u64)length);

    ContextReply reply;
    buildContextPacket(IFILE_CMD_READ, CONTEXT_TOKEN_READ, fileObject,
                       input, sizeof(input), NULL, 0,
                       g_readBuffer, length, CMIF_DESCRIPTOR_MODE);
    Result rc = sendBuiltContextPacket(code->copySession, &reply);
    if (R_SUCCEEDED(rc) && R_FAILED(reply.result)) {
        rc = reply.result;
    }
    if (R_SUCCEEDED(rc)) {
        memcpy(out, g_readBuffer, length);
        *readOut = length;
    }
    {
        const Result parkRc = parkEndpoint(fs);
        if (R_SUCCEEDED(rc) && R_FAILED(parkRc)) {
            rc = parkRc;
        }
    }
    return rc;
}
