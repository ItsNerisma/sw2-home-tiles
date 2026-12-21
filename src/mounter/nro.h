#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NRO_MAX_ICON_BYTES 0x20000u
#define NRO_MAX_NACP_BYTES 0x4000u
#define NRO_ICON_SIZE 256u

typedef struct {
    char name[0x200];    /* Empty when no NACP name was found. */
    char author[0x100];
    char version[0x10];
    bool has_name;
    bool has_icon;
    size_t icon_size;
    uint64_t image_size; /* NroHeader.size: the executable image length. */
    uint64_t file_size;
} NroMeta;

/* Reads only the NRO header, ASET asset header, NACP and icon from `path`.
 * `icon_buf` receives at most `icon_cap` bytes; missing or oversized assets
 * leave the corresponding fields unset rather than failing metadata parse. */
bool nroReadFile(const char* path, NroMeta* out, uint8_t* icon_buf,
                 size_t icon_cap);

/* Baseline JPEG, 256x256, SOI/EOI and at most NRO_MAX_ICON_BYTES. */
bool nroValidateIconJpeg(const uint8_t* jpeg, size_t len);
