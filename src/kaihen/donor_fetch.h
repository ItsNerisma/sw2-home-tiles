#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "mounter/donor.h"

/* Extracts a Switch 2 Application donor NPDM and its signed code_info from
 * one of the console's installed titles. The caller must have applied the FS
 * patches (NCA reader, external-key gate) and initialized
 * FS first. Returns false when no installed Switch 2 Application can serve as
 * donor; *out is cleared in that case. */
bool donorFetchInstalled(DonorNpdm* out);

/* Identifies the set of installed Switch 2 applications, game card included,
 * or returns 0 when there is none. Needs no FS patch.
 *
 * donorFetchInstalled must not run on every poll: the ticket store it reads
 * can be mounted only once until the console restarts. Call it again only
 * when this value changes. */
uint64_t donorInstalledFingerprint(void);

/* Logs the installed applications that donorFetchInstalled ignores because
 * they have no Switch 2 title id, and what the inserted game card holds.
 * Writes again only when these titles change. Never provides a donor and
 * needs no FS patch. Call it while no application runs. */
void donorLogSkipped(void);
