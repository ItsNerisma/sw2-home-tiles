#include "nro.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NRO_MAGIC 0x304f524eu
#define ASET_MAGIC 0x54455341u
#define ASET_HEADER_BYTES 0x38u
#define NACP_MIN_BYTES 0x3070u
#define NACP_LANGUAGE_STRIDE 0x300u
#define NACP_NAME_BYTES 0x200u
#define NACP_AUTHOR_BYTES 0x100u

static uint32_t readLe32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t readLe64(const uint8_t* p) {
    uint64_t value = 0;
    for (unsigned i = 0; i < 8u; i++) {
        value |= (uint64_t)p[i] << (8u * i);
    }
    return value;
}

static bool rangeInFile(uint64_t file_size, uint64_t offset, uint64_t length) {
    return offset <= file_size && length <= file_size - offset;
}

static size_t cstrLengthCapped(const uint8_t* data, size_t cap) {
    size_t len = 0;
    while (len < cap && data[len] != 0u) {
        len++;
    }
    return len;
}

static bool isAsciiSpace(uint8_t c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' ||
           c == '\v';
}

/* Copies a trimmed, NUL-free UTF-8 field without splitting a code point. */
static void copyTrimmedUtf8(const uint8_t* data, size_t cap, char* out,
                            size_t out_cap, size_t max_bytes) {
    if (!out || out_cap == 0u) {
        return;
    }
    out[0] = '\0';
    const size_t length = cstrLengthCapped(data, cap);
    size_t start = 0;
    while (start < length && isAsciiSpace(data[start])) {
        start++;
    }
    size_t end = length;
    while (end > start && isAsciiSpace(data[end - 1u])) {
        end--;
    }
    size_t take = end - start;
    const size_t limit = max_bytes < out_cap - 1u ? max_bytes : out_cap - 1u;
    if (take > limit) {
        take = limit;
        while (take > 0u && (data[start + take] & 0xC0u) == 0x80u) {
            take--;
        }
        while (take > 0u && isAsciiSpace(data[start + take - 1u])) {
            take--;
        }
    }
    if (take > 0u) {
        memcpy(out, data + start, take);
    }
    out[take] = '\0';
}

static void parseNacp(const uint8_t* nacp, size_t nacp_size, NroMeta* out) {
    for (unsigned i = 0; i < 16u; i++) {
        const uint8_t* entry = nacp + (size_t)i * NACP_LANGUAGE_STRIDE;
        char candidate[0x200];
        copyTrimmedUtf8(entry, NACP_NAME_BYTES, candidate, sizeof(candidate),
                        0x1FFu);
        if (candidate[0] != '\0') {
            memcpy(out->name, candidate, sizeof(out->name));
            out->has_name = true;
            break;
        }
    }
    for (unsigned i = 0; i < 16u; i++) {
        const uint8_t* entry =
            nacp + (size_t)i * NACP_LANGUAGE_STRIDE + NACP_NAME_BYTES;
        char candidate[0x100];
        copyTrimmedUtf8(entry, NACP_AUTHOR_BYTES, candidate, sizeof(candidate),
                        0xFFu);
        if (candidate[0] != '\0') {
            memcpy(out->author, candidate, sizeof(out->author));
            break;
        }
    }
    if (nacp_size >= 0x3070u) {
        char candidate[0x10];
        copyTrimmedUtf8(nacp + 0x3060u, 0x10u, candidate, sizeof(candidate),
                        0x0Fu);
        if (candidate[0] != '\0') {
            memcpy(out->version, candidate, sizeof(out->version));
        }
    }
}

bool nroReadFile(const char* path, NroMeta* out, uint8_t* icon_buf,
                 size_t icon_cap) {
    if (!path || !out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    strcpy(out->author, "Homebrew");
    strcpy(out->version, "1.0.0");

    FILE* file = fopen(path, "rb");
    if (!file) {
        return false;
    }
    bool ok = false;
    uint8_t* nacp = NULL;

    if (fseek(file, 0, SEEK_END) != 0) {
        goto cleanup;
    }
    const long end = ftell(file);
    if (end < 0x80 || fseek(file, 0, SEEK_SET) != 0) {
        goto cleanup;
    }
    const uint64_t file_size = (uint64_t)end;
    out->file_size = file_size;

    uint8_t header[0x80];
    if (fread(header, 1u, sizeof(header), file) != sizeof(header)) {
        goto cleanup;
    }
    if (readLe32(header + 0x10u) != NRO_MAGIC) {
        goto cleanup;
    }
    const uint64_t image_size = readLe32(header + 0x18u);
    if (image_size < sizeof(header) || !rangeInFile(file_size, 0, image_size)) {
        goto cleanup;
    }
    out->image_size = image_size;

    if (image_size + ASET_HEADER_BYTES > file_size ||
        fseek(file, (long)image_size, SEEK_SET) != 0) {
        ok = true;
        goto cleanup;
    }
    uint8_t asset[ASET_HEADER_BYTES];
    if (fread(asset, 1u, sizeof(asset), file) != sizeof(asset) ||
        readLe32(asset) != ASET_MAGIC) {
        ok = true;
        goto cleanup;
    }

    const uint64_t icon_offset = readLe64(asset + 0x08u);
    const uint64_t icon_size = readLe64(asset + 0x10u);
    const uint64_t nacp_offset = readLe64(asset + 0x18u);
    const uint64_t nacp_size = readLe64(asset + 0x20u);

    if (nacp_size >= NACP_MIN_BYTES && nacp_size <= NRO_MAX_NACP_BYTES &&
        rangeInFile(file_size, image_size + nacp_offset, nacp_size)) {
        nacp = (uint8_t*)malloc((size_t)nacp_size);
        if (nacp &&
            fseek(file, (long)(image_size + nacp_offset), SEEK_SET) == 0 &&
            fread(nacp, 1u, (size_t)nacp_size, file) == (size_t)nacp_size) {
            parseNacp(nacp, (size_t)nacp_size, out);
        }
    }

    if (icon_size > 0u && icon_size <= NRO_MAX_ICON_BYTES &&
        rangeInFile(file_size, image_size + icon_offset, icon_size) &&
        icon_buf && icon_cap >= icon_size &&
        fseek(file, (long)(image_size + icon_offset), SEEK_SET) == 0 &&
        fread(icon_buf, 1u, (size_t)icon_size, file) == (size_t)icon_size) {
        out->has_icon = true;
        out->icon_size = (size_t)icon_size;
    }
    ok = true;

cleanup:
    free(nacp);
    fclose(file);
    return ok;
}

bool nroValidateIconJpeg(const uint8_t* jpeg, size_t len) {
    if (!jpeg || len < 4u || len > NRO_MAX_ICON_BYTES ||
        jpeg[0] != 0xFFu || jpeg[1] != 0xD8u ||
        jpeg[len - 2u] != 0xFFu || jpeg[len - 1u] != 0xD9u) {
        return false;
    }

    bool has_sof0 = false;
    bool dimensions_ok = false;
    size_t pos = 2u;
    while (pos < len) {
        if (jpeg[pos] != 0xFFu) {
            return false;
        }
        while (pos < len && jpeg[pos] == 0xFFu) {
            pos++;
        }
        if (pos >= len) {
            break;
        }
        const uint8_t marker = jpeg[pos++];
        if (marker == 0xD9u) {
            break;
        }
        if (marker == 0x00u || marker == 0x01u ||
            (marker >= 0xD0u && marker <= 0xD7u)) {
            continue;
        }
        if (marker == 0xC2u) {
            return false;
        }
        if (pos + 2u > len) {
            return false;
        }
        const size_t segment_length =
            ((size_t)jpeg[pos] << 8) | (size_t)jpeg[pos + 1u];
        if (segment_length < 2u || segment_length > len - pos) {
            return false;
        }
        if (marker == 0xC0u) {
            if (segment_length < 7u) {
                return false;
            }
            const size_t height =
                ((size_t)jpeg[pos + 3u] << 8) | (size_t)jpeg[pos + 4u];
            const size_t width =
                ((size_t)jpeg[pos + 5u] << 8) | (size_t)jpeg[pos + 6u];
            has_sof0 = true;
            dimensions_ok =
                width == NRO_ICON_SIZE && height == NRO_ICON_SIZE;
        }
        if (marker == 0xDAu) {
            break;
        }
        pos += segment_length;
    }
    return has_sof0 && dimensions_ok;
}
