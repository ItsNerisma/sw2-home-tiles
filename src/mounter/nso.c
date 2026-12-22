#include "nso.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NSO_HEADER_BYTES 0x100u
#define NSO_SEGMENT_COUNT 3u

static uint32_t readLe32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool segmentInFile(size_t file_size, uint32_t offset, uint32_t length) {
    return length == 0u ||
           (offset >= NSO_HEADER_BYTES && offset <= file_size &&
            length <= file_size - offset);
}

static bool nsoHeaderValid(const uint8_t* data, size_t size) {
    if (size < NSO_HEADER_BYTES || memcmp(data, "NSO0", 4u) != 0) {
        return false;
    }
    static const size_t offset_fields[NSO_SEGMENT_COUNT] = {0x10u, 0x20u,
                                                            0x30u};
    static const size_t size_fields[NSO_SEGMENT_COUNT] = {0x60u, 0x64u,
                                                          0x68u};
    for (size_t i = 0; i < NSO_SEGMENT_COUNT; i++) {
        if (!segmentInFile(size, readLe32(data + offset_fields[i]),
                           readLe32(data + size_fields[i]))) {
            return false;
        }
    }
    return true;
}

bool nsoReadFile(const char* path, uint8_t** out, size_t* out_size) {
    if (!path || !out || !out_size) {
        return false;
    }
    *out = NULL;
    *out_size = 0;

    FILE* file = fopen(path, "rb");
    if (!file) {
        return false;
    }
    uint8_t* data = NULL;
    bool ok = false;

    if (fseek(file, 0, SEEK_END) != 0) {
        goto cleanup;
    }
    const long end = ftell(file);
    if (end < (long)NSO_HEADER_BYTES || fseek(file, 0, SEEK_SET) != 0) {
        goto cleanup;
    }
    const size_t size = (size_t)end;
    data = (uint8_t*)malloc(size);
    if (!data || fread(data, 1u, size, file) != size ||
        !nsoHeaderValid(data, size)) {
        goto cleanup;
    }
    *out = data;
    *out_size = size;
    data = NULL;
    ok = true;

cleanup:
    free(data);
    fclose(file);
    return ok;
}

/* Present in the mounter's own image, so it never mounts itself even when the
 * file is renamed. The marker keeps the project's former name: changing it would
 * make older copies of the mounter under /switch mountable. */
static const char g_self_marker[] = "sw2-nro-mounter:self-image";
/* Read through a volatile pointer: otherwise memcmp is inlined and the string
 * disappears from rodata. */
static const char* const volatile g_self_marker_ref = g_self_marker;

#define CHILD_ATTACH_MAGIC 0x31484d53u    /* "SMH1" */
#define CHILD_ATTACH_FS_MAGIC 0x31464d53u /* "SMF1" */
#define MOVK_WINDOW_WORDS 8u

/* Decodes one LZ4 block that must produce exactly out_size bytes. */
static bool lz4Decode(const uint8_t* in, size_t in_size, uint8_t* out,
                      size_t out_size) {
    size_t ip = 0u;
    size_t op = 0u;
    while (ip < in_size) {
        const uint8_t token = in[ip++];
        size_t literals = token >> 4;
        if (literals == 15u) {
            uint8_t extra;
            do {
                if (ip >= in_size) {
                    return false;
                }
                extra = in[ip++];
                literals += extra;
            } while (extra == 255u);
        }
        if (literals > in_size - ip || literals > out_size - op) {
            return false;
        }
        memcpy(out + op, in + ip, literals);
        ip += literals;
        op += literals;
        if (ip == in_size) {
            break;
        }
        if (in_size - ip < 2u) {
            return false;
        }
        const size_t offset = (size_t)in[ip] | ((size_t)in[ip + 1u] << 8);
        ip += 2u;
        size_t match = token & 0xFu;
        if (match == 15u) {
            uint8_t extra;
            do {
                if (ip >= in_size) {
                    return false;
                }
                extra = in[ip++];
                match += extra;
            } while (extra == 255u);
        }
        match += 4u;
        if (offset == 0u || offset > op || match > out_size - op) {
            return false;
        }
        for (size_t i = 0; i < match; i++, op++) {
            out[op] = out[op - offset];
        }
    }
    return op == out_size;
}

static bool containsBytes(const uint8_t* data, size_t size, const void* needle,
                          size_t needle_size) {
    for (size_t i = 0; needle_size <= size && i <= size - needle_size; i++) {
        if (memcmp(data + i, needle, needle_size) == 0) {
            return true;
        }
    }
    return false;
}

/* The compiler loads a 32-bit constant as MOVZ (low half) then MOVK (high
 * half) on the same register. */
static bool codeLoadsConstant(const uint8_t* text, size_t size,
                              uint32_t value) {
    const uint32_t movz = 0x52800000u | ((value & 0xFFFFu) << 5);
    const uint32_t movk = 0x72A00000u | ((value >> 16) << 5);
    const size_t words = size / 4u;
    for (size_t i = 0; i < words; i++) {
        const uint32_t word = readLe32(text + i * 4u);
        if ((word & ~0x1Fu) != movz) {
            continue;
        }
        const uint32_t reg = word & 0x1Fu;
        for (size_t j = i + 1u; j < words && j <= i + MOVK_WINDOW_WORDS; j++) {
            if (readLe32(text + j * 4u) == (movk | reg)) {
                return true;
            }
        }
    }
    return false;
}

/* Returns the decompressed segment (0 = text, 1 = rodata, 2 = data), or NULL.
 * The caller frees it. */
static uint8_t* loadSegment(const uint8_t* nso, size_t size, unsigned index,
                            size_t* out_size) {
    const uint32_t flags = readLe32(nso + 0x0Cu);
    const uint32_t offset = readLe32(nso + 0x10u + index * 0x10u);
    const uint32_t memory_size = readLe32(nso + 0x18u + index * 0x10u);
    const uint32_t stored_size = readLe32(nso + 0x60u + index * 4u);
    const bool compressed = (flags & (1u << index)) != 0u;
    const size_t file_size = compressed ? stored_size : memory_size;
    if (memory_size == 0u || offset > size || file_size > size - offset) {
        return NULL;
    }
    uint8_t* out = (uint8_t*)malloc(memory_size);
    if (!out) {
        return NULL;
    }
    if (!compressed) {
        memcpy(out, nso + offset, memory_size);
    } else if (!lz4Decode(nso + offset, stored_size, out, memory_size)) {
        free(out);
        return NULL;
    }
    *out_size = memory_size;
    return out;
}

NsoKind nsoClassifyFile(const char* path) {
    FILE* probe = fopen(path, "rb");
    if (!probe) {
        return NSO_KIND_UNREADABLE;
    }
    uint8_t magic[4];
    const size_t got = fread(magic, 1u, sizeof(magic), probe);
    const bool read_error = ferror(probe) != 0;
    fclose(probe);
    if (read_error) {
        return NSO_KIND_UNREADABLE;
    }
    if (got != sizeof(magic) || memcmp(magic, "NSO0", 4u) != 0) {
        return NSO_KIND_INVALID;
    }
    uint8_t* nso = NULL;
    size_t size = 0;
    if (!nsoReadFile(path, &nso, &size)) {
        return NSO_KIND_UNREADABLE;
    }

    size_t text_size = 0;
    size_t rodata_size = 0;
    uint8_t* text = loadSegment(nso, size, 0u, &text_size);
    uint8_t* rodata = loadSegment(nso, size, 1u, &rodata_size);
    /* Without both segments (out of memory, corrupt data) the kind is unknown:
     * guessing "application" could launch a sys module the wrong way. */
    if (!text || !rodata) {
        free(text);
        free(rodata);
        free(nso);
        return NSO_KIND_UNREADABLE;
    }
    const bool child =
        codeLoadsConstant(text, text_size, CHILD_ATTACH_FS_MAGIC) ||
        codeLoadsConstant(text, text_size, CHILD_ATTACH_MAGIC);
    const bool self = containsBytes(rodata, rodata_size, g_self_marker_ref,
                                    sizeof(g_self_marker));
    /* Only the loader hosts mig:usr; it carries the attach magic too. */
    const bool hosts_handoff =
        containsBytes(rodata, rodata_size, "mig:usr", 7u);
    free(text);
    free(rodata);
    free(nso);
    if (self || (child && hosts_handoff)) {
        return NSO_KIND_EXCLUDED;
    }
    return child ? NSO_KIND_SYS : NSO_KIND_APPLICATION;
}
