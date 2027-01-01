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

/* Loads the cached Switch 2 donor from <sd_root>/switch/sw2-home-tiles/config/
 * (donor.npdm and codeinfo.bin). */
bool donorLoadCached(const char* sd_root, DonorNpdm* out);

/* Scans the SD layout for a Switch 2 Application NPDM that grants fsp-srv:
 * the cached donor, explicit config donor files, SeedSwap host folders and
 * sw2-nro-forwarder fallbacks. `sd_root` ends with ':' (sdmc:) or is a host
 * directory used by tests. Switch 1 donors are ignored. */
bool donorScan(const char* sd_root, DonorNpdm* out);

/* Moves a donor whose ACI0 program id is in the mounter bank out of it,
 * inside its ACID range. This happens when a donor is recovered from an
 * existing Home Tiles title, whose NPDM carries the tile id. The ACID
 * signature and code_info are untouched; only the ACI0 program id changes,
 * as it already does when building a tile. */
bool donorNormalizeHost(DonorNpdm* donor);

/* Saves an installed donor to donor.npdm and codeinfo.bin so later runs need
 * neither the FS patch nor a ticket lookup to recover the donor. The donor
 * host id is normalized out of the mounter bank before writing, and both
 * files are replaced atomically. */
bool donorWriteSd(const char* sd_root, DonorNpdm* donor);

bool donorAllowsTitleId(const DonorNpdm* donor, uint64_t title_id);

/* First title-id base to try for the donor, 0x0400F0... when the ACID covers
 * it; otherwise the first stride-aligned (0x2000) id in the ACID range. */
uint64_t donorTitleBase(const DonorNpdm* donor);

bool donorPatchForTitle(const DonorNpdm* donor, uint64_t title_id,
                        uint8_t* out, size_t out_cap, size_t* out_size);
