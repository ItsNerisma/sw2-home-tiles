#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../shared/nca_mark.h"

#define NCA_INDEX_PROGRAM 0u
#define NCA_INDEX_CONTROL 1u
#define NCA_INDEX_META 2u
#define NCA_COUNT 3u

#define NCA_INSTALL_META_BYTES 0x60u

typedef struct {
    const uint8_t* main_nso;
    size_t main_nso_len;
    const uint8_t* donor_npdm;
    size_t donor_npdm_len;
    const uint8_t* donor_code_info;
    size_t donor_code_info_len;
    uint64_t title_id;
    const char* name;
    const char* author;
    const char* version;
    const uint8_t* icon_jpeg; /* NULL or invalid uses the default icon. */
    size_t icon_jpeg_len;
} NcaTitleInput;

typedef struct {
    uint8_t* nca[NCA_COUNT];
    size_t nca_size[NCA_COUNT];
    uint8_t digest[NCA_COUNT][32];
    uint8_t content_id[NCA_COUNT][16];
    uint8_t cnmt[0xC0];
} NcaTitleSet;

/* Builds the three plaintext NCAs for one title: Program (exefs with the main
 * NSO, patched donor NPDM and the IWasHere CodeVerificationData mark),
 * Control (NACP + icon) and Meta (CNMT). donor_code_info must be the 0x1a4
 * signed bytes from fsp-ldr (or a donor codeinfo.bin). */
bool ncaBuildTitleSet(const NcaTitleInput* input, NcaTitleSet* out, char* err,
                      size_t err_cap);

void ncaTitleSetFree(NcaTitleSet* set);

/* Serialized nn::ncm content meta passed to IContentMetaDatabase::Set: header,
 * application extended header and ContentInfo entries for Meta, Program and
 * Control. */
bool ncaBuildInstallMeta(const NcaTitleSet* set,
                         uint8_t out[NCA_INSTALL_META_BYTES]);
