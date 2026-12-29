#pragma once

#include <stdbool.h>
#include <stdint.h>

// The main thread owns the catalog and registry. Tiles are installed only once
// the FS patches are ready, which allow_install tells.
bool homePrepareDirectories(void);
bool homeStart(void);
uint32_t homePoll(uint64_t running_id, bool allow_install);
void homeStop(uint64_t running_id);
