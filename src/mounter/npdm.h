#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NPDM_MAX_BYTES 0x4000u

typedef struct {
    uint64_t host_program_id;
    uint64_t program_id_min;
    uint64_t program_id_max;
    uint32_t aci0_offset;
    uint32_t aci0_size;
    uint32_t acid_offset;
    uint32_t acid_size;
    uint32_t acid_flags;
    uint32_t memory_region; /* ACID Flags bits 2-5: 0 = Application. */
    bool is_switch2_layout; /* ACID body at acid+0x300 (RSA-3072 NPDM). */
    bool has_fsp_srv;       /* Client access to fsp-srv in the ACI0 SAC. */
    bool has_ro_service;    /* Client access to ldr:ro in the SAC. */
    bool has_bsd_service;   /* Client access to bsd:u or bsd:s. */
} NpdmInfo;

/* Parses Switch 2 (ACID body at acid+0x300) and Switch 1 (acid+0x200)
 * NPDM layouts without verifying signatures. */
bool npdmInspect(const uint8_t* data, size_t size, NpdmInfo* out);

bool npdmTitleIdInRange(const NpdmInfo* info, uint64_t title_id);

/* True for an Application memory-region NPDM whose SAC grants fsp-srv and a
 * RO service, the two capabilities the NRO host needs. */
bool npdmIsDonorApplication(const NpdmInfo* info);

/* Copies the donor NPDM with ACI0 program_id rewritten to title_id. The
 * caller owns `out`; signing is untouched because the donor ACID already
 * allowed the range. */
bool npdmPatchProgramId(const uint8_t* data, size_t size, uint64_t title_id,
                        uint8_t* out, size_t out_cap, size_t* out_size);
