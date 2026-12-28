/* SPDX-License-Identifier: LicenseRef-TBD
 * Library screen: KOReader and 3DS tabs; copy, move and delete in both directions; transfer queue. */
#ifndef BB_BROWSER_H
#define BB_BROWSER_H

#include <stdbool.h>

#include "config.h"

/*
 * Runs until the user leaves. Returns true if the app should quit (START, the Exit button or the
 * HOME menu), false to go back to the connect screen (the Back button or SELECT).
 * cfg must hold a validated URL and token.
 */
bool browser_run(const bb_config *cfg);

#endif
