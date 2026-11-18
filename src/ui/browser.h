/* SPDX-License-Identifier: LicenseRef-TBD
 * Library screen: Kindle tab (browse, download) and 3DS tab (send, delete). */
#ifndef BB_BROWSER_H
#define BB_BROWSER_H

#include <stdbool.h>

#include "config.h"

/*
 * Runs until the user leaves. Returns true if the app should quit (START or the HOME menu),
 * false to go back to the connect screen (SELECT). cfg must hold a validated URL and token.
 */
bool browser_run(const bb_config *cfg);

#endif
