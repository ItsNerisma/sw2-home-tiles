#pragma once

#include <stdbool.h>
#include <stdint.h>

// The main thread owns the catalog and registry. Only an active dispatcher
// may change HOME visibility. NSO application content is installed by the
// separate installer once the FS patches are ready.
bool homePrepareDirectories(void);
bool homeStart(bool manage_records);
uint32_t homePoll(uint64_t running_id, bool allow_nso);
bool homeCanLaunch(uint64_t id, const char* path);
void homeStop(uint64_t running_id);
