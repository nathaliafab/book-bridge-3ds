/* SPDX-License-Identifier: LicenseRef-TBD */
#include "busy.h"

#include <3ds.h>
#include <stdlib.h>

#include "ui.h"

#define WORKER_STACK (256 * 1024)

struct bb_worker {
    Thread th;
    bb_task_fn fn;
    void *ctx;
    volatile int done;
};

static void worker_main(void *arg)
{
    bb_worker *w = arg;
    w->fn(w->ctx);
    __sync_synchronize();
    w->done = 1;
}

bb_worker *bb_worker_start(bb_task_fn fn, void *ctx)
{
    bb_worker *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    w->fn = fn;
    w->ctx = ctx;
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    /* lower priority than the UI thread so a download never delays a frame */
    w->th = threadCreate(worker_main, w, WORKER_STACK, prio + 1, -2, false);
    if (!w->th) {
        free(w);
        return NULL;
    }
    return w;
}

bool bb_worker_done(const bb_worker *w) { return w->done != 0; }

void bb_worker_join(bb_worker *w)
{
    if (!w) return;
    threadJoin(w->th, U64_MAX);
    threadFree(w->th);
    free(w);
}

void ui_wait_draw(const char *title, const char *detail)
{
    ui_frame_begin();
    ui_select_top();
    ui_clear(ui_color_bg());
    ui_hero(88, 0.32f);
    ui_head_center(0, UI_TOP_W, 168, 0.8f, ui_color_ink(), title);
    if (detail) {
        if (ui_text_width(0.42f, detail) <= 360) ui_text_center_v(0, UI_TOP_W, 192, 0.42f, ui_color_muted(), detail);
        else ui_text_fit(20, 192 - 15.5f * 0.42f, 0.42f, ui_color_muted(), detail, 360);
    }
    ui_water(214);
    ui_select_bottom();
    ui_clear(ui_color_bg());
    ui_wave(160, 104, 120, 9);
    ui_head_center(0, UI_BOT_W, 146, 0.6f, ui_color_muted(), "Working...");
    ui_frame_end();
}

void ui_busy_run(const char *title, const char *detail, bb_task_fn fn, void *ctx)
{
    ui_transition();
    bb_worker *w = bb_worker_start(fn, ctx);
    if (!w) {
        ui_wait_draw(title, detail);
        fn(ctx);
        return;
    }
    while (!bb_worker_done(w)) {
        if (!aptMainLoop()) break; /* quitting: stop animating but still wait for the task */
        ui_wait_draw(title, detail);
    }
    bb_worker_join(w);
    ui_transition();
}
