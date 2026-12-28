#pragma once

#include <stdbool.h>
#include <switch.h>

/* Registers the title key of `program_id` with FS from the console's ticket
 * system save (fsp-srv cmd 607, the call ES makes after reading a ticket).
 * Requires the FS patch that removes the RegisterExternalKey policy gate:
 * the caller's FS policy lacks the bit 28 permission that gates cmd 607.
 *
 * Returns true when a matching ticket was found and FS accepted the key. */
bool ticketRegisterForProgram(u64 program_id);

/* Creates an ES content store (cmd 0x7d0), fills it with the installed
 * program ids (store cmds 2 and 3), then asks ES to register external keys
 * via cmif command 0x1f7 for the console tickets and the first native 04
 * title. Must run before ticketRegisterForProgram: FS returns the first
 * registered entry for a duplicate key id, and ES writes the license record
 * types accepted by OpenCodeFileSystem. */
void ticketProbeEsLicenses(const u64* program_ids, u32 program_count);

/* Frees the cached ticket store after donor acquisition. Marks the store as
 * unavailable so a later call never mounts the system save a second time. */
void ticketStoreRelease(void);

/* Closes the ES content store and session left open by
 * ticketProbeEsLicenses.  ES then runs its external-key cleanup
 * (412e0 -> bdb20 -> fsp-srv cmd 0x269 UnregisterExternalKey) and drops
 * its registry entries: a later ES refresh (3f260 -> 40800 -> cmd 607)
 * would otherwise re-register an entry with different record bytes and
 * hit FS 0x326802, which makes ES abort (2002-6452).  Call once the donor
 * has been extracted. */
void ticketReleaseEs(void);
