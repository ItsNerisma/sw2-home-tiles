#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FS_PATCH_CODE_CAVES 11u
#define FS_PATCH_READER_CAVES 13u
#define FS_PATCH_HDRCRYPTO_CAVES 8u
#define FS_PATCH_HDRCHECK_CAVES 5u
#define FS_PATCH_CODE_CAVE_BYTES 16u

/* Builds the cave program that replaces FUN_001e8950's code-info zeroing.
 * `caves` holds FS_PATCH_CODE_CAVES distinct 16-byte-aligned addresses in FS
 * text; `out` receives one 16-byte block per cave. */
bool fsPatchBuildCodeInfo(const uint64_t caves[FS_PATCH_CODE_CAVES],
                          uint64_t site,
                          uint8_t out[FS_PATCH_CODE_CAVES]
                                    [FS_PATCH_CODE_CAVE_BYTES]);

/* Builds SeedSwap's "NCA reader" wrapper around FUN_0002de60 (13 caves). On
 * a mode-1 failure it retries with mode 0 and marks the object's byte 3.
 * This fallback applies to every NCA, not only Home Tiles. */
bool fsPatchBuildReader(const uint64_t caves[FS_PATCH_READER_CAVES],
                        uint64_t site,
                        uint8_t out[FS_PATCH_READER_CAVES]
                                  [FS_PATCH_CODE_CAVE_BYTES]);

/* Builds the conditional header-crypto pass-through for FUN_00035aa0 at
 * `site` (its second instruction). Home Tiles blocks skip XTS: the marked
 * Home Tiles storage carries a magic tweak base set by fsPatchBuildHeaderCheck,
 * and its header blocks are recognized by the IWasHere mark or title ID. All
 * other blocks keep the stock XTS transform. */
bool fsPatchBuildHeaderCrypto(const uint64_t caves[FS_PATCH_HDRCRYPTO_CAVES],
                              uint64_t site,
                              uint8_t out[FS_PATCH_HDRCRYPTO_CAVES]
                                        [FS_PATCH_CODE_CAVE_BYTES]);

/* Checks the NCA title ID at the stock TBZ/TBNZ site. Home Tiles skip the
 * rejection branch and stamp the magic tweak base into the storage wrapper
 * (x24) so later reads of that NCA also bypass XTS; every other title replays
 * the original branch. */
bool fsPatchBuildHeaderCheck(const uint64_t caves[FS_PATCH_HDRCHECK_CAVES],
                             uint64_t site, uint32_t stock_branch,
                             uint8_t out[FS_PATCH_HDRCHECK_CAVES]
                                       [FS_PATCH_CODE_CAVE_BYTES]);

/* Decodes a direct B/BL at `site`. */
bool fsPatchDecodeBranchTarget(uint32_t branch, uint64_t site,
                               uint64_t* target);

/* Encodes a B/BL with a 26-bit immediate when from/to are 4-byte aligned and
 * within +-128 MiB. */
bool fsPatchMakeBranch(uint32_t opcode, uint64_t from, uint64_t to,
                       uint32_t* out);
