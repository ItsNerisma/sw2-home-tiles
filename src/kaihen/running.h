#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Returns the program id of the running application, game or tile, or 0. */
uint64_t runningApplicationId(void);

/* True while any application runs, even one whose id cannot be read. */
bool applicationIsRunning(void);
