/* SPDX-License-Identifier: LicenseRef-TBD
 * Thin citro2d helpers: shapes, text, a few icons.
 * Everything drawn in a frame is layered in the order it is submitted. */
#ifndef BB_UI_H
#define BB_UI_H

#include <3ds.h>
#include <stdbool.h>

#define UI_TOP_W 400
#define UI_TOP_H 240
#define UI_BOT_W 320

bool ui_init(void);
void ui_exit(void);

void ui_frame_begin(void);
void ui_frame_end(void);
void ui_select_top(void);
void ui_select_bottom(void);

void ui_clear(u32 rgba);

/* shapes */
void ui_rect(float x, float y, float w, float h, u32 rgba);
void ui_round_rect(float x, float y, float w, float h, float r, u32 rgba);
void ui_card(float x, float y, float w, float h, u32 fill, u32 line); /* rounded, 2 px border */
void ui_circle(float cx, float cy, float r, u32 rgba);
/* Like ui_rect but does not raise the layer: for many small non-overlapping cells (camera preview). */
void ui_rect_flat(float x, float y, float w, float h, u32 rgba);
void ui_line(float x0, float y0, float x1, float y1, float thickness, u32 rgba);

/* text (y is the top of the line) */
void ui_text(float x, float y, float scale, u32 rgba, const char *text);
float ui_text_width(float scale, const char *text);
void ui_text_center(float x, float w, float y, float scale, u32 rgba, const char *text);
void ui_text_right(float right_x, float y, float scale, u32 rgba, const char *text);
void ui_text_wrap(float x, float y, float wrap_w, float scale, u32 rgba, const char *text);
/* Like ui_text, but cut with "..." so it is never wider than max_px (measured, not counted in characters).
 * ui_text_fit_start keeps the END of the text instead ("...Downloads/books"): right for paths. */
void ui_text_fit(float x, float y, float scale, u32 rgba, const char *text, float max_px);
void ui_text_fit_start(float x, float y, float scale, u32 rgba, const char *text, float max_px);
/* cy is the vertical centre of the line: use this instead of guessing a top y inside pills and buttons. */
void ui_text_vcenter(float x, float cy, float scale, u32 rgba, const char *text);
void ui_text_center_v(float x, float w, float cy, float scale, u32 rgba, const char *text);

/* Pill sized to its text; lead = extra room on the left for an icon. ui_pill_w gives the width first,
 * for right-aligned pills. */
float ui_pill_w(float scale, const char *text, float lead);
void ui_pill(float x, float y, float h, float scale, const char *text, u32 fill, u32 ink, float lead);

/* The Book Bridge arch logo. size = width in pixels (the logo is about 0.46 x size tall). */
void ui_logo(float x, float y, float size, u32 left, u32 right);

/* icons, drawn from shapes; (cx, cy) is the centre, s the half-size in pixels */
void ui_icon_check(float cx, float cy, float s, u32 rgba);
void ui_icon_cross(float cx, float cy, float s, u32 rgba);
void ui_icon_arrow(float cx, float cy, float s, bool down, u32 rgba);
void ui_icon_clock(float cx, float cy, float s, u32 rgba);
void ui_icon_wifi(float x, float y, bool on, u32 rgba); /* arcs and a dot, 14x10 px; slashed when !on */
void ui_icon_alert(float cx, float cy, float r, u32 rgba); /* ring with an exclamation mark */
void ui_icon_chevron(float cx, float cy, float s, bool right, u32 rgba);
void ui_icon_folder(float x, float y, float w, u32 rgba); /* w wide, 0.75 w tall */

/* buttons: pill-shaped, label centred; tap areas are tested with ui_in() using the same numbers */
typedef enum ui_btn { UI_BTN_PRIMARY, UI_BTN_OUTLINE, UI_BTN_DANGER, UI_BTN_DANGER_OUTLINE, UI_BTN_OFF } ui_btn;
void ui_button(float x, float y, float w, float h, const char *label, float scale, ui_btn style);

static inline bool ui_in(int px, int py, float x, float y, float w, float h)
{
    return px >= x && px < x + w && py >= y && py < y + h;
}

/* Palette */
u32 ui_rgb(unsigned r, unsigned g, unsigned b);
u32 ui_color_bg(void);
u32 ui_color_primary(void);
u32 ui_color_tint(void);    /* selected row / soft fill */
u32 ui_color_line(void);    /* card borders */
u32 ui_color_ink(void);
u32 ui_color_muted(void);
u32 ui_color_danger(void);
u32 ui_color_danger_bg(void);
u32 ui_color_warn(void);
u32 ui_color_dark(void);    /* format badges, active filter chip */
u32 ui_color_disabled(void);
u32 ui_color_card(void);    /* white */

#endif
