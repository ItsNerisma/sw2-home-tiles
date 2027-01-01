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
#define MOUNTER_TITLE_ID_BASE 0x0400F00000000000ull
#define MOUNTER_TITLE_ID_STRIDE 0x2000ull
#define MOUNTER_TITLE_ID_COUNT 256u

static inline uint64_t titleIdForIndex(uint64_t base, unsigned index) {
    return base + (uint64_t)index * MOUNTER_TITLE_ID_STRIDE;
}

/* Returns the stride-aligned index in [0, MOUNTER_TITLE_ID_COUNT), or -1
 * when title_id is below base, misaligned or outside the range. */
static inline int titleIdIndexFor(uint64_t base, uint64_t title_id) {
    if (base == 0u || title_id < base) {
        return -1;
    }
    const uint64_t delta = title_id - base;
    if ((delta % MOUNTER_TITLE_ID_STRIDE) != 0u) {
        return -1;
    }
    const uint64_t index = delta / MOUNTER_TITLE_ID_STRIDE;
    if (index >= MOUNTER_TITLE_ID_COUNT) {
        return -1;
    }
    return (int)index;
}

#define TITLE_ID_FROM_INDEX(index) \
    titleIdForIndex(MOUNTER_TITLE_ID_BASE, (index))

/* True for the ids of the mounter's Home Tiles bank. */
static inline bool titleIdIsMounter(uint64_t title_id) {
    return titleIdIndexFor(MOUNTER_TITLE_ID_BASE, title_id) >= 0;
}

/* A Switch 2 Edition published under a Switch 1 application id keeps that
 * application id in its meta database. The Switch 2 program uses the same
 * id with the 04 prefix and the Program content's id_offset in its low
 * nibble, for offsets 1 through 0x0f. */
static inline uint64_t titleIdEditionProgram(uint64_t application_id,
                                             uint8_t id_offset) {
    if ((application_id >> 56u) != 0x01u || id_offset == 0u ||
        id_offset > 0x0fu) {
        return 0u;
    }
    return (application_id & 0x00FFFFFFFFFFF000ull) |
           0x0400000000000000ull | id_offset;
}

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
