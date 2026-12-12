/* SPDX-License-Identifier: LicenseRef-TBD
 * Thin citro2d helpers. Draws are layered in submission order. */
#ifndef BB_UI_H
#define BB_UI_H

#include <3ds.h>
#include <stdbool.h>

#define UI_TOP_W 400
#define UI_TOP_H 240
#define UI_BOT_W 320
#define UI_BOT_H 240

bool ui_init(void);
void ui_exit(void);

/* Per frame: ui_frame_begin(), then per screen ui_select_*() + ui_clear() + drawing, then ui_frame_end(). */
void ui_frame_begin(void);
void ui_frame_end(void);
void ui_select_top(void);
void ui_select_bottom(void);
void ui_clear(u32 rgba);

/* Time is fixed for the whole frame; ui_sec() is 0 at app start. */
float ui_sec(void);
u64 ui_ms(void);
float ui_clamp01(float t);
float ui_ease_out(float t);
float ui_ease_back(float t);

void ui_transition(void);

void ui_rect(float x, float y, float w, float h, u32 rgba);
void ui_round_rect(float x, float y, float w, float h, float r, u32 rgba);
void ui_circle(float cx, float cy, float r, u32 rgba);
/* Like ui_rect but does not raise the layer: only for non-overlapping cells. */
void ui_rect_flat(float x, float y, float w, float h, u32 rgba);
void ui_line(float x0, float y0, float x1, float y1, float thickness, u32 rgba);
void ui_tri(float x0, float y0, float x1, float y1, float x2, float y2, u32 rgba);

#define UI_R 10.0f

void ui_card(float x, float y, float w, float h, u32 fill);
void ui_panel(float x, float y, float w, float h, float r, u32 fill);
void ui_frame(float x, float y, float w, float h, float r, u32 fill, u32 line);

/* Body text uses the system font (covers every language a title can be in).
 * ui_head_* use Fredoka if built in, else the system font: app ASCII strings only, never file or book names. */

/* y is the top of the line */
void ui_text(float x, float y, float scale, u32 rgba, const char *text);
float ui_text_width(float scale, const char *text);
void ui_text_center(float x, float w, float y, float scale, u32 rgba, const char *text);
void ui_text_right(float right_x, float y, float scale, u32 rgba, const char *text);
void ui_text_wrap(float x, float y, float wrap_w, float scale, u32 rgba, const char *text);
/* Cut with "..." to at most max_px wide; _fit_start keeps the END of the text (for paths). */
void ui_text_fit(float x, float y, float scale, u32 rgba, const char *text, float max_px);
void ui_text_fit_start(float x, float y, float scale, u32 rgba, const char *text, float max_px);
/* cy is the vertical centre of the line. */
void ui_text_vcenter(float x, float cy, float scale, u32 rgba, const char *text);
void ui_text_center_v(float x, float w, float cy, float scale, u32 rgba, const char *text);

/* Heading font; all take the vertical centre. */
void ui_head(float x, float cy, float scale, u32 rgba, const char *text);
void ui_head_center(float x, float w, float cy, float scale, u32 rgba, const char *text);
void ui_head_right(float right_x, float cy, float scale, u32 rgba, const char *text);
float ui_head_width(float scale, const char *text);
/* The scale to use (<= scale) so the text is at most max_px wide. */
float ui_head_fit(float scale, float max_px, const char *text);
float ui_text_fit_scale(float scale, float max_px, const char *text);

/* lead = extra room on the left for an icon. */
float ui_pill_w(float scale, const char *text, float lead);
void ui_pill(float x, float y, float h, float scale, const char *text, u32 fill, u32 ink, float lead);
void ui_pill_line(float x, float y, float h, float scale, const char *text, u32 fill, u32 ink, float lead);

/* Icons: (cx, cy) is the centre, s the half-size. */

void ui_icon_check(float cx, float cy, float s, u32 rgba);
void ui_icon_cross(float cx, float cy, float s, u32 rgba);
void ui_icon_arrow(float cx, float cy, float s, bool down, u32 rgba);
void ui_icon_arrow_right(float cx, float cy, float s, u32 rgba);
void ui_icon_clock(float cx, float cy, float s, u32 rgba);
void ui_icon_wifi(float x, float y, bool on, u32 rgba); /* top-left origin, 14x10 px */
void ui_icon_alert(float cx, float cy, float r, u32 ring, u32 fill);
void ui_icon_info(float cx, float cy, float r, u32 ring, u32 fill);
void ui_icon_chevron(float cx, float cy, float s, bool right, u32 rgba);
void ui_icon_chevron_down(float cx, float cy, float s, u32 rgba);
void ui_icon_folder(float x, float y, float w, u32 fill); /* 0.75 w tall */
void ui_icon_camera(float cx, float cy, float s, u32 fill);
void ui_icon_gear(float cx, float cy, float s, u32 fill);
void ui_icon_trash(float cx, float cy, float s, u32 rgba);
void ui_icon_refresh(float cx, float cy, float s, u32 rgba);
void ui_icon_lock(float cx, float cy, float s, u32 fill);
void ui_icon_key(float cx, float cy, const char *letter); /* 15 px key cap */

/* Bottom screen only. */
bool ui_touching(float x, float y, float w, float h);

typedef enum ui_btn {
    UI_BTN_PRIMARY,
    UI_BTN_SOFT,
    UI_BTN_SKY,
    UI_BTN_BUTTER,
    UI_BTN_QUIET,
    UI_BTN_DANGER,
    UI_BTN_DANGER_SOFT,
    UI_BTN_OFF
} ui_btn;

/* key: optional key cap letter drawn before the label, or NULL. */
void ui_button(float x, float y, float w, float h, const char *label, float scale, ui_btn style);
void ui_button_key(float x, float y, float w, float h, const char *label, const char *key, float scale, ui_btn style);
/* Returns the pressed offset (0 or 2 px): draw the icon at cy + that. label may be NULL. */
float ui_tile(float x, float y, float w, float h, u32 fill, const char *label);

void ui_progress(float x, float y, float w, float h, float frac, u32 fill);

static inline bool ui_in(int px, int py, float x, float y, float w, float h)
{
    return px >= x && px < x + w && py >= y && py < y + h;
}

/* Draw last on the top screen. ms = 0 keeps it until the next ui_toast() or ui_toast_clear(). */
typedef enum ui_toast_kind { UI_TOAST_INFO, UI_TOAST_OK, UI_TOAST_ERROR } ui_toast_kind;
void ui_toast(const char *msg, ui_toast_kind kind, unsigned ms);
void ui_toast_clear(void);
bool ui_toast_active(void);
void ui_toast_draw(void);

/* (x, y) = top-left, size = width in pixels (height is about 0.65 x size). */
void ui_logo(float x, float y, float size, bool animate);

void ui_kindle(float x, float y, float h);
void ui_3ds(float x, float y, float w);
void ui_book(float cx, float cy, float scale, float deg, u32 fill);
void ui_cover(float x, float y, float w, float h, const char *name);
/* Draws a C3D_Tex / Tex3DS_SubTexture pair (opaque here) with its top-left at x,y. */
void ui_image_draw(const void *tex, const void *subtex, float x, float y, float sx, float sy);
/* A cover picture in the same frame as ui_cover(): shadow, ink outline, rounded corners (baked in the picture). */
void ui_cover_image(const void *tex, const void *subtex, float x, float y, float w, float h);

/* cy = vertical middle of the devices. speed: 0.12 calm, 0.4 busy. */
void ui_hero(float cy, float speed);

void ui_water(float top_y);
void ui_wave(float cx, float cy, float w, float amp);

u32 ui_rgb(unsigned r, unsigned g, unsigned b);
u32 ui_alpha(u32 rgba, float a);
u32 ui_color_bg(void);
u32 ui_color_card(void);
u32 ui_color_ink(void);
u32 ui_color_muted(void);
u32 ui_color_butter(void);
u32 ui_color_butter_bg(void);
u32 ui_color_butter_deep(void);
u32 ui_color_sky(void);
u32 ui_color_sky_bg(void);
u32 ui_color_sky_deep(void);
u32 ui_color_blush(void);
u32 ui_color_blush_bg(void);
u32 ui_color_mint(void);
u32 ui_color_mint_deep(void);
u32 ui_color_lav(void);
u32 ui_color_danger(void);
u32 ui_color_danger_bg(void);
u32 ui_color_disabled(void);
u32 ui_color_screen(void);

#endif
