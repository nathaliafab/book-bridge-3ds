/* SPDX-License-Identifier: LicenseRef-TBD */
#include "ui.h"

#include <citro2d.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static C3D_RenderTarget *g_top, *g_bottom, *g_current;
static C2D_TextBuf g_buf;

/*
 * Every shape and text gets a slightly larger z than the previous one, so what is drawn later is
 * always on top regardless of the depth function citro2d uses.
 */
static float g_z;
static float nz(void)
{
    g_z += 0.0002f;
    return g_z;
}

bool ui_init(void)
{
    gfxInitDefault();
    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE)) return false;
    if (!C2D_Init(8192)) return false;
    C2D_Prepare();
    g_top = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    g_bottom = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);
    g_buf = C2D_TextBufNew(16384);
    return g_top && g_bottom && g_buf;
}

void ui_exit(void)
{
    if (g_buf) C2D_TextBufDelete(g_buf);
    C2D_Fini();
    C3D_Fini();
    gfxExit();
}

void ui_frame_begin(void)
{
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
    C2D_TextBufClear(g_buf);
    g_z = 0.05f;
}

void ui_frame_end(void) { C3D_FrameEnd(0); }

void ui_select_top(void) { g_current = g_top; }
void ui_select_bottom(void) { g_current = g_bottom; }

void ui_clear(u32 rgba)
{
    C2D_TargetClear(g_current, rgba);
    C2D_SceneBegin(g_current);
}

/* ---- shapes ---- */

void ui_rect(float x, float y, float w, float h, u32 rgba)
{
    C2D_DrawRectSolid(x, y, nz(), w, h, rgba);
}

void ui_rect_flat(float x, float y, float w, float h, u32 rgba)
{
    C2D_DrawRectSolid(x, y, g_z, w, h, rgba);
}

void ui_circle(float cx, float cy, float r, u32 rgba)
{
    C2D_DrawCircleSolid(cx, cy, nz(), r, rgba);
}

void ui_line(float x0, float y0, float x1, float y1, float thickness, u32 rgba)
{
    C2D_DrawLine(x0, y0, rgba, x1, y1, rgba, thickness, nz());
}

void ui_round_rect(float x, float y, float w, float h, float r, u32 rgba)
{
    if (r * 2 > h) r = h / 2;
    if (r * 2 > w) r = w / 2;
    ui_rect(x + r, y, w - 2 * r, h, rgba);
    ui_rect(x, y + r, w, h - 2 * r, rgba);
    ui_circle(x + r, y + r, r, rgba);
    ui_circle(x + w - r, y + r, r, rgba);
    ui_circle(x + r, y + h - r, r, rgba);
    ui_circle(x + w - r, y + h - r, r, rgba);
}

void ui_card(float x, float y, float w, float h, u32 fill, u32 line)
{
    ui_round_rect(x, y, w, h, 7.0f, line);
    ui_round_rect(x + 2, y + 2, w - 4, h - 4, 5.0f, fill);
}

static void fit_px(char *out, size_t n, const char *s, float scale, float max_px, bool keep_end);

void ui_button(float x, float y, float w, float h, const char *label, float scale, ui_btn style)
{
    u32 fill = ui_color_card(), line = 0, ink = ui_color_ink();
    bool outlined = false;
    switch (style) {
    case UI_BTN_PRIMARY: fill = ui_color_primary(); ink = ui_color_card(); break;
    case UI_BTN_DANGER:  fill = ui_color_danger(); ink = ui_color_card(); break;
    case UI_BTN_OUTLINE: outlined = true; line = ui_color_muted(); break;
    case UI_BTN_DANGER_OUTLINE: outlined = true; line = ui_color_danger(); ink = ui_color_danger(); break;
    case UI_BTN_OFF: fill = ui_color_disabled(); ink = ui_color_muted(); break;
    }
    ui_round_rect(x, y, w, h, h / 2, outlined ? line : fill);
    if (outlined) ui_round_rect(x + 2, y + 2, w - 4, h - 4, h / 2 - 2, fill);
    char buf[96];
    fit_px(buf, sizeof buf, label, scale, w - 12, false);
    ui_text_center_v(x, w, y + h / 2, scale, ink, buf);
}

/* ---- text ---- */

void ui_text(float x, float y, float scale, u32 rgba, const char *text)
{
    C2D_Text t;
    C2D_TextParse(&t, g_buf, text); /* g_buf is cleared every frame; the text is copied */
    C2D_TextOptimize(&t);
    C2D_DrawText(&t, C2D_WithColor, x, y, nz(), scale, scale, rgba);
}

float ui_text_width(float scale, const char *text)
{
    C2D_Text t;
    float w = 0, h = 0;
    C2D_TextParse(&t, g_buf, text);
    C2D_TextGetDimensions(&t, scale, scale, &w, &h);
    return w;
}

void ui_text_center(float x, float w, float y, float scale, u32 rgba, const char *text)
{
    float tw = ui_text_width(scale, text);
    ui_text(x + (w > tw ? (w - tw) / 2 : 0), y, scale, rgba, text);
}

void ui_text_right(float right_x, float y, float scale, u32 rgba, const char *text)
{
    ui_text(right_x - ui_text_width(scale, text), y, scale, rgba, text);
}

void ui_text_wrap(float x, float y, float wrap_w, float scale, u32 rgba, const char *text)
{
    C2D_Text t;
    C2D_TextParse(&t, g_buf, text);
    C2D_TextOptimize(&t);
    C2D_DrawText(&t, C2D_WithColor | C2D_WordWrap, x, y, nz(), scale, scale, rgba, wrap_w);
}

#define FIT_MAX 320 /* longest text (in characters) fit_px looks at */

static size_t u8_next(const char *s, size_t i)
{
    i++;
    while (s[i] && ((unsigned char)s[i] & 0xC0) == 0x80) i++;
    return i;
}

/* The first (or, with keep_end, last) k of nc characters of s, with "..." where text was cut. */
static void fit_build(char *out, size_t n, const char *s, const size_t *off, size_t nc, size_t k, bool keep_end)
{
    if (k >= nc) snprintf(out, n, "%.*s", (int)off[nc], s);
    else if (!keep_end) snprintf(out, n, "%.*s...", (int)off[k], s);
    else snprintf(out, n, "...%.*s", (int)(off[nc] - off[nc - k]), s + off[nc - k]);
}

/* Copies s into out, cut so that it is at most max_px wide at this scale. */
static void fit_px(char *out, size_t n, const char *s, float scale, float max_px, bool keep_end)
{
    size_t off[FIT_MAX + 1], nc = 0, i = 0;
    while (s[i] && nc < FIT_MAX) {
        off[nc++] = i;
        i = u8_next(s, i);
    }
    off[nc] = i;
    fit_build(out, n, s, off, nc, nc, keep_end);
    if (nc == 0 || ui_text_width(scale, out) <= max_px) return;
    size_t lo = 0, hi = nc - 1; /* largest k whose cut text still fits; k = 0 is just "..." */
    while (lo < hi) {
        size_t mid = (lo + hi + 1) / 2;
        fit_build(out, n, s, off, nc, mid, keep_end);
        if (ui_text_width(scale, out) <= max_px) lo = mid;
        else hi = mid - 1;
    }
    fit_build(out, n, s, off, nc, lo, keep_end);
}

void ui_text_fit(float x, float y, float scale, u32 rgba, const char *text, float max_px)
{
    char buf[FIT_MAX * 4 + 8];
    fit_px(buf, sizeof buf, text, scale, max_px, false);
    ui_text(x, y, scale, rgba, buf);
}

void ui_text_fit_start(float x, float y, float scale, u32 rgba, const char *text, float max_px)
{
    char buf[FIT_MAX * 4 + 8];
    fit_px(buf, sizeof buf, text, scale, max_px, true);
    ui_text(x, y, scale, rgba, buf);
}

void ui_text_vcenter(float x, float cy, float scale, u32 rgba, const char *text)
{
    ui_text(x, cy - 15.5f * scale, scale, rgba, text);
}

void ui_text_center_v(float x, float w, float cy, float scale, u32 rgba, const char *text)
{
    ui_text_center(x, w, cy - 15.5f * scale, scale, rgba, text);
}

float ui_pill_w(float scale, const char *text, float lead)
{
    return lead + ui_text_width(scale, text) + 16.0f;
}

void ui_pill(float x, float y, float h, float scale, const char *text, u32 fill, u32 ink, float lead)
{
    ui_round_rect(x, y, ui_pill_w(scale, text, lead), h, h / 2, fill);
    ui_text_vcenter(x + lead + 8.0f, y + h / 2, scale, ink, text);
}

/* ---- icons ---- */

/* The small circles at the ends and joints round off the 2 px lines, which would otherwise leave notches. */

void ui_icon_check(float cx, float cy, float s, u32 rgba)
{
    ui_line(cx - s, cy, cx - s / 3, cy + s * 0.7f, 2.0f, rgba);
    ui_line(cx - s / 3, cy + s * 0.7f, cx + s, cy - s * 0.7f, 2.0f, rgba);
    ui_circle(cx - s, cy, 1.0f, rgba);
    ui_circle(cx - s / 3, cy + s * 0.7f, 1.0f, rgba);
    ui_circle(cx + s, cy - s * 0.7f, 1.0f, rgba);
}

void ui_icon_cross(float cx, float cy, float s, u32 rgba)
{
    ui_line(cx - s, cy - s, cx + s, cy + s, 2.0f, rgba);
    ui_line(cx - s, cy + s, cx + s, cy - s, 2.0f, rgba);
    ui_circle(cx - s, cy - s, 1.0f, rgba);
    ui_circle(cx + s, cy + s, 1.0f, rgba);
    ui_circle(cx - s, cy + s, 1.0f, rgba);
    ui_circle(cx + s, cy - s, 1.0f, rgba);
}

void ui_icon_arrow(float cx, float cy, float s, bool down, u32 rgba)
{
    float d = down ? 1.0f : -1.0f;
    ui_line(cx, cy - s * d, cx, cy + s * d, 2.0f, rgba);
    ui_line(cx, cy + s * d, cx - s * 0.7f, cy + s * 0.2f * d, 2.0f, rgba);
    ui_line(cx, cy + s * d, cx + s * 0.7f, cy + s * 0.2f * d, 2.0f, rgba);
    ui_circle(cx, cy + s * d, 1.0f, rgba);
    ui_circle(cx - s * 0.7f, cy + s * 0.2f * d, 1.0f, rgba);
    ui_circle(cx + s * 0.7f, cy + s * 0.2f * d, 1.0f, rgba);
}

void ui_icon_clock(float cx, float cy, float s, u32 rgba)
{
    ui_circle(cx, cy, s, rgba);
    ui_circle(cx, cy, s - 2, ui_color_card());
    ui_line(cx, cy, cx, cy - s * 0.6f, 1.5f, rgba);
    ui_line(cx, cy, cx + s * 0.5f, cy, 1.5f, rgba);
}

void ui_icon_wifi(float x, float y, bool on, u32 rgba)
{
    static const float radius[3] = {3.5f, 6.0f, 8.5f};
    const float cx = x + 7.0f, by = y + 9.0f; /* the dot; the arcs open upwards from it */
    for (int r = 0; r < 3; r++) {
        float px = 0, py = 0;
        for (int i = 0; i <= 4; i++) {
            float a = (-45.0f + 22.5f * (float)i) * 3.14159265f / 180.0f;
            float X = cx + radius[r] * sinf(a), Y = by - radius[r] * cosf(a);
            if (i > 0) ui_line(px, py, X, Y, 1.6f, rgba);
            px = X;
            py = Y;
        }
    }
    ui_circle(cx, by, 1.4f, rgba);
    if (!on) ui_line(x + 1, y + 1, x + 13, y + 10, 2.0f, ui_color_danger());
}

void ui_icon_alert(float cx, float cy, float r, u32 rgba)
{
    ui_circle(cx, cy, r, rgba);
    ui_circle(cx, cy, r - 2, ui_color_card());
    ui_line(cx, cy - r * 0.55f, cx, cy + r * 0.1f, 2.0f, rgba);
    ui_circle(cx, cy + r * 0.5f, 1.3f, rgba);
}

void ui_icon_chevron(float cx, float cy, float s, bool right, u32 rgba)
{
    float d = right ? 1.0f : -1.0f;
    ui_line(cx - d * s * 0.5f, cy - s, cx + d * s * 0.5f, cy, 2.0f, rgba);
    ui_line(cx + d * s * 0.5f, cy, cx - d * s * 0.5f, cy + s, 2.0f, rgba);
    ui_circle(cx + d * s * 0.5f, cy, 1.0f, rgba);
}

void ui_icon_folder(float x, float y, float w, u32 rgba)
{
    float h = w * 0.75f;
    ui_round_rect(x, y, w * 0.42f, h * 0.3f, 2.0f, rgba);      /* tab */
    ui_round_rect(x, y + h * 0.15f, w, h * 0.85f, 3.0f, rgba); /* body */
}

/* ---- logo ---- */

/* The Book Bridge arch, built from shapes: two arch halves, two posts and a deck on a 404-unit-wide base. */
void ui_logo(float x, float y, float size, u32 left, u32 right)
{
    const float s = size / 404.0f;
    const float pi = 3.14159265f, end = 1.6097f; /* arc runs from 180 degrees up to just short of the top */
    const float rx = 165.0f, ry = 138.35f;      /* mid-line of the 30-unit-thick ring */
    float px[2] = {0, 0}, py[2] = {0, 0};
    for (int side = 0; side < 2; side++) {
        u32 col = side == 0 ? left : right;
        for (int i = 0; i <= 14; i++) {
            float t = pi - (pi - end) * (float)i / 14.0f;
            float ax = 256.0f + (side == 0 ? 1.0f : -1.0f) * rx * cosf(t);
            float ay = 330.0f - ry * sinf(t) - 13.6f;
            float X = x + (ax - 54.0f) * s, Y = y + (ay - 163.5f) * s;
            ui_circle(X, Y, 15.0f * s, col);
            if (i > 0) ui_line(px[side], py[side], X, Y, 30.0f * s, col);
            px[side] = X;
            py[side] = Y;
        }
    }
    ui_rect(x + (176.0f - 6.0f - 54.0f) * s, y + (222.4f - 13.6f - 163.5f) * s, 12.0f * s, 107.6f * s, left);
    ui_rect(x + (336.0f - 6.0f - 54.0f) * s, y + (222.4f - 13.6f - 163.5f) * s, 12.0f * s, 107.6f * s, right);
    ui_round_rect(x, y + (330.0f - 13.6f - 163.5f) * s, 404.0f * s, 32.0f * s, 16.0f * s, left);
}

/* ---- palette ---- */

u32 ui_rgb(unsigned r, unsigned g, unsigned b) { return C2D_Color32(r, g, b, 0xFF); }
u32 ui_color_bg(void)       { return C2D_Color32(0xF2, 0xFB, 0xF7, 0xFF); }
u32 ui_color_primary(void)  { return C2D_Color32(0x0F, 0x7F, 0x6B, 0xFF); }
u32 ui_color_tint(void)     { return C2D_Color32(0xD7, 0xF2, 0xE8, 0xFF); }
u32 ui_color_line(void)     { return C2D_Color32(0xBF, 0xE6, 0xD8, 0xFF); }
u32 ui_color_ink(void)      { return C2D_Color32(0x1E, 0x2B, 0x28, 0xFF); }
u32 ui_color_muted(void)    { return C2D_Color32(0x5B, 0x6F, 0x69, 0xFF); }
u32 ui_color_danger(void)   { return C2D_Color32(0xA8, 0x32, 0x2D, 0xFF); }
u32 ui_color_danger_bg(void){ return C2D_Color32(0xFD, 0xEC, 0xEA, 0xFF); }
u32 ui_color_warn(void)     { return C2D_Color32(0xB2, 0x6A, 0x00, 0xFF); }
u32 ui_color_dark(void)     { return C2D_Color32(0x20, 0x30, 0x2C, 0xFF); }
u32 ui_color_disabled(void) { return C2D_Color32(0xC9, 0xD6, 0xD1, 0xFF); }
u32 ui_color_card(void)     { return C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF); }
