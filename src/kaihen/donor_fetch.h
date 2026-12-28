#pragma once

#include <stdbool.h>

#include "mounter/donor.h"

/* Extracts an Application donor NPDM and its signed code_info from one of
 * the console's installed titles. The caller must have applied the FS
 * patches (NCA reader, external-key gate, ticket-save mount) and initialized
 * FS first. Returns false when no installed Application can serve as donor;
 * *out is cleared in that case. */
bool donorFetchInstalled(DonorNpdm* out);
