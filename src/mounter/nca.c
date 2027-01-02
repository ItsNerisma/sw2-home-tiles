/* SPDX-License-Identifier: GPL-2.0-only
 * Plaintext Switch 2 NCA/PFS0/RomFS/CNMT encoders adapted from
 * sw2-nro-forwarder (ImDella), nro/source/nsp_core.c, whose layout was
 * verified against SeedSwap v1.5.0 on Switch 2 23.0.1.
 */
#include "nca.h"

#include "default_icon.h"
#include "npdm.h"
#include "nro.h"
#include "../shared/sha256.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PFS_BLOCK 0x10000u
#define IVFC_BLOCK 0x4000u
#define IVFC_LEVELS 6u
#define SDK_VERSION 0x000C1100u
#define NACP_BYTES 0x4000u
#define ROMFS_NONE 0xFFFFFFFFu

#define NCA_TYPE_PROGRAM 0u
#define NCA_TYPE_META 1u
#define NCA_TYPE_CONTROL 2u

typedef struct {
    const char* name;
    const uint8_t* data;
    size_t size;
} MemEntry;

typedef struct {
    uint8_t fs_header[0x200];
    uint8_t* payload;
    size_t payload_size;
} NcaSection;

static void setError(char* err, size_t err_cap, const char* format, ...) {
    if (!err || err_cap == 0u) {
        return;
    }
    va_list args;
    va_start(args, format);
    vsnprintf(err, err_cap, format, args);
    va_end(args);
}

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

static void writeLe16(uint8_t* p, uint16_t value) {
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
}

static void writeLe32(uint8_t* p, uint32_t value) {
    p[0] = (uint8_t)(value & 0xFFu);
    p[1] = (uint8_t)((value >> 8) & 0xFFu);
    p[2] = (uint8_t)((value >> 16) & 0xFFu);
    p[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static void writeLe64(uint8_t* p, uint64_t value) {
    for (unsigned i = 0; i < 8u; i++) {
        p[i] = (uint8_t)((value >> (8u * i)) & 0xFFu);
    }
}

static size_t alignUp(size_t value, size_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

static void writeContentInfo(uint8_t* out, const uint8_t content_id[16],
                             uint64_t size, uint8_t content_type) {
    memcpy(out, content_id, 16u);
    writeLe32(out + 0x10u, (uint32_t)(size & 0xFFFFFFFFu));
    out[0x14] = (uint8_t)((size >> 32) & 0xFFu);
    out[0x15] = 0u;
    out[0x16] = content_type;
    out[0x17] = 0u;
}

static int compareNames(const char* a, const char* b) {
    const unsigned char* left = (const unsigned char*)a;
    const unsigned char* right = (const unsigned char*)b;
    while (*left != '\0' && *left == *right) {
        left++;
        right++;
    }
    return (int)*left - (int)*right;
}

static bool buildPfs0(const MemEntry* entries, size_t count, uint8_t** out,
                      size_t* out_size, char* err, size_t err_cap) {
    if (!out || !out_size || (count > 0u && !entries) || count > 16u) {
        setError(err, err_cap, "invalid PFS0 arguments");
        return false;
    }
    *out = NULL;
    *out_size = 0;

    const MemEntry* sorted[16];
    size_t names_size = 0;
    size_t payload_total = 0;
    for (size_t i = 0; i < count; i++) {
        if (!entries[i].name) {
            setError(err, err_cap, "PFS0 entry without a name");
            return false;
        }
        sorted[i] = &entries[i];
        names_size += strlen(entries[i].name) + 1u;
        payload_total += entries[i].size;
    }
    for (size_t i = 1; i < count; i++) {
        const MemEntry* current = sorted[i];
        size_t j = i;
        while (j > 0u && compareNames(sorted[j - 1u]->name, current->name) > 0) {
            sorted[j] = sorted[j - 1u];
            j--;
        }
        sorted[j] = current;
    }

    const size_t header_size = 16u + 0x18u * count + names_size;
    const size_t total_size = header_size + payload_total;
    uint8_t* buffer = (uint8_t*)calloc(1u, total_size);
    if (!buffer) {
        setError(err, err_cap, "out of memory for PFS0");
        return false;
    }

    memcpy(buffer, "PFS0", 4u);
    writeLe32(buffer + 4u, (uint32_t)count);
    writeLe32(buffer + 8u, (uint32_t)names_size);
    writeLe32(buffer + 12u, 0u);

    size_t name_at = 0;
    size_t data_at = 0;
    size_t payload_at = header_size;
    const size_t strings_at = 16u + 0x18u * count;
    for (size_t i = 0; i < count; i++) {
        const MemEntry* entry = sorted[i];
        const size_t name_len = strlen(entry->name);
        uint8_t* record = buffer + 16u + 0x18u * i;
        writeLe64(record, data_at);
        writeLe64(record + 8u, entry->size);
        writeLe32(record + 16u, (uint32_t)name_at);
        writeLe32(record + 20u, 0u);

        memcpy(buffer + strings_at + name_at, entry->name, name_len + 1u);
        name_at += name_len + 1u;
        if (entry->size > 0u && entry->data) {
            memcpy(buffer + payload_at, entry->data, entry->size);
        }
        payload_at += entry->size;
        data_at += entry->size;
    }

    *out = buffer;
    *out_size = total_size;
    return true;
}

static uint32_t romfsNameHash(uint32_t parent, const uint8_t* name,
                              size_t name_len) {
    uint32_t value = parent ^ 123456789u;
    for (size_t i = 0; i < name_len; i++) {
        value = ((value >> 5) | (value << 27)) ^ (uint32_t)name[i];
    }
    return value;
}

static size_t romfsHashCount(size_t entries) {
    if (entries < 3u) {
        return 3u;
    }
    if (entries < 19u) {
        return entries | 1u;
    }
    static const size_t primes[7] = {2u, 3u, 5u, 7u, 11u, 13u, 17u};
    size_t count = entries;
    for (;;) {
        bool divisible = false;
        for (size_t i = 0; i < 7u; i++) {
            if (count % primes[i] == 0u) {
                divisible = true;
                break;
            }
        }
        if (!divisible) {
            return count;
        }
        count++;
    }
}

static bool buildSmallRomfs(const MemEntry* entries, size_t count,
                            uint8_t** out, size_t* out_size, char* err,
                            size_t err_cap) {
    if (!out || !out_size || (count > 0u && !entries) || count > 16u) {
        setError(err, err_cap, "invalid RomFS arguments");
        return false;
    }
    *out = NULL;
    *out_size = 0;

    const size_t directory_hash_count = romfsHashCount(1u);
    const size_t file_hash_count = romfsHashCount(count);
    size_t file_meta_size = 0;
    size_t data_size = 0;
    for (size_t i = 0; i < count; i++) {
        if (!entries[i].name) {
            setError(err, err_cap, "RomFS entry without a name");
            return false;
        }
        file_meta_size +=
            alignUp(0x20u + strlen(entries[i].name), 4u);
        data_size = alignUp(data_size, 0x10u) + entries[i].size;
    }

    const size_t dir_hash_at = 0x50u;
    const size_t dir_meta_at = dir_hash_at + 4u * directory_hash_count;
    const size_t file_hash_at = dir_meta_at + 0x18u;
    const size_t file_meta_at = file_hash_at + 4u * file_hash_count;
    const size_t data_at = alignUp(file_meta_at + file_meta_size, 0x10u);
    const size_t total = data_at + data_size;

    uint8_t* image = (uint8_t*)calloc(1u, total);
    if (!image) {
        setError(err, err_cap, "out of memory for RomFS");
        return false;
    }

    writeLe64(image + 0x00u, 0x50u);
    writeLe64(image + 0x08u, dir_hash_at);
    writeLe64(image + 0x10u, 4u * directory_hash_count);
    writeLe64(image + 0x18u, dir_meta_at);
    writeLe64(image + 0x20u, 0x18u);
    writeLe64(image + 0x28u, file_hash_at);
    writeLe64(image + 0x30u, 4u * file_hash_count);
    writeLe64(image + 0x38u, file_meta_at);
    writeLe64(image + 0x40u, file_meta_size);
    writeLe64(image + 0x48u, data_at);

    memset(image + dir_hash_at, 0xFF, 4u * directory_hash_count);
    memset(image + file_hash_at, 0xFF, 4u * file_hash_count);

    const uint32_t root_bucket =
        romfsNameHash(0u, (const uint8_t*)"", 0u) %
        (uint32_t)directory_hash_count;
    writeLe32(image + dir_hash_at + 4u * root_bucket, 0u);
    writeLe32(image + dir_meta_at + 0x00u, 0u);
    writeLe32(image + dir_meta_at + 0x04u, ROMFS_NONE);
    writeLe32(image + dir_meta_at + 0x08u, ROMFS_NONE);
    writeLe32(image + dir_meta_at + 0x0Cu,
              count > 0u ? 0u : ROMFS_NONE);
    writeLe32(image + dir_meta_at + 0x10u, ROMFS_NONE);
    writeLe32(image + dir_meta_at + 0x14u, 0u);

    size_t meta = 0;
    size_t data_offset = 0;
    for (size_t i = 0; i < count; i++) {
        const uint8_t* name = (const uint8_t*)entries[i].name;
        const size_t name_len = strlen(entries[i].name);
        const size_t next_meta = meta + alignUp(0x20u + name_len, 4u);
        data_offset = alignUp(data_offset, 0x10u);

        const uint32_t bucket =
            romfsNameHash(0u, name, name_len) % (uint32_t)file_hash_count;
        const uint32_t previous =
            readLe32(image + file_hash_at + 4u * bucket);
        writeLe32(image + file_hash_at + 4u * bucket, (uint32_t)meta);

        uint8_t* record = image + file_meta_at + meta;
        writeLe32(record + 0x00u, 0u);
        writeLe32(record + 0x04u,
                  (i + 1u < count) ? (uint32_t)next_meta : ROMFS_NONE);
        writeLe64(record + 0x08u, data_offset);
        writeLe64(record + 0x10u, entries[i].size);
        writeLe32(record + 0x18u, previous);
        writeLe32(record + 0x1Cu, (uint32_t)name_len);
        memcpy(record + 0x20u, name, name_len);
        if (entries[i].size > 0u && entries[i].data) {
            memcpy(image + data_at + data_offset, entries[i].data,
                   entries[i].size);
        }
        data_offset += entries[i].size;
        meta = next_meta;
    }

    *out = image;
    *out_size = total;
    return true;
}

static bool makePfsSection(const uint8_t* pfs, size_t pfs_size,
                           NcaSection* section, char* err, size_t err_cap) {
    const size_t blocks = (pfs_size + PFS_BLOCK - 1u) / PFS_BLOCK;
    const size_t table_size = 32u * blocks;
    const size_t body_at = alignUp(table_size, 0x200u);
    const size_t total_size = alignUp(body_at + pfs_size, 0x200u);
    uint8_t* payload = (uint8_t*)calloc(1u, total_size);
    if (!payload) {
        setError(err, err_cap, "out of memory for PFS section");
        return false;
    }
    for (size_t block = 0; block < blocks; block++) {
        const size_t start = block * PFS_BLOCK;
        size_t end = start + PFS_BLOCK;
        if (end > pfs_size) {
            end = pfs_size;
        }
        sha256_oneshot(pfs + start, end - start, payload + 32u * block);
    }
    memcpy(payload + body_at, pfs, pfs_size);

    memset(section->fs_header, 0, sizeof(section->fs_header));
    section->fs_header[0] = 2u;
    section->fs_header[2] = 1u; /* PFS0 */
    section->fs_header[3] = 2u; /* SHA-256 block table */
    section->fs_header[4] = 1u; /* plain */
    sha256_oneshot(payload, table_size, section->fs_header + 0x08u);
    writeLe32(section->fs_header + 0x28u, PFS_BLOCK);
    writeLe32(section->fs_header + 0x2Cu, 2u);
    writeLe64(section->fs_header + 0x30u, 0u);
    writeLe64(section->fs_header + 0x38u, table_size);
    writeLe64(section->fs_header + 0x40u, body_at);
    writeLe64(section->fs_header + 0x48u, pfs_size);
    section->payload = payload;
    section->payload_size = total_size;
    return true;
}

static bool makeIvfcSection(const uint8_t* romfs, size_t romfs_size,
                            NcaSection* section, char* err, size_t err_cap) {
    size_t level_size[IVFC_LEVELS];
    size_t level_offset[IVFC_LEVELS];
    level_size[IVFC_LEVELS - 1u] = romfs_size;
    for (int i = (int)IVFC_LEVELS - 2; i >= 0; i--) {
        level_size[i] =
            32u * ((level_size[i + 1] + IVFC_BLOCK - 1u) / IVFC_BLOCK);
    }
    size_t at = 0;
    for (size_t i = 0; i < IVFC_LEVELS; i++) {
        level_offset[i] = at;
        at = alignUp(at + level_size[i], IVFC_BLOCK);
    }

    uint8_t* data = (uint8_t*)calloc(1u, at);
    if (!data) {
        setError(err, err_cap, "out of memory for IVFC section");
        return false;
    }
    memcpy(data + level_offset[IVFC_LEVELS - 1u], romfs, romfs_size);
    for (int i = (int)IVFC_LEVELS - 1; i > 0; i--) {
        for (size_t offset = 0; offset < level_size[i];
             offset += IVFC_BLOCK) {
            uint8_t digest[32];
            sha256_oneshot(data + level_offset[i] + offset, IVFC_BLOCK,
                           digest);
            memcpy(data + level_offset[i - 1] + (offset / IVFC_BLOCK) * 32u,
                   digest, sizeof(digest));
        }
    }

    memset(section->fs_header, 0, sizeof(section->fs_header));
    section->fs_header[0] = 2u;
    section->fs_header[2] = 0u; /* RomFS */
    section->fs_header[3] = 3u; /* IVFC hash tree */
    section->fs_header[4] = 1u; /* plain */
    memcpy(section->fs_header + 0x08u, "IVFC", 4u);
    writeLe32(section->fs_header + 0x0Cu, 0x20000u);
    writeLe32(section->fs_header + 0x10u, 0x20u);
    writeLe32(section->fs_header + 0x14u, IVFC_LEVELS + 1u);
    for (size_t i = 0; i < IVFC_LEVELS; i++) {
        const size_t entry = 0x18u + 0x18u * i;
        writeLe64(section->fs_header + entry, level_offset[i]);
        writeLe64(section->fs_header + entry + 0x08u, level_size[i]);
        writeLe32(section->fs_header + entry + 0x10u, 14u);
    }
    sha256_oneshot(data, IVFC_BLOCK, section->fs_header + 0xC8u);
    section->payload = data;
    section->payload_size = at;
    return true;
}

static bool buildNca(uint8_t nca_type, uint64_t title_id,
                     const NcaSection* sections, size_t section_count,
                     uint8_t** out, size_t* out_size, char* err,
                     size_t err_cap) {
    if (!out || !out_size || section_count == 0u || section_count > 4u) {
        setError(err, err_cap, "invalid NCA section count");
        return false;
    }
    size_t total = 0xC00u;
    for (size_t i = 0; i < section_count; i++) {
        if ((sections[i].payload_size % 0x200u) != 0u) {
            setError(err, err_cap, "NCA section payload is not 0x200-aligned");
            return false;
        }
        total += sections[i].payload_size;
    }

    uint8_t* nca = (uint8_t*)calloc(1u, total);
    if (!nca) {
        setError(err, err_cap, "out of memory for NCA");
        return false;
    }

    size_t at = 0xC00u;
    for (size_t i = 0; i < section_count; i++) {
        const uint32_t start_block = (uint32_t)(at / 0x200u);
        memcpy(nca + at, sections[i].payload, sections[i].payload_size);
        at += sections[i].payload_size;
        const uint32_t end_block = (uint32_t)(at / 0x200u);
        writeLe32(nca + 0x240u + 16u * i, start_block);
        writeLe32(nca + 0x240u + 16u * i + 4u, end_block);
        memcpy(nca + 0x400u + 0x200u * i, sections[i].fs_header, 0x200u);
        sha256_oneshot(sections[i].fs_header, 0x200u,
                       nca + 0x280u + 0x20u * i);
    }

    memcpy(nca + 0x200u, "NCA3", 4u);
    nca[0x205u] = nca_type;
    nca[0x206u] = 1u; /* key_generation_old = 1, matching the SeedSwap path */
    writeLe64(nca + 0x208u, total);
    writeLe64(nca + 0x210u, title_id);
    writeLe32(nca + 0x21Cu, SDK_VERSION);

    *out = nca;
    *out_size = total;
    return true;
}

/* Writes the FS code-info mark into the first 0x200 bytes of the Program NCA.
 * The bound hash covers the already-final header body at 0x200..0x3ff.
 * Returns false when the donor code-info is unsigned or does not fit. */
static bool markProgramHeader(uint8_t* nca, size_t nca_size,
                              const uint8_t* code_info) {
    if (!nca || nca_size < 0x400u || !code_info ||
        code_info[NCA_CODE_INFO_SIGNED_OFFSET] != 1u) {
        return false;
    }
    size_t signature_size = NCA_MARK_MIN_SIGNATURE_BYTES;
    for (size_t i = NCA_MARK_MIN_SIGNATURE_BYTES;
         i < NCA_MARK_MAX_SIGNATURE_BYTES; i++) {
        if (code_info[i] != 0u) {
            signature_size = NCA_MARK_MAX_SIGNATURE_BYTES;
            break;
        }
    }
    const size_t place = NCA_MARK_HEADER_AREA - signature_size;
    if (place + signature_size > NCA_MARK_LIMIT) {
        return false;
    }
    memset(nca, 0, place);
    memcpy(nca + place, code_info, signature_size);
    memcpy(nca, NCA_MARK_MAGIC, NCA_MARK_MAGIC_BYTES);
    writeLe32(nca + NCA_MARK_PLACE_OFFSET, (uint32_t)place);
    writeLe32(nca + NCA_MARK_SIZE_OFFSET, (uint32_t)signature_size);
    memcpy(nca + NCA_MARK_HASH_OFFSET,
           code_info + NCA_CODE_INFO_HASH_OFFSET, 0x20u);
    uint8_t bound[32];
    sha256_oneshot(nca + NCA_MARK_BODY_OFFSET, NCA_MARK_BODY_BYTES, bound);
    memcpy(nca + NCA_MARK_BOUND_OFFSET, bound, sizeof(bound));
    return true;
}

static void trimAscii(const char* text, const char** out, size_t* out_len) {
    const char* start = text;
    while (*start == ' ' || *start == '\t' || *start == '\r' ||
           *start == '\n') {
        start++;
    }
    size_t length = strlen(start);
    while (length > 0u &&
           (start[length - 1u] == ' ' || start[length - 1u] == '\t' ||
            start[length - 1u] == '\r' || start[length - 1u] == '\n')) {
        length--;
    }
    *out = start;
    *out_len = length;
}

static bool buildNacp(uint64_t title_id, const char* name, const char* author,
                      const char* version, bool needs_user,
                      uint8_t out[NACP_BYTES],
                      char* err, size_t err_cap) {
    const char* name_ptr = NULL;
    const char* author_ptr = NULL;
    const char* version_ptr = NULL;
    size_t name_len = 0;
    size_t author_len = 0;
    size_t version_len = 0;
    if (!name || !author || !version) {
        setError(err, err_cap, "missing NACP fields");
        return false;
    }
    trimAscii(name, &name_ptr, &name_len);
    trimAscii(author, &author_ptr, &author_len);
    trimAscii(version, &version_ptr, &version_len);
    if (name_len == 0u || name_len > 0x1FFu) {
        setError(err, err_cap, "title name must be 1..511 bytes");
        return false;
    }
    if (author_len == 0u || author_len > 0xFFu) {
        setError(err, err_cap, "author must be 1..255 bytes");
        return false;
    }
    if (version_len == 0u || version_len > 0x0Fu) {
        setError(err, err_cap, "version must be 1..15 bytes");
        return false;
    }

    memset(out, 0, NACP_BYTES);
    for (unsigned i = 0; i < 16u; i++) {
        const size_t base = 0x300u * i;
        memcpy(out + base, name_ptr, name_len);
        memcpy(out + base + 0x200u, author_ptr, author_len);
    }
    /* StartupUserAccount: Required or None. With None, HOME asks nothing but
     * the program gets no preselected user. */
    out[0x3025u] = needs_user ? 1u : 0u;
    writeLe32(out + 0x302Cu, 1u); /* SupportedLanguageFlag: American English */
    out[0x3035u] = 2u; /* VideoCapture: On */
    writeLe64(out + 0x3038u, title_id);
    memcpy(out + 0x3060u, version_ptr, version_len);
    /* DLC base id; stays inside the tile's 0x2000 slot (stride 0x2000). */
    writeLe64(out + 0x3070u, title_id + 0x1000u);
    writeLe64(out + 0x3078u, title_id);
    writeLe64(out + 0x3080u, 0x100000u);
    writeLe64(out + 0x3088u, 0x100000u);
    writeLe64(out + 0x3168u, 0x400000u);
    out[0x3214u] = 3u;
    out[0x3217u] = 1u;
    return true;
}

static void buildCnmt(uint64_t title_id, const uint8_t program_digest[32],
                      uint64_t program_size, const uint8_t control_digest[32],
                      uint64_t control_size, uint8_t out[0xC0]) {
    memset(out, 0, 0xC0u);
    writeLe64(out + 0x00u, title_id);
    writeLe32(out + 0x08u, 0u);
    out[0x0Cu] = 0x80u; /* Application */
    /* ContentMetaPlatform: 0 is the NX layout, 1 marks Switch 2 content.
     * SeedSwap writes the same byte (1 for 0x04 titles) into the stored
     * NcmContentMetaHeader; leaving 0 makes the title look like NX content
     * to NCM/NS. */
    out[0x0Du] = 1u;
    writeLe16(out + 0x0Eu, 0x10u);
    writeLe16(out + 0x10u, 2u);
    writeLe64(out + 0x20u, title_id | 0x800u);

    const uint8_t* digests[2] = {program_digest, control_digest};
    const uint64_t sizes[2] = {program_size, control_size};
    const uint8_t types[2] = {1u, 3u}; /* Program, Control */
    for (size_t i = 0; i < 2u; i++) {
        const size_t at = 0x30u + 0x38u * i;
        memcpy(out + at, digests[i], 32u);
        memcpy(out + at + 0x20u, digests[i], 16u);
        writeLe32(out + at + 0x30u, (uint32_t)(sizes[i] & 0xFFFFFFFFu));
        out[at + 0x34u] = (uint8_t)((sizes[i] >> 32) & 0xFFu);
        out[at + 0x35u] = (uint8_t)((sizes[i] >> 40) & 0xFFu);
        out[at + 0x36u] = types[i];
    }
}

bool ncaBuildTitleSet(const NcaTitleInput* input, NcaTitleSet* out, char* err,
                      size_t err_cap) {
    if (!input || !out || !input->main_nso || input->main_nso_len == 0u ||
        !input->donor_npdm || input->donor_npdm_len == 0u ||
        !input->donor_code_info ||
        input->donor_code_info_len != NCA_CODE_INFO_BYTES ||
        input->donor_code_info[NCA_CODE_INFO_SIGNED_OFFSET] != 1u ||
        !input->name || !input->author || !input->version) {
        setError(err, err_cap, "invalid title input or unsigned donor code_info");
        return false;
    }
    memset(out, 0, sizeof(*out));

    uint8_t* npdm = NULL;
    uint8_t* exefs = NULL;
    uint8_t* placeholder_romfs = NULL;
    uint8_t* control_romfs = NULL;
    uint8_t* meta_pfs = NULL;
    uint8_t* nacp = NULL;
    const uint8_t* icon = input->icon_jpeg;
    size_t icon_size = input->icon_jpeg_len;
    if (!icon || !nroValidateIconJpeg(icon, icon_size)) {
        icon = default_icon_jpeg;
        icon_size = default_icon_jpeg_len;
    }

    NcaSection program_sections[2];
    NcaSection control_section;
    NcaSection meta_section;
    memset(program_sections, 0, sizeof(program_sections));
    memset(&control_section, 0, sizeof(control_section));
    memset(&meta_section, 0, sizeof(meta_section));

    size_t npdm_size = 0;
    npdm = (uint8_t*)malloc(input->donor_npdm_len);
    if (!npdm ||
        !npdmPatchProgramId(input->donor_npdm, input->donor_npdm_len,
                            input->title_id, npdm, input->donor_npdm_len,
                            &npdm_size)) {
        setError(err, err_cap,
                 "donor NPDM does not allow title id 0x%016llx",
                 (unsigned long long)input->title_id);
        goto fail;
    }

    /* Program NCA: ExeFS PFS0 (main, main.npdm) plus a placeholder RomFS. */
    {
        const MemEntry entries[2] = {
            {"main", input->main_nso, input->main_nso_len},
            {"main.npdm", npdm, npdm_size},
        };
        size_t exefs_size = 0;
        if (!buildPfs0(entries, 2u, &exefs, &exefs_size, err, err_cap)) {
            goto fail;
        }
        free(npdm);
        npdm = NULL;
        if (!makePfsSection(exefs, exefs_size, &program_sections[0], err,
                            err_cap)) {
            goto fail;
        }
        free(exefs);
        exefs = NULL;
        static const char placeholder_text[] =
            "Switch 2 homebrew title placeholder\n";
        const MemEntry placeholder[1] = {
            {"custom_nsp.txt", (const uint8_t*)placeholder_text,
             sizeof(placeholder_text) - 1u},
        };
        size_t placeholder_size = 0;
        if (!buildSmallRomfs(placeholder, 1u, &placeholder_romfs,
                             &placeholder_size, err, err_cap)) {
            goto fail;
        }
        if (!makeIvfcSection(placeholder_romfs, placeholder_size,
                             &program_sections[1], err, err_cap)) {
            goto fail;
        }
        free(placeholder_romfs);
        placeholder_romfs = NULL;
        if (!buildNca(NCA_TYPE_PROGRAM, input->title_id, program_sections, 2u,
                      &out->nca[NCA_INDEX_PROGRAM],
                      &out->nca_size[NCA_INDEX_PROGRAM], err, err_cap)) {
            goto fail;
        }
        if (!markProgramHeader(out->nca[NCA_INDEX_PROGRAM],
                               out->nca_size[NCA_INDEX_PROGRAM],
                               input->donor_code_info)) {
            setError(err, err_cap, "cannot mark Program NCA header");
            goto fail;
        }
        for (size_t i = 0; i < 2u; i++) {
            free(program_sections[i].payload);
            program_sections[i].payload = NULL;
        }
    }

    /* Control NCA: RomFS with control.nacp and icon_AmericanEnglish.dat. */
    {
        nacp = (uint8_t*)malloc(NACP_BYTES);
        if (!nacp ||
            !buildNacp(input->title_id, input->name, input->author,
                       input->version, input->needs_user, nacp, err, err_cap)) {
            goto fail;
        }
        const MemEntry entries[2] = {
            {"control.nacp", nacp, NACP_BYTES},
            {"icon_AmericanEnglish.dat", icon, icon_size},
        };
        size_t romfs_size = 0;
        if (!buildSmallRomfs(entries, 2u, &control_romfs, &romfs_size, err,
                             err_cap)) {
            goto fail;
        }
        free(nacp);
        nacp = NULL;
        if (!makeIvfcSection(control_romfs, romfs_size, &control_section, err,
                             err_cap)) {
            goto fail;
        }
        free(control_romfs);
        control_romfs = NULL;
        if (!buildNca(NCA_TYPE_CONTROL, input->title_id, &control_section, 1u,
                      &out->nca[NCA_INDEX_CONTROL],
                      &out->nca_size[NCA_INDEX_CONTROL], err, err_cap)) {
            goto fail;
        }
        free(control_section.payload);
        control_section.payload = NULL;
    }

    for (size_t i = 0; i < NCA_COUNT; i++) {
        sha256_oneshot(out->nca[i], out->nca_size[i], out->digest[i]);
        memcpy(out->content_id[i], out->digest[i], 16u);
    }

    /* Meta NCA: CNMT packaged in PFS0 and wrapped in a plaintext NCA. */
    {
        buildCnmt(input->title_id, out->digest[NCA_INDEX_PROGRAM],
                  out->nca_size[NCA_INDEX_PROGRAM],
                  out->digest[NCA_INDEX_CONTROL],
                  out->nca_size[NCA_INDEX_CONTROL], out->cnmt);
        char cnmt_name[64];
        snprintf(cnmt_name, sizeof(cnmt_name), "Application_%016llx.cnmt",
                 (unsigned long long)input->title_id);
        const MemEntry entries[1] = {
            {cnmt_name, out->cnmt, sizeof(out->cnmt)},
        };
        size_t meta_pfs_size = 0;
        if (!buildPfs0(entries, 1u, &meta_pfs, &meta_pfs_size, err, err_cap)) {
            goto fail;
        }
        if (!makePfsSection(meta_pfs, meta_pfs_size, &meta_section, err,
                            err_cap)) {
            goto fail;
        }
        free(meta_pfs);
        meta_pfs = NULL;
        if (!buildNca(NCA_TYPE_META, input->title_id, &meta_section, 1u,
                      &out->nca[NCA_INDEX_META],
                      &out->nca_size[NCA_INDEX_META], err, err_cap)) {
            goto fail;
        }
        free(meta_section.payload);
        meta_section.payload = NULL;
        sha256_oneshot(out->nca[NCA_INDEX_META],
                       out->nca_size[NCA_INDEX_META],
                       out->digest[NCA_INDEX_META]);
        memcpy(out->content_id[NCA_INDEX_META],
               out->digest[NCA_INDEX_META], 16u);
    }

    free(npdm);
    free(exefs);
    free(placeholder_romfs);
    free(control_romfs);
    free(meta_pfs);
    free(nacp);
    for (size_t i = 0; i < 2u; i++) {
        free(program_sections[i].payload);
    }
    free(control_section.payload);
    free(meta_section.payload);
    return true;

fail:
    free(npdm);
    free(exefs);
    free(placeholder_romfs);
    free(control_romfs);
    free(meta_pfs);
    free(nacp);
    for (size_t i = 0; i < 2u; i++) {
        free(program_sections[i].payload);
    }
    free(control_section.payload);
    free(meta_section.payload);
    ncaTitleSetFree(out);
    return false;
}

void ncaTitleSetFree(NcaTitleSet* set) {
    if (!set) {
        return;
    }
    for (size_t i = 0; i < NCA_COUNT; i++) {
        free(set->nca[i]);
        set->nca[i] = NULL;
        set->nca_size[i] = 0;
    }
}

/* Fixed bytes of the 0x60-byte install meta. Only the content ids and sizes
 * vary per title; build and signature verification share this template so the
 * stored layout cannot drift between them. */
static void buildInstallMetaTemplate(uint8_t out[NCA_INSTALL_META_BYTES],
                                     uint64_t title_id) {
    memset(out, 0, NCA_INSTALL_META_BYTES);
    writeLe16(out + 0x00u, 0x10u); /* extended_header_size */
    writeLe16(out + 0x02u, (uint16_t)NCA_COUNT); /* Meta, Program, Control */
    writeLe16(out + 0x04u, 0u); /* content_meta_count */
    out[0x06u] = 0u; /* attributes */
    out[0x07u] = 1u; /* platform: Switch 2 */
    writeLe64(out + 0x08u, title_id | 0x800u); /* patch_id */
    /* Required system/application versions at 0x10..0x17 stay zero. */
    out[0x18u + 0x16u] = 0u; /* Meta content */
    out[0x30u + 0x16u] = 1u; /* Program content */
    out[0x48u + 0x16u] = 3u; /* Control content */
}

static bool installMetaByteIsContentField(size_t at) {
    for (size_t i = 0; i < NCA_COUNT; i++) {
        const size_t base = 0x18u + 0x18u * i;
        if ((at >= base && at < base + 0x10u) ||
            (at >= base + 0x10u && at < base + 0x15u)) {
            return true;
        }
    }
    return false;
}

bool ncaBuildInstallMeta(const NcaTitleSet* set,
                         uint8_t out[NCA_INSTALL_META_BYTES]) {
    if (!set || !out || set->nca_size[NCA_INDEX_PROGRAM] == 0u ||
        set->nca_size[NCA_INDEX_CONTROL] == 0u ||
        set->nca_size[NCA_INDEX_META] == 0u) {
        return false;
    }
    buildInstallMetaTemplate(out, readLe64(set->cnmt + 0x00u));

    /* The self meta content comes first, followed by the CNMT contents. */
    writeContentInfo(out + 0x18u, set->content_id[NCA_INDEX_META],
                     set->nca_size[NCA_INDEX_META], 0u);
    writeContentInfo(out + 0x30u, set->content_id[NCA_INDEX_PROGRAM],
                     set->nca_size[NCA_INDEX_PROGRAM], 1u);
    writeContentInfo(out + 0x48u, set->content_id[NCA_INDEX_CONTROL],
                     set->nca_size[NCA_INDEX_CONTROL], 3u);
    return true;
}

bool ncaVerifyStoredInstallMeta(uint64_t title_id, uint32_t version,
                                uint64_t id_min, uint64_t id_max,
                                const uint8_t* data, size_t size,
                                uint8_t out_content_id[NCA_COUNT][16]) {
    if (!data || !out_content_id || version != 0u ||
        title_id < id_min || title_id >= id_max ||
        size != NCA_INSTALL_META_BYTES) {
        return false;
    }
    uint8_t expected[NCA_INSTALL_META_BYTES];
    buildInstallMetaTemplate(expected, title_id);
    for (size_t at = 0; at < NCA_INSTALL_META_BYTES; at++) {
        if (!installMetaByteIsContentField(at) && data[at] != expected[at]) {
            return false;
        }
    }
    memcpy(out_content_id[NCA_INDEX_META], data + 0x18u, 16u);
    memcpy(out_content_id[NCA_INDEX_PROGRAM], data + 0x30u, 16u);
    memcpy(out_content_id[NCA_INDEX_CONTROL], data + 0x48u, 16u);
    return true;
}
