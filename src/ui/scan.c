/* SPDX-License-Identifier: LicenseRef-TBD
 *
 * QR scanning screen. The outer camera delivers 400x240 RGB565 frames; every second frame goes to
 * the decoder in src/core/qr.c. The preview is a grey grid of 4 px cells (100x60), enough to aim.
 * If no frame arrives for 3 s the bottom screen shows the camera error code, so a camera that does
 * not deliver frames can be told apart from a code that is not recognised.
 */
#include "scan.h"

#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

#include "qr.h"
#include "ui.h"

#define CAM_W 400
#define CAM_H 240
#define CELL 4

typedef struct stats {
    unsigned frames;
    unsigned restarts;
    Result rc;
    u64 t0;
} stats;

static bool camera_start(u32 *max_bytes)
{
    if (R_FAILED(camInit())) return false;
    bool ok = R_SUCCEEDED(CAMU_SetSize(SELECT_OUT1, SIZE_CTR_TOP_LCD, CONTEXT_A)) &&
              R_SUCCEEDED(CAMU_SetOutputFormat(SELECT_OUT1, OUTPUT_RGB_565, CONTEXT_A)) &&
              R_SUCCEEDED(CAMU_SetNoiseFilter(SELECT_OUT1, true)) &&
              R_SUCCEEDED(CAMU_SetAutoExposure(SELECT_OUT1, true)) &&
              R_SUCCEEDED(CAMU_SetAutoWhiteBalance(SELECT_OUT1, true)) &&
              R_SUCCEEDED(CAMU_SetTrimming(PORT_CAM1, false)) &&
              R_SUCCEEDED(CAMU_GetMaxBytes(max_bytes, CAM_W, CAM_H)) &&
              R_SUCCEEDED(CAMU_SetTransferBytes(PORT_CAM1, *max_bytes, CAM_W, CAM_H)) &&
              R_SUCCEEDED(CAMU_Activate(SELECT_OUT1)) &&
              R_SUCCEEDED(CAMU_ClearBuffer(PORT_CAM1)) &&
              R_SUCCEEDED(CAMU_StartCapture(PORT_CAM1));
    if (!ok) camExit();
    return ok;
}

static void camera_stop(void)
{
    CAMU_StopCapture(PORT_CAM1);
    CAMU_Activate(SELECT_NONE);
    camExit();
}

static unsigned grey_of(unsigned p)
{
    return (77 * ((p >> 11) << 3) + 150 * (((p >> 5) & 63) << 2) + 29 * ((p & 31) << 3)) >> 8;
}

static void draw(const uint16_t *frame, bool have_frame, const stats *st)
{
    ui_frame_begin();
    ui_select_top();
    if (have_frame) {
        ui_clear(ui_color_ink());
        ui_rect(0, 0, CAM_W, CAM_H, ui_rgb(0, 0, 0));
        for (int cy = 0; cy < CAM_H / CELL; cy++) {
            for (int cx = 0; cx < CAM_W / CELL; cx++) {
                unsigned g = grey_of(frame[(cy * CELL + CELL / 2) * CAM_W + cx * CELL + CELL / 2]);
                ui_rect_flat((float)(cx * CELL), (float)(cy * CELL), CELL, CELL, ui_rgb(g, g, g));
            }
        }
    } else {
        ui_clear(ui_color_sky_bg());
        ui_wave(200, 96, 140, 8);
        ui_head_center(0, CAM_W, 150, 0.8f, ui_color_ink(), "Starting the camera...");
    }
    float k = 28, pulse = have_frame ? 3.0f * sinf(ui_sec() * 4.0f) * 0.5f + 1.5f : 0.0f;
    const float x0 = 120 - pulse, y0 = 24 - pulse, x1 = 280 + pulse, y1 = 184 + pulse;
    for (int pass = 0; pass < (have_frame ? 2 : 0); pass++) {
        u32 c = pass == 0 ? ui_color_ink() : ui_color_blush();
        float t = pass == 0 ? 8.0f : 4.0f;
        ui_line(x0, y0, x0 + k, y0, t, c); ui_line(x0, y0, x0, y0 + k, t, c);
        ui_line(x1, y0, x1 - k, y0, t, c); ui_line(x1, y0, x1, y0 + k, t, c);
        ui_line(x0, y1, x0 + k, y1, t, c); ui_line(x0, y1, x0, y1 - k, t, c);
        ui_line(x1, y1, x1 - k, y1, t, c); ui_line(x1, y1, x1, y1 - k, t, c);
        for (int i = 0; i < 4; i++) ui_circle(i & 1 ? x1 : x0, i & 2 ? y1 : y0, t / 2, c);
    }
    const char *cap = "Point the camera at ZenFM's QR code";
    float cw = ui_text_width(0.45f, cap) + 28;
    ui_round_rect((UI_TOP_W - cw) / 2 + 2, 204 + 2, cw, 26, 13, ui_color_ink());
    ui_round_rect((UI_TOP_W - cw) / 2, 204, cw, 26, 13, ui_color_card());
    ui_text_center_v((UI_TOP_W - cw) / 2, cw, 217, 0.45f, ui_color_ink(), cap);

    ui_select_bottom();
    ui_clear(ui_color_bg());
    ui_head_center(0, UI_BOT_W, 24, 0.8f, ui_color_ink(), "Scan QR code");
    ui_circle(160, 78, 26, ui_color_blush_bg());
    ui_icon_camera(160, 78, 14, ui_color_blush());
    ui_head_center(0, UI_BOT_W, 124, 0.55f, ui_color_ink(), have_frame ? "Looking for a QR code..." : "Starting...");
    if (have_frame) ui_wave(160, 146, 96, 4);
    bool broken = st->frames == 0 && osGetTime() - st->t0 > 3000;
    if (!broken)
        ui_text_wrap(24, 160, 272, 0.38f, ui_color_muted(),
                     "On the other device, open ZenFM and show its QR code. Hold the 3DS 20-30 cm away. The code only carries the address.");
    if (broken) {
        char diag[80];
        snprintf(diag, sizeof diag, "No image from the camera (error 0x%08X).", (unsigned)st->rc);
        ui_round_rect(8, 164, 304, 24, 12, ui_color_danger_bg());
        ui_text_fit(16, 164 + 12 - 15.5f * 0.38f, 0.38f, ui_color_danger(), diag, 288);
    }
    ui_button_key(8, 200, 304, 30, "Cancel", "B", 0.6f, UI_BTN_QUIET);
    ui_frame_end();
}

scan_result scan_qr(char *text, size_t text_size)
{
    bb_qr *q = bb_qr_new(CAM_W, CAM_H);
    uint16_t *frame = calloc((size_t)CAM_W * CAM_H, sizeof *frame);
    u32 max_bytes = 0;
    if (!q || !frame || !camera_start(&max_bytes)) {
        bb_qr_free(q);
        free(frame);
        return SCAN_NO_CAMERA;
    }

    scan_result res = SCAN_CANCELLED;
    stats st = {0, 0, 0, osGetTime()};
    bool have_frame = false;
    Handle ev = 0;
    bool pending = false;
    Handle err_ev = 0;
    if (R_FAILED(CAMU_GetBufferErrorInterruptEvent(&err_ev, PORT_CAM1))) err_ev = 0;

    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown();
        if (down & (KEY_B | KEY_START | KEY_SELECT)) break;
        if (down & KEY_TOUCH) {
            touchPosition tp;
            hidTouchRead(&tp);
            if (ui_in(tp.px, tp.py, 8, 200, 304, 30)) break;
        }

        if (!pending) {
            st.rc = CAMU_SetReceiving(&ev, frame, PORT_CAM1, (u32)CAM_W * CAM_H * 2, (s16)max_bytes);
            pending = R_SUCCEEDED(st.rc);
        }
        if (pending && R_SUCCEEDED(svcWaitSynchronization(ev, 100000000LL))) { /* 100 ms; a timeout keeps it pending */
            svcCloseHandle(ev);
            pending = false;
            have_frame = true;
            st.frames++;
            if ((st.frames & 1) == 0 && bb_qr_scan_rgb565(q, frame, text, text_size)) {
                res = SCAN_OK;
                break;
            }
        }
        if (err_ev && R_SUCCEEDED(svcWaitSynchronization(err_ev, 0))) {
            if (pending) {
                svcCloseHandle(ev);
                pending = false;
            }
            CAMU_ClearBuffer(PORT_CAM1);
            CAMU_StartCapture(PORT_CAM1);
            st.restarts++;
        }
        draw(frame, have_frame, &st);
    }
    camera_stop();
    if (pending) { /* the camera must be done writing into frame[] before it is freed */
        svcWaitSynchronization(ev, 500000000LL);
        svcCloseHandle(ev);
    }
    if (err_ev) svcCloseHandle(err_ev);
    bb_qr_free(q);
    free(frame);
    return res;
}
