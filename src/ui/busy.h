/* SPDX-License-Identifier: LicenseRef-TBD
 * "Please wait" page while a slow task runs on a worker thread.
 * While it runs the task owns its data (nothing else may touch it) and must not draw. */
#ifndef BB_BUSY_H
#define BB_BUSY_H

#include <stdbool.h>

typedef void (*bb_task_fn)(void *ctx);

void ui_busy_run(const char *title, const char *detail, bb_task_fn fn, void *ctx);

void ui_wait_draw(const char *title, const char *detail);

/* start() returns NULL if no thread could be made (the work has NOT run: do it inline). */
typedef struct bb_worker bb_worker;
bb_worker *bb_worker_start(bb_task_fn fn, void *ctx);
bool bb_worker_done(const bb_worker *w);
void bb_worker_join(bb_worker *w); /* waits, then frees */

#endif
