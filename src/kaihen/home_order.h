#pragma once

#include "mounter/registry.h"

/* Record launches before listing HOME so NS can also locate a recent game. */
uint64_t homeOrderObserve(uint64_t running_id);

/* Reuse the listing unless installation changed it. */
void homeOrderPoll(RegistryMenu* menu, bool menu_changed);
void homeOrderStop(void);
