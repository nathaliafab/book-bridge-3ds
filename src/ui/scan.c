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
#include <string.h>

#include "qr.h"
#include "ui.h"

#define CAM_W 400
#define CAM_H 240
#define CELL 4

typedef struct stats {
    unsigned frames;   /* frames received */
    unsigned restarts; /* times the camera reported a lost buffer and was restarted */
    Result rc;         /* last CAMU_SetReceiving result */
    u64 t0;            /* when the scan started (ms), to tell "still starting" from "no frames" */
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
    ui_clear(ui_rgb(0x10, 0x18, 0x17));
    if (have_frame) {
        ui_rect(0, 0, CAM_W, CAM_H, ui_rgb(0, 0, 0));
        for (int cy = 0; cy < CAM_H / CELL; cy++) {
            for (int cx = 0; cx < CAM_W / CELL; cx++) {
                unsigned g = grey_of(frame[(cy * CELL + CELL / 2) * CAM_W + cx * CELL + CELL / 2]);
                ui_rect_flat((float)(cx * CELL), (float)(cy * CELL), CELL, CELL, ui_rgb(g, g, g));
            }
        }
    } else {
        ui_text_center(0, CAM_W, 100, 0.6f, ui_rgb(0xD7, 0xF3, 0xEA), "Starting the camera...");
    }
    /* viewfinder corners: a square, because QR codes are square */
    u32 mint = ui_color_tint();
    const float x0 = 120, y0 = 24, x1 = 280, y1 = 184, k = 28;
    ui_line(x0, y0, x0 + k, y0, 4, mint); ui_line(x0, y0, x0, y0 + k, 4, mint);
    ui_line(x1, y0, x1 - k, y0, 4, mint); ui_line(x1, y0, x1, y0 + k, 4, mint);
    ui_line(x0, y1, x0 + k, y1, 4, mint); ui_line(x0, y1, x0, y1 - k, 4, mint);
    ui_line(x1, y1, x1 - k, y1, 4, mint); ui_line(x1, y1, x1, y1 - k, 4, mint);
    ui_rect(0, 208, CAM_W, 32, ui_color_dark());
    ui_text_center(0, CAM_W, 216, 0.5f, ui_color_card(), "Point the camera at ZenFM's QR code");

    ui_select_bottom();
    ui_clear(ui_color_bg());
    ui_text(14, 6, 0.6f, ui_color_ink(), "Scan QR code");
    ui_text(14, 40, 0.45f, ui_color_ink(), "On the Kindle, open ZenFM and show the");
    ui_text(14, 58, 0.45f, ui_color_ink(), "QR code with its address. Hold the 3DS");
    ui_text(14, 76, 0.45f, ui_color_ink(), "20-30 cm away and keep it steady.");
    ui_text(14, 110, 0.42f, ui_color_muted(), "The code only carries the address.");
    ui_text(14, 126, 0.42f, ui_color_muted(), "You still enter the API token yourself.");
    /* the top screen already says "Starting the camera..." until the first frame arrives */
    if (have_frame) ui_text(14, 156, 0.45f, ui_color_primary(), "Looking for a QR code...");
    /* camera diagnostics only when something is wrong: no frame after 3 s */
    if (st->frames == 0 && osGetTime() - st->t0 > 3000) {
        char diag[80];
        snprintf(diag, sizeof diag, "No image from the camera (error 0x%08X).", (unsigned)st->rc);
        ui_text_fit(14, 176, 0.38f, ui_color_danger(), diag, 292);
    }
    ui_button(12, 196, 296, 30, "B: Cancel", 0.55f, UI_BTN_OUTLINE);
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
    bool pending = false; /* a receive into frame[] is in flight */
    Handle err_ev = 0;    /* signalled when the camera drops a buffer */
    if (R_FAILED(CAMU_GetBufferErrorInterruptEvent(&err_ev, PORT_CAM1))) err_ev = 0;

    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown();
        if (down & (KEY_B | KEY_START | KEY_SELECT)) break;
        if (down & KEY_TOUCH) {
            touchPosition tp;
            hidTouchRead(&tp);
            if (ui_in(tp.px, tp.py, 12, 196, 296, 30)) break;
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
        if (err_ev && R_SUCCEEDED(svcWaitSynchronization(err_ev, 0))) { /* lost data: restart the capture */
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
