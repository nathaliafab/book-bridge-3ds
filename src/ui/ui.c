/* SPDX-License-Identifier: LicenseRef-TBD */
#include "ui.h"

#include <citro2d.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifdef BB_HAVE_FONT
#include "fredoka_bin.h"
#endif

#define PI_F 3.14159265f

static C3D_RenderTarget *g_top, *g_bottom, *g_current;
static C2D_TextBuf g_buf;
static C2D_Font g_head;
static float g_head_norm = 1.0f;

/* Fredoka sits differently in its line box than the system font; tune if headings look off (line-heights, + = down). */
#define HEAD_DY 0.0f

static u64 g_t0, g_now;
static bool g_touch_held;
static int g_touch_x, g_touch_y;
static u64 g_trans_t0;

/* Each draw gets a slightly larger z so later draws are on top whatever depth function citro2d uses. */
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
    g_buf = C2D_TextBufNew(32768);
#ifdef BB_HAVE_FONT
    g_head = C2D_FontLoadFromMem(fredoka_bin, fredoka_bin_size);
    if (g_head) {
        float sys = (float)fontGetInfo(NULL)->lineFeed, mine = (float)C2D_FontGetInfo(g_head)->lineFeed;
        if (sys > 0 && mine > 0) g_head_norm = sys / mine;
    }
#endif
    g_t0 = g_now = osGetTime();
    return g_top && g_bottom && g_buf;
}

void ui_exit(void)
{
    if (g_head) C2D_FontFree(g_head);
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
    g_now = osGetTime();
    g_touch_held = (hidKeysHeld() & KEY_TOUCH) != 0;
    if (g_touch_held) {
        touchPosition tp;
        hidTouchRead(&tp);
        g_touch_x = tp.px;
        g_touch_y = tp.py;
    }
}

/* The fade is drawn at the end of each screen, while that screen's target is still the current one. */
static void transition_overlay(float w, float h)
{
    if (!g_trans_t0) return;
    float t = (float)(g_now - g_trans_t0) / 200.0f;
    if (t >= 1.0f) return;
    C2D_DrawRectSolid(0, 0, nz(), w, h, ui_alpha(ui_color_bg(), 0.9f * (1.0f - t) * (1.0f - t)));
}

void ui_frame_end(void)
{
    if (g_current == g_bottom) transition_overlay(UI_BOT_W, UI_BOT_H);
    C3D_FrameEnd(0);
}

void ui_select_top(void) { g_current = g_top; }

void ui_select_bottom(void)
{
    if (g_current == g_top) transition_overlay(UI_TOP_W, UI_TOP_H);
    g_current = g_bottom;
}

void ui_clear(u32 rgba)
{
    C2D_TargetClear(g_current, rgba);
    C2D_SceneBegin(g_current);
}

void ui_transition(void) { g_trans_t0 = osGetTime(); }
float ui_sec(void) { return (float)(g_now - g_t0) / 1000.0f; }
u64 ui_ms(void) { return g_now; }
float ui_clamp01(float t) { return t < 0 ? 0 : (t > 1 ? 1 : t); }
float ui_ease_out(float t)
{
    t = ui_clamp01(t);
    return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
}
float ui_ease_back(float t)
{
    t = ui_clamp01(t) - 1.0f;
    return 1.0f + t * t * (2.7f * t + 1.7f);
}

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

void ui_tri(float x0, float y0, float x1, float y1, float x2, float y2, u32 rgba)
{
    C2D_DrawTriangle(x0, y0, rgba, x1, y1, rgba, x2, y2, rgba, nz());
}

void ui_round_rect(float x, float y, float w, float h, float r, u32 rgba)
{
    if (r * 2 > h) r = h / 2;
    if (r * 2 > w) r = w / 2;
    if (r < 1.0f) {
        ui_rect(x, y, w, h, rgba);
        return;
    }
    ui_rect(x + r, y, w - 2 * r, h, rgba);
    ui_rect(x, y + r, r, h - 2 * r, rgba);
    ui_rect(x + w - r, y + r, r, h - 2 * r, rgba);
    ui_circle(x + r, y + r, r, rgba);
    ui_circle(x + w - r, y + r, r, rgba);
    ui_circle(x + r, y + h - r, r, rgba);
    ui_circle(x + w - r, y + h - r, r, rgba);
}

void ui_card(float x, float y, float w, float h, u32 fill) { ui_round_rect(x, y, w, h, UI_R, fill); }

void ui_frame(float x, float y, float w, float h, float r, u32 fill, u32 line)
{
    ui_round_rect(x, y, w, h, r, line);
    ui_round_rect(x + 2, y + 2, w - 4, h - 4, r - 2 > 1 ? r - 2 : 1, fill);
}

void ui_panel(float x, float y, float w, float h, float r, u32 fill)
{
    ui_round_rect(x + 2, y + 2, w, h, r, ui_color_ink());
    ui_frame(x, y, w, h, r, fill, ui_color_ink());
}

static void quad_rot(float cx, float cy, float w, float h, float deg, u32 rgba)
{
    float a = deg * PI_F / 180.0f, c = cosf(a), s = sinf(a);
    float hx = w / 2, hy = h / 2;
    float px[4] = {-hx, hx, hx, -hx}, py[4] = {-hy, -hy, hy, hy}, X[4], Y[4];
    for (int i = 0; i < 4; i++) {
        X[i] = cx + px[i] * c - py[i] * s;
        Y[i] = cy + px[i] * s + py[i] * c;
    }
    ui_tri(X[0], Y[0], X[1], Y[1], X[2], Y[2], rgba);
    ui_tri(X[0], Y[0], X[2], Y[2], X[3], Y[3], rgba);
}

static void text_draw(C2D_Font font, float norm, float x, float y, float scale, u32 rgba, const char *text)
{
    C2D_Text t;
    C2D_TextFontParse(&t, font, g_buf, text); /* g_buf is cleared every frame; the text is copied */
    C2D_TextOptimize(&t);
    C2D_DrawText(&t, C2D_WithColor, x, y, nz(), scale * norm, scale * norm, rgba);
}

static float text_w(C2D_Font font, float norm, float scale, const char *text)
{
    C2D_Text t;
    float w = 0, h = 0;
    C2D_TextFontParse(&t, font, g_buf, text);
    C2D_TextGetDimensions(&t, scale * norm, scale * norm, &w, &h);
    return w;
}

void ui_text(float x, float y, float scale, u32 rgba, const char *text)
{
    text_draw(NULL, 1.0f, x, y, scale, rgba, text);
}

float ui_text_width(float scale, const char *text) { return text_w(NULL, 1.0f, scale, text); }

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

#define FIT_MAX 320
static size_t u8_next(const char *s, size_t i)
{
    i++;
    while (s[i] && ((unsigned char)s[i] & 0xC0) == 0x80) i++;
    return i;
}

static void fit_build(char *out, size_t n, const char *s, const size_t *off, size_t nc, size_t k, bool keep_end)
{
    if (k >= nc) snprintf(out, n, "%.*s", (int)off[nc], s);
    else if (!keep_end) snprintf(out, n, "%.*s...", (int)off[k], s);
    else snprintf(out, n, "...%.*s", (int)(off[nc] - off[nc - k]), s + off[nc - k]);
}

static void fit_px(char *out, size_t n, const char *s, float scale, float max_px, bool keep_end, bool head)
{
    C2D_Font f = head ? g_head : NULL;
    float norm = head ? g_head_norm : 1.0f;
    size_t off[FIT_MAX + 1], nc = 0, i = 0;
    while (s[i] && nc < FIT_MAX) {
        off[nc++] = i;
        i = u8_next(s, i);
    }
    off[nc] = i;
    fit_build(out, n, s, off, nc, nc, keep_end);
    if (nc == 0 || text_w(f, norm, scale, out) <= max_px) return;
    size_t lo = 0, hi = nc - 1;
    while (lo < hi) {
        size_t mid = (lo + hi + 1) / 2;
        fit_build(out, n, s, off, nc, mid, keep_end);
        if (text_w(f, norm, scale, out) <= max_px) lo = mid;
        else hi = mid - 1;
    }
    fit_build(out, n, s, off, nc, lo, keep_end);
}

void ui_text_fit(float x, float y, float scale, u32 rgba, const char *text, float max_px)
{
    char buf[FIT_MAX * 4 + 8];
    fit_px(buf, sizeof buf, text, scale, max_px, false, false);
    ui_text(x, y, scale, rgba, buf);
}

void ui_text_fit_start(float x, float y, float scale, u32 rgba, const char *text, float max_px)
{
    char buf[FIT_MAX * 4 + 8];
    fit_px(buf, sizeof buf, text, scale, max_px, true, false);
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

float ui_head_width(float scale, const char *text) { return text_w(g_head, g_head_norm, scale, text); }

float ui_head_fit(float scale, float max_px, const char *text)
{
    float w = text_w(g_head, g_head_norm, scale, text);
    return w > max_px && w > 0 ? scale * max_px / w : scale;
}

float ui_text_fit_scale(float scale, float max_px, const char *text)
{
    float w = text_w(NULL, 1.0f, scale, text);
    return w > max_px && w > 0 ? scale * max_px / w : scale;
}

void ui_head(float x, float cy, float scale, u32 rgba, const char *text)
{
    text_draw(g_head, g_head_norm, x, cy - (15.5f - HEAD_DY) * scale, scale, rgba, text);
}

void ui_head_center(float x, float w, float cy, float scale, u32 rgba, const char *text)
{
    float tw = ui_head_width(scale, text);
    ui_head(x + (w > tw ? (w - tw) / 2 : 0), cy, scale, rgba, text);
}

void ui_head_right(float right_x, float cy, float scale, u32 rgba, const char *text)
{
    ui_head(right_x - ui_head_width(scale, text), cy, scale, rgba, text);
}

float ui_pill_w(float scale, const char *text, float lead)
{
    return lead + ui_text_width(scale, text) + 18.0f;
}

void ui_pill(float x, float y, float h, float scale, const char *text, u32 fill, u32 ink, float lead)
{
    ui_round_rect(x, y, ui_pill_w(scale, text, lead), h, h / 2, fill);
    ui_text_vcenter(x + lead + 9.0f, y + h / 2, scale, ink, text);
}

void ui_pill_line(float x, float y, float h, float scale, const char *text, u32 fill, u32 ink, float lead)
{
    ui_frame(x, y, ui_pill_w(scale, text, lead), h, h / 2, fill, ui_color_ink());
    ui_text_vcenter(x + lead + 9.0f, y + h / 2, scale, ink, text);
}

#define SW 2.4f
static void stroke(float x0, float y0, float x1, float y1, u32 c)
{
    ui_line(x0, y0, x1, y1, SW, c);
    ui_circle(x0, y0, SW / 2, c);
    ui_circle(x1, y1, SW / 2, c);
}

void ui_icon_check(float cx, float cy, float s, u32 rgba)
{
    stroke(cx - s, cy, cx - s / 3, cy + s * 0.75f, rgba);
    stroke(cx - s / 3, cy + s * 0.75f, cx + s, cy - s * 0.75f, rgba);
}

void ui_icon_cross(float cx, float cy, float s, u32 rgba)
{
    stroke(cx - s, cy - s, cx + s, cy + s, rgba);
    stroke(cx - s, cy + s, cx + s, cy - s, rgba);
}

void ui_icon_arrow(float cx, float cy, float s, bool down, u32 rgba)
{
    float d = down ? 1.0f : -1.0f;
    stroke(cx, cy - s * d, cx, cy + s * d, rgba);
    stroke(cx, cy + s * d, cx - s * 0.75f, cy + s * 0.25f * d, rgba);
    stroke(cx, cy + s * d, cx + s * 0.75f, cy + s * 0.25f * d, rgba);
}

void ui_icon_arrow_right(float cx, float cy, float s, u32 rgba)
{
    stroke(cx - s, cy, cx + s, cy, rgba);
    stroke(cx + s, cy, cx + s * 0.25f, cy - s * 0.75f, rgba);
    stroke(cx + s, cy, cx + s * 0.25f, cy + s * 0.75f, rgba);
}

void ui_icon_clock(float cx, float cy, float s, u32 rgba)
{
    ui_circle(cx, cy, s, rgba);
    ui_circle(cx, cy, s - 2, ui_color_card());
    ui_line(cx, cy, cx, cy - s * 0.6f, 1.6f, rgba);
    ui_line(cx, cy, cx + s * 0.5f, cy, 1.6f, rgba);
}

void ui_icon_wifi(float x, float y, bool on, u32 rgba)
{
    static const float radius[3] = {3.5f, 6.0f, 8.5f};
    const float cx = x + 7.0f, by = y + 9.0f;
    for (int r = 0; r < 3; r++) {
        float px = 0, py = 0;
        for (int i = 0; i <= 4; i++) {
            float a = (-45.0f + 22.5f * (float)i) * PI_F / 180.0f;
            float X = cx + radius[r] * sinf(a), Y = by - radius[r] * cosf(a);
            if (i > 0) ui_line(px, py, X, Y, 1.8f, rgba);
            px = X;
            py = Y;
        }
    }
    ui_circle(cx, by, 1.6f, rgba);
    if (!on) ui_line(x + 1, y + 1, x + 13, y + 10, 2.0f, ui_color_danger());
}

void ui_icon_alert(float cx, float cy, float r, u32 ring, u32 fill)
{
    ui_circle(cx, cy, r, ring);
    ui_circle(cx, cy, r - 2.2f, fill);
    ui_line(cx, cy - r * 0.5f, cx, cy + r * 0.12f, 2.2f, ring);
    ui_circle(cx, cy + r * 0.5f, 1.3f, ring);
}

void ui_icon_info(float cx, float cy, float r, u32 ring, u32 fill)
{
    ui_circle(cx, cy, r, ring);
    ui_circle(cx, cy, r - 2.2f, fill);
    ui_circle(cx, cy - r * 0.5f, 1.3f, ring);
    ui_line(cx, cy - r * 0.12f, cx, cy + r * 0.5f, 2.2f, ring);
}

void ui_icon_chevron(float cx, float cy, float s, bool right, u32 rgba)
{
    float d = right ? 1.0f : -1.0f;
    stroke(cx - d * s * 0.5f, cy - s, cx + d * s * 0.5f, cy, rgba);
    stroke(cx + d * s * 0.5f, cy, cx - d * s * 0.5f, cy + s, rgba);
}

void ui_icon_chevron_down(float cx, float cy, float s, u32 rgba)
{
    stroke(cx - s, cy - s * 0.5f, cx, cy + s * 0.5f, rgba);
    stroke(cx, cy + s * 0.5f, cx + s, cy - s * 0.5f, rgba);
}

void ui_icon_folder(float x, float y, float w, u32 fill)
{
    float h = w * 0.75f, ink = 2.0f;
    ui_round_rect(x, y, w * 0.45f, h * 0.34f, 3.0f, ui_color_ink());
    ui_round_rect(x + ink, y + ink, w * 0.45f - 2 * ink, h * 0.34f, 2.0f, ui_color_butter_deep());
    ui_frame(x, y + h * 0.18f, w, h * 0.82f, 4.0f, fill, ui_color_ink());
}

void ui_icon_camera(float cx, float cy, float s, u32 fill)
{
    ui_round_rect(cx - s * 0.45f, cy - s * 0.95f, s * 0.9f, s * 0.5f, 1.5f, ui_color_ink());
    ui_frame(cx - s, cy - s * 0.7f, 2 * s, 1.6f * s, 3.0f, fill, ui_color_ink());
    ui_circle(cx, cy + s * 0.1f, s * 0.5f, ui_color_ink());
    ui_circle(cx, cy + s * 0.1f, s * 0.28f, ui_color_sky());
}

void ui_icon_gear(float cx, float cy, float s, u32 fill)
{
    for (int i = 0; i < 8; i++) {
        float a = (float)i * PI_F / 4.0f;
        ui_line(cx + cosf(a) * s * 0.8f, cy + sinf(a) * s * 0.8f, cx + cosf(a) * (s + 2.5f), cy + sinf(a) * (s + 2.5f),
                s * 0.5f, ui_color_ink());
    }
    ui_circle(cx, cy, s, ui_color_ink());
    ui_circle(cx, cy, s - 2.4f, fill);
    ui_circle(cx, cy, s * 0.3f, ui_color_ink());
}

void ui_icon_trash(float cx, float cy, float s, u32 rgba)
{
    float k = s / 7.0f;
    ui_round_rect(cx - 5.5f * k, cy - 3.5f * k, 11 * k, 11.5f * k, 2.0f, rgba);
    ui_round_rect(cx - 3.5f * k, cy - 1.5f * k, 7 * k, 7.5f * k, 1.0f, ui_color_card());
    stroke(cx - 7.5f * k, cy - 5 * k, cx + 7.5f * k, cy - 5 * k, rgba);
    stroke(cx - 2.5f * k, cy - 7.5f * k, cx + 2.5f * k, cy - 7.5f * k, rgba);
}

void ui_icon_refresh(float cx, float cy, float s, u32 rgba)
{
    float px = 0, py = 0;
    for (int i = 0; i <= 10; i++) {
    float a = (-30.0f + 28.0f * (float)i) * PI_F / 180.0f;
        float X = cx + s * cosf(a), Y = cy + s * sinf(a);
        if (i > 0) stroke(px, py, X, Y, rgba);
        px = X;
        py = Y;
    }
    ui_tri(cx + s + 3.5f, cy - s * 0.1f, cx + s - 3.5f, cy - s * 0.1f, cx + s, cy - s * 0.1f - 5.5f, rgba);
}

void ui_icon_lock(float cx, float cy, float s, u32 fill)
{
    float px = 0, py = 0;
    for (int i = 0; i <= 8; i++) {
    float a = (180.0f + 22.5f * (float)i) * PI_F / 180.0f;
        float X = cx + s * 0.55f * cosf(a), Y = cy - s * 0.2f + s * 0.55f * sinf(a);
        if (i > 0) stroke(px, py, X, Y, ui_color_ink());
        px = X;
        py = Y;
    }
    ui_frame(cx - s, cy - s * 0.2f, 2 * s, s * 1.4f, 3.0f, fill, ui_color_ink());
    ui_circle(cx, cy + s * 0.5f, 1.6f, ui_color_ink());
}

void ui_icon_key(float cx, float cy, const char *letter)
{
    ui_circle(cx, cy, 7.5f, ui_color_ink());
    ui_text_center_v(cx - 8, 16, cy, 0.34f, ui_color_bg(), letter);
}

bool ui_touching(float x, float y, float w, float h)
{
    return g_current == g_bottom && g_touch_held && ui_in(g_touch_x, g_touch_y, x, y, w, h);
}

void ui_button_key(float x, float y, float w, float h, const char *label, const char *key, float scale, ui_btn style)
{
    bool off = style == UI_BTN_OFF, pressed = !off && ui_touching(x, y, w, h);
    float dy = pressed ? 2.0f : 0.0f, r = h / 2.2f;
    u32 ink = ui_color_ink();
    switch (style) {
    case UI_BTN_PRIMARY: ui_panel(x, y + dy, w, h, r, ui_color_blush()); break;
    case UI_BTN_DANGER:  ui_panel(x, y + dy, w, h, r, ui_color_danger()); ink = ui_color_card(); break;
    case UI_BTN_SOFT:    ui_round_rect(x, y + dy, w, h, r, ui_color_card()); break;
    case UI_BTN_SKY:     ui_round_rect(x, y + dy, w, h, r, ui_color_sky_bg()); break;
    case UI_BTN_BUTTER:  ui_round_rect(x, y + dy, w, h, r, ui_color_butter_bg()); break;
    case UI_BTN_QUIET:   ui_round_rect(x, y + dy, w, h, r, ui_color_disabled()); break;
    case UI_BTN_DANGER_SOFT:
        ui_round_rect(x, y + dy, w, h, r, ui_color_danger_bg());
        ink = ui_color_danger();
        break;
    case UI_BTN_OFF:
        ui_round_rect(x, y, w, h, r, ui_color_disabled());
        ink = ui_color_muted();
        break;
    }
    if (pressed && (style == UI_BTN_SOFT || style == UI_BTN_SKY || style == UI_BTN_BUTTER || style == UI_BTN_QUIET))
        ui_round_rect(x, y + dy, w, h, r, ui_alpha(ink, 0.08f));
    char buf[96];
    float avail = w - 16 - (key ? 22 : 0);
    scale = ui_head_fit(scale, avail, label);
    fit_px(buf, sizeof buf, label, scale, avail, false, true);
    float cy = y + dy + h / 2, tw = ui_head_width(scale, buf);
    if (key) {
        float gx = x + w / 2 - (tw + 22) / 2;
        ui_icon_key(gx + 7.5f, cy, key);
        ui_head(gx + 22, cy, scale, ink, buf);
    } else {
        ui_head_center(x, w, cy, scale, ink, buf);
    }
}

void ui_button(float x, float y, float w, float h, const char *label, float scale, ui_btn style)
{
    ui_button_key(x, y, w, h, label, NULL, scale, style);
}

float ui_tile(float x, float y, float w, float h, u32 fill, const char *label)
{
    float dy = ui_touching(x, y, w, h) ? 2.0f : 0.0f;
    ui_round_rect(x, y + dy, w, h, 12.0f, fill);
    if (dy > 0) ui_round_rect(x, y + dy, w, h, 12.0f, ui_alpha(ui_color_ink(), 0.08f));
    if (label) ui_head_center(x, w, y + dy + h - 13.0f, 0.42f, ui_color_ink(), label);
    return dy;
}

void ui_progress(float x, float y, float w, float h, float frac, u32 fill)
{
    frac = ui_clamp01(frac);
    ui_round_rect(x, y, w, h, h / 2, ui_color_ink());
    ui_round_rect(x + 2, y + 2, w - 4, h - 4, (h - 4) / 2, ui_color_card());
    float fw = (w - 4) * frac;
    if (fw > 0.5f) ui_round_rect(x + 2, y + 2, fw < h - 4 ? h - 4 : fw, h - 4, (h - 4) / 2, fill);
}

static char g_toast[160];
static ui_toast_kind g_toast_kind;
static u64 g_toast_t0, g_toast_until; /* until = 0: stays */

void ui_toast(const char *msg, ui_toast_kind kind, unsigned ms)
{
    if (!msg || !msg[0]) {
        g_toast[0] = '\0';
        return;
    }
    snprintf(g_toast, sizeof g_toast, "%s", msg);
    g_toast_kind = kind;
    g_toast_t0 = osGetTime(); /* not g_now: a blocking call may have run since the last frame */
    g_toast_until = ms ? g_toast_t0 + ms : 0;
}

void ui_toast_clear(void) { g_toast[0] = '\0'; }

bool ui_toast_active(void)
{
    return g_toast[0] && (g_toast_until == 0 || g_now < g_toast_until);
}

void ui_toast_draw(void)
{
    if (!ui_toast_active()) return;
    const float sc = 0.42f, maxw = 330.0f;
    float tw = ui_text_width(sc, g_toast);
    bool two = tw > maxw;
    float w = (two ? maxw : tw) + 52, h = two ? 40.0f : 28.0f;
    float in = ui_ease_back((float)(g_now - g_toast_t0) / 260.0f), a = 1.0f;
    if (g_toast_until) {
        float left = (float)(g_toast_until - g_now) / 250.0f; /* fades out over the last 0.25 s */
        if (left < 1.0f) a = ui_clamp01(left);
    }
    float x = (UI_TOP_W - w) / 2, y = UI_TOP_H - 6 - h + (1.0f - in) * 40.0f;
    bool err = g_toast_kind == UI_TOAST_ERROR;
    u32 ink = ui_alpha(ui_color_ink(), a);
    ui_round_rect(x + 2, y + 2, w, h, 12, ink);
    ui_round_rect(x, y, w, h, 12, ink);
    ui_round_rect(x + 2, y + 2, w - 4, h - 4, 10, ui_alpha(err ? ui_color_danger_bg() : ui_color_card(), a));
    float cy = y + h / 2;
    u32 ic = g_toast_kind == UI_TOAST_OK ? ui_color_mint_deep() : (err ? ui_color_danger() : ui_color_sky_deep());
    if (g_toast_kind == UI_TOAST_OK) {
        ui_circle(x + 20, cy, 8, ui_alpha(ic, a));
        ui_icon_check(x + 20, cy, 3.5f, ui_alpha(ui_color_card(), a));
    } else if (err) {
        ui_icon_alert(x + 20, cy, 8.5f, ui_alpha(ic, a), ui_alpha(ui_color_danger_bg(), a));
    } else {
        ui_icon_info(x + 20, cy, 8.5f, ui_alpha(ic, a), ui_alpha(ui_color_card(), a));
    }
    u32 txt = ui_alpha(ui_color_ink(), a);
    if (two) ui_text_wrap(x + 38, y + 5, w - 46, sc, txt, g_toast);
    else ui_text_vcenter(x + 38, cy, sc, txt, g_toast);
}

/* ------------------------------------------------------------------ illustrations */

/* A thick polyline with round joints: the ink under, the colour over. */
static void wave_poly(float cx, float cy, float w, float amp, float periods, float ink_w, float col_w, u32 col,
                      float phase, bool with_ink)
{
    enum { N = 24 };
    float X[N + 1], Y[N + 1];
    for (int i = 0; i <= N; i++) {
        float u = (float)i / N;
        X[i] = cx - w / 2 + w * u;
        Y[i] = cy + amp * sinf(2 * PI_F * (periods * u + phase));
    }
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 0 && !with_ink) continue;
        float t = pass == 0 ? ink_w : col_w;
        u32 c = pass == 0 ? ui_color_ink() : col;
        for (int i = 0; i < N; i++) ui_line(X[i], Y[i], X[i + 1], Y[i + 1], t, c);
        for (int i = 0; i <= N; i++) ui_circle(X[i], Y[i], t / 2, c);
    }
}

void ui_wave(float cx, float cy, float w, float amp)
{
    wave_poly(cx, cy, w, amp, 2.5f, 9.0f, 5.0f, ui_color_sky(), -ui_sec() * 0.9f, true);
}

/* One layer of water: a sine edge at base +- amp, filled down to the bottom of the screen. */
static void water_layer(float base, float amp, float length, float phase, u32 col)
{
    const float step = 10.0f;
    float px = 0, py = base + amp * sinf(2 * PI_F * phase);
    for (float x = step; x <= UI_TOP_W + step; x += step) {
        float y = base + amp * sinf(2 * PI_F * (x / length + phase));
        ui_tri(px, py, x, y, x, UI_TOP_H, col);
        ui_tri(px, py, x, UI_TOP_H, px, UI_TOP_H, col);
        px = x;
        py = y;
    }
}

void ui_water(float top_y)
{
    float t = ui_sec();
    water_layer(top_y, 3.5f, 56.0f, -t * 0.09f, ui_rgb(0xD3, 0xEC, 0xF9));
    water_layer(top_y + 8.0f, 3.2f, 44.0f, t * 0.13f, ui_color_sky());
}

/* A ring segment between radii r0 and r1, from angle a0 to a1 (degrees, counter-clockwise, y up). */
static void ring(float cx, float cy, float r0, float r1, float a0, float a1, u32 col)
{
    const int steps = 14;
    for (int i = 0; i < steps; i++) {
        float t0 = (a0 + (a1 - a0) * (float)i / steps) * PI_F / 180.0f;
        float t1 = (a0 + (a1 - a0) * (float)(i + 1) / steps) * PI_F / 180.0f;
        float ox0 = cx + r0 * cosf(t0), oy0 = cy - r0 * sinf(t0), ox1 = cx + r0 * cosf(t1), oy1 = cy - r0 * sinf(t1);
        float ix0 = cx + r1 * cosf(t0), iy0 = cy - r1 * sinf(t0), ix1 = cx + r1 * cosf(t1), iy1 = cy - r1 * sinf(t1);
        ui_tri(ox0, oy0, ox1, oy1, ix1, iy1, col);
        ui_tri(ox0, oy0, ix1, iy1, ix0, iy0, col);
    }
}

void ui_logo(float x, float y, float size, bool animate)
{
    const float s = size / 164.0f; /* the mark is 164 units wide in its own drawing, from x = 18 to 182 */
    const float cx = x + (100.0f - 18.0f) * s, cy = y + 85.0f * s; /* the top of the arch (with its outline) is at y */
    const float r0 = 82.0f * s, r1 = 44.0f * s, e = 3.0f * s; /* e: half of the ink outline */
    /* outline first (a little wider and longer), then the two halves with a thin ink seam between them */
    ring(cx, cy, r0 + e, r1 - e, 182.0f, 90.0f, ui_color_ink());
    ring(cx, cy, r0 + e, r1 - e, 90.0f, -2.0f, ui_color_ink());
    ui_rect(cx - r0 - e, cy, 2 * (r0 + e), e, ui_color_ink()); /* the flat feet */
    ring(cx, cy, r0, r1, 180.0f, 92.0f, ui_color_butter());
    ring(cx, cy, r0, r1, 88.0f, 0.0f, ui_color_sky());
    /* the bookmark in the seam */
    float bx = cx, by = cy - r0 + 4 * s, bw = 6 * s, bh = 26 * s;
    ui_rect(bx - bw / 2 - 1.5f * s, by - 1.5f * s, bw + 3 * s, bh + 3 * s, ui_color_ink());
    ui_rect(bx - bw / 2, by, bw, bh, ui_color_blush());
    ui_tri(bx - bw / 2, by + bh, bx + bw / 2, by + bh, bx, by + bh - 6 * s, ui_color_bg());
    /* water under the arch */
    float ph = animate ? -ui_sec() * 0.5f : 0.0f;
    wave_poly(cx, cy + 18 * s, 144 * s, 4.0f * s, 3.0f, 0, 6.0f * s, ui_color_sky_deep(), ph, false);
}

static void rr_ink(float x, float y, float w, float h, float r, u32 fill, float sw)
{
    ui_round_rect(x, y, w, h, r, ui_color_ink());
    ui_round_rect(x + sw, y + sw, w - 2 * sw, h - 2 * sw, r - sw > 1 ? r - sw : 1, fill);
}

void ui_kindle(float x, float y, float h)
{
    const float w = h * 0.75f, sw = h > 60 ? 2.5f : 1.8f, r = w * 0.1f, m = w * 0.1f;
    ui_round_rect(x + 3, y + 3, w, h, r, ui_color_ink());
    rr_ink(x, y, w, h, r, ui_color_butter(), sw);
    float sx = x + m, sy = y + m, sww = w - 2 * m, shh = h - m - w * 0.2f;
    ui_rect(sx - sw * 0.7f, sy - sw * 0.7f, sww + sw * 1.4f, shh + sw * 1.4f, ui_color_ink());
    ui_rect(sx, sy, sww, shh, ui_color_screen());
    if (h < 40) return;
    int n = (int)(shh / (h * 0.095f));
    if (n < 3) n = 3;
    float step = shh / (float)n;
    for (int i = 0; i < n; i++) {
        float lw = (sww - 2 * m) * ((i % 4 == 3) ? 0.55f : 1.0f);
        ui_round_rect(sx + m, sy + m * 0.8f + (float)i * step * 0.92f, lw, step * 0.3f < 1.5f ? 1.5f : step * 0.3f, 1.0f,
                      ui_alpha(ui_color_ink(), 0.28f));
    }
}

void ui_3ds(float x, float y, float w)
{
    const float h = w * 1.08f, th = h * 0.47f, hg = h * 0.04f, bh = h - th - hg, r = w * 0.07f;
    const float sw = w > 40 ? (w > 70 ? 2.4f : 2.0f) : 1.4f;
    const bool fine = w >= 60; /* below this, leave out the tiny details */
    u32 ink = ui_color_ink(), sky = ui_color_sky(), lcd = ui_color_screen();
    ui_round_rect(x + 3, y + 3, w, h, r, ink);
    /* upper half: shell, black bezel, screen, camera, speakers */
    rr_ink(x, y, w, th, r, sky, sw);
    ui_round_rect(x + w * 0.045f, y + w * 0.045f, w * 0.91f, th - w * 0.09f, r * 0.7f, ink);
    float sw_ = w * 0.64f, sh = sw_ * 0.6f;
    ui_rect(x + (w - sw_) / 2, y + (th - sh) / 2 + w * 0.015f, sw_, sh, lcd);
    if (fine) {
        ui_circle(x + w / 2, y + w * 0.067f, w * 0.014f, ui_rgb(0x8A, 0x86, 0xA3));
        for (int side = 0; side < 2; side++) {
            float sx = x + w * (side ? 0.88f : 0.12f), sy = y + th * 0.52f, d = w * 0.022f;
            u32 c = ui_rgb(0x8A, 0x86, 0xA3);
            ui_rect(sx - 0.7f, sy - d - 0.7f, 1.4f, 1.4f, c);
            ui_rect(sx - d - 0.7f, sy - 0.7f, 1.4f, 1.4f, c);
            ui_rect(sx + d - 0.7f, sy - 0.7f, 1.4f, 1.4f, c);
            ui_rect(sx - 0.7f, sy + d - 0.7f, 1.4f, 1.4f, c);
        }
    }
    /* hinge */
    rr_ink(x + w * 0.015f, y + th - 1, w * 0.97f, hg + 2, hg / 2 + 1, ui_color_sky_deep(), sw * 0.7f);
    /* lower half */
    float by = y + th + hg;
    rr_ink(x, by, w, bh, r, sky, sw);
    float bw = w * 0.5f, bsh = bw * 0.75f, bx = x + (w - bw) / 2, byy = by + bh * 0.1f;
    ui_rect(bx - w * 0.02f, byy - w * 0.02f, bw + w * 0.04f, bsh + w * 0.04f, ink);
    ui_rect(bx, byy, bw, bsh, lcd);
    float px = x + w * 0.135f, py = by + bh * 0.27f;
    ui_circle(px, py, w * 0.065f + sw * 0.5f, ink);
    ui_circle(px, py, w * 0.065f - sw * 0.3f, ui_color_lav());
    float dx = px, dy = by + bh * 0.66f, a = w * 0.075f, b = w * 0.027f;
    ui_rect(dx - a - 1, dy - b - 1, 2 * a + 2, 2 * b + 2, ink);
    ui_rect(dx - b - 1, dy - a - 1, 2 * b + 2, 2 * a + 2, ink);
    ui_rect(dx - a, dy - b, 2 * a, 2 * b, ui_color_sky_deep());
    ui_rect(dx - b, dy - a, 2 * b, 2 * a, ui_color_sky_deep());
    float ax = x + w * 0.865f, ay = by + bh * 0.45f, d = w * 0.05f, br = w * 0.028f;
    float ox[4] = {0, -d, d, 0}, oy[4] = {-d, 0, 0, d};
    for (int i = 0; i < 4; i++) {
        ui_circle(ax + ox[i], ay + oy[i], br + 0.9f, ink);
        ui_circle(ax + ox[i], ay + oy[i], br - 0.2f, ui_color_sky_deep());
    }
    for (int i = 0; i < 3; i++) {
        float kx = x + w * (0.31f + 0.19f * (float)i);
        ui_rect(kx - w * 0.035f, byy + bsh + w * 0.045f, w * 0.07f, w * 0.022f < 1.4f ? 1.4f : w * 0.022f, ui_alpha(ink, 0.75f));
    }
    if (fine) {
        ui_circle(x + w * 0.865f, by + bh * 0.84f, w * 0.024f + 0.8f, ink);
        ui_circle(x + w * 0.865f, by + bh * 0.84f, w * 0.024f - 0.3f, ui_color_sky_deep());
    }
}

void ui_book(float cx, float cy, float scale, float deg, u32 fill)
{
    float w = 18 * scale, h = 25 * scale, e = 2.0f * scale;
    quad_rot(cx, cy, w + 2 * e, h + 2 * e, deg, ui_color_ink());
    quad_rot(cx, cy, w, h, deg, fill);
    float a = deg * PI_F / 180.0f; /* the spine: a darker strip along the left edge */
    quad_rot(cx - (w / 2 - 1.8f * scale) * cosf(a), cy - (w / 2 - 1.8f * scale) * sinf(a), 3.6f * scale, h, deg,
             ui_alpha(ui_color_ink(), 0.18f));
}

/* The curve the books follow: a cubic from the Kindle to the 3DS. */
static void arc_point(float cy, float t, float *px, float *py)
{
    const float x0 = 132, x1 = 160, x2 = 240, x3 = 268, rise = 84;
    float u = 1 - t, a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
    *px = a * x0 + b * x1 + c * x2 + d * x3;
    *py = (a + d) * cy + (b + c) * (cy - rise);
}

void ui_hero(float cy, float speed)
{
    ui_kindle(48, cy - 48, 96);
    ui_3ds(280, cy - 43, 80);
    float x, y;
    for (int i = 1; i < 28; i++) { /* the dotted path */
        arc_point(cy, (float)i / 28.0f, &x, &y);
        ui_circle(x, y, 1.6f, ui_color_ink());
    }
    u32 col[3] = {ui_color_butter(), ui_color_blush(), ui_color_sky()};
    float t = ui_sec() * speed;
    for (int i = 0; i < 3; i++) {
        float u = t + (float)i / 3.0f;
        u -= floorf(u);
        arc_point(cy, u, &x, &y);
        float s = 0.25f + 0.85f * sinf(PI_F * u); /* they shrink into the devices at both ends */
        ui_book(x, y, s, -35.0f + 70.0f * u, col[i]);
    }
}

void ui_image_draw(const void *tex, const void *subtex, float x, float y, float sx, float sy)
{
    C2D_Image img = {(C3D_Tex *)tex, (const Tex3DS_SubTexture *)subtex};
    C2D_DrawImageAt(img, x, y, nz(), NULL, sx, sy);
}

void ui_cover_image(const void *tex, const void *subtex, float x, float y, float w, float h)
{
    const float sw = 2.4f;
    ui_round_rect(x + 3, y + 3, w, h, 6, ui_color_ink());
    rr_ink(x, y, w, h, 6, ui_color_card(), sw);
    const Tex3DS_SubTexture *st = subtex;
    ui_image_draw(tex, subtex, x + sw, y + sw, (w - 2 * sw) / st->width, (h - 2 * sw) / st->height);
}

void ui_cover(float x, float y, float w, float h, const char *name)
{
    u32 pal[5] = {ui_color_sky(), ui_color_blush(), ui_color_butter(), ui_color_mint(), ui_color_lav()};
    unsigned hash = 2166136261u; /* FNV-1a: close names still get different colours */
    for (const char *p = name; *p; p++) hash = (hash ^ (unsigned char)*p) * 16777619u;
    u32 col = pal[(hash >> 8) % 5];
    ui_round_rect(x + 3, y + 3, w, h, 6, ui_color_ink());
    rr_ink(x, y, w, h, 6, col, 2.4f);
    ui_rect(x + 2.4f, y + 2.4f, w * 0.14f, h - 4.8f, ui_alpha(ui_color_ink(), 0.16f)); /* spine */
    ui_round_rect(x + w * 0.3f, y + h * 0.12f, w * 0.52f, 2.6f, 1.3f, ui_alpha(ui_color_ink(), 0.5f));
    ui_round_rect(x + w * 0.3f, y + h * 0.12f + 7, w * 0.36f, 2.6f, 1.3f, ui_alpha(ui_color_ink(), 0.5f));
    /* the title, cut to what fits the lower part of the cover */
    char t[96], shown[64];
    snprintf(t, sizeof t, "%s", name);
    char *dot = strrchr(t, '.');
    if (dot && dot != t && strlen(dot + 1) <= 5) *dot = '\0';
    int lines = (int)(h * 0.5f / 14.0f), per_line = (int)((w * 0.62f) / 5.6f);
    size_t cap = (size_t)(lines * per_line * 0.8f);
    if (cap < 8) cap = 8;
    if (cap > 60) cap = 60;
    size_t o = 0, chars = 0;
    for (const char *p = t; *p && o + 4 < sizeof shown; p++) { /* UTF-8 aware cut */
        if (((unsigned char)*p & 0xC0) != 0x80) {
            if (chars == cap) break;
            chars++;
        }
        shown[o++] = *p;
    }
    shown[o] = '\0';
    if (*(t + strlen(t)) == '\0' && chars == cap && strlen(t) > o && o + 4 < sizeof shown) strcat(shown, "...");
    ui_text_wrap(x + w * 0.3f, y + h * 0.42f, w * 0.62f, 0.4f, ui_color_ink(), shown);
}

/* ------------------------------------------------------------------ palette */

u32 ui_rgb(unsigned r, unsigned g, unsigned b) { return C2D_Color32(r, g, b, 0xFF); }
u32 ui_alpha(u32 rgba, float a)
{
    unsigned al = (unsigned)((float)(rgba >> 24) * ui_clamp01(a) + 0.5f);
    return (rgba & 0x00FFFFFFu) | (al << 24);
}
u32 ui_color_bg(void)          { return C2D_Color32(0xFF, 0xF8, 0xEC, 0xFF); }
u32 ui_color_card(void)        { return C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF); }
u32 ui_color_ink(void)         { return C2D_Color32(0x2F, 0x2B, 0x45, 0xFF); }
u32 ui_color_muted(void)       { return C2D_Color32(0x6A, 0x66, 0x84, 0xFF); }
u32 ui_color_butter(void)      { return C2D_Color32(0xFF, 0xE0, 0x8A, 0xFF); }
u32 ui_color_butter_bg(void)   { return C2D_Color32(0xFF, 0xF2, 0xC2, 0xFF); }
u32 ui_color_butter_deep(void) { return C2D_Color32(0xE9, 0xB9, 0x49, 0xFF); }
u32 ui_color_sky(void)         { return C2D_Color32(0xA9, 0xDA, 0xF2, 0xFF); }
u32 ui_color_sky_bg(void)      { return C2D_Color32(0xE2, 0xF3, 0xFC, 0xFF); }
u32 ui_color_sky_deep(void)    { return C2D_Color32(0x4E, 0x9F, 0xCF, 0xFF); }
u32 ui_color_blush(void)       { return C2D_Color32(0xF9, 0xB9, 0xCB, 0xFF); }
u32 ui_color_blush_bg(void)    { return C2D_Color32(0xFF, 0xE3, 0xEC, 0xFF); }
u32 ui_color_mint(void)        { return C2D_Color32(0xBD, 0xEB, 0xD0, 0xFF); }
u32 ui_color_mint_deep(void)   { return C2D_Color32(0x2F, 0x7D, 0x5A, 0xFF); }
u32 ui_color_lav(void)         { return C2D_Color32(0xD4, 0xCB, 0xF5, 0xFF); }
u32 ui_color_danger(void)      { return C2D_Color32(0xC2, 0x3A, 0x52, 0xFF); }
u32 ui_color_danger_bg(void)   { return C2D_Color32(0xFF, 0xDD, 0xE3, 0xFF); }
u32 ui_color_disabled(void)    { return C2D_Color32(0xE6, 0xE1, 0xEF, 0xFF); }
u32 ui_color_screen(void)      { return C2D_Color32(0xEE, 0xF3, 0xFA, 0xFF); }
