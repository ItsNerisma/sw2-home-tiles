#pragma once

#include <stdbool.h>

/* Writes whether the console has exactly one profile. Returns false, and leaves
 * *single as it is, when the console does not answer. */
bool usersReadSingle(bool* single);
