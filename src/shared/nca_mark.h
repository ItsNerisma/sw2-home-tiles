/*
 * NCA header mark and donor CodeVerificationData layout.
 *
 * The FS code-info patch reads these fields from the program NCA header and
 * passes them to Loader instead of the empty CodeVerificationData of an
 * unsigned plaintext NCA. Keep the offsets in sync with fs_patch_code.c and
 * the cave program it emits.
 */
#pragma once

#include <stdint.h>

#define NCA_MARK_MAGIC "IWasHere"
#define NCA_MARK_MAGIC_BYTES 8u

#define NCA_CODE_INFO_BYTES 0x1a4u
#define NCA_CODE_INFO_HASH_OFFSET 0x180u
#define NCA_CODE_INFO_SIGNED_OFFSET 0x1a0u

#define NCA_MARK_PLACE_OFFSET 0x08u
#define NCA_MARK_SIZE_OFFSET 0x0cu
#define NCA_MARK_BOUND_OFFSET 0x10u
#define NCA_MARK_HASH_OFFSET 0x30u

#define NCA_MARK_HEADER_AREA 0x200u
#define NCA_MARK_BODY_OFFSET 0x200u
#define NCA_MARK_BODY_BYTES 0x200u
#define NCA_MARK_MIN_SIGNATURE_BYTES 0x100u
#define NCA_MARK_MAX_SIGNATURE_BYTES 0x180u
#define NCA_MARK_LIMIT 0xc00u

_Static_assert(NCA_MARK_MAGIC_BYTES == 8u, "marker magic must be one qword");
