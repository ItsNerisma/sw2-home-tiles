#pragma once

#include "mounter/registry.h"

/* Stopping the plugin removes its tiles from HOME, and starting it puts them
 * back in front. Save the order before they are removed; the next start reads
 * it, and homeOrderPoll applies it once the tiles are back. */
void homeOrderSave(uint64_t title_base);
void homeOrderStart(void);

/* Call before reinstalling tiles, which puts them in front, with the current
 * listing. homeOrderPoll then puts every title back in its place. */
void homeOrderKeep(const RegistryMenu* menu, uint64_t title_base);

/* Call once per start, before the tiles are installed. When some are missing
 * from HOME and no order was saved, an older plugin removed them: put the games
 * in front, since the order they had is lost. */
void homeOrderCheckStart(const RegistryMenu* menu,
                         const MounterTitleRecord* const installed[]);

/* Call at every poll, even when the order cannot be applied yet, so that a
 * launch is not missed. */
void homeOrderObserve(uint64_t running_id);

/* Reuse the listing unless installation changed it. */
void homeOrderPoll(RegistryMenu* menu, bool menu_changed);
void homeOrderStop(void);
