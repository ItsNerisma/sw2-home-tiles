#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/*
 * Mounted titles take 0x0400F00000000000 + index * 0x2000 so every tile owns
 * the slot [id, id + 0x2000): the application base id (low 13 bits clear),
 * its update id id | 0x800, and its DLC base id id + 0x1000. A forwarder's
 * NPDM ACID must allow the chosen id; the mounter may re-base the range on a
 * donor whose ProgramIdMin/Max excludes the preferred base.
 */
#define NRO_MOUNTER_TITLE_ID_BASE 0x0400F00000000000ull
#define NRO_MOUNTER_TITLE_ID_STRIDE 0x2000ull
#define NRO_MOUNTER_TITLE_ID_COUNT 256u

static inline uint64_t titleIdForIndex(uint64_t base, unsigned index) {
    return base + (uint64_t)index * NRO_MOUNTER_TITLE_ID_STRIDE;
}

#define TITLE_ID_FROM_INDEX(index) \
    titleIdForIndex(NRO_MOUNTER_TITLE_ID_BASE, (index))

static inline void titleIdFormat(uint64_t title_id, char out[17]) {
    static const char digits[] = "0123456789abcdef";
    for (unsigned i = 0; i < 16u; i++) {
        out[15u - i] = digits[title_id & 0xFu];
        title_id >>= 4;
    }
    out[16] = '\0';
}

static inline bool titleIdParse16(const char* text, size_t len, uint64_t* out) {
    if (!text || !out || len != 16u) {
        return false;
    }
    uint64_t value = 0;
    for (size_t i = 0; i < 16u; i++) {
        const char c = text[i];
        unsigned digit;
        if (c >= '0' && c <= '9') {
            digit = (unsigned)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = (unsigned)(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            digit = (unsigned)(c - 'A' + 10);
        } else {
            return false;
        }
        value = (value << 4) | digit;
    }
    *out = value;
    return true;
}
