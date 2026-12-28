#pragma once

#include <stdint.h>

/* Returns the program id of the application HEN currently knows as running,
 * or 0 when HEN/RO cannot name one. The plugin cannot call pm:dmnt itself
 * (the migration NPDM lacks it), so HEN's homebrew command is the source. */
uint64_t runningApplicationId(void);
