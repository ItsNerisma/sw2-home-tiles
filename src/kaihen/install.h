#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "mounter/registry.h"

/* Loads the donor cached on SD (or scans the SD layout) and prepares the
 * title range for NSO tiles. Returns false when no usable Application donor
 * is present; the NRO catalog still works in that case. */
bool installStart(const char* sd_root);

/* True when a usable donor file is on the SD card. Cheap enough to call on
 * each poll while there is no donor; installStart then loads the file. */
bool installDonorOnSd(const char* sd_root);

/* Fetches a donor from an installed Application once the FS patches are
 * ready, saves it beside the SD cache, and prepares the NSO installer. Must
 * run after fsPatchReady(); returns false when no installed Application can
 * provide a donor. */
bool installAcquire(const char* sd_root);

/* True after installStart found a usable donor. */
bool installAvailable(void);

/* First title id of the donor range, or 0 when installStart failed. */
uint64_t installTitleBase(void);

/* True when title_id belongs to the donor range and this catalog. */
bool installAllowsTitleId(uint64_t title_id);

/* Reads the settings that change the contents of every tile. Returns true when
 * the next installPoll will reinstall tiles for that reason. */
bool installReadSettings(uint64_t running_id);

/* Reconciles tiles with the registry: an application NSO is embedded as
 * main, an NRO is embedded as an NRO host forwarder. installed is the current
 * snapshot from registryListMounterTitles() indexed by slot. The caller owns
 * the registry and has verified the snapshot is complete. Returns true if
 * the HOME listing may have changed during reconciliation. */
bool installPoll(uint64_t running_id,
                 const MounterTitleRecord* const installed[]);

/* Retracts tiles registered or re-registered by this run and keeps their
 * contents, matching the plugin's clean-shutdown policy. The next start
 * adopts and re-registers them. */
void installStop(uint64_t running_id);
