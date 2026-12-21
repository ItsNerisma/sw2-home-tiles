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
