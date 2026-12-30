#pragma once

#include <stdbool.h>

#include "manager/release.h"

/* Looks in the background for a release newer than this build. */

/* Also opens the network services, which the download needs. Returns false
 * when the check could not start. */
bool updaterStart(void);

/* True once, when the check has finished. *newer is then the newer release,
 * valid until updaterStop, or NULL; *error says why the check failed, or is
 * NULL. */
bool updaterPoll(const Release** newer, const char** error);

/* Waits for the check to end and closes the network services. */
void updaterStop(void);
