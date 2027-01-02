#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "mounter/default_icon.h"
#include "mounter/donor.h"
#include "mounter/fs_patch_code.h"
#include "mounter/nca.h"
#include "mounter/npdm.h"
#include "mounter/nro.h"
#include "mounter/nso.h"
#include "mounter/ticket.h"
#include "shared/nca_mark.h"
#include "shared/sha256.h"
#include "shared/title_files.h"
#include "shared/title_id.h"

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

static uint16_t readLe16(const uint8_t* p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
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

static void testSha256(void) {
    uint8_t digest[32];
    sha256_oneshot("abc", 3u, digest);
    static const uint8_t expected[32] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
        0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
        0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad,
    };
    assert(memcmp(digest, expected, 32u) == 0);
    sha256_oneshot("", 0u, digest);
    assert(digest[0] == 0xe3u && digest[31] == 0x55u);
    printf("[PASS] sha256\n");
}

static void testNaming(void) {
    char hex[17];
    titleIdFormat(TITLE_ID_FROM_INDEX(3u), hex);
    assert(strcmp(hex, "0400f00000006000") == 0);
    uint64_t parsed = 0;
    assert(titleIdParse16("0400F00000006000", 16u, &parsed));
    assert(parsed == TITLE_ID_FROM_INDEX(3u));
    assert(titleIdEditionProgram(0x0100f2c0115b6000ull, 1u) ==
           0x0400f2c0115b6001ull);
    assert(titleIdEditionProgram(0x0100f2c0115b6000ull, 0u) == 0u);
    assert(titleIdEditionProgram(0x0100f2c0115b6000ull, 0x10u) == 0u);
    assert(titleIdEditionProgram(0x0400c3f00006e000ull, 1u) == 0u);

    assert(titlePathIsNro("app.nro"));
    assert(titlePathIsNro("APP.NRO"));
    assert(!titlePathIsNro("app.nso"));
    assert(!titlePathIsNro("nro"));
    assert(titlePathIsNso("app.nso"));
    assert(titlePathIsNso("APP.NSO"));
    assert(!titlePathIsNso("app.nro"));
    assert(titlePathEquals("/switch/App.NRO", "/SWITCH/app.nro"));
    assert(!titlePathEquals("/switch/a.nro", "/switch/b.nro"));

    char stem[NRO_TITLE_PATH_MAX];
    assert(titlePathStem("/switch/webfile/WebFile.NRO", stem));
    assert(strcmp(stem, "WebFile") == 0);
    assert(titlePathStem("/switch/plain", stem));
    assert(strcmp(stem, "plain") == 0);

    char fs_path[NRO_TITLE_FS_PATH_MAX];
    assert(titlePathToFs("/switch/webfile/webfile.nro", fs_path,
                         sizeof(fs_path)));
    assert(strcmp(fs_path, "sdmc:/switch/webfile/webfile.nro") == 0);
    printf("[PASS] naming\n");
}

static bool writeFileAt(const char* path, const uint8_t* data, size_t size) {
    FILE* file = fopen(path, "wb");
    if (!file) {
        return false;
    }
    const bool ok = fwrite(data, 1u, size, file) == size;
    fclose(file);
    return ok;
}

static void makeNro(uint8_t* buffer, size_t buffer_size, uint64_t image_size,
                    const char* name, const char* author,
                    const char* version, const uint8_t* icon,
                    size_t icon_size) {
    memset(buffer, 0, buffer_size);
    writeLe32(buffer + 0x00u, 0x14000020u);
    memcpy(buffer + 0x10u, "NRO0", 4u);
    writeLe32(buffer + 0x18u, (uint32_t)image_size);

    const size_t asset = (size_t)image_size;
    memcpy(buffer + asset, "ASET", 4u);
    writeLe32(buffer + asset + 4u, 0u);
    const uint64_t icon_offset = 0x38u;
    const uint64_t nacp_offset = 0x40u;
    writeLe64(buffer + asset + 0x08u, icon_offset);
    writeLe64(buffer + asset + 0x10u, icon_size);
    writeLe64(buffer + asset + 0x18u, nacp_offset);
    writeLe64(buffer + asset + 0x20u, 0x4000u);
    if (icon && icon_size > 0u) {
        memcpy(buffer + asset + icon_offset, icon, icon_size);
    }
    uint8_t* nacp = buffer + asset + nacp_offset;
    if (name) {
        for (unsigned i = 0; i < 16u; i++) {
            memcpy(nacp + 0x300u * i, name, strlen(name));
        }
    }
    if (author) {
        for (unsigned i = 0; i < 16u; i++) {
            memcpy(nacp + 0x300u * i + 0x200u, author, strlen(author));
        }
    }
    if (version) {
        memcpy(nacp + 0x3060u, version, strlen(version));
    }
}

static void testNsoRead(const char* dir) {
    uint8_t image[0x1100];
    memset(image, 0, sizeof(image));
    memcpy(image, "NSO0", 4u);
    writeLe32(image + 0x10u, 0x100u); /* text file offset */
    writeLe32(image + 0x60u, 0x1000u); /* text file size */

    char path[1024];
    snprintf(path, sizeof(path), "%s/app.nso", dir);
    assert(writeFileAt(path, image, sizeof(image)));
    uint8_t* read = NULL;
    size_t read_size = 0;
    assert(nsoReadFile(path, &read, &read_size));
    assert(read_size == sizeof(image));
    assert(memcmp(read, image, sizeof(image)) == 0);
    free(read);

    /* NRO bytes under a .nso name are rejected before mounting. */
    image[0] = 'N';
    image[1] = 'R';
    assert(writeFileAt(path, image, sizeof(image)));
    read = NULL;
    read_size = 0;
    assert(!nsoReadFile(path, &read, &read_size));
    assert(read == NULL && read_size == 0u);

    /* A segment that extends past the file is rejected. */
    memcpy(image, "NSO0", 4u);
    writeLe32(image + 0x60u, 0x10000u);
    assert(writeFileAt(path, image, sizeof(image)));
    assert(!nsoReadFile(path, &read, &read_size));
    remove(path);
    printf("[PASS] nso read\n");
}

static void testNroParser(const char* dir) {
    uint8_t icon[] = {0xFF, 0xD8, 0x11, 0x22, 0x33, 0xFF, 0xD9};
    uint8_t image[0x1000 + 0x38 + 0x40 + 0x4000];
    makeNro(image, sizeof(image), 0x1000u, "Test NRO", "Unit Author",
            "2.3.4", icon, sizeof(icon));

    char path[512];
    snprintf(path, sizeof(path), "%s/test.nro", dir);
    assert(writeFileAt(path, image, sizeof(image)));

    uint8_t icon_out[0x20000];
    NroMeta meta;
    assert(nroReadFile(path, &meta, icon_out, sizeof(icon_out)));
    assert(meta.has_name && strcmp(meta.name, "Test NRO") == 0);
    assert(strcmp(meta.author, "Unit Author") == 0);
    assert(strcmp(meta.version, "2.3.4") == 0);
    assert(meta.has_icon && meta.icon_size == sizeof(icon));
    assert(memcmp(icon_out, icon, sizeof(icon)) == 0);
    assert(meta.image_size == 0x1000u);

    /* No ASET section: metadata still parses with fallback author/version. */
    uint8_t plain[0x1000];
    memset(plain, 0, sizeof(plain));
    memcpy(plain + 0x10u, "NRO0", 4u);
    writeLe32(plain + 0x18u, 0x1000u);
    snprintf(path, sizeof(path), "%s/plain.nro", dir);
    assert(writeFileAt(path, plain, sizeof(plain)));
    assert(nroReadFile(path, &meta, icon_out, sizeof(icon_out)));
    assert(!meta.has_name && !meta.has_icon);
    assert(strcmp(meta.author, "Homebrew") == 0);
    assert(strcmp(meta.version, "1.0.0") == 0);

    /* Bad magic is refused. */
    plain[0x10u] = 'X';
    snprintf(path, sizeof(path), "%s/bad.nro", dir);
    assert(writeFileAt(path, plain, sizeof(plain)));
    assert(!nroReadFile(path, &meta, icon_out, sizeof(icon_out)));

    assert(nroValidateIconJpeg(default_icon_jpeg, default_icon_jpeg_len));
    static const uint8_t notJpeg[8] = {0xFF, 0xD8, 0, 0, 0, 0, 0xFF, 0xD9};
    assert(!nroValidateIconJpeg(notJpeg, sizeof(notJpeg)));
    printf("[PASS] nro parser\n");
}

static void putService(uint8_t* sac, size_t* at, const char* name,
                       bool server) {
    const size_t length = strlen(name);
    assert(length >= 1u && length <= 8u);
    sac[(*at)++] =
        (uint8_t)(((length - 1u) & 0x7u) | (server ? 0x80u : 0u));
    memcpy(sac + *at, name, length);
    *at += length;
}

static size_t buildSyntheticNpdmLayout(uint8_t* data, size_t cap,
                                       uint32_t acid_body_offset,
                                       uint32_t acid_size,
                                       uint32_t aci_offset,
                                       uint64_t host_program_id,
                                       uint64_t pid_min, uint64_t pid_max,
                                       uint32_t memory_region,
                                       bool with_fsp_srv,
                                       const char* ro_service) {
    memset(data, 0, cap);
    memcpy(data, "META", 4u);
    const uint32_t acid_offset = 0x80u;
    const uint32_t aci_size = 0x200u;
    assert(acid_offset + acid_size <= aci_offset);
    assert(aci_offset + aci_size <= cap);
    writeLe32(data + 0x70u, aci_offset);
    writeLe32(data + 0x74u, aci_size);
    writeLe32(data + 0x78u, acid_offset);
    writeLe32(data + 0x7Cu, acid_size);

    memcpy(data + acid_offset + acid_body_offset, "ACID", 4u);
    writeLe32(data + acid_offset + acid_body_offset + 0x0Cu,
              (memory_region & 0xFu) << 2 | 1u);
    writeLe64(data + acid_offset + acid_body_offset + 0x10u, pid_min);
    writeLe64(data + acid_offset + acid_body_offset + 0x18u, pid_max);

    memcpy(data + aci_offset, "ACI0", 4u);
    writeLe64(data + aci_offset + 0x10u, host_program_id);
    uint8_t* sac = data + aci_offset + 0x60u;
    size_t sac_size = 0;
    if (with_fsp_srv) {
        putService(sac, &sac_size, "fsp-srv", false);
    }
    if (ro_service) {
        putService(sac, &sac_size, ro_service, false);
    }
    /* Host entry: must not count as client access. */
    putService(sac, &sac_size, "ro:dmnt", true);
    writeLe32(data + aci_offset + 0x20u, 0x40u);
    writeLe32(data + aci_offset + 0x24u, 0x1Cu);
    writeLe32(data + aci_offset + 0x28u, 0x60u);
    writeLe32(data + aci_offset + 0x2Cu, (uint32_t)sac_size);
    return aci_offset + aci_size;
}

static size_t buildSyntheticNpdm(uint8_t* data, size_t cap,
                                 uint64_t host_program_id, uint64_t pid_min,
                                 uint64_t pid_max, uint32_t memory_region,
                                 bool with_fsp_srv, const char* ro_service) {
    return buildSyntheticNpdmLayout(data, cap, 0x300u, 0x340u, 0x400u,
                                    host_program_id, pid_min, pid_max,
                                    memory_region, with_fsp_srv, ro_service);
}

static void testNpdm(void) {
    uint8_t npdm[0x600];
    const uint64_t host = 0x0400E00000100000ull;
    const uint64_t low = 0x0400000000010000ull;
    const uint64_t high = 0x04FFFFFFFFFFF000ull;
    const size_t size =
        buildSyntheticNpdm(npdm, sizeof(npdm), host, low, high, 0u, true,
                           "ldr:ro");
    NpdmInfo info;
    assert(npdmInspect(npdm, size, &info));
    assert(info.host_program_id == host);
    assert(info.program_id_min == low && info.program_id_max == high);
    assert(info.memory_region == 0u);
    assert(info.is_switch2_layout);
    assert(info.has_fsp_srv && info.has_ro_service);
    assert(npdmIsDonorApplication(&info));

    /* A Switch 1 NPDM parses but cannot serve as a Switch 2 donor. */
    uint8_t npdm_s1[0x600];
    size_t s1_size = buildSyntheticNpdmLayout(
        npdm_s1, sizeof(npdm_s1), 0x200u, 0x240u, 0x300u,
        0x0100E00000100000ull, 0x0100000000010000ull,
        0x01FFFFFFFFFFF000ull, 0u, true, NULL);
    NpdmInfo s1_info;
    assert(npdmInspect(npdm_s1, s1_size, &s1_info));
    assert(!s1_info.is_switch2_layout);
    assert(s1_info.memory_region == 0u && s1_info.has_fsp_srv);
    assert(!npdmIsDonorApplication(&s1_info));
    assert(npdmTitleIdInRange(&info, TITLE_ID_FROM_INDEX(0u)));

    uint8_t patched[sizeof(npdm)];
    size_t patched_size = 0;
    const uint64_t tid = TITLE_ID_FROM_INDEX(2u);
    assert(npdmPatchProgramId(npdm, size, tid, patched, sizeof(patched),
                              &patched_size));
    assert(patched_size == size);
    assert(readLe64(patched + info.aci0_offset + 0x10u) == tid);
    const size_t program_id_at = info.aci0_offset + 0x10u;
    assert(memcmp(patched, npdm, size) != 0 ||
           memcmp(patched + program_id_at, npdm + program_id_at, 8u) == 0);
    assert(memcmp(patched, npdm, program_id_at) == 0);
    assert(memcmp(patched + program_id_at + 8u,
                  npdm + program_id_at + 8u, size - program_id_at - 8u) == 0);

    assert(!npdmPatchProgramId(npdm, size, host, patched, sizeof(patched),
                               &patched_size));
    assert(!npdmPatchProgramId(npdm, size, high + 0x1000u, patched,
                               sizeof(patched), &patched_size));

    uint8_t variant[sizeof(npdm)];
    size_t variant_size =
        buildSyntheticNpdm(variant, sizeof(variant), host, low, high, 2u,
                           true, "ldr:ro");
    assert(npdmInspect(variant, variant_size, &info));
    assert(!npdmIsDonorApplication(&info));
    variant_size = buildSyntheticNpdm(variant, sizeof(variant), host, low,
                                      high, 0u, false, "ldr:ro");
    assert(npdmInspect(variant, variant_size, &info));
    assert(!npdmIsDonorApplication(&info));
    /* The NRO host uses ldr:ro only; a donor granting just ro:1 is not enough. */
    variant_size = buildSyntheticNpdm(variant, sizeof(variant), host, low,
                                      high, 0u, true, "ro:1");
    assert(npdmInspect(variant, variant_size, &info));
    assert(!info.has_ro_service);
    assert(npdmIsDonorApplication(&info));
    /* Pure NSO mounting does not require ldr:ro. */
    variant_size = buildSyntheticNpdm(variant, sizeof(variant), host, low,
                                      high, 0u, true, NULL);
    assert(npdmInspect(variant, variant_size, &info));
    assert(!info.has_ro_service);
    assert(npdmIsDonorApplication(&info));
    printf("[PASS] npdm\n");
}

typedef struct {
    char name[64];
    const uint8_t* data;
    size_t size;
} PfsEntry;

static void parsePfs0(const uint8_t* buffer, size_t length, PfsEntry* entries,
                      size_t max_entries, size_t* out_count) {
    assert(length >= 16u && memcmp(buffer, "PFS0", 4u) == 0);
    const uint32_t count = readLe32(buffer + 4u);
    const uint32_t names_size = readLe32(buffer + 8u);
    assert(count <= max_entries);
    const size_t header_size = 16u + 0x18u * count + names_size;
    assert(header_size <= length);
    const size_t strings_at = 16u + 0x18u * count;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t* record = buffer + 16u + 0x18u * i;
        const uint64_t data_offset = readLe64(record);
        const uint64_t data_size = readLe64(record + 8u);
        const uint32_t name_offset = readLe32(record + 16u);
        assert(name_offset < names_size);
        const uint32_t max_name = names_size - name_offset;
        const char* name = (const char*)(buffer + strings_at + name_offset);
        const size_t name_len = strnlen(name, max_name);
        assert(name_len < max_name);
        assert(data_offset <= length - header_size &&
               data_size <= length - header_size - data_offset);
        assert(strlen(name) < sizeof(entries[i].name));
        strcpy(entries[i].name, name);
        entries[i].data = buffer + header_size + data_offset;
        entries[i].size = (size_t)data_size;
    }
    *out_count = count;
}

static void verifyPfsSection(const uint8_t* payload, size_t payload_size,
                             const uint8_t fs_header[0x200], const char* what) {
    (void)what;
    assert(fs_header[0] == 2u && fs_header[2] == 1u &&
           fs_header[3] == 2u && fs_header[4] == 1u);
    const uint64_t table_size = readLe64(fs_header + 0x38u);
    const uint64_t body_at = readLe64(fs_header + 0x40u);
    const uint64_t pfs_size = readLe64(fs_header + 0x48u);
    assert(table_size <= body_at && body_at + pfs_size <= payload_size);
    const size_t blocks = (size_t)(pfs_size + 0xFFFFu) / 0x10000u;
    assert(table_size == blocks * 32u);
    uint8_t table_digest[32];
    sha256_oneshot(payload, (size_t)table_size, table_digest);
    assert(memcmp(table_digest, fs_header + 0x08u, 32u) == 0);
    for (size_t block = 0; block < blocks; block++) {
        const size_t start = block * 0x10000u;
        size_t end = start + 0x10000u;
        if (end > pfs_size) {
            end = (size_t)pfs_size;
        }
        uint8_t digest[32];
        sha256_oneshot(payload + body_at + start, end - start, digest);
        assert(memcmp(digest, payload + 32u * block, 32u) == 0);
    }
}

static void verifyIvfcSection(const uint8_t* payload, size_t payload_size,
                              const uint8_t fs_header[0x200]) {
    assert(fs_header[0] == 2u && fs_header[2] == 0u &&
           fs_header[3] == 3u && fs_header[4] == 1u);
    assert(memcmp(fs_header + 8u, "IVFC", 4u) == 0);
    uint64_t offsets[6];
    uint64_t sizes[6];
    for (size_t i = 0; i < 6u; i++) {
        const size_t at = 0x18u + 0x18u * i;
        offsets[i] = readLe64(fs_header + at);
        sizes[i] = readLe64(fs_header + at + 8u);
        assert(readLe32(fs_header + at + 16u) == 14u);
        assert(offsets[i] <= payload_size &&
               sizes[i] <= payload_size - offsets[i]);
    }
    uint8_t master[32];
    sha256_oneshot(payload, 0x4000u, master);
    assert(memcmp(master, fs_header + 0xC8u, 32u) == 0);
    for (size_t level = 5u; level > 0u; level--) {
        for (uint64_t offset = 0; offset < sizes[level];
             offset += 0x4000u) {
            assert(offsets[level] + offset + 0x4000u <= payload_size);
            uint8_t digest[32];
            sha256_oneshot(payload + offsets[level] + offset, 0x4000u,
                           digest);
            const uint64_t target =
                offsets[level - 1u] + (offset / 0x4000u) * 32u;
            assert(target + 32u <= payload_size);
            assert(memcmp(digest, payload + target, 32u) == 0);
        }
    }
}

typedef struct {
    const uint8_t* data;
    size_t size;
} FileView;

static void parseFlatRomfs(const uint8_t* romfs, size_t romfs_size,
                           const char* const* names, FileView* out,
                           size_t count) {
    assert(romfs_size >= 0x50u);
    const uint64_t dir_meta_at = readLe64(romfs + 0x18u);
    const uint64_t file_meta_at = readLe64(romfs + 0x38u);
    const uint64_t data_at = readLe64(romfs + 0x48u);
    assert(file_meta_at <= romfs_size && data_at <= romfs_size);
    uint32_t meta = readLe32(romfs + dir_meta_at + 0x0Cu);
    for (size_t index = 0; index < count; index++) {
        assert(meta != 0xFFFFFFFFu);
        const uint8_t* record = romfs + file_meta_at + meta;
        const uint64_t offset = readLe64(record + 0x08u);
        const uint64_t size = readLe64(record + 0x10u);
        const uint32_t name_len = readLe32(record + 0x1Cu);
        const char* name = (const char*)(record + 0x20u);
        assert(strlen(names[index]) == name_len &&
               memcmp(name, names[index], name_len) == 0);
        assert(offset <= romfs_size - data_at &&
               size <= romfs_size - data_at - offset);
        out[index].data = romfs + data_at + offset;
        out[index].size = (size_t)size;
        const uint32_t next = readLe32(record + 0x04u);
        meta = next;
    }
    assert(meta == 0xFFFFFFFFu);
}

static void makeCodeInfo(uint8_t info[NCA_CODE_INFO_BYTES],
                         bool rsa3072) {
    memset(info, 0, NCA_CODE_INFO_BYTES);
    for (size_t i = 0; i < NCA_CODE_INFO_BYTES; i++) {
        info[i] = (uint8_t)(i * 29u + 7u);
    }
    if (!rsa3072) {
        memset(info + NCA_MARK_MIN_SIGNATURE_BYTES, 0,
               NCA_MARK_MAX_SIGNATURE_BYTES -
                   NCA_MARK_MIN_SIGNATURE_BYTES);
    }
    info[NCA_CODE_INFO_SIGNED_OFFSET] = 1u;
}

static void verifyNcaHeader(const uint8_t* nca, size_t size,
                            uint8_t expected_type, uint64_t title_id,
                            size_t section_count, uint32_t* out_starts,
                            uint32_t* out_ends) {
    assert(size >= 0xC00u && (size % 0x200u) == 0u);
    assert(memcmp(nca + 0x200u, "NCA3", 4u) == 0);
    assert(nca[0x205u] == expected_type);
    assert(nca[0x206u] == 1u);
    assert(readLe64(nca + 0x208u) == size);
    assert(readLe64(nca + 0x210u) == title_id);
    assert(readLe32(nca + 0x21Cu) == 0x000C1100u);
    uint32_t previous_end = 0xC00u / 0x200u;
    for (size_t i = 0; i < section_count; i++) {
        const uint32_t start = readLe32(nca + 0x240u + 16u * i);
        const uint32_t end = readLe32(nca + 0x240u + 16u * i + 4u);
        assert(start == previous_end && end > start);
        assert((size_t)end * 0x200u <= size);
        const uint8_t* fs_header = nca + 0x400u + 0x200u * i;
        uint8_t digest[32];
        sha256_oneshot(fs_header, 0x200u, digest);
        assert(memcmp(digest, nca + 0x280u + 0x20u * i, 32u) == 0);
        previous_end = end;
        if (out_starts) {
            out_starts[i] = start;
        }
        if (out_ends) {
            out_ends[i] = end;
        }
    }
    assert((size_t)previous_end * 0x200u == size);
}

static void testNcaBuild(void) {
    uint8_t donor[0x600];
    const uint64_t host = 0x0400E00000100000ull;
    const size_t donor_size = buildSyntheticNpdm(
        donor, sizeof(donor), host, 0x0400000000010000ull,
        0x04FFFFFFFFFFF000ull, 0u, true, "ldr:ro");

    uint8_t nro_host[256];
    for (size_t i = 0; i < sizeof(nro_host); i++) {
        nro_host[i] = (uint8_t)(i * 37u + 11u);
    }
    memcpy(nro_host, "NSO0", 4u);

    const uint64_t tid = TITLE_ID_FROM_INDEX(5u);
    uint8_t code_info[NCA_CODE_INFO_BYTES];
    makeCodeInfo(code_info, true);
    NcaTitleInput input;
    memset(&input, 0, sizeof(input));
    input.main_nso = nro_host;
    input.main_nso_len = sizeof(nro_host);
    input.donor_npdm = donor;
    input.donor_npdm_len = donor_size;
    input.donor_code_info = code_info;
    input.donor_code_info_len = sizeof(code_info);
    input.title_id = tid;
    input.name = "My Homebrew";
    input.author = "Tester";
    input.version = "1.2.3";
    input.icon_jpeg = NULL;
    input.icon_jpeg_len = 0;

    NcaTitleSet set;
    char err[256];
    assert(ncaBuildTitleSet(&input, &set, err, sizeof(err)));
    for (size_t i = 0; i < NCA_COUNT; i++) {
        assert(set.nca[i] != NULL);
        assert((set.nca_size[i] % 0x200u) == 0u);
        uint8_t digest[32];
        sha256_oneshot(set.nca[i], set.nca_size[i], digest);
        assert(memcmp(digest, set.digest[i], 32u) == 0);
        assert(memcmp(digest, set.content_id[i], 16u) == 0);
    }

    uint32_t starts[2];
    uint32_t ends[2];

    /* Program NCA: PFS0 exefs, then the placeholder RomFS. */
    const uint8_t* program = set.nca[NCA_INDEX_PROGRAM];
    const size_t program_size = set.nca_size[NCA_INDEX_PROGRAM];
    assert(memcmp(program, NCA_MARK_MAGIC, NCA_MARK_MAGIC_BYTES) == 0);
    assert(readLe32(program + NCA_MARK_PLACE_OFFSET) == 0x80u);
    assert(readLe32(program + NCA_MARK_SIZE_OFFSET) == 0x180u);
    assert(memcmp(program + 0x80u, code_info, 0x180u) == 0);
    assert(memcmp(program + NCA_MARK_HASH_OFFSET,
                  code_info + NCA_CODE_INFO_HASH_OFFSET, 0x20u) == 0);
    uint8_t mark_bound[32];
    sha256_oneshot(program + NCA_MARK_BODY_OFFSET, NCA_MARK_BODY_BYTES,
                   mark_bound);
    assert(memcmp(program + NCA_MARK_BOUND_OFFSET, mark_bound, 32u) == 0);
    verifyNcaHeader(program, program_size, 0u, tid, 2u, starts, ends);
    const uint8_t* program_fs_header = program + 0x400u;
    const uint8_t* pfs_payload = program + (size_t)starts[0] * 0x200u;
    const size_t pfs_payload_size =
        (size_t)(ends[0] - starts[0]) * 0x200u;
    verifyPfsSection(pfs_payload, pfs_payload_size, program_fs_header,
                     "program exefs");
    const uint8_t* exefs = pfs_payload + readLe64(program_fs_header + 0x40u);
    const size_t exefs_size = (size_t)readLe64(program_fs_header + 0x48u);
    PfsEntry entries[4];
    size_t entry_count = 0;
    parsePfs0(exefs, exefs_size, entries, 4u, &entry_count);
    assert(entry_count == 2u);
    assert(strcmp(entries[0].name, "main") == 0);
    assert(entries[0].size == sizeof(nro_host));
    assert(memcmp(entries[0].data, nro_host, sizeof(nro_host)) == 0);
    assert(strcmp(entries[1].name, "main.npdm") == 0);
    assert(entries[1].size == donor_size);
    NpdmInfo patched_info;
    assert(npdmInspect(entries[1].data, entries[1].size, &patched_info));
    assert(patched_info.host_program_id == tid);

    verifyIvfcSection(program + (size_t)starts[1] * 0x200u,
                      (size_t)(ends[1] - starts[1]) * 0x200u,
                      program + 0x600u);

    /* Control NCA: NACP and fallback icon in IVFC RomFS. */
    const uint8_t* control = set.nca[NCA_INDEX_CONTROL];
    const size_t control_size = set.nca_size[NCA_INDEX_CONTROL];
    verifyNcaHeader(control, control_size, 2u, tid, 1u, starts, ends);
    const uint8_t* control_fs_header = control + 0x400u;
    const uint8_t* control_payload = control + (size_t)starts[0] * 0x200u;
    const size_t control_payload_size =
        (size_t)(ends[0] - starts[0]) * 0x200u;
    verifyIvfcSection(control_payload, control_payload_size, control_fs_header);
    const uint8_t* control_romfs =
        control_payload + readLe64(control_fs_header + 0x18u + 0x18u * 5u);
    const size_t control_romfs_size =
        (size_t)readLe64(control_fs_header + 0x18u + 0x18u * 5u + 8u);
    static const char* const control_names[2] = {
        "control.nacp",
        "icon_AmericanEnglish.dat",
    };
    FileView control_files[2];
    parseFlatRomfs(control_romfs, control_romfs_size, control_names,
                   control_files, 2u);
    assert(control_files[0].size == 0x4000u);
    assert(memcmp(control_files[0].data, "My Homebrew", 11u) == 0);
    assert(memcmp(control_files[0].data + 0x200u, "Tester", 6u) == 0);
    assert(control_files[0].data[0x3025u] == 0u);
    assert(readLe64(control_files[0].data + 0x3038u) == tid);
    assert(memcmp(control_files[0].data + 0x3060u, "1.2.3", 5u) == 0);
    assert(control_files[1].size == default_icon_jpeg_len);
    assert(memcmp(control_files[1].data, default_icon_jpeg,
                  default_icon_jpeg_len) == 0);

    /* Meta NCA: PFS0 with the CNMT whose content ids link Program and
     * Control. */
    const uint8_t* meta = set.nca[NCA_INDEX_META];
    const size_t meta_size = set.nca_size[NCA_INDEX_META];
    verifyNcaHeader(meta, meta_size, 1u, tid, 1u, starts, ends);
    const uint8_t* meta_fs_header = meta + 0x400u;
    const uint8_t* meta_payload = meta + (size_t)starts[0] * 0x200u;
    const size_t meta_payload_size = (size_t)(ends[0] - starts[0]) * 0x200u;
    verifyPfsSection(meta_payload, meta_payload_size, meta_fs_header, "meta");
    const uint8_t* meta_pfs = meta_payload + readLe64(meta_fs_header + 0x40u);
    const size_t meta_pfs_size = (size_t)readLe64(meta_fs_header + 0x48u);
    parsePfs0(meta_pfs, meta_pfs_size, entries, 4u, &entry_count);
    assert(entry_count == 1u);
    assert(strcmp(entries[0].name, "Application_0400f0000000a000.cnmt") == 0);
    assert(entries[0].size == 0xC0u);
    assert(memcmp(entries[0].data, set.cnmt, 0xC0u) == 0);
    assert(readLe64(entries[0].data + 0x00u) == tid);
    assert(entries[0].data[0x0Cu] == 0x80u);
    assert(readLe16(entries[0].data + 0x0Eu) == 0x10u);
    assert(readLe16(entries[0].data + 0x10u) == 2u);
    assert(readLe64(entries[0].data + 0x20u) == (tid | 0x800u));
    assert(memcmp(entries[0].data + 0x30u, set.digest[NCA_INDEX_PROGRAM],
                  32u) == 0);
    assert(memcmp(entries[0].data + 0x50u,
                  set.content_id[NCA_INDEX_PROGRAM], 16u) == 0);
    assert(readLe32(entries[0].data + 0x60u) ==
           (uint32_t)set.nca_size[NCA_INDEX_PROGRAM]);
    assert(entries[0].data[0x66u] == 1u);
    assert(memcmp(entries[0].data + 0x68u, set.digest[NCA_INDEX_CONTROL],
                  32u) == 0);
    assert(entries[0].data[0x9Eu] == 3u);

    uint8_t install_meta[NCA_INSTALL_META_BYTES];
    assert(ncaBuildInstallMeta(&set, install_meta));
    assert(readLe16(install_meta + 0x00u) == 0x10u);
    assert(readLe16(install_meta + 0x02u) == 3u);
    assert(readLe16(install_meta + 0x04u) == 0u);
    assert(memcmp(install_meta + 0x08u, set.cnmt + 0x20u, 0x10u) == 0);
    assert(memcmp(install_meta + 0x18u, set.content_id[NCA_INDEX_META],
                  16u) == 0);
    assert(install_meta[0x2E] == 0u);
    assert(memcmp(install_meta + 0x30u, set.content_id[NCA_INDEX_PROGRAM],
                  16u) == 0);
    assert(install_meta[0x46u] == 1u);
    assert(memcmp(install_meta + 0x48u, set.content_id[NCA_INDEX_CONTROL],
                  16u) == 0);
    assert(install_meta[0x5E] == 3u);

    /* Stored-meta signature: the builder's output passes, and altering any
     * structural byte, version or title-id range fails. */
    const uint64_t adopt_min = MOUNTER_TITLE_ID_BASE;
    const uint64_t adopt_max =
        MOUNTER_TITLE_ID_BASE +
        (uint64_t)MOUNTER_TITLE_ID_COUNT * MOUNTER_TITLE_ID_STRIDE;
    uint8_t verified_ids[NCA_COUNT][16];
    assert(ncaVerifyStoredInstallMeta(tid, 0u, adopt_min, adopt_max,
                                      install_meta, sizeof(install_meta),
                                      verified_ids));
    assert(memcmp(verified_ids[NCA_INDEX_META],
                  set.content_id[NCA_INDEX_META], 16u) == 0);
    assert(memcmp(verified_ids[NCA_INDEX_PROGRAM],
                  set.content_id[NCA_INDEX_PROGRAM], 16u) == 0);
    assert(memcmp(verified_ids[NCA_INDEX_CONTROL],
                  set.content_id[NCA_INDEX_CONTROL], 16u) == 0);
    assert(!ncaVerifyStoredInstallMeta(tid, 1u, adopt_min, adopt_max,
                                       install_meta, sizeof(install_meta),
                                       verified_ids));
    assert(!ncaVerifyStoredInstallMeta(tid, 0u, tid + 1u, adopt_max,
                                       install_meta, sizeof(install_meta),
                                       verified_ids));
    assert(!ncaVerifyStoredInstallMeta(tid, 0u, adopt_min, tid,
                                       install_meta, sizeof(install_meta),
                                       verified_ids));
    assert(!ncaVerifyStoredInstallMeta(tid, 0u, adopt_min, adopt_max,
                                       install_meta,
                                       sizeof(install_meta) - 1u,
                                       verified_ids));
    assert(!ncaVerifyStoredInstallMeta(TITLE_ID_FROM_INDEX(6u), 0u,
                                       adopt_min, adopt_max, install_meta,
                                       sizeof(install_meta), verified_ids));
    for (size_t at = 0; at < NCA_INSTALL_META_BYTES; at++) {
        const bool variable =
            (at >= 0x18u && at < 0x2Du) ||
            (at >= 0x30u && at < 0x45u) ||
            (at >= 0x48u && at < 0x5Du);
        uint8_t altered[NCA_INSTALL_META_BYTES];
        memcpy(altered, install_meta, sizeof(altered));
        altered[at] ^= 0x01u;
        assert(ncaVerifyStoredInstallMeta(tid, 0u, adopt_min, adopt_max,
                                          altered, sizeof(altered),
                                          verified_ids) == variable);
    }

    ncaTitleSetFree(&set);
    assert(set.nca[0] == NULL && set.nca[1] == NULL && set.nca[2] == NULL);

    /* A title id outside the donor ACID fails cleanly. */
    input.title_id = 0x0500000000000000ull;
    assert(!ncaBuildTitleSet(&input, &set, err, sizeof(err)));
    assert(set.nca[0] == NULL && set.nca[1] == NULL && set.nca[2] == NULL);

    /* A 2048-bit donor signature uses the 0x100 signature layout. */
    uint8_t code_info_2048[NCA_CODE_INFO_BYTES];
    makeCodeInfo(code_info_2048, false);
    input.title_id = tid;
    input.donor_code_info = code_info_2048;
    assert(ncaBuildTitleSet(&input, &set, err, sizeof(err)));
    assert(memcmp(set.nca[NCA_INDEX_PROGRAM], NCA_MARK_MAGIC,
                  NCA_MARK_MAGIC_BYTES) == 0);
    assert(readLe32(set.nca[NCA_INDEX_PROGRAM] + NCA_MARK_PLACE_OFFSET) ==
           0x100u);
    assert(readLe32(set.nca[NCA_INDEX_PROGRAM] + NCA_MARK_SIZE_OFFSET) ==
           0x100u);
    assert(memcmp(set.nca[NCA_INDEX_PROGRAM] + 0x100u, code_info_2048,
                  0x100u) == 0);
    ncaTitleSetFree(&set);

    /* Missing or unsigned code_info is rejected. */
    input.donor_code_info = NULL;
    assert(!ncaBuildTitleSet(&input, &set, err, sizeof(err)));
    code_info_2048[NCA_CODE_INFO_SIGNED_OFFSET] = 0u;
    input.donor_code_info = code_info_2048;
    assert(!ncaBuildTitleSet(&input, &set, err, sizeof(err)));
    printf("[PASS] nca build\n");
}

static void testIconFallbackAndInvalidTitle(void) {
    uint8_t donor[0x600];
    const size_t donor_size = buildSyntheticNpdm(
        donor, sizeof(donor), 0x0400E00000100000ull, 0x0400000000010000ull,
        0x04FFFFFFFFFFF000ull, 0u, true, "ldr:ro");
    const uint8_t nro_host[8] = {'N', 'S', 'O', '0', 1, 2, 3, 4};
    /* Valid donor but title outside its range: no build. */
    uint8_t narrow[0x600];
    const uint64_t narrow_low = 0x0400F00000000000ull;
    const uint64_t narrow_high = 0x0400F00000001000ull;
    const size_t narrow_size =
        buildSyntheticNpdm(narrow, sizeof(narrow), 0x0400E00000100000ull,
                           narrow_low, narrow_high, 0u, true, "ldr:ro");
    uint8_t code_info[NCA_CODE_INFO_BYTES];
    makeCodeInfo(code_info, true);
    NcaTitleInput input;
    memset(&input, 0, sizeof(input));
    input.main_nso = nro_host;
    input.main_nso_len = sizeof(nro_host);
    input.donor_npdm = donor;
    input.donor_npdm_len = donor_size;
    input.donor_code_info = code_info;
    input.donor_code_info_len = sizeof(code_info);
    input.title_id = TITLE_ID_FROM_INDEX(0u);
    input.name = "Icon Test";
    input.author = "Auth";
    input.version = "0.1";
    static const uint8_t invalid_icon[4] = {1, 2, 3, 4};
    input.icon_jpeg = invalid_icon;
    input.icon_jpeg_len = sizeof(invalid_icon);
    NcaTitleSet set;
    char err[256];
    assert(ncaBuildTitleSet(&input, &set, err, sizeof(err)));
    ncaTitleSetFree(&set);

    /* StartupUserAccount: Required. The NACP starts with the title name. */
    input.needs_user = true;
    assert(ncaBuildTitleSet(&input, &set, err, sizeof(err)));
    const uint8_t* control = set.nca[NCA_INDEX_CONTROL];
    size_t nacp = 0;
    while (memcmp(control + nacp, "Icon Test", 10u) != 0) {
        nacp++;
        assert(nacp + 0x4000u <= set.nca_size[NCA_INDEX_CONTROL]);
    }
    assert(control[nacp + 0x3025u] == 1u);
    ncaTitleSetFree(&set);
    input.needs_user = false;

    input.donor_npdm = narrow;
    input.donor_npdm_len = narrow_size;
    input.title_id = TITLE_ID_FROM_INDEX(0u);
    assert(ncaBuildTitleSet(&input, &set, err, sizeof(err)));
    ncaTitleSetFree(&set);
    input.title_id = TITLE_ID_FROM_INDEX(5u);
    assert(!ncaBuildTitleSet(&input, &set, err, sizeof(err)));
    printf("[PASS] icon fallback and title range\n");
}

static void testDonorScan(const char* dir) {
    uint8_t donor[0x600];
    const uint64_t host = 0x0400E00000100000ull;
    const size_t donor_size = buildSyntheticNpdm(
        donor, sizeof(donor), host, 0x0400000000010000ull,
        0x04FFFFFFFFFFF000ull, 0u, true, "ldr:ro");

    char path[1024];
    char sub[512];
    char invalid_path[1024];
    snprintf(sub, sizeof(sub), "%s/switch", dir);
    assert(mkdir(sub, 0777) == 0);
    snprintf(sub, sizeof(sub), "%s/switch/sw2-home-tiles", dir);
    assert(mkdir(sub, 0777) == 0);
    snprintf(sub, sizeof(sub), "%s/switch/sw2-home-tiles/config", dir);
    assert(mkdir(sub, 0777) == 0);
    snprintf(path, sizeof(path), "%s/donor.npdm", sub);
    assert(writeFileAt(path, donor, donor_size));
    uint8_t code_info[NCA_CODE_INFO_BYTES];
    makeCodeInfo(code_info, true);
    snprintf(path, sizeof(path), "%s/codeinfo.bin", sub);
    assert(writeFileAt(path, code_info, sizeof(code_info)));

    DonorNpdm found;
    assert(donorLoadCached(dir, &found));
    assert(found.has_code_info);
    assert(memcmp(found.code_info, code_info, sizeof(code_info)) == 0);
    snprintf(path, sizeof(path), "%s/donor.npdm", sub);
    assert(strcmp(found.path, path) == 0);
    assert(donorScan(dir, &found));
    assert(strcmp(found.path, path) == 0);
    assert(donorAllowsTitleId(&found, TITLE_ID_FROM_INDEX(0u)));
    assert(donorAllowsTitleId(&found, TITLE_ID_FROM_INDEX(1u)));
    assert(!donorAllowsTitleId(&found,
                               MOUNTER_TITLE_ID_BASE + 0x1000ull));
    assert(!donorAllowsTitleId(&found, host));
    assert(donorTitleBase(&found) == MOUNTER_TITLE_ID_BASE);

    /* Remove the explicit donor and use the SeedSwap host layout instead. */
    assert(remove(path) == 0);
    assert(!donorLoadCached(dir, &found));
    snprintf(sub, sizeof(sub), "%s/switch/seedswap", dir);
    assert(mkdir(sub, 0777) == 0);
    snprintf(sub, sizeof(sub), "%s/switch/seedswap/hosts", dir);
    assert(mkdir(sub, 0777) == 0);
    snprintf(sub, sizeof(sub), "%s/switch/seedswap/hosts/0400000000001234",
             dir);
    assert(mkdir(sub, 0777) == 0);
    snprintf(path, sizeof(path), "%s/main.npdm", sub);
    assert(writeFileAt(path, donor, donor_size));
    snprintf(invalid_path, sizeof(invalid_path), "%s/codeinfo.bin", sub);
    assert(writeFileAt(invalid_path, code_info, sizeof(code_info)));
    /* Invalid files in another host folder must be skipped. */
    snprintf(sub, sizeof(sub), "%s/switch/seedswap/hosts/0000000000000001",
             dir);
    assert(mkdir(sub, 0777) == 0);
    snprintf(invalid_path, sizeof(invalid_path), "%s/main.npdm", sub);
    static const uint8_t invalid[0x100] = {'N', 'O', 'P', 'E'};
    assert(writeFileAt(invalid_path, invalid, sizeof(invalid)));

    assert(donorScan(dir, &found));
    assert(strcmp(found.path, path) == 0);

    /* A donor range that excludes the preferred base re-bases. */
    uint8_t narrow[0x600];
    const uint64_t narrow_low = 0x0400200000000000ull;
    const uint64_t narrow_high = 0x0400200000003000ull;
    const size_t narrow_size =
        buildSyntheticNpdm(narrow, sizeof(narrow), host, narrow_low,
                           narrow_high, 0u, true, "ldr:ro");
    snprintf(sub, sizeof(sub), "%s/switch/sw2-home-tiles/config", dir);
    snprintf(path, sizeof(path), "%s/donor.npdm", sub);
    assert(writeFileAt(path, narrow, narrow_size));
    assert(donorScan(dir, &found));
    assert(donorTitleBase(&found) == narrow_low);

    /* A Switch 1 donor file is ignored by both the cache and the scan. */
    uint8_t s1_donor[0x600];
    const size_t s1_size = buildSyntheticNpdmLayout(
        s1_donor, sizeof(s1_donor), 0x200u, 0x240u, 0x300u,
        0x0100E00000100000ull, 0x0100000000010000ull,
        0x01FFFFFFFFFFF000ull, 0u, true, "ldr:ro");
    assert(writeFileAt(path, s1_donor, s1_size));
    assert(!donorLoadCached(dir, &found));
    /* The SeedSwap host still holds a valid Switch 2 donor, so the scan
     * finds it rather than the Switch 1 file. */
    assert(donorScan(dir, &found));
    assert(found.info.is_switch2_layout);
    snprintf(invalid_path, sizeof(invalid_path),
             "%s/switch/seedswap/hosts/0400000000001234/main.npdm", dir);
    assert(remove(invalid_path) == 0);
    assert(!donorScan(dir, &found));

    /* donorWriteSd writes donor.npdm and codeinfo.bin and reloads them. */
    DonorNpdm cache_s2;
    memset(&cache_s2, 0, sizeof(cache_s2));
    memcpy(cache_s2.npdm, donor, donor_size);
    cache_s2.npdm_size = donor_size;
    assert(npdmInspect(cache_s2.npdm, cache_s2.npdm_size, &cache_s2.info));
    memcpy(cache_s2.code_info, code_info, sizeof(code_info));
    cache_s2.has_code_info = true;
    assert(donorWriteSd(dir, &cache_s2));
    DonorNpdm loaded_s2;
    assert(donorLoadCached(dir, &loaded_s2));
    assert(loaded_s2.info.is_switch2_layout);
    assert(loaded_s2.npdm_size == donor_size);
    assert(memcmp(loaded_s2.npdm, donor, donor_size) == 0);
    assert(memcmp(loaded_s2.code_info, code_info, sizeof(code_info)) == 0);
    snprintf(path, sizeof(path), "%s/donor.npdm", sub);
    assert(strcmp(loaded_s2.path, path) == 0);
    /* A donor NPDM without signed code info is not usable from the cache. */
    snprintf(invalid_path, sizeof(invalid_path),
             "%s/switch/sw2-home-tiles/config/codeinfo.bin", dir);
    assert(remove(invalid_path) == 0);
    assert(!donorLoadCached(dir, &found));

    /* A donor recovered from an existing Home Tiles tile carries the tile's
     * id as its ACI0 host id. It must be moved out of the mounter bank so
     * the cached donor keeps the normal 0x0400f000... base. */
    uint8_t tile_npdm[0x600];
    const size_t tile_size = buildSyntheticNpdm(
        tile_npdm, sizeof(tile_npdm), MOUNTER_TITLE_ID_BASE,
        0x0400000000010000ull, 0x04FFFFFFFFFFF000ull, 0u, true, "ldr:ro");
    DonorNpdm from_tile;
    memset(&from_tile, 0, sizeof(from_tile));
    memcpy(from_tile.npdm, tile_npdm, tile_size);
    from_tile.npdm_size = tile_size;
    assert(npdmInspect(from_tile.npdm, from_tile.npdm_size,
                       &from_tile.info));
    assert(!donorAllowsTitleId(&from_tile, MOUNTER_TITLE_ID_BASE));
    memcpy(from_tile.code_info, code_info, sizeof(code_info));
    from_tile.has_code_info = true;
    assert(donorNormalizeHost(&from_tile));
    assert(from_tile.info.host_program_id != MOUNTER_TITLE_ID_BASE);
    assert(!titleIdIsMounter(from_tile.info.host_program_id));
    assert(donorTitleBase(&from_tile) == MOUNTER_TITLE_ID_BASE);
    assert(donorAllowsTitleId(&from_tile, MOUNTER_TITLE_ID_BASE));
    assert(donorAllowsTitleId(&from_tile, TITLE_ID_FROM_INDEX(1u)));
    assert(donorWriteSd(dir, &from_tile));
    DonorNpdm recovered;
    assert(donorLoadCached(dir, &recovered));
    assert(recovered.info.is_switch2_layout);
    assert(recovered.info.host_program_id != MOUNTER_TITLE_ID_BASE);
    assert(donorTitleBase(&recovered) == MOUNTER_TITLE_ID_BASE);
    assert(donorAllowsTitleId(&recovered, MOUNTER_TITLE_ID_BASE));
    assert(memcmp(recovered.code_info, code_info, sizeof(code_info)) == 0);

    /* Empty root finds nothing. */
    char empty[512];
    snprintf(empty, sizeof(empty), "%s-empty", dir);
    assert(mkdir(empty, 0777) == 0);
    assert(!donorLoadCached(empty, &found));
    assert(!donorScan(empty, &found));

    printf("[PASS] donor scan\n");
}

static uint32_t readLe32At(const uint8_t* p) {
    return readLe32(p);
}

static void testFsPatchCode(void) {
    uint64_t caves[FS_PATCH_CODE_CAVES];
    for (size_t i = 0; i < FS_PATCH_CODE_CAVES; i++) {
        caves[i] = 0x100000ull + (uint64_t)i * 0x10u;
    }
    uint8_t program[FS_PATCH_CODE_CAVES][FS_PATCH_CODE_CAVE_BYTES];
    const uint64_t site = 0x200000ull;
    assert(fsPatchBuildCodeInfo(caves, site, program));

    /* Rebuild the 64-bit immediate loaded by movz/movk in caves 0 and 1 and
     * compare it with the marker magic in little-endian order. */
    const uint32_t movz = readLe32At(program[0] + 8u);
    const uint32_t movk1 = readLe32At(program[1] + 0u);
    const uint32_t movk2 = readLe32At(program[1] + 4u);
    const uint32_t movk3 = readLe32At(program[1] + 8u);
    uint64_t magic = ((uint64_t)((movz >> 5) & 0xffffu)) |
                     ((uint64_t)((movk1 >> 5) & 0xffffu) << 16) |
                     ((uint64_t)((movk2 >> 5) & 0xffffu) << 32) |
                     ((uint64_t)((movk3 >> 5) & 0xffffu) << 48);
    uint64_t expected = 0;
    memcpy(&expected, NCA_MARK_MAGIC, NCA_MARK_MAGIC_BYTES);
    assert(magic == expected);

    uint32_t branch = 0;
    assert(fsPatchMakeBranch(0x94000000u, site, caves[0], &branch));
    assert((branch & 0xfc000000u) == 0x94000000u);
    uint32_t raw = branch & 0x03ffffffu;
    if ((raw & 0x02000000u) != 0u) {
        raw |= 0xfc000000u;
    }
    assert((uint64_t)(site + (int64_t)(int32_t)raw * 4) == caves[0]);
    assert(!fsPatchMakeBranch(0x94000000u, 0, 0x10000000ull, &branch));

    uint64_t hc_caves[FS_PATCH_HDRCRYPTO_CAVES];
    uint8_t hc_program[FS_PATCH_HDRCRYPTO_CAVES]
                      [FS_PATCH_CODE_CAVE_BYTES];
    for (size_t i = 0; i < FS_PATCH_HDRCRYPTO_CAVES; i++) {
        hc_caves[i] = 0x100000ull + (uint64_t)i * 0x2000u;
    }
    assert(fsPatchBuildHeaderCrypto(hc_caves, 0x180000ull, hc_program));
    assert(readLe32At(hc_program[0]) == 0xf9400069u);

    uint64_t hdr1_caves[FS_PATCH_HDRCHECK_CAVES];
    uint8_t hdr1_program[FS_PATCH_HDRCHECK_CAVES]
                        [FS_PATCH_CODE_CAVE_BYTES];
    for (size_t i = 0; i < FS_PATCH_HDRCHECK_CAVES; i++) {
        hdr1_caves[i] = 0x100000ull + (uint64_t)i * 0x2000u;
    }
    assert(fsPatchBuildHeaderCheck(hdr1_caves, 0x180000ull, 0x360002a0u,
                                   hdr1_program));
    assert(readLe32At(hdr1_program[0]) == 0xf94123e9u);
    assert(!fsPatchBuildHeaderCheck(hdr1_caves, 0x180000ull, 0x54000181u,
                                    hdr1_program));
    assert(fsPatchBuildHeaderCheck(hdr1_caves, 0x180000ull, 0x360034fau,
                                   hdr1_program));
    printf("[PASS] fs patch code\n");
}

static void testTicket(void) {
    uint8_t ticket[0x140u + 0x180u];
    memset(ticket, 0, sizeof(ticket));
    ticket[0] = 0x01;
    ticket[1] = 0x00;
    ticket[2] = 0x01;
    /* 0x10001: RSA-2048 signature area (0x140 bytes) then the body. */
    uint8_t* body = ticket + 0x140u;
    const uint8_t title_key[16] = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16,
                                   0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c,
                                   0x1d, 0x1e, 0x1f};
    memcpy(body + 0x40u, title_key, sizeof(title_key));
    body[0x141u] = 0x00;
    body[0x145u] = 0x0cu;
    const uint8_t rights_id[16] = {0x04, 0x00, 0xc3, 0xf0, 0x00, 0x06,
                                   0xe0, 0x00, 0, 0, 0, 0, 0, 0, 0, 0};
    memcpy(body + 0x160u, rights_id, sizeof(rights_id));

    TicketInfo info;
    assert(ticketParse(ticket, sizeof(ticket), &info));
    assert(memcmp(info.rights_id, rights_id, sizeof(rights_id)) == 0);
    assert(memcmp(info.title_key, title_key, sizeof(title_key)) == 0);
    assert(info.key_generation == 0x0cu);
    assert(info.common);
    assert(ticketMatchesProgram(&info, 0x0400c3f00006e000ull));
    assert(!ticketMatchesProgram(&info, 0x0400c3f00006e001ull));

    /* Store tickets carry the 0x800 sale suffix on the title id. */
    uint8_t sale[0x140u + 0x180u];
    memcpy(sale, ticket, sizeof(sale));
    const uint8_t sale_rights[16] = {0x04, 0x00, 0xc3, 0xf0, 0x00, 0x06,
                                     0xe8, 0x00, 0, 0, 0, 0, 0, 0, 0, 0};
    memcpy(sale + 0x140u + 0x160u, sale_rights, sizeof(sale_rights));
    assert(ticketParse(sale, sizeof(sale), &info));
    assert(ticketMatchesProgram(&info, 0x0400c3f00006e000ull));

    /* A longer signature area (0x10000 -> 0x240) shifts the body. */
    uint8_t wide[0x240u + 0x180u];
    memset(wide, 0, sizeof(wide));
    wide[0] = 0x00;
    wide[2] = 0x01;
    memcpy(wide + 0x240u + 0x160u, rights_id, sizeof(rights_id));
    wide[0x240u + 0x141u] = 0x01;
    assert(ticketParse(wide, sizeof(wide), &info));
    assert(ticketMatchesProgram(&info, 0x0400c3f00006e000ull));
    assert(!info.common);

    assert(!ticketParse(ticket, sizeof(ticket) - 1u, &info));
    uint8_t bad[0x2c0u];
    memset(bad, 0, sizeof(bad));
    bad[3] = 0x00;
    assert(!ticketParse(bad, sizeof(bad), &info));
    printf("[PASS] ticket parse\n");
}

int main(void) {
    char directory[] = "/tmp/home-tiles-test-XXXXXX";
    assert(mkdtemp(directory) != NULL);
    testSha256();
    testNaming();
    testNsoRead(directory);
    testNroParser(directory);
    testNpdm();
    testNcaBuild();
    testIconFallbackAndInvalidTitle();
    testFsPatchCode();
    testTicket();
    testDonorScan(directory);

    char command[512];
    snprintf(command, sizeof(command), "rm -rf '%s' '%s-empty'", directory,
             directory);
    assert(system(command) == 0);
    printf("All format tests passed.\n");
    return 0;
}
