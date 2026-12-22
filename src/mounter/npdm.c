#include "npdm.h"

#include <string.h>

#define ACI0_MAGIC "ACI0"
#define ACID_MAGIC "ACID"
#define ACID_BODY_SWITCH2_OFFSET 0x300u
#define ACID_BODY_SWITCH1_OFFSET 0x200u
#define ACID_BODY_BYTES 0x40u
#define ACID_FLAGS_OFFSET 0x0Cu
#define ACID_RANGE_OFFSET 0x10u
#define MEMORY_REGION_APPLICATION 0u

static uint32_t readLe32(const uint8_t* p) {
    uint32_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static uint64_t readLe64(const uint8_t* p) {
    uint64_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static void writeLe64(uint8_t* p, uint64_t value) {
    memcpy(p, &value, sizeof(value));
}

static bool inBounds(size_t size, uint64_t offset, uint64_t length) {
    return offset <= size && length <= size - offset;
}

/* SAC entries are one length byte followed by the name: bits 0-2 hold
 * (length - 1), bit 7 marks a hosted service (IsServer). */
static bool wildcardMatch(const char* pattern, size_t pattern_len,
                          const char* text, size_t text_len) {
    if (pattern_len == 0u) {
        return text_len == 0u;
    }
    if (pattern[0] == '*') {
        if (wildcardMatch(pattern + 1u, pattern_len - 1u, text, text_len)) {
            return true;
        }
        return text_len > 0u &&
               wildcardMatch(pattern, pattern_len, text + 1u, text_len - 1u);
    }
    if (text_len == 0u || pattern[0] != text[0]) {
        return false;
    }
    return wildcardMatch(pattern + 1u, pattern_len - 1u, text + 1u,
                         text_len - 1u);
}

static bool serviceNameMatches(const char* pattern, size_t pattern_len,
                               const char* name, size_t name_len) {
    if (pattern_len == 0u) {
        return false;
    }
    return wildcardMatch(pattern, pattern_len, name, name_len) ||
           wildcardMatch(name, name_len, pattern, pattern_len);
}

static bool sacHasClientService(const uint8_t* sac, size_t sac_size,
                                const char* service) {
    const size_t service_len = strlen(service);
    size_t cursor = 0;
    while (cursor < sac_size) {
        const uint8_t descriptor = sac[cursor++];
        const size_t name_len = (size_t)(descriptor & 0x7u) + 1u;
        const bool is_server = (descriptor & 0x80u) != 0u;
        if (name_len > sac_size - cursor) {
            return false;
        }
        if (!is_server &&
            serviceNameMatches(service, service_len,
                               (const char*)sac + cursor, name_len)) {
            return true;
        }
        cursor += name_len;
    }
    return false;
}

bool npdmInspect(const uint8_t* data, size_t size, NpdmInfo* out) {
    if (!data || !out || size < 0x80u || size > NPDM_MAX_BYTES ||
        memcmp(data, "META", 4u) != 0) {
        return false;
    }

    const uint32_t aci_offset = readLe32(data + 0x70u);
    const uint32_t aci_size = readLe32(data + 0x74u);
    const uint32_t acid_offset = readLe32(data + 0x78u);
    const uint32_t acid_size = readLe32(data + 0x7Cu);

    if (aci_offset < 0x80u || acid_offset < 0x80u || aci_size < 0x40u ||
        acid_size < 0x240u || !inBounds(size, aci_offset, aci_size) ||
        !inBounds(size, acid_offset, acid_size)) {
        return false;
    }
    if (memcmp(data + aci_offset, ACI0_MAGIC, 4u) != 0) {
        return false;
    }
    uint32_t acid_body_offset = ACID_BODY_SWITCH2_OFFSET;
    bool is_switch2 = true;
    if (acid_size < ACID_BODY_SWITCH2_OFFSET + ACID_BODY_BYTES ||
        memcmp(data + acid_offset + ACID_BODY_SWITCH2_OFFSET, ACID_MAGIC,
               4u) != 0) {
        acid_body_offset = ACID_BODY_SWITCH1_OFFSET;
        is_switch2 = false;
        if (acid_size < ACID_BODY_SWITCH1_OFFSET + ACID_BODY_BYTES ||
            memcmp(data + acid_offset + ACID_BODY_SWITCH1_OFFSET, ACID_MAGIC,
                   4u) != 0) {
            return false;
        }
    }

    const uint32_t fac_offset = readLe32(data + aci_offset + 0x20u);
    const uint32_t fac_size = readLe32(data + aci_offset + 0x24u);
    const uint32_t sac_offset = readLe32(data + aci_offset + 0x28u);
    const uint32_t sac_size = readLe32(data + aci_offset + 0x2Cu);
    if (fac_size < 0x1Cu || sac_size == 0u ||
        !inBounds(aci_size, fac_offset, fac_size) ||
        !inBounds(aci_size, sac_offset, sac_size)) {
        return false;
    }

    NpdmInfo info;
    memset(&info, 0, sizeof(info));
    info.aci0_offset = aci_offset;
    info.aci0_size = aci_size;
    info.acid_offset = acid_offset;
    info.acid_size = acid_size;
    const uint8_t* acid_body = data + acid_offset + acid_body_offset;
    info.host_program_id = readLe64(data + aci_offset + 0x10u);
    info.acid_flags = readLe32(acid_body + ACID_FLAGS_OFFSET);
    info.memory_region = (info.acid_flags >> 2) & 0xFu;
    info.is_switch2_layout = is_switch2;
    info.program_id_min = readLe64(acid_body + ACID_RANGE_OFFSET);
    info.program_id_max = readLe64(acid_body + ACID_RANGE_OFFSET + 8u);

    const uint8_t* sac = data + aci_offset + sac_offset;
    info.has_fsp_srv = sacHasClientService(sac, sac_size, "fsp-srv");
    info.has_ro_service = sacHasClientService(sac, sac_size, "ldr:ro");
    info.has_bsd_service = sacHasClientService(sac, sac_size, "bsd:u") ||
                           sacHasClientService(sac, sac_size, "bsd:s");

    *out = info;
    return true;
}

bool npdmTitleIdInRange(const NpdmInfo* info, uint64_t title_id) {
    return info && info->program_id_min <= title_id &&
           title_id <= info->program_id_max;
}

bool npdmPatchProgramId(const uint8_t* data, size_t size, uint64_t title_id,
                        uint8_t* out, size_t out_cap, size_t* out_size) {
    NpdmInfo info;
    if (!out_size || !out || out_cap < size ||
        !npdmInspect(data, size, &info) ||
        !npdmTitleIdInRange(&info, title_id) ||
        title_id == info.host_program_id) {
        return false;
    }

    memcpy(out, data, size);
    writeLe64(out + info.aci0_offset + 0x10u, title_id);
    *out_size = size;
    return true;
}

bool npdmIsDonorApplication(const NpdmInfo* info) {
    /* The ldr:ro client service is only needed by the NRO host, so pure NSO
     * titles can use game donors that do not grant ldr:ro. */
    return info && info->is_switch2_layout &&
           info->memory_region == MEMORY_REGION_APPLICATION &&
           info->has_fsp_srv &&
           info->program_id_min <= info->program_id_max;
}
