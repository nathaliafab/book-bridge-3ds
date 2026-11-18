/* SPDX-License-Identifier: LicenseRef-TBD
 *
 * Library screen. Two tabs over the same data: "Kindle" (the Kindle folder being shown) and "3DS"
 * (the books folder on the SD card). A book that exists on both is tagged "On 3DS" / "On Kindle".
 * Actions on the selected book: copy (download / send), move, delete from either or both.
 * Copies and moves go through a queue; the queue screen shows progress.
 *
 * Everything runs on the UI thread, on purpose (simplest thing that works):
 *  - a blocking network call first draws a "busy" frame;
 *  - a transfer redraws the queue screens from its progress hook and polls the touch screen
 *    ("Cancel all", the X on a waiting job) and the B button.
 */
#include "browser.h"

#include <3ds.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bb_status.h"
#include "entry.h"
#include "filename.h"
#include "library.h"
#include "platform.h"
#include "transfer.h"
#include "ui.h"
#include "url.h"
#include "zenfm_api.h"

/* ---- bottom-screen layout (320x240). Button rectangles are written out in draw_* and again in tap_*:
 *      change both together. ---- */
#define ROWS 5
#define ROW_PITCH 30
#define ROW_H 27
#define LIST_X 12
#define LIST_Y 60
#define LIST_W 286
#define BTN_Y 214
#define BTN_H 24
#define MAX_JOBS 12

enum { TAB_KINDLE, TAB_3DS };
enum { F_ALL, F_EPUB, F_PDF, F_NOTK, F_COUNT };
typedef enum dlg_kind { DLG_NONE, DLG_DELETE, DLG_MOVE } dlg_kind;
typedef enum jstate { J_QUEUED, J_ACTIVE, J_DONE, J_FAILED, J_CANCELLED } jstate;

/* Everything an action needs about a book, copied so list reloads cannot leave dangling pointers. */
typedef struct book {
    char name[BB_NAME_MAX_LEN + 1];
    char kpath[BB_PATH_MAX_LEN + 1];
    char lpath[BB_DIR_MAX + BB_NAME_MAX_LEN + 2];
    int64_t ksize, lsize;
    bool on_k, on_l;
} book;

typedef struct job {
    book b;
    bool to_kindle; /* false = download to the 3DS */
    bool move;      /* delete the source after a verified copy */
    char dest[BB_PATH_MAX_LEN + 1]; /* Kindle folder for an upload */
    jstate st;
    int64_t done, total;
    u64 t0;
    char note[96];
} job;

/* One screen, one instance: kept static so the big strings stay off the 3DS stack. */
static struct {
    const bb_config *cfg;
    bb_api api;
    char kdir[BB_PATH_MAX_LEN + 1]; /* Kindle folder being shown; uploads go here too */
    char host[64];
    bb_entry_list kl, ll;           /* what the Kindle / the 3DS reported */
    bb_row *rows;                   /* merged; points into kl and ll */
    size_t nrows;
    size_t *vis;                    /* indices into rows shown in the current tab/filter */
    size_t nvis, cursor, top;
    size_t n_k, n_l, n_epub, n_pdf, n_notk;
    int tab, filter;
    char sel[BB_NAME_MAX_LEN + 1];  /* selection to restore after a reload */
    bool sel_dir;
    dlg_kind dlg;
    book dbook;                     /* the book a dialog is about */
    bool chk_k, chk_l;              /* delete dialog checkboxes */
    job q[MAX_JOBS];
    int nq, active;
    bool running, cancel_all;
    char status[160];
    bool status_is_error;
} g;

/* ------------------------------------------------------------------ small helpers */

static void set_status(const char *msg)
{
    snprintf(g.status, sizeof g.status, "%s", msg);
    g.status_is_error = false;
}

static void set_fail(const char *msg)
{
    snprintf(g.status, sizeof g.status, "%s", msg);
    g.status_is_error = true;
}

static void set_error(const char *what, bb_status r)
{
    snprintf(g.status, sizeof g.status, "%s: %s", what, bb_status_str(r));
    g.status_is_error = true;
}

static size_t u8_chars(const char *s)
{
    size_t n = 0;
    for (; *s; s++)
        if (((unsigned char)*s & 0xC0) != 0x80) n++;
    return n;
}

/* Copies s, cutting it to max_chars characters (UTF-8 aware) and ending with "..." if cut. */
static void fit(char *out, size_t out_size, const char *s, size_t max_chars)
{
    size_t keep = (u8_chars(s) <= max_chars) ? (size_t)-1 : max_chars - 3;
    size_t o = 0, chars = 0;
    for (; *s && o + 1 < out_size; s++) {
        if (((unsigned char)*s & 0xC0) != 0x80) {
            if (chars == keep) break;
            chars++;
        }
        out[o++] = *s;
    }
    out[o] = '\0';
    if (keep != (size_t)-1 && o + 4 <= out_size) strcat(out, "...");
}

static void text_fit(float x, float y, float scale, u32 color, const char *s, size_t max_chars)
{
    char buf[320];
    fit(buf, sizeof buf, s, max_chars);
    ui_text(x, y, scale, color, buf);
}

static void fmt_size(int64_t b, char *out, size_t n)
{
    if (b >= 1048576) snprintf(out, n, "%.1f MB", (double)b / 1048576.0);
    else if (b >= 1024) snprintf(out, n, "%lld KB", (long long)(b / 1024));
    else snprintf(out, n, "%lld B", (long long)b);
}

static void path_parent(char *p)
{
    char *s = strrchr(p, '/');
    if (!s || s == p) strcpy(p, "/");
    else *s = '\0';
}

static const char *base_name(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

/* "Title.epub" -> "epub" (no dot), or "" when there is no short extension. */
static const char *ext_of(const char *name)
{
    const char *d = strrchr(name, '.');
    return (d && d != name && strlen(d + 1) <= 5) ? d + 1 : "";
}

static bool ext_is(const char *name, const char *ext)
{
    const char *e = ext_of(name);
    size_t n = strlen(ext);
    if (strlen(e) != n) return false;
    for (size_t i = 0; i < n; i++) {
        char c = e[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c != ext[i]) return false;
    }
    return true;
}

/* Name without its extension, for display. */
static void title_of(const char *name, char *out, size_t n)
{
    snprintf(out, n, "%s", name);
    const char *e = ext_of(name);
    if (e[0] && strlen(name) - strlen(e) - 1 < n) out[strlen(name) - strlen(e) - 1] = '\0';
}

/* Display title cut so it wraps to at most two lines (long file names used to overlap other text). */
static void title_short(const char *name, char *out, size_t n, size_t max_chars)
{
    char full[320];
    title_of(name, full, sizeof full);
    fit(out, n, full, max_chars);
}

/* Strips "sdmc:/" or "/" and ends with a slash: "sdmc:/3ds/x" -> "3ds/x/". */
static void shown_dir(const char *dir, char *out, size_t n)
{
    if (strncmp(dir, "sdmc:/", 6) == 0) dir += 6;
    else if (dir[0] == '/') dir++;
    snprintf(out, n, "%s%s", dir, (dir[0] && dir[strlen(dir) - 1] != '/') ? "/" : "");
}

/* "/documents/Downloads/books" -> "Home > documents > Downloads > books" */
static void breadcrumb(const char *path, char *out, size_t n)
{
    snprintf(out, n, "Home");
    size_t o = strlen(out);
    for (const char *p = path; *p && o + 4 < n;) {
        if (*p == '/') { p++; continue; }
        o += (size_t)snprintf(out + o, n - o, " > ");
        for (; *p && *p != '/' && o + 1 < n; p++) out[o++] = *p;
        out[o] = '\0';
    }
}

static const char *row_name(const bb_row *r) { return r->remote ? r->remote->name : r->local->name; }

static const bb_row *cur(void) { return g.cursor < g.nvis ? &g.rows[g.vis[g.cursor]] : NULL; }

static bool can_copy(const bb_row *r)
{
    return r && !r->dir && ((r->remote && !r->local) || (r->local && !r->remote));
}

/* ------------------------------------------------------------------ list state */

static void clamp_view(void)
{
    if (g.nvis == 0) { g.cursor = g.top = 0; return; }
    if (g.cursor >= g.nvis) g.cursor = g.nvis - 1;
    if (g.cursor < g.top) g.top = g.cursor;
    if (g.cursor >= g.top + ROWS) g.top = g.cursor - ROWS + 1;
}

static void move_cursor(int delta)
{
    if (g.nvis == 0) return;
    if (delta < 0 && g.cursor < (size_t)-delta) g.cursor = 0;
    else if (delta < 0) g.cursor -= (size_t)-delta;
    else g.cursor += (size_t)delta;
    clamp_view();
}

/*
 * Scrolls the window (touch drag). The cursor is pulled into the visible rows, so an action button
 * never acts on a book that is scrolled out of sight.
 */
static void scroll_window(int delta)
{
    size_t max_top = g.nvis > ROWS ? g.nvis - ROWS : 0;
    if (delta < 0 && g.top < (size_t)-delta) g.top = 0;
    else if (delta < 0) g.top -= (size_t)-delta;
    else g.top += (size_t)delta;
    if (g.top > max_top) g.top = max_top;
    if (g.nvis == 0) return;
    if (g.cursor < g.top) g.cursor = g.top;
    if (g.cursor >= g.top + ROWS) g.cursor = g.top + ROWS - 1;
    if (g.cursor >= g.nvis) g.cursor = g.nvis - 1;
}

static void save_selection(void)
{
    const bb_row *r = cur();
    if (!r) return;
    snprintf(g.sel, sizeof g.sel, "%s", row_name(r));
    g.sel_dir = r->dir;
}

static bool passes_filter(const bb_row *r)
{
    switch (g.filter) {
    case F_EPUB: return ext_is(r->local->name, "epub");
    case F_PDF:  return ext_is(r->local->name, "pdf");
    case F_NOTK: return r->remote == NULL;
    default:     return true;
    }
}

/* Picks the rows for the current tab/filter and puts the cursor back on the remembered book. */
static void rebuild_vis(void)
{
    g.nvis = 0;
    for (size_t i = 0; i < g.nrows; i++) {
        const bb_row *r = &g.rows[i];
        bool show = (g.tab == TAB_KINDLE) ? (r->remote != NULL) : (r->local != NULL && passes_filter(r));
        if (show) g.vis[g.nvis++] = i;
    }
    g.cursor = 0;
    for (size_t i = 0; i < g.nvis; i++) {
        const bb_row *r = &g.rows[g.vis[i]];
        if (r->dir == g.sel_dir && strcmp(row_name(r), g.sel) == 0) { g.cursor = i; break; }
    }
    clamp_view();
}

static void switch_view(int tab, int filter)
{
    save_selection();
    g.tab = tab;
    g.filter = filter;
    g.top = 0;
    rebuild_vis();
}

/*
 * g.rows and g.vis point into kl/ll, so they must be dropped before either list is reloaded.
 * This remembers the selection first. Calling it twice in a row keeps the first answer.
 */
static void detach_rows(void)
{
    if (g.nvis) save_selection();
    g.nvis = 0;
    g.nrows = 0;
}

/* Merges the Kindle list and the 3DS list, counts, and rebuilds the visible rows. */
static void rebuild(void)
{
    free(g.rows);
    free(g.vis);
    size_t cap = g.kl.count + g.ll.count + 1;
    g.rows = malloc(cap * sizeof *g.rows);
    g.vis = malloc(cap * sizeof *g.vis);
    g.nrows = g.nvis = 0;
    g.n_k = g.n_l = g.n_epub = g.n_pdf = g.n_notk = 0;
    if (!g.rows || !g.vis) {
        free(g.rows);
        free(g.vis);
        g.rows = NULL;
        g.vis = NULL;
        set_fail("Out of memory.");
        return;
    }
    g.nrows = bb_library_merge(&g.kl, &g.ll, g.rows);
    bb_library_sort_rows(g.rows, g.nrows);
    for (size_t i = 0; i < g.nrows; i++) {
        const bb_row *r = &g.rows[i];
        if (r->dir) continue;
        if (r->remote) g.n_k++;
        if (!r->local) continue;
        g.n_l++;
        if (ext_is(r->local->name, "epub")) g.n_epub++;
        if (ext_is(r->local->name, "pdf")) g.n_pdf++;
        if (!r->remote) g.n_notk++;
    }
    rebuild_vis();
}

static bool snapshot(const bb_row *r, book *b)
{
    if (!r || r->dir) return false;
    memset(b, 0, sizeof *b);
    snprintf(b->name, sizeof b->name, "%s", row_name(r));
    if (r->remote) {
        b->on_k = true;
        b->ksize = r->remote->size;
        snprintf(b->kpath, sizeof b->kpath, "%s", r->remote->path);
    }
    if (r->local) {
        b->on_l = true;
        b->lsize = r->local->size;
        snprintf(b->lpath, sizeof b->lpath, "%s", r->local->path);
    }
    return true;
}

/* ------------------------------------------------------------------ drawing: shared pieces */

static void top_frame(const char *title, const char *pill)
{
    ui_select_top();
    ui_clear(ui_color_bg());
    ui_rect(0, 0, UI_TOP_W, 32, ui_color_primary());
    ui_text(14, 4, 0.7f, ui_color_card(), title);
    float w = ui_text_width(0.4f, pill) + 34;
    ui_round_rect(394 - w, 5, w, 22, 11, ui_color_tint());
    ui_circle(394 - w + 12, 16, 4, ui_color_primary());
    ui_text(394 - w + 22, 8, 0.4f, ui_color_primary(), pill);
}

static void draw_cover(float x, float y, float w, float h, const char *name)
{
    static const unsigned pal[][3] = {{0x7B, 0x2D, 0x3B}, {0x25, 0x46, 0x6B}, {0x2F, 0x6B, 0x4F},
                                      {0x8A, 0x6A, 0x1F}, {0x5B, 0x3A, 0x6B}, {0x1F, 0x6F, 0x8B},
                                      {0xA0, 0x4A, 0x2A}, {0x4B, 0x5D, 0x2A}, {0x6B, 0x3F, 0x2A},
                                      {0x3A, 0x4A, 0x7A}};
    unsigned hash = 2166136261u; /* FNV-1a: close names still get different colours */
    for (const char *p = name; *p; p++) hash = (hash ^ (unsigned char)*p) * 16777619u;
    const unsigned *c = pal[(hash >> 8) % 10];
    ui_rect(x + 6, y + 6, w, h, ui_rgb(0xD5, 0xDB, 0xD8)); /* soft shadow */
    ui_round_rect(x, y, w, h, 6, ui_rgb(c[0], c[1], c[2]));
    ui_rect(x, y + 4, 8, h - 8, ui_rgb(c[0] * 3 / 4, c[1] * 3 / 4, c[2] * 3 / 4));
    u32 cream = ui_rgb(0xF6, 0xE6, 0xC0);
    ui_rect(x + 18, y + h * 0.18f, w - 32, 2, ui_rgb(0xD9, 0xB5, 0x6E));
    ui_rect(x + 18, y + h * 0.72f, w - 32, 2, ui_rgb(0xD9, 0xB5, 0x6E));
    char t[96];
    title_of(name, t, sizeof t);
    /* the text zone sits between the two gold lines: cut the title to what fits in it */
    int lines = (int)(h * 0.46f / 15.0f), per_line = (int)((w - 34) / 5.8f);
    size_t cap = (size_t)(lines * per_line * 0.8f);
    char shown[64];
    fit(shown, sizeof shown, t, cap < 8 ? 8 : (cap > 60 ? 60 : cap));
    ui_text_wrap(x + 18, y + h * 0.24f, w - 34, 0.45f, cream, shown);
}

static void draw_badge(float x, float y, const char *name)
{
    bool pdf = ext_is(name, "pdf");
    char ext[8] = "";
    snprintf(ext, sizeof ext, "%s", ext_of(name));
    for (char *p = ext; *p; p++)
        if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
    ui_round_rect(x, y, 34, 17, 4, pdf ? ui_rgb(0x7B, 0x2D, 0x3B) : ui_color_dark());
    ui_text_center(x, 34, y + 3, 0.34f, ui_color_card(), ext[0] ? ext : "?");
}

/* ------------------------------------------------------------------ drawing: busy + library */

/* Full-screen message while a blocking call runs. */
static void draw_busy(const char *what, const char *name)
{
    ui_frame_begin();
    top_frame(what, g.host);
    text_fit(14, 90, 0.6f, ui_color_ink(), name, 44);
    ui_text(14, 120, 0.5f, ui_color_muted(), "Please wait...");
    ui_select_bottom();
    ui_clear(ui_color_bg());
    ui_text_center(0, UI_BOT_W, 100, 0.55f, ui_color_ink(), "Working...");
    ui_frame_end();
}

static void draw_row(const bb_row *r, float y, bool sel, bool queued)
{
    ui_card(LIST_X, y, LIST_W, ROW_H, sel ? ui_color_tint() : ui_color_card(), sel ? ui_color_primary() : ui_color_line());
    float x = LIST_X;
    char title[320];
    if (r->dir) {
        ui_round_rect(x + 8, y + 5, 34, 17, 4, ui_color_dark());
        ui_text_center(x + 8, 34, y + 8, 0.3f, ui_color_card(), "DIR");
        text_fit(x + 50, y + 6, 0.5f, ui_color_ink(), r->remote->name, 28);
        ui_text_right(x + LIST_W - 10, y + 5, 0.55f, ui_color_primary(), ">");
        return;
    }
    draw_badge(x + 8, y + 5, row_name(r));
    title_of(row_name(r), title, sizeof title);
    text_fit(x + 48, y, 0.44f, ui_color_ink(), title, 31);
    char sz[24];
    fmt_size(g.tab == TAB_KINDLE ? r->remote->size : r->local->size, sz, sizeof sz);
    ui_text(x + 48, y + 15.5f, 0.32f, ui_color_muted(), sz);

    bool other = (g.tab == TAB_KINDLE) ? (r->local != NULL) : (r->remote != NULL);
    float rx = x + LIST_W;
    if (other) {
        ui_round_rect(rx - 66, y + 4, 58, 19, 9, ui_color_tint());
        ui_icon_check(rx - 58, y + 14, 3.5f, ui_color_primary());
        ui_text(rx - 50, y + 7, 0.36f, ui_color_primary(), g.tab == TAB_KINDLE ? "On 3DS" : "On Kindle");
    } else {
        ui_circle(rx - 20, y + 13, 10, ui_color_primary());
        ui_circle(rx - 20, y + 13, 8, queued ? ui_color_primary() : ui_color_card());
        if (queued) ui_icon_check(rx - 20, y + 13, 4, ui_color_card());
        else ui_icon_arrow(rx - 20, y + 13, 4, g.tab == TAB_KINDLE, ui_color_primary());
    }
}

/* What a job reads from: its path on the device it copies FROM (Kindle and SD paths never clash). */
static const char *job_src(const job *j) { return j->to_kindle ? j->b.lpath : j->b.kpath; }
static const char *row_src(const bb_row *r) { return r->remote ? r->remote->path : r->local->path; }

static bool is_queued(const bb_row *r)
{
    const char *src = row_src(r);
    for (int i = 0; i < g.nq; i++)
        if (g.q[i].st == J_QUEUED && strcmp(job_src(&g.q[i]), src) == 0) return true;
    return false;
}

static int pending_jobs(void)
{
    int n = 0;
    for (int i = 0; i < g.nq; i++)
        if (g.q[i].st == J_QUEUED) n++;
    return n;
}

static const char *const chip_name[F_COUNT] = {"All", "EPUB", "PDF", "Not on Kindle"};
static const float chip_w[F_COUNT] = {46, 66, 58, 112};

static size_t chip_count(int f)
{
    switch (f) {
    case F_EPUB: return g.n_epub;
    case F_PDF:  return g.n_pdf;
    case F_NOTK: return g.n_notk;
    default:     return g.n_l;
    }
}

static void draw_bottom_list(void)
{
    ui_select_bottom();
    ui_clear(ui_color_bg());

    /* row 1: Back, tabs, Sync */
    ui_button(12, 4, 48, 24, "< Back", 0.4f, UI_BTN_OUTLINE);
    ui_card(64, 4, 162, 26, ui_color_card(), ui_color_line());
    char lab[40];
    snprintf(lab, sizeof lab, "Kindle %u", (unsigned)g.n_k);
    if (g.tab == TAB_KINDLE) ui_round_rect(68, 7, 76, 20, 10, ui_color_primary());
    ui_text_center(68, 76, 10, 0.43f, g.tab == TAB_KINDLE ? ui_color_card() : ui_color_ink(), lab);
    snprintf(lab, sizeof lab, "3DS %u", (unsigned)g.n_l);
    if (g.tab == TAB_3DS) ui_round_rect(148, 7, 76, 20, 10, ui_color_primary());
    ui_text_center(148, 76, 10, 0.43f, g.tab == TAB_3DS ? ui_color_card() : ui_color_ink(), lab);
    ui_button(230, 4, 40, 24, "Sync", 0.4f, UI_BTN_OUTLINE);
    ui_button(274, 4, 34, 24, "Exit", 0.4f, UI_BTN_DANGER_OUTLINE);

    /* row 2: Kindle = up + breadcrumb, 3DS = filter chips */
    if (g.tab == TAB_KINDLE) {
        ui_card(12, 32, 28, 24, ui_color_card(), ui_color_line());
        ui_icon_arrow(26, 44, 5, false, ui_color_ink());
        char bc[200];
        breadcrumb(g.kdir, bc, sizeof bc);
        ui_card(44, 32, 264, 24, ui_color_card(), ui_color_line());
        text_fit(52, 37, 0.42f, ui_color_ink(), bc, 38);
    } else {
        float x = 12;
        for (int f = 0; f < F_COUNT; f++) {
            char c[40];
            snprintf(c, sizeof c, "%s %u", chip_name[f], (unsigned)chip_count(f));
            bool on = (g.filter == f);
            ui_round_rect(x, 33, chip_w[f], 22, 11, on ? ui_color_dark() : ui_color_line());
            if (!on) ui_round_rect(x + 1.5f, 34.5f, chip_w[f] - 3, 19, 9.5f, ui_color_card());
            ui_text_center(x, chip_w[f], 37, 0.4f, on ? ui_color_card() : ui_color_ink(), c);
            x += chip_w[f] + 5;
        }
    }

    /* the list */
    for (size_t i = 0; i < ROWS && g.top + i < g.nvis; i++) {
        const bb_row *r = &g.rows[g.vis[g.top + i]];
        draw_row(r, (float)(LIST_Y + (int)i * ROW_PITCH), g.top + i == g.cursor, !r->dir && is_queued(r));
    }
    if (g.nvis == 0)
        ui_text_center(0, UI_BOT_W, 110, 0.5f, ui_color_muted(), g.tab == TAB_KINDLE ? "No books or folders here." : "No books to show.");
    if (g.nvis > ROWS) { /* scroll bar */
        float track = ROWS * ROW_PITCH - 3, th = track * (float)ROWS / (float)g.nvis;
        float ty = LIST_Y + (track - th) * (float)g.top / (float)(g.nvis - ROWS);
        ui_rect(310, LIST_Y, 4, track, ui_color_line());
        ui_round_rect(310, ty, 4, th < 10 ? 10 : th, 2, ui_color_primary());
    }

    /* actions */
    const bb_row *r = cur();
    bool is_book = r && !r->dir;
    int pend = pending_jobs();
    bool queued = r && is_queued(r);
    bool run_queue = pend > 0 && (queued || !can_copy(r));
    bool can_go = can_copy(r) || run_queue;
    char main_lab[40];
    if (run_queue) snprintf(main_lab, sizeof main_lab, "Start queue (%d)", pend);
    else snprintf(main_lab, sizeof main_lab, "%s", g.tab == TAB_KINDLE ? "Download to 3DS" : "Send to Kindle");
    ui_button(12, BTN_Y, 134, BTN_H, main_lab, 0.45f, can_go ? UI_BTN_PRIMARY : UI_BTN_OFF);
    ui_button(150, BTN_Y, 66, BTN_H, "Move", 0.45f, can_copy(r) ? UI_BTN_OUTLINE : UI_BTN_OFF);
    ui_button(220, BTN_Y, 88, BTN_H, "Delete", 0.45f, is_book ? UI_BTN_DANGER_OUTLINE : UI_BTN_OFF);
}

static void draw_top_list(void)
{
    char pill[80];
    if (g.tab == TAB_KINDLE) snprintf(pill, sizeof pill, "Connected - %s", g.host);
    else snprintf(pill, sizeof pill, "SD card - %u book%s", (unsigned)g.n_l, g.n_l == 1 ? "" : "s");
    top_frame(g.tab == TAB_KINDLE ? "Kindle library" : "3DS library", pill);

    const bb_row *r = cur();
    if (!r) {
        ui_text_center(0, UI_TOP_W, 100, 0.6f, ui_color_muted(), "Nothing selected");
    } else if (r->dir) {
        ui_text(30, 70, 0.7f, ui_color_ink(), r->remote->name);
        ui_text(30, 104, 0.5f, ui_color_muted(), "A folder on the Kindle. Tap it to open.");
    } else {
        draw_cover(30, 48, 100, 140, row_name(r));
        char title[160], sz[24];
        title_short(row_name(r), title, sizeof title, 44);
        ui_text_wrap(150, 44, 240, 0.6f, ui_color_ink(), title);
        fmt_size(r->remote ? r->remote->size : r->local->size, sz, sizeof sz);
        char ext[8] = "";
        snprintf(ext, sizeof ext, "%s", ext_of(row_name(r)));
        for (char *p = ext; *p; p++)
            if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
        ui_round_rect(150, 98, 52, 22, 11, ui_color_dark());
        ui_text_center(150, 52, 101, 0.42f, ui_color_card(), ext[0] ? ext : "?");
        float sw = ui_text_width(0.42f, sz) + 20;
        ui_card(208, 98, sw, 22, ui_color_card(), ui_color_line());
        ui_text(218, 101, 0.42f, ui_color_ink(), sz);

        bool on_k = r->remote != NULL, on_l = r->local != NULL;
        const char *head, *sub;
        bool both = on_k && on_l;
        if (both) { head = "On both devices"; sub = "Nothing to copy. You can still delete it."; }
        else if (on_k) { head = "Not on your 3DS yet"; sub = "Tap Download on the bottom screen"; }
        else { head = "Not on your Kindle yet"; sub = "Tap Send to Kindle on the bottom screen"; }
        ui_card(150, 128, 240, 40, ui_color_card(), ui_color_line());
        if (both) {
            ui_circle(168, 148, 9, ui_color_primary());
            ui_icon_check(168, 148, 4, ui_color_card());
        } else {
            ui_circle(168, 148, 9, ui_color_warn());
            ui_circle(168, 148, 7.5f, ui_color_card());
            ui_text(165, 138, 0.5f, ui_color_warn(), "!");
        }
        ui_text(184, 131, 0.5f, ui_color_ink(), head);
        text_fit(184, 148, 0.36f, ui_color_muted(), sub, 42);

        char dir[200];
        ui_card(150, 174, 240, 40, ui_color_card(), ui_color_line());
        if (g.tab == TAB_KINDLE) {
            shown_dir(g.cfg->books_dir, dir, sizeof dir);
            ui_text(162, 177, 0.36f, ui_color_muted(), "Will be saved to");
        } else {
            shown_dir(g.kdir, dir, sizeof dir);
            ui_text(162, 177, 0.36f, ui_color_muted(), "Will be sent to Kindle folder");
        }
        text_fit(162, 191, 0.5f, ui_color_ink(), dir, 30);
    }
    if (g.status[0]) { /* the status takes the footer line, so it never overlaps the cards */
        char st[80];
        fit(st, sizeof st, g.status, 62);
        ui_text_center(0, UI_TOP_W, 224, 0.42f, g.status_is_error ? ui_color_danger() : ui_color_primary(), st);
    } else {
        ui_text_center(0, UI_TOP_W, 224, 0.4f, ui_color_muted(), "Scroll with the D-pad or drag the list on the bottom screen");
    }
}

/* ------------------------------------------------------------------ drawing: dialogs */

static int checked_count(void)
{
    return (g.dbook.on_l && g.chk_l ? 1 : 0) + (g.dbook.on_k && g.chk_k ? 1 : 0);
}

static void check_card(float y, bool on, const char *head, const char *sub)
{
    ui_card(12, y, 296, 44, ui_color_card(), on ? ui_color_danger() : ui_color_line());
    if (on) {
        ui_round_rect(26, y + 10, 24, 24, 4, ui_color_danger());
        ui_icon_check(38, y + 22, 8, ui_color_card());
    } else {
        ui_round_rect(26, y + 10, 24, 24, 4, ui_color_muted());
        ui_round_rect(28, y + 12, 20, 20, 3, ui_color_card());
    }
    ui_text(64, y + 5, 0.55f, ui_color_ink(), head);
    text_fit(64, y + 25, 0.38f, ui_color_muted(), sub, 40);
}

static float dialog_card_y(bool kindle_card)
{
    /* the 3DS card comes first; a missing card leaves no gap */
    return (kindle_card && g.dbook.on_l) ? 98.0f : 46.0f;
}

static void draw_dialog_bottom(void)
{
    ui_select_bottom();
    ui_clear(ui_color_bg());
    char t[320], dir[200], sub[240];
    title_of(g.dbook.name, t, sizeof t);
    if (g.dlg == DLG_DELETE) {
        ui_text(14, 4, 0.6f, ui_color_ink(), "Where should it be deleted?");
        text_fit(14, 26, 0.42f, ui_color_muted(), t, 50);
        if (g.dbook.on_l) {
            shown_dir(g.cfg->books_dir, dir, sizeof dir);
            snprintf(sub, sizeof sub, "SD card - %s", dir);
            check_card(dialog_card_y(false), g.chk_l, "Delete from 3DS", sub);
        }
        if (g.dbook.on_k) {
            shown_dir(g.kdir, dir, sizeof dir);
            snprintf(sub, sizeof sub, "Kindle - %s", dir);
            check_card(dialog_card_y(true), g.chk_k, "Delete from Kindle", sub);
        }
        ui_text(14, 150, 0.38f, ui_color_muted(), "Uncheck one to keep that copy. Pick at least one to continue.");
        int n = checked_count();
        char lab[40];
        snprintf(lab, sizeof lab, "Delete %d cop%s", n, n == 1 ? "y" : "ies");
        ui_button(12, 196, 112, 30, "Cancel", 0.55f, UI_BTN_OUTLINE);
        ui_button(132, 196, 176, 30, lab, 0.55f, n > 0 ? UI_BTN_DANGER : UI_BTN_OFF);
    } else {
        ui_text(14, 4, 0.6f, ui_color_ink(), g.dbook.on_k ? "Move to the 3DS?" : "Move to the Kindle?");
        text_fit(14, 26, 0.42f, ui_color_muted(), t, 50);
        ui_card(12, 56, 296, 70, ui_color_card(), ui_color_line());
        ui_text(24, 62, 0.42f, ui_color_ink(), "The book is copied and verified first.");
        ui_text(24, 80, 0.42f, ui_color_ink(), "Only then is the original deleted.");
        if (g.dbook.on_k) ui_text(24, 100, 0.38f, ui_color_muted(), "Its reading progress on the Kindle is deleted too.");
        ui_button(12, 196, 112, 30, "Cancel", 0.55f, UI_BTN_OUTLINE);
        ui_button(132, 196, 176, 30, "Move", 0.55f, UI_BTN_PRIMARY);
    }
}

static void draw_dialog_top(void)
{
    char pill[80];
    snprintf(pill, sizeof pill, "Connected - %s", g.host);
    top_frame(g.dlg == DLG_DELETE ? "Delete book" : "Move book", pill);
    draw_cover(30, 56, 86, 122, g.dbook.name);
    char t[160];
    title_short(g.dbook.name, t, sizeof t, 44);
    ui_text_wrap(140, 46, 250, 0.6f, ui_color_ink(), t);
    ui_card(140, 96, 118, 30, ui_color_card(), ui_color_line());
    ui_card(266, 96, 126, 30, ui_color_card(), ui_color_line());
    if (g.dbook.on_l) {
        ui_icon_check(154, 111, 5, ui_color_primary());
        ui_text(166, 101, 0.45f, ui_color_ink(), "On your 3DS");
    } else {
        ui_text(152, 101, 0.45f, ui_color_muted(), "Not on 3DS");
    }
    if (g.dbook.on_k) {
        ui_icon_check(280, 111, 5, ui_color_primary());
        ui_text(292, 101, 0.45f, ui_color_ink(), "On your Kindle");
    } else {
        ui_text(278, 101, 0.45f, ui_color_muted(), "Not on Kindle");
    }
    if (g.dlg == DLG_DELETE) {
        ui_card(140, 136, 252, 56, ui_color_danger_bg(), ui_color_danger());
        ui_text(152, 140, 0.55f, ui_color_danger(), "This can't be undone");
        ui_text(152, 160, 0.38f, ui_color_ink(), "The file is removed from the devices you");
        ui_text(152, 173, 0.38f, ui_color_ink(), "choose on the bottom screen.");
        ui_text_center(0, UI_TOP_W, 214, 0.4f, ui_color_muted(), "Tip: if one device keeps a copy, you can transfer it back later.");
    } else {
        ui_card(140, 136, 252, 56, ui_color_card(), ui_color_line());
        ui_text(152, 140, 0.5f, ui_color_ink(), "A move is a copy, then a delete.");
        ui_text(152, 160, 0.38f, ui_color_muted(), "If the copy cannot be verified, the");
        ui_text(152, 173, 0.38f, ui_color_muted(), "original is kept.");
    }
}

/* ------------------------------------------------------------------ drawing: queue */

#define QROW_Y0 28
#define QROW_PITCH 40
#define QROW_H 36

static int queue_first_visible(void)
{
    if (g.nq <= 3) return 0;
    int first = g.active - 1;
    if (first < 0) first = 0;
    if (first > g.nq - 3) first = g.nq - 3;
    return first;
}

static void draw_job_row(const job *j, float y)
{
    bool active = (j->st == J_ACTIVE);
    ui_card(12, y, 296, QROW_H, active ? ui_color_tint() : ui_color_card(), active ? ui_color_primary() : ui_color_line());
    char t[320], sz[24], sub[160];
    title_of(j->b.name, t, sizeof t);
    fmt_size(j->to_kindle ? j->b.lsize : j->b.ksize, sz, sizeof sz);
    float tx = 24;
    sub[0] = '\0';
    switch (j->st) {
    case J_DONE:
        ui_circle(30, y + 18, 9, ui_color_primary());
        ui_icon_check(30, y + 18, 4, ui_color_card());
        tx = 50;
        snprintf(sub, sizeof sub, "%s - %s", j->note, sz);
        break;
    case J_QUEUED:
        ui_icon_clock(30, y + 18, 9, ui_color_muted());
        ui_circle(284, y + 18, 11, ui_color_line());
        ui_circle(284, y + 18, 9, ui_color_card());
        ui_icon_cross(284, y + 18, 4, ui_color_ink());
        tx = 50;
        snprintf(sub, sizeof sub, "Waiting - will %s - %s", j->to_kindle ? "send to Kindle" : "download", sz);
        break;
    case J_FAILED:
    case J_CANCELLED:
        ui_circle(30, y + 18, 9, j->st == J_FAILED ? ui_color_danger() : ui_color_muted());
        ui_icon_cross(30, y + 18, 4, ui_color_card());
        tx = 50;
        snprintf(sub, sizeof sub, "%s", j->note);
        break;
    case J_ACTIVE: {
        char a[24], p[8];
        fmt_size(j->done, a, sizeof a);
        snprintf(sub, sizeof sub, "%s - %s of %s", j->to_kindle ? "Sending to Kindle" : "Downloading from Kindle", a, sz);
        int pct = j->total > 0 ? (int)(j->done * 100 / j->total) : 0;
        snprintf(p, sizeof p, "%d%%", pct);
        ui_text_right(298, y + 2, 0.5f, ui_color_primary(), p);
        ui_rect(24, y + 28, 272, 5, ui_color_card());
        ui_rect(24, y + 28, j->total > 0 ? 272.0f * (float)((double)j->done / (double)j->total) : 0.0f, 5, ui_color_primary());
        break;
    }
    }
    text_fit(tx, y + 1, 0.46f, ui_color_ink(), t, active ? 30 : 28);
    text_fit(tx, y + 15, 0.34f, ui_color_muted(), sub, 56);
}

static void draw_queue_bottom(void)
{
    ui_select_bottom();
    ui_clear(ui_color_bg());
    ui_text(14, 4, 0.6f, ui_color_ink(), "Transfer queue");
    int first = queue_first_visible();
    for (int k = 0; k < 3 && first + k < g.nq; k++) draw_job_row(&g.q[first + k], (float)(QROW_Y0 + k * QROW_PITCH));
    ui_card(12, 152, 296, 34, ui_color_card(), ui_color_line());
    ui_text(22, 155, 0.36f, ui_color_ink(), "Downloaded books show up in 3DSlibris the next time you open it.");
    ui_text(22, 169, 0.36f, ui_color_ink(), "Books sent to the Kindle may need a library refresh there.");
    ui_button(12, 196, 130, 30, "Cancel all", 0.55f, g.running ? UI_BTN_OUTLINE : UI_BTN_OFF);
    ui_button(150, 196, 158, 30, "Back to library", 0.55f, g.running ? UI_BTN_OFF : UI_BTN_PRIMARY);
}

static void draw_queue_top(void)
{
    char pill[48];
    if (g.running) {
        snprintf(pill, sizeof pill, "%d of %d in queue", g.active + 1, g.nq);
        top_frame("Transferring...", pill);
    } else {
        int ok = 0, bad = 0;
        for (int i = 0; i < g.nq; i++) {
            if (g.q[i].st == J_DONE) ok++;
            else if (g.q[i].st == J_FAILED) bad++;
        }
        snprintf(pill, sizeof pill, "%d done, %d failed", ok, bad);
        top_frame(bad ? "Finished with errors" : "All done", pill);
    }
    const job *j = (g.active >= 0 && g.active < g.nq) ? &g.q[g.active] : NULL;
    if (!j) return;
    draw_cover(30, 48, 86, 120, j->b.name);
    char t[160];
    title_short(j->b.name, t, sizeof t, 44);
    ui_round_rect(136, 44, 190, 22, 11, ui_color_tint());
    ui_text(148, 47, 0.42f, ui_color_primary(), j->to_kindle ? "Sending to Kindle" : "Downloading from Kindle");
    ui_text_wrap(136, 70, 256, 0.6f, ui_color_ink(), t);
    if (g.running) {
        int pct = j->total > 0 ? (int)(j->done * 100 / j->total) : 0;
        char p[8];
        snprintf(p, sizeof p, "%d%%", pct);
        ui_text(136, 108, 1.4f, ui_color_primary(), p);
        float frac = j->total > 0 ? (float)((double)j->done / (double)j->total) : 0.0f;
        ui_round_rect(136, 152, 256, 12, 6, ui_color_tint());
        if (frac > 0.02f) ui_round_rect(136, 152, 256.0f * frac, 12, 6, ui_color_primary());
        char a[24], b[24], line[64];
        fmt_size(j->done, a, sizeof a);
        fmt_size(j->total, b, sizeof b);
        snprintf(line, sizeof line, "%s of %s", a, b);
        ui_text(136, 168, 0.42f, ui_color_ink(), line);
        double secs = (double)(osGetTime() - j->t0) / 1000.0;
        if (secs > 1.0 && j->done > 0) {
            double rate = (double)j->done / secs;
            char r[24], l[80];
            fmt_size((int64_t)rate, r, sizeof r);
            snprintf(l, sizeof l, "%s/s - about %d s left", r, (int)((double)(j->total - j->done) / rate) + 1);
            ui_text_right(392, 168, 0.42f, ui_color_muted(), l);
        }
        ui_card(136, 190, 256, 28, ui_color_card(), ui_color_line());
        ui_icon_wifi(146, 199, ui_color_primary());
        ui_text(168, 195, 0.4f, ui_color_ink(), "Keep the Kindle's Wi-Fi on until this finishes.");
    } else {
        ui_text(136, 120, 0.5f, ui_color_ink(), g.status);
    }
}

static void draw_queue_frame(void)
{
    ui_frame_begin();
    draw_queue_top();
    draw_queue_bottom();
    ui_frame_end();
}

static void draw_screen(void)
{
    ui_frame_begin();
    if (g.dlg != DLG_NONE) {
        draw_dialog_top();
        draw_dialog_bottom();
    } else {
        draw_top_list();
        draw_bottom_list();
    }
    ui_frame_end();
}

/* ------------------------------------------------------------------ loading */

static bool need_wifi(void)
{
    if (bb_platform_wifi_connected()) return true;
    set_fail("Wi-Fi is off. Connect to your home network.");
    return false;
}

static void load_kindle(void)
{
    detach_rows();
    bb_entry_list_free(&g.kl);
    if (!need_wifi()) return;
    draw_busy("Loading the Kindle", g.kdir);
    bb_status r = bb_api_list(&g.api, g.kdir, &g.kl);
    if (r != BB_OK) {
        bb_entry_list_free(&g.kl);
        set_error("Could not list the Kindle", r);
        return;
    }
    bb_library_filter_browse(&g.kl);
    bb_library_sort(&g.kl);
    if (g.kl.truncated) set_fail("Kindle list cut short: too many items.");
}

static void load_local(void)
{
    detach_rows();
    bb_entry_list_free(&g.ll);
    if (bb_platform_list_dir(g.cfg->books_dir, &g.ll) != BB_OK) {
        bb_entry_list_free(&g.ll); /* folder missing: created on the first download */
        return;
    }
    if (g.ll.truncated) set_fail("Too many files in the 3DS folder: some books are not listed.");
    bb_library_filter_books(&g.ll);
    bb_library_sort(&g.ll);
}

static void refresh(bool kindle, bool local)
{
    if (kindle) load_kindle();
    if (local) load_local();
    rebuild();
}

/* ------------------------------------------------------------------ transfers and jobs */

/*
 * Polled from the transfer hooks: B (or the HOME menu) cancels everything; a tap on "Cancel all"
 * does too; a tap on the X of a waiting job removes just that job. Returns true to stop the
 * current transfer.
 */
static bool poll_cancel(void)
{
    hidScanInput();
    if (!aptMainLoop()) g.cancel_all = true;
    if (hidKeysHeld() & KEY_B) g.cancel_all = true;
    if (hidKeysDown() & KEY_TOUCH) {
        touchPosition tp;
        hidTouchRead(&tp);
        if (ui_in(tp.px, tp.py, 12, 196, 130, 30)) g.cancel_all = true;
        int first = queue_first_visible();
        for (int k = 0; k < 3 && first + k < g.nq; k++) {
            job *j = &g.q[first + k];
            float y = (float)(QROW_Y0 + k * QROW_PITCH);
            if (j->st == J_QUEUED && ui_in(tp.px, tp.py, 270, y, 38, QROW_H)) {
                j->st = J_CANCELLED;
                snprintf(j->note, sizeof j->note, "Removed from the queue");
            }
        }
    }
    return g.cancel_all;
}

static bool x_cancelled(void *ctx)
{
    (void)ctx;
    return poll_cancel();
}

static void x_progress(int64_t done, int64_t total, void *ctx)
{
    static u64 last_ms;
    job *j = ctx;
    j->done = done;
    if (total > 0) j->total = total; /* libcurl reports 0 before an upload starts */
    u64 now = osGetTime();
    if (now - last_ms < 150) return; /* a vsync per redraw would throttle the transfer */
    last_ms = now;
    draw_queue_frame();
}

static bool x_progress_up(int64_t done, int64_t total, void *ctx)
{
    if (poll_cancel()) return false;
    x_progress(done, total, ctx);
    return true;
}

typedef struct reader {
    bb_fs *fs;
    void *h;
} reader;

static size_t read_cb(void *dst, size_t cap, void *ctx)
{
    reader *rd = ctx;
    size_t got = 0;
    if (rd->fs->read(rd->fs->ctx, rd->h, dst, cap, &got) != BB_OK) return SIZE_MAX;
    return got;
}

/* Kindle -> 3DS. Size and SHA-256 are verified before the file gets its final name. */
static bb_status job_download(job *j)
{
    if (!bb_platform_wifi_connected()) return BB_ERR_NETWORK;
    if (bb_platform_mkdirs(g.cfg->books_dir) != BB_OK) return BB_ERR_IO;
    bb_transfer_hooks hooks = {x_cancelled, x_progress, j};
    char out[320];
    return bb_transfer_download(&g.api, bb_platform_fs(), j->b.kpath, j->b.ksize, g.cfg->books_dir,
                                j->b.name, NULL, &hooks, out, sizeof out);
}

/* 3DS -> Kindle, into the folder chosen when the job was queued. remote_out receives the Kindle path. */
static bb_status job_upload(job *j, char *remote_out, size_t remote_size)
{
    if (!bb_platform_wifi_connected()) return BB_ERR_NETWORK;
    char name[BB_FILENAME_MAX_DEFAULT * 2 + 8];
    bb_status r = bb_filename_sanitize(j->b.name, BB_FILENAME_MAX_DEFAULT, name, sizeof name);
    if (r == BB_OK) r = bb_path_join(j->dest, name, remote_out, remote_size);
    if (r != BB_OK) return r;
    bb_fs *fs = bb_platform_fs();
    reader rd = {fs, NULL};
    if (fs->open_read(fs->ctx, j->b.lpath, &rd.h) != BB_OK) return BB_ERR_IO;
    r = bb_api_upload(&g.api, remote_out, read_cb, &rd, j->b.lsize, x_progress_up, j, false);
    fs->close(fs->ctx, rd.h);
    return r;
}

/*
 * After an upload: the Kindle's SHA-256 of the file must equal ours before the 3DS copy is deleted.
 * Any failure (including a Kindle too slow to hash a big file) keeps the 3DS copy.
 */
static bool upload_verified(const job *j, const char *remote)
{
    char want[BB_SHA256_HEX_LEN], have[BB_SHA256_HEX_LEN];
    if (bb_transfer_hash_file(bb_platform_fs(), j->b.lpath, want) != BB_OK) return false;
    if (bb_api_checksum_sha256(&g.api, remote, have) != BB_OK) return false;
    return strcmp(want, have) == 0;
}

/*
 * KOReader keeps one "<stem>.sdr" folder per book name, shared by Title.epub and Title.pdf.
 * True if another file in the same Kindle folder uses it, or if that cannot be told.
 */
static bool sdr_shared(const book *b, const char *sdr)
{
    char dir[BB_PATH_MAX_LEN + 1];
    snprintf(dir, sizeof dir, "%s", b->kpath);
    path_parent(dir);
    bb_entry_list l;
    bb_entry_list_init(&l);
    bool shared = true;
    if (bb_api_list(&g.api, dir, &l) == BB_OK && !l.truncated) {
        shared = false;
        for (size_t i = 0; i < l.count && !shared; i++) {
            char other[BB_PATH_MAX_LEN + 1];
            const bb_entry *e = &l.items[i];
            shared = e->type == BB_ENTRY_FILE && strcmp(e->path, b->kpath) != 0 &&
                     bb_library_sdr_path(e->path, other, sizeof other) == BB_OK && strcmp(other, sdr) == 0;
        }
    }
    bb_entry_list_free(&l);
    return shared;
}

static bool delete_kindle(const book *b)
{
    if (!bb_platform_wifi_connected()) return false;
    if (bb_api_delete(&g.api, b->kpath, false) != BB_OK) return false;
    char sdr[BB_PATH_MAX_LEN + 1];
    /* reading progress goes with the book, unless a sibling format still needs it; best effort */
    if (bb_library_sdr_path(b->kpath, sdr, sizeof sdr) == BB_OK && bb_name_is_sdr(base_name(sdr)) &&
        !sdr_shared(b, sdr))
        (void)bb_api_delete(&g.api, sdr, true);
    return true;
}

static bool delete_local(const book *b)
{
    bb_fs *fs = bb_platform_fs();
    return fs->remove(fs->ctx, b->lpath) == BB_OK;
}

static void run_job(job *j)
{
    j->st = J_ACTIVE;
    j->done = 0;
    j->total = j->to_kindle ? j->b.lsize : j->b.ksize;
    j->t0 = osGetTime();
    draw_queue_frame();

    char remote[BB_PATH_MAX_LEN + 1] = "";
    bb_status r = j->to_kindle ? job_upload(j, remote, sizeof remote) : job_download(j);
    if (r == BB_OK) {
        j->st = J_DONE;
        snprintf(j->note, sizeof j->note, "%s", j->to_kindle ? "Sent to Kindle" : "Saved to 3DS");
        if (j->move && !j->to_kindle) {
            if (delete_kindle(&j->b)) snprintf(j->note, sizeof j->note, "Moved to 3DS");
            else snprintf(j->note, sizeof j->note, "Copied; Kindle copy not deleted");
        } else if (j->move) {
            if (!upload_verified(j, remote)) snprintf(j->note, sizeof j->note, "Sent; not verified, 3DS copy kept");
            else if (delete_local(&j->b)) snprintf(j->note, sizeof j->note, "Moved to Kindle");
            else snprintf(j->note, sizeof j->note, "Sent; 3DS copy not deleted");
        }
    } else if (r == BB_ERR_CANCELLED) {
        j->st = J_CANCELLED;
        snprintf(j->note, sizeof j->note, "Cancelled");
    } else {
        j->st = J_FAILED;
        snprintf(j->note, sizeof j->note, "%s",
                 r == BB_ERR_CONFLICT && j->to_kindle ? "Already on the Kindle" : bb_status_str(r));
    }
}

static job *queued_job(const char *src)
{
    for (int i = 0; i < g.nq; i++)
        if (g.q[i].st == J_QUEUED && strcmp(job_src(&g.q[i]), src) == 0) return &g.q[i];
    return NULL;
}

/* False when the job could not be queued (the reason is in the status line). */
static bool queue_add(const book *b, bool move)
{
    if (b->on_k == b->on_l) { set_fail("It is already on both devices."); return false; }
    bool to_kindle = b->on_l;
    job *old = queued_job(to_kindle ? b->lpath : b->kpath);
    if (old) { /* already queued: a Move upgrades a plain copy, it is never silently dropped */
        if (move) old->move = true;
        return true;
    }
    if (g.nq == MAX_JOBS) { set_fail("The queue is full. Start it first."); return false; }
    job *j = &g.q[g.nq++];
    memset(j, 0, sizeof *j);
    j->b = *b;
    j->to_kindle = to_kindle;
    j->move = move;
    j->st = J_QUEUED;
    snprintf(j->dest, sizeof j->dest, "%s", g.kdir); /* uploads go where the user was looking */
    return true;
}

static void queue_remove_queued(const char *src)
{
    for (int i = 0; i < g.nq; i++) {
        if (g.q[i].st == J_QUEUED && strcmp(job_src(&g.q[i]), src) == 0) {
            memmove(&g.q[i], &g.q[i + 1], (size_t)(g.nq - i - 1) * sizeof g.q[0]);
            g.nq--;
            return;
        }
    }
}

/* Runs every queued job, then shows the results until the user goes back. Returns true to quit. */
static bool queue_run(void)
{
    g.running = true;
    g.cancel_all = false;
    for (int i = 0; i < g.nq; i++) {
        g.active = i;
        if (g.q[i].st != J_QUEUED) continue;
        if (g.cancel_all) {
            g.q[i].st = J_CANCELLED;
            snprintf(g.q[i].note, sizeof g.q[i].note, "Cancelled");
            continue;
        }
        run_job(&g.q[i]);
    }
    g.running = false;
    if (!aptMainLoop()) { /* HOME / close was requested: no more network calls, no results screen */
        g.nq = 0;
        g.active = 0;
        return true;
    }
    g.active = g.nq - 1;
    int ok = 0;
    for (int i = 0; i < g.nq; i++)
        if (g.q[i].st == J_DONE) ok++;
    snprintf(g.status, sizeof g.status, "%d of %d transferred.", ok, g.nq);
    g.status_is_error = false;

    refresh(true, true); /* shows what changed */
    bool quit = false;
    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown();
        if (down & (KEY_A | KEY_B)) break;
        if (down & KEY_START) { quit = true; break; }
        if (down & KEY_TOUCH) {
            touchPosition tp;
            hidTouchRead(&tp);
            if (ui_in(tp.px, tp.py, 150, 196, 158, 30)) break;
        }
        draw_queue_frame();
    }
    if (!aptMainLoop()) quit = true;
    g.nq = 0;
    g.active = 0;
    return quit;
}

/* Deletes the copies ticked in the delete dialog. */
static void run_delete(void)
{
    int done = 0, want = checked_count();
    if (g.dbook.on_l && g.chk_l) {
        draw_busy("Deleting from the 3DS", g.dbook.name);
        if (delete_local(&g.dbook)) done++;
    }
    if (g.dbook.on_k && g.chk_k) {
        draw_busy("Deleting from the Kindle", g.dbook.name);
        if (delete_kindle(&g.dbook)) done++;
    }
    char msg[80];
    snprintf(msg, sizeof msg, "Deleted %d of %d cop%s.", done, want, want == 1 ? "y" : "ies");
    if (done == want) set_status(msg);
    else set_fail(msg);
    refresh(true, true);
}

/* ------------------------------------------------------------------ actions from the list */

static void open_dialog(dlg_kind k)
{
    if (!snapshot(cur(), &g.dbook)) { set_fail("Select a book first."); return; }
    if (k == DLG_MOVE && !can_copy(cur())) { set_fail("It is already on both devices."); return; }
    g.dlg = k;
    /* tick only the copy of the tab you are on; ticking the other one is a deliberate extra tap */
    bool kt = (g.tab == TAB_KINDLE);
    g.chk_k = g.dbook.on_k && (kt || !g.dbook.on_l);
    g.chk_l = g.dbook.on_l && (!kt || !g.dbook.on_k);
}

static void open_folder(const bb_row *r)
{
    snprintf(g.kdir, sizeof g.kdir, "%s", r->remote->path); /* server path, already validated */
    detach_rows(); /* before clearing the selection, or it would be saved again */
    g.sel[0] = '\0';
    g.sel_dir = false;
    g.top = 0;
    refresh(true, false);
}

static void go_up(void)
{
    char child[BB_NAME_MAX_LEN + 1];
    snprintf(child, sizeof child, "%.*s", BB_NAME_MAX_LEN, base_name(g.kdir));
    path_parent(g.kdir);
    detach_rows();
    snprintf(g.sel, sizeof g.sel, "%s", child); /* land on the folder we just left */
    g.sel_dir = true;
    g.top = 0;
    refresh(true, false);
}

/* Main button: queue the selected book (if needed) and run the queue. Returns true to quit. */
static bool primary_action(void)
{
    const bb_row *r = cur();
    book b;
    if (can_copy(r) && snapshot(r, &b) && !is_queued(r)) queue_add(&b, false);
    if (pending_jobs() == 0) return false;
    return queue_run();
}

static void toggle_queue(const bb_row *r)
{
    book b;
    if (!can_copy(r) || !snapshot(r, &b)) return;
    if (is_queued(r)) queue_remove_queued(row_src(r));
    else queue_add(&b, false);
}

/* ------------------------------------------------------------------ input */

static const bb_row *row_at(int y)
{
    if (y < LIST_Y || y >= LIST_Y + ROWS * ROW_PITCH) return NULL;
    size_t idx = g.top + (size_t)((y - LIST_Y) / ROW_PITCH);
    return idx < g.nvis ? &g.rows[g.vis[idx]] : NULL;
}

/* A finished tap on the list screen. Returns true to leave it ("Back"); *quit asks to exit the app. */
static bool tap_list(int x, int y, bool *quit)
{
    if (ui_in(x, y, 12, 4, 48, 24)) return true;
    if (ui_in(x, y, 64, 4, 82, 26)) { if (g.tab != TAB_KINDLE) switch_view(TAB_KINDLE, g.filter); return false; }
    if (ui_in(x, y, 146, 4, 80, 26)) { if (g.tab != TAB_3DS) switch_view(TAB_3DS, g.filter); return false; }
    if (ui_in(x, y, 230, 4, 40, 24)) { refresh(true, true); return false; }
    if (ui_in(x, y, 274, 4, 34, 24)) { *quit = true; return false; } /* Exit the app */
    if (g.tab == TAB_KINDLE && ui_in(x, y, 12, 32, 28, 24)) { go_up(); return false; }
    if (g.tab == TAB_3DS && y >= 33 && y < 55) {
        float cx = 12;
        for (int f = 0; f < F_COUNT; f++) {
            if (x >= cx && x < cx + chip_w[f]) { switch_view(TAB_3DS, f); return false; }
            cx += chip_w[f] + 5;
        }
        return false;
    }
    const bb_row *r = row_at(y);
    if (r && x >= LIST_X && x < LIST_X + LIST_W) {
        g.cursor = g.top + (size_t)((y - LIST_Y) / ROW_PITCH);
        if (r->dir) open_folder(r);
        else if (x >= LIST_X + LIST_W - 36) toggle_queue(r); /* the circle on the right */
        return false;
    }
    if (ui_in(x, y, 12, BTN_Y, 134, BTN_H)) *quit = primary_action();
    else if (ui_in(x, y, 150, BTN_Y, 66, BTN_H)) open_dialog(DLG_MOVE);
    else if (ui_in(x, y, 220, BTN_Y, 88, BTN_H)) open_dialog(DLG_DELETE);
    return false;
}

static void confirm_dialog(bool *quit)
{
    dlg_kind k = g.dlg;
    if (k == DLG_DELETE && checked_count() == 0) return;
    g.dlg = DLG_NONE;
    if (k == DLG_DELETE) {
        run_delete();
    } else {
        if (queue_add(&g.dbook, true)) *quit = queue_run();
    }
}

static void tap_dialog(int x, int y, bool *quit)
{
    if (ui_in(x, y, 12, 196, 112, 30)) { g.dlg = DLG_NONE; return; }
    if (ui_in(x, y, 132, 196, 176, 30)) { confirm_dialog(quit); return; }
    if (g.dlg != DLG_DELETE) return;
    if (g.dbook.on_l && ui_in(x, y, 12, dialog_card_y(false), 296, 44)) g.chk_l = !g.chk_l;
    if (g.dbook.on_k && ui_in(x, y, 12, dialog_card_y(true), 296, 44)) g.chk_k = !g.chk_k;
}

/* Key-repeat for held D-pad directions: fires on press, then every 3rd frame after ~0.3 s. */
static bool repeat(bool down_now, bool held, int *count)
{
    if (down_now) { *count = 0; return true; }
    if (!held) { *count = 0; return false; }
    return ++*count > 18 && (*count % 3) == 0;
}

bool browser_run(const bb_config *cfg)
{
    memset(&g, 0, sizeof g);
    g.cfg = cfg;
    if (bb_api_init(&g.api, bb_platform_http(), cfg->base_url, cfg->token, false) != BB_OK) return false;
    snprintf(g.kdir, sizeof g.kdir, "%s", cfg->kindle_dir);
    const char *h = strstr(cfg->base_url, "://");
    snprintf(g.host, sizeof g.host, "%.*s", (int)sizeof g.host - 1, h ? h + 3 : cfg->base_url);
    char *colon = strchr(g.host, ':');
    if (colon) *colon = '\0';
    refresh(true, true);

    bool quit = true; /* also true when the HOME menu ends aptMainLoop() */
    int up_count = 0, down_count = 0;
    struct { bool active, moved, in_list; int sx, sy, ly, acc; } t = {0};

    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown(), held = hidKeysHeld(), up = hidKeysUp();
        bool leave = false, app_quit = false;

        /* --- touch: a tap acts on release; dragging inside the list scrolls it --- */
        touchPosition tp = {0, 0};
        if (down & KEY_TOUCH) {
            hidTouchRead(&tp);
            t.active = true;
            t.moved = false;
            t.sx = tp.px;
            t.sy = t.ly = tp.py;
            t.acc = 0;
            t.in_list = g.dlg == DLG_NONE && ui_in(tp.px, tp.py, LIST_X, LIST_Y, LIST_W, ROWS * ROW_PITCH);
        } else if ((held & KEY_TOUCH) && t.active) {
            hidTouchRead(&tp);
            if (t.in_list) {
                if (tp.py - t.sy > 10 || t.sy - tp.py > 10) t.moved = true;
                t.acc += tp.py - t.ly;
                while (t.acc >= ROW_PITCH) { scroll_window(-1); t.acc -= ROW_PITCH; } /* drag down = earlier rows */
                while (t.acc <= -ROW_PITCH) { scroll_window(1); t.acc += ROW_PITCH; }
            }
            t.ly = tp.py;
        }
        if ((up & KEY_TOUCH) && t.active) {
            t.active = false;
            if (!t.moved) {
                if (g.dlg != DLG_NONE) tap_dialog(t.sx, t.sy, &app_quit);
                else leave = tap_list(t.sx, t.sy, &app_quit);
            }
        }
        if (app_quit) { quit = true; break; }
        if (leave) { quit = false; break; }

        /* --- buttons --- */
        if (g.dlg != DLG_NONE) {
            if (down & KEY_B) {
                g.dlg = DLG_NONE;
            } else if (down & KEY_A) {
                confirm_dialog(&app_quit);
                if (app_quit) { quit = true; break; }
            }
            if (g.dlg == DLG_DELETE) {
                if (down & KEY_X) g.chk_l = !g.chk_l;
                if (down & KEY_Y) g.chk_k = !g.chk_k;
            }
            draw_screen();
            continue;
        }
        if (down & KEY_START) break;
        if (down & KEY_SELECT) { quit = false; break; }
        if ((down & KEY_L) && g.tab != TAB_KINDLE) switch_view(TAB_KINDLE, g.filter);
        if ((down & KEY_R) && g.tab != TAB_3DS) switch_view(TAB_3DS, g.filter);
        if (repeat(down & KEY_DUP, held & KEY_DUP, &up_count)) move_cursor(-1);
        if (repeat(down & KEY_DDOWN, held & KEY_DDOWN, &down_count)) move_cursor(1);
        if (down & KEY_DLEFT) move_cursor(-ROWS);
        if (down & KEY_DRIGHT) move_cursor(ROWS);
        if (down & KEY_A) {
            const bb_row *r = cur();
            if (r && r->dir) open_folder(r);
            else if (primary_action()) { quit = true; break; }
        }
        if (down & KEY_X) open_dialog(DLG_MOVE);
        if (down & KEY_Y) open_dialog(DLG_DELETE);
        if ((down & KEY_B) && g.tab == TAB_KINDLE) go_up();
        draw_screen();
    }

    bb_entry_list_free(&g.kl);
    bb_entry_list_free(&g.ll);
    free(g.rows);
    free(g.vis);
    bb_api_wipe(&g.api);
    return quit;
}
