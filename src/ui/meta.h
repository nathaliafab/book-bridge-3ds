/* SPDX-License-Identifier: LicenseRef-TBD
 * Title, author and cover of the selected EPUB, read in the background and cached. */
#ifndef BB_UI_META_H
#define BB_UI_META_H

#include <stdbool.h>
#include <stdint.h>

#include "zenfm_api.h"

typedef struct ui_meta {
    char title[160];
    char author[96];
    bool has_cover;
} ui_meta;

/*
 * Call once per frame with the selected EPUB (path NULL when none). Returns its metadata once it is
 * ready, NULL before that or when it could not be read. A KOReader book (remote) is only fetched while
 * net_ok, because the network is shared with transfers.
 */
const ui_meta *ui_meta_track(bb_api *api, const char *path, int64_t size, bool remote, bool net_ok);

/* Draws the cover (aspect kept, centred in the box). Nothing when m has none. */
void ui_meta_draw_cover(const ui_meta *m, float x, float y, float w, float h);

/* Cancels and waits for the background read: call before anything else uses the network. */
void ui_meta_quiesce(void);
void ui_meta_clear(void);

#endif
