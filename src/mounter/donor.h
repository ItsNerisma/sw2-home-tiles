#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "npdm.h"
#include "../shared/nca_mark.h"

#define DONOR_PATH_CAP 512u

typedef struct {
    uint8_t npdm[NPDM_MAX_BYTES];
    size_t npdm_size;
    NpdmInfo info;
    uint8_t code_info[NCA_CODE_INFO_BYTES];
    bool has_code_info;
    char path[DONOR_PATH_CAP];
} DonorNpdm;

/* Loads only the cached donor at
 * <sd_root>/switch/sw2-home-tiles/config/donor.npdm (with its sibling
 * codeinfo.bin). The runtime tries this first so later boots do not
 * need the installed-donor scan or the ES/ticket setup. */
bool donorLoadCached(const char* sd_root, DonorNpdm* out);

/* Scans the SD layout for an Application NPDM that grants fsp-srv: explicit
 * /switch/sw2-home-tiles/config/donor.npdm, SeedSwap host folders and
 * sw2-nro-forwarder fallbacks. `sd_root` ends with ':' (sdmc:) or is a host directory used by
 * tests. The runtime uses this after donorLoadCached() and an installed
 * application scan both fail. */
bool donorScan(const char* sd_root, DonorNpdm* out);

/* Saves an installed donor to <sd_root>/switch/sw2-home-tiles/config/donor.npdm and
 * codeinfo.bin, the layout donorScan() reads, so later runs need neither the
 * FS patch nor a ticket lookup to recover the donor. */
bool donorWriteSd(const char* sd_root, const DonorNpdm* donor);

bool donorAllowsTitleId(const DonorNpdm* donor, uint64_t title_id);

/* First title-id base to try: the preferred mounter range when the donor
 * ACID covers it, otherwise the first stride-aligned (0x2000) id in the ACID
 * range. */
uint64_t donorTitleBase(const DonorNpdm* donor);

bool donorPatchForTitle(const DonorNpdm* donor, uint64_t title_id,
                        uint8_t* out, size_t out_cap, size_t* out_size);
