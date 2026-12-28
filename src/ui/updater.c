/* SPDX-License-Identifier: LicenseRef-TBD */
#include "updater.h"

#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>

#include "busy.h"
#include "platform.h"
#include "ui.h"

#ifndef BB_VERSION
#error "BB_VERSION comes from VERSION in the Makefile"
#endif

#define CHECK_MS 5000

#define YES_Y 112
#define YES_H 44
#define NO_Y 164
#define NO_H 36

typedef enum choice { CHOICE_NO, CHOICE_YES, CHOICE_QUIT } choice;

typedef struct check_job {
    bb_release rel;
    bb_status r;
    volatile bool cancel;
} check_job;

static void check_task(void *c)
{
    check_job *j = c;
    j->r = bb_platform_update_check(&j->rel, &j->cancel);
}

static bool find_update(bb_release *rel)
{
    bb_version mine;
    if (!bb_platform_update_supported() || !bb_platform_wifi_connected() || !bb_version_parse(BB_VERSION, &mine))
        return false;
    check_job *j = calloc(1, sizeof *j);
    if (!j) return false;
    bb_worker *w = bb_worker_start(check_task, j);
    if (!w) {
        free(j);
        return false;
    }
    u64 start = osGetTime();
    while (!bb_worker_done(w)) {
        if (!aptMainLoop() || osGetTime() - start > CHECK_MS) {
            /* A DNS lookup cannot be interrupted: do not wait. The worker still uses j, so both leak. */
            j->cancel = true;
            return false;
        }
        hidScanInput(); /* so the A that launched the app does not answer the next screen */
        ui_wait_draw("Checking for updates...", NULL);
    }
    bb_worker_join(w);
    bool newer = j->r == BB_OK && bb_version_cmp(j->rel.version, mine) > 0;
    *rel = j->rel;
    free(j);
    return newer;
}

static void draw_question(const char *title, const char *l1, const char *l2, const char *yes, const char *no, bool alert)
{
    ui_frame_begin();
    ui_select_top();
    ui_clear(ui_color_bg());
    if (alert) ui_icon_alert(200, 64, 20, ui_color_danger(), ui_color_danger_bg());
    else ui_hero(74, 0.12f);
    ui_head_center(0, UI_TOP_W, 140, 0.9f, alert ? ui_color_danger() : ui_color_ink(), title);
    ui_text_center_v(0, UI_TOP_W, 168, ui_text_fit_scale(0.5f, 376, l1), ui_color_ink(), l1);
    ui_text_center_v(0, UI_TOP_W, 188, ui_text_fit_scale(0.42f, 376, l2), ui_color_muted(), l2);
    ui_water(214);
    ui_select_bottom();
    ui_clear(ui_color_bg());
    ui_wave(160, 60, 120, 9);
    if (yes) ui_button_key(8, YES_Y, 304, YES_H, yes, "A", 0.8f, UI_BTN_PRIMARY);
    ui_button_key(8, NO_Y, 304, NO_H, no, "B", 0.6f, yes ? UI_BTN_QUIET : UI_BTN_PRIMARY);
    ui_frame_end();
}

static choice ask(const char *title, const char *l1, const char *l2, const char *yes, const char *no, bool alert)
{
    choice c = CHOICE_QUIT;
    ui_transition();
    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown();
        if (yes && (down & KEY_A)) { c = CHOICE_YES; break; }
        if (down & KEY_B) { c = CHOICE_NO; break; }
        if (down & KEY_TOUCH) {
            touchPosition tp;
            hidTouchRead(&tp);
            if (yes && ui_in(tp.px, tp.py, 8, YES_Y, 304, YES_H)) { c = CHOICE_YES; break; }
            if (ui_in(tp.px, tp.py, 8, NO_Y, 304, NO_H)) { c = CHOICE_NO; break; }
        }
        draw_question(title, l1, l2, yes, no, alert);
    }
    ui_transition();
    return c;
}

typedef struct update_job {
    const bb_release *rel;
    bb_status r;
    unsigned long code;
    volatile bool cancel;
    volatile bool installing;
    volatile uint32_t done;
} update_job;

static void update_task(void *c)
{
    update_job *j = c;
    j->r = bb_platform_update_download(j->rel, &j->cancel, &j->done);
    if (j->r == BB_OK && j->cancel) j->r = BB_ERR_CANCELLED;
    if (j->r == BB_OK) {
        j->done = 0;
        j->installing = true;
        j->r = bb_platform_update_install(&j->done, &j->code);
    }
    bb_platform_update_discard();
}

static void draw_update(const update_job *j)
{
    bool installing = j->installing;
    float frac = ui_clamp01((float)j->done / (float)j->rel->size);
    char pct[16];
    snprintf(pct, sizeof pct, "%d%%", (int)(frac * 100.0f));
    ui_frame_begin();
    ui_select_top();
    ui_clear(ui_color_bg());
    ui_hero(74, 0.4f);
    ui_head_center(0, UI_TOP_W, 140, 0.8f, ui_color_ink(), installing ? "Installing the update..." : "Downloading the update...");
    ui_progress(50, 162, 300, 14, frac, ui_color_sky());
    ui_text_center_v(0, UI_TOP_W, 192, 0.45f, ui_color_muted(), installing ? "Do not turn off the console." : pct);
    ui_water(214);
    ui_select_bottom();
    ui_clear(ui_color_bg());
    ui_wave(160, 60, 120, 9);
    if (installing) ui_head_center(0, UI_BOT_W, NO_Y + NO_H / 2.0f, 0.6f, ui_color_muted(), "Book Bridge will reopen by itself.");
    else ui_button_key(8, NO_Y, 304, NO_H, j->cancel ? "Cancelling..." : "Cancel", "B", 0.6f, UI_BTN_QUIET);
    ui_frame_end();
}

static void run_update(update_job *j)
{
    bb_worker *w = bb_worker_start(update_task, j);
    if (!w) {
        j->r = BB_ERR_NOMEM;
        return;
    }
    bool home = aptIsHomeAllowed(), sleep = aptIsSleepAllowed();
    aptSetHomeAllowed(false);
    aptSetSleepAllowed(false);
    ui_transition();
    while (!bb_worker_done(w)) {
        if (!aptMainLoop()) j->cancel = true;
        hidScanInput();
        u32 down = hidKeysDown();
        if (down & KEY_B) j->cancel = true;
        if (down & KEY_TOUCH) {
            touchPosition tp;
            hidTouchRead(&tp);
            if (ui_in(tp.px, tp.py, 8, NO_Y, 304, NO_H)) j->cancel = true;
        }
        draw_update(j);
    }
    bb_worker_join(w);
    aptSetSleepAllowed(sleep);
    aptSetHomeAllowed(home);
    ui_transition();
}

static const char *reason(const update_job *j)
{
    if (j->installing) return j->r == BB_ERR_INTEGRITY ? "The file is not Book Bridge." : "The console refused the installation.";
    switch (j->r) {
    case BB_ERR_NETWORK: return "The download failed. Check your Wi-Fi and try again later.";
    case BB_ERR_NO_SPACE: return "There is not enough free space on the SD card.";
    case BB_ERR_INTEGRITY: return "The downloaded file is incomplete or damaged.";
    case BB_ERR_IO: return "Could not write the file to the SD card.";
    default: return bb_status_str(j->r);
    }
}

bool bb_updater_run(void)
{
    bb_release rel;
    if (!find_update(&rel)) {
        ui_transition();
        return false;
    }
    char versions[64], size[48];
    snprintf(versions, sizeof versions, "Version %d.%d.%d is out. You have %s.", rel.version.major, rel.version.minor,
             rel.version.micro, BB_VERSION);
    snprintf(size, sizeof size, "Download: %.1f MB. Your settings are kept.", (double)rel.size / 1e6);
    choice c = ask("Update available", versions, size, "Update now", "Not now", false);
    if (c != CHOICE_YES) return c == CHOICE_QUIT;

    update_job j = {.rel = &rel};
    run_update(&j);
    if (j.r == BB_OK) {
        bb_platform_update_relaunch();
        return true;
    }
    if (j.r == BB_ERR_CANCELLED) return false;
    char detail[64] = "You can keep using this version.";
    if (j.code) snprintf(detail, sizeof detail, "You can keep using this version. Error 0x%08lX", j.code);
    return ask("Update failed", reason(&j), detail, NULL, "Open Book Bridge", true) == CHOICE_QUIT;
}
