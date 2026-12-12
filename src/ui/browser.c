/* SPDX-License-Identifier: LicenseRef-TBD
 *
 * Library screen. The UI thread never blocks: one-off network calls run under ui_busy_run(), the transfer
 * queue runs on a worker thread (inline if none can be made).
 */
#include "browser.h"

#include <3ds.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <math.h>

#include "bb_status.h"
#include "busy.h"
#include "entry.h"
#include "filename.h"
#include "library.h"
#include "meta.h"
#include "platform.h"
#include "progress.h"
#include "transfer.h"
#include "ui.h"
#include "url.h"
#include "zenfm_api.h"

#define ui_busy_run(...) (ui_meta_quiesce(), ui_busy_run(__VA_ARGS__))

/* Button rectangles are written out in draw_* and again in tap_*: change both together. */
#define ROWS 4
#define ROW_PITCH 33
#define ROW_H 30
#define LIST_X 8
#define LIST_Y 64
#define LIST_W 292
#define BTN_Y 198
#define BTN_H 34
#define MAX_JOBS 12

#define B1_X 8
#define B1_W 192
#define B2_X 204
#define B2_W 52
#define B3_X 260
#define B3_W 52

enum { TAB_KINDLE, TAB_3DS };
enum { F_ALL, F_EPUB, F_PDF, F_NOTK, F_COUNT };
typedef enum dlg_kind { DLG_NONE, DLG_DELETE, DLG_MOVE, DLG_COPY, DLG_NOPROG, DLG_SYNC } dlg_kind;
enum { PM_NOW, PM_LATER };
typedef enum jstate { J_QUEUED, J_ACTIVE, J_DONE, J_FAILED, J_CANCELLED } jstate;

/* Copied so list reloads cannot leave dangling pointers. */
typedef struct book {
    char name[BB_NAME_MAX_LEN + 1];
    char kpath[BB_PATH_MAX_LEN + 1];
    char lpath[BB_DIR_MAX + BB_NAME_MAX_LEN + 2];
    int64_t ksize, lsize;
    bool on_k, on_l;
} book;

typedef struct job {
    book b;
    bool to_kindle;
    bool move;
    char dest[BB_PATH_MAX_LEN + 1];
    jstate st;
    int64_t done, total;
    u64 t0;
    char note[96];
    bool asked;
    bool progress;
    int pmode;
    double pct;
    uint32_t pages;
    uint32_t page;
    char got[320];
} job;

/* Static so the big strings stay off the 3DS stack. */
static struct {
    const bb_config *cfg;
    bb_api api;
    char kdir[BB_PATH_MAX_LEN + 1];
    char host[64];
    bb_entry_list kl, ll;
    bb_row *rows;                   /* points into kl and ll */
    size_t nrows;
    size_t *vis;
    size_t nvis, cursor, top;
    size_t n_k, n_l, n_epub, n_pdf, n_notk;
    int tab, filter;
    char sel[BB_NAME_MAX_LEN + 1];
    bool sel_dir;
    dlg_kind dlg;
    book dbook;
    bool chk_k, chk_l;
    int copy_n;
    bool copy_down, copy_up;
    char noprog_why[160];
    double sync_k, sync_l;          /* < 0 = unknown */
    uint32_t sync_pages;            /* 0 = unknown */
    char sync_epc[BB_DIR_MAX + 64];
    char sync_why[100];
    job q[MAX_JOBS];
    int nq, active;
    bool running;
    volatile bool cancel_all;
    LightLock lock;
    bool inline_run;
    char status[160];
    bool status_is_error;
    u64 status_until;
    int qtop;
    float chip_x[F_COUNT], chip_w[F_COUNT];
} g;

#define STATUS_MS 7000

static void show_status(const char *msg, bool is_error)
{
    snprintf(g.status, sizeof g.status, "%s", msg);
    g.status_is_error = is_error;
    g.status_until = osGetTime() + STATUS_MS;
    ui_toast(g.status, is_error ? UI_TOAST_ERROR : UI_TOAST_OK, STATUS_MS);
}

static void set_status(const char *msg) { show_status(msg, false); }
static void set_fail(const char *msg) { show_status(msg, true); }

static void set_error(const char *what, bb_status r)
{
    char msg[sizeof g.status];
    snprintf(msg, sizeof msg, "%s: %s", what, bb_status_str(r));
    show_status(msg, true);
}

static size_t u8_chars(const char *s)
{
    size_t n = 0;
    for (; *s; s++)
        if (((unsigned char)*s & 0xC0) != 0x80) n++;
    return n;
}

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

static void title_of(const char *name, char *out, size_t n)
{
    snprintf(out, n, "%s", name);
    const char *e = ext_of(name);
    if (e[0] && strlen(name) - strlen(e) - 1 < n) out[strlen(name) - strlen(e) - 1] = '\0';
}

static void title_short(const char *name, char *out, size_t n, size_t max_chars)
{
    char full[320];
    title_of(name, full, sizeof full);
    fit(out, n, full, max_chars);
}

static void shown_dir(const char *dir, char *out, size_t n)
{
    if (strncmp(dir, "sdmc:/", 6) == 0) dir += 6;
    else if (dir[0] == '/') dir++;
    snprintf(out, n, "%s%s", dir, (dir[0] && dir[strlen(dir) - 1] != '/') ? "/" : "");
}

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

static bool can_sync(const bb_row *r)
{
    return r && !r->dir && r->remote && r->local && ext_is(r->local->name, "epub");
}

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

/* The cursor is pulled into view so an action never hits a book scrolled out of sight. */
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

/* g.rows points into kl/ll: drop it before a reload. Idempotent: a second call keeps the first selection. */
static void detach_rows(void)
{
    if (g.nvis) save_selection();
    g.nvis = 0;
    g.nrows = 0;
}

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

#define COLX 142
#define COLW 246
#define QX 128
#define QW 260

static bool at_root(void) { return g.kdir[0] == '\0' || strcmp(g.kdir, "/") == 0; }

static void top_chrome(const char *left, u32 bg)
{
    ui_select_top();
    ui_clear(bg);
    char p[48], l[64];
    fit(l, sizeof l, left, 30);
    fit(p, sizeof p, g.host, 22);
    ui_pill(14, 10, 24, 0.45f, l, ui_color_card(), ui_color_ink(), 0);
    float rw = ui_pill_w(0.4f, p, 18), rx = UI_TOP_W - 14 - rw;
    ui_pill(rx, 10, 24, 0.4f, p, ui_color_card(), ui_color_muted(), 18);
    ui_icon_wifi(rx + 7, 17, true, ui_color_sky_deep());
}

static u32 tab_bg(void) { return g.tab == TAB_KINDLE ? ui_color_butter_bg() : ui_color_sky_bg(); }

static void upper_ext(const char *name, char *ext, size_t n)
{
    snprintf(ext, n, "%s", ext_of(name));
    for (char *p = ext; *p; p++)
        if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
    if (!ext[0]) snprintf(ext, n, "?");
}

static u32 ext_color(const char *name)
{
    return ext_is(name, "epub") ? ui_color_sky() : (ext_is(name, "pdf") ? ui_color_blush() : ui_color_lav());
}

static void draw_badge(float x, float cy, const char *name)
{
    char ext[8];
    upper_ext(name, ext, sizeof ext);
    ui_round_rect(x, cy - 8, 36, 16, 8, ext_color(name));
    ui_text_center_v(x, 36, cy, ui_text_fit_scale(0.42f, 32, ext), ui_color_ink(), ext);
}

static void bar_wave(float x, float y, float w, float h, float frac, u32 fill)
{
    frac = ui_clamp01(frac);
    ui_round_rect(x, y, w, h, h / 2, ui_color_ink());
    ui_round_rect(x + 2, y + 2, w - 4, h - 4, (h - 4) / 2, ui_color_card());
    const float x0 = x + 2, y0 = y + 2, ih = h - 4, r = ih / 2, fw = (w - 4) * frac;
    if (fw < 1.0f) return;
    float body = fw - 6.0f;
    if (body < r) {
        ui_round_rect(x0, y0, fw < ih ? ih : fw, ih, r, fill);
        return;
    }
    ui_circle(x0 + r, y0 + r, r, fill);
    ui_rect(x0 + r, y0, body - r, ih, fill);
    int rows = (int)(ih / 2.0f);
    for (int k = 0; k < rows; k++) {
        float e = 3.0f + 3.0f * sinf(ui_sec() * 5.0f + (float)k * 1.1f);
        ui_rect(x0 + body, y0 + (float)k * 2.0f, e, 2.0f, fill);
    }
}

/* kind: 0 = chevron (Back), 1 = refresh (Reload). */
static void icon_label_button(float x, float y, float w, float h, int kind, const char *label)
{
    float dy = ui_tile(x, y, w, h, ui_color_card(), NULL);
    float sc = ui_head_fit(0.58f, w - 34, label);
    float cy = y + h / 2 + dy, tw = ui_head_width(sc, label), gx = x + (w - (tw + 24)) / 2;
    if (kind == 0) ui_icon_chevron(gx + 6, cy, 5.5f, false, ui_color_ink());
    else ui_icon_refresh(gx + 7, cy, 6.5f, ui_color_ink());
    ui_head(gx + 24, cy, sc, ui_color_ink(), label);
}

static void draw_row(const bb_row *r, float y, bool sel, bool queued)
{
    const float x = LIST_X, rx = LIST_X + LIST_W, cy = y + ROW_H / 2.0f;
    if (sel) ui_panel(x, y, LIST_W - 2, ROW_H - 2, 10, tab_bg());
    else ui_card(x, y, LIST_W, ROW_H, ui_color_card());
    if (r->dir) {
        ui_icon_folder(x + 12, cy - 9, 24, ui_color_butter());
        ui_text_fit(x + 48, cy - 15.5f * 0.5f, 0.5f, ui_color_ink(), r->remote->name, LIST_W - 48 - 30);
        ui_icon_chevron(rx - 16, cy, 5, true, ui_color_muted());
        return;
    }
    draw_badge(x + 8, cy, row_name(r));
    char title[320], sz[24];
    title_of(row_name(r), title, sizeof title);
    fmt_size(g.tab == TAB_KINDLE ? r->remote->size : r->local->size, sz, sizeof sz);

    bool other = (g.tab == TAB_KINDLE) ? (r->local != NULL) : (r->remote != NULL);
    const char *tag = g.tab == TAB_KINDLE ? "On 3DS" : "On Kindle";
    float pw = other ? ui_pill_w(0.42f, tag, 12) : 0;
    float right = other ? rx - 10 - pw - 8 : rx - 30 - 8;
    ui_text_fit(x + 50, y + 1.0f, 0.5f, ui_color_ink(), title, right - (x + 50));
    ui_text(x + 50, y + 17.0f, 0.36f, ui_color_muted(), sz);
    if (other) {
        float px = rx - 10 - pw;
        ui_pill(px, cy - 10.5f, 21, 0.42f, tag, ui_color_mint(), ui_color_mint_deep(), 12);
        ui_icon_check(px + 10, cy, 3.5f, ui_color_mint_deep());
    } else if (queued) {
        ui_circle(rx - 20, cy, 10, ui_color_blush());
        ui_icon_check(rx - 20, cy, 4, ui_color_ink());
    } else {
        ui_circle(rx - 20, cy, 10, ui_color_blush());
        ui_circle(rx - 20, cy, 8, ui_color_blush_bg());
        ui_icon_arrow(rx - 20, cy, 4, g.tab == TAB_KINDLE, ui_color_ink());
    }
}

/* Kindle and SD paths never clash, so a source path identifies a job. */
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

    icon_label_button(8, 6, 60, 28, 0, "Back");
    char lab[40];
    ui_round_rect(74, 6, 164, 28, 14, ui_color_card());
    bool kt = g.tab == TAB_KINDLE;
    ui_frame(kt ? 74 : 156, 6, 82, 28, 14, kt ? ui_color_butter() : ui_color_sky(), ui_color_ink());
    snprintf(lab, sizeof lab, "Kindle %u", (unsigned)g.n_k);
    ui_head_center(74, 82, 20, ui_head_fit(0.6f, 70, lab), ui_color_ink(), lab);
    snprintf(lab, sizeof lab, "3DS %u", (unsigned)g.n_l);
    ui_head_center(156, 82, 20, ui_head_fit(0.6f, 70, lab), ui_color_ink(), lab);
    icon_label_button(244, 6, 68, 28, 1, "Reload");

    if (g.tab == TAB_KINDLE) {
        bool root = at_root();
        ui_card(8, 38, 28, 22, root ? ui_color_disabled() : ui_color_card());
        ui_icon_arrow(22, 49, 5, false, root ? ui_color_muted() : ui_color_ink());
        char bc[200];
        breadcrumb(g.kdir, bc, sizeof bc);
        ui_card(40, 38, 272, 22, ui_color_card());
        ui_text_fit_start(50, 49 - 15.5f * 0.5f, 0.5f, ui_color_ink(), bc, 254);
    } else {
        float x = 8, csc = 0.44f, tot = 0;
        for (int f = 0; f < F_COUNT; f++) {
            char c[40];
            snprintf(c, sizeof c, "%s %u", chip_name[f], (unsigned)chip_count(f));
            tot += ui_text_width(0.44f, c) + 18 + 5;
        }
        if (tot - 5 > 304) csc = 0.44f * 304 / (tot - 5);
        for (int f = 0; f < F_COUNT; f++) {
            char c[40];
            snprintf(c, sizeof c, "%s %u", chip_name[f], (unsigned)chip_count(f));
            float w = ui_text_width(csc, c) + 18;
            g.chip_x[f] = x;
            g.chip_w[f] = w;
            if (g.filter == f) ui_round_rect(x, 38, w, 22, 11, ui_color_ink());
            else ui_round_rect(x, 38, w, 22, 11, ui_color_card());
            ui_text_center_v(x, w, 49, csc, g.filter == f ? ui_color_bg() : ui_color_ink(), c);
            x += w + 5;
        }
    }

    for (size_t i = 0; i < ROWS && g.top + i < g.nvis; i++) {
        const bb_row *r = &g.rows[g.vis[g.top + i]];
        draw_row(r, (float)(LIST_Y + (int)i * ROW_PITCH), g.top + i == g.cursor, !r->dir && is_queued(r));
    }
    if (g.nvis == 0) {
        const char *l1, *l2;
        if (g.tab == TAB_KINDLE) {
            l1 = "No books or folders here.";
            l2 = at_root() ? "Tap Reload to try again." : "Tap the arrow to go up.";
        } else if (g.filter != F_ALL) {
            l1 = "No books match this filter.";
            l2 = "Tap All to see every book.";
        } else {
            l1 = "No books on the 3DS yet.";
            l2 = "Download one from the Kindle tab.";
        }
        ui_icon_folder(145, 76, 30, ui_color_butter_bg());
        ui_head_center(0, UI_BOT_W, 122, 0.55f, ui_color_ink(), l1);
        ui_text_center_v(0, UI_BOT_W, 144, 0.42f, ui_color_muted(), l2);
    }
    if (g.nvis > ROWS) {
        float track = ROWS * ROW_PITCH - 4, th = track * (float)ROWS / (float)g.nvis;
        float ty = LIST_Y + (track - th) * (float)g.top / (float)(g.nvis - ROWS);
        ui_round_rect(305, LIST_Y, 5, track, 2.5f, ui_color_disabled());
        ui_round_rect(305, ty, 5, th < 12 ? 12 : th, 2.5f, ui_color_blush());
    }

    const bb_row *r = cur();
    bool is_book = r && !r->dir;
    int pend = pending_jobs();
    bool queued = r && is_queued(r);
    bool run_queue = pend > 0 && (queued || !can_copy(r));
    bool can_go = can_copy(r) || run_queue;
    char main_lab[40];
    if (run_queue) snprintf(main_lab, sizeof main_lab, "Start queue (%d)", pend);
    else snprintf(main_lab, sizeof main_lab, "%s", g.tab == TAB_KINDLE ? "Download to 3DS" : "Send to Kindle");
    bool sync = can_sync(r);
    ui_button_key(B1_X, BTN_Y, B1_W, BTN_H, main_lab, can_go ? "A" : NULL, 0.72f, can_go ? UI_BTN_PRIMARY : UI_BTN_OFF);
    bool mv = can_copy(r) || sync;
    float dy = ui_tile(B2_X, BTN_Y, B2_W, BTN_H, mv ? ui_color_card() : ui_color_disabled(), NULL);
    if (sync) ui_icon_refresh(B2_X + B2_W / 2, BTN_Y + BTN_H / 2 + dy, 8.5f, ui_color_ink());
    else ui_icon_arrow_right(B2_X + B2_W / 2, BTN_Y + BTN_H / 2 + dy, 8.5f, mv ? ui_color_ink() : ui_color_muted());
    dy = ui_tile(B3_X, BTN_Y, B3_W, BTN_H, is_book ? ui_color_danger_bg() : ui_color_disabled(), NULL);
    ui_icon_trash(B3_X + B3_W / 2, BTN_Y + BTN_H / 2 + dy, 9.5f, is_book ? ui_color_danger() : ui_color_muted());
}

static void footer_hint(const char *t) { ui_text_center_v(0, UI_TOP_W, 226, ui_text_fit_scale(0.45f, 388, t), ui_color_muted(), t); }

static void draw_top_list(void)
{
    top_chrome(g.tab == TAB_KINDLE ? "Kindle library" : "3DS library", tab_bg());

    const bb_row *r = cur();
    if (!r || r->dir) ui_meta_track(NULL, NULL, 0, false, false);
    if (!r) {
        ui_icon_folder(168, 90, 64, ui_color_card());
        ui_head_center(0, UI_TOP_W, 176, 0.8f, ui_color_ink(), "Nothing selected");
    } else if (r->dir) {
        char nm[160];
        fit(nm, sizeof nm, r->remote->name, 56);
        ui_icon_folder(40, 70, 64, ui_color_butter());
        ui_text_wrap(124, 66, 264, 0.7f, ui_color_ink(), nm);
        ui_text_wrap(124, 120, 264, 0.45f, ui_color_muted(), "A folder on the Kindle. Tap it or press A to open.");
    } else {
        const ui_meta *mt = NULL;
        if (ext_is(row_name(r), "epub")) {
            bool loc = r->local != NULL;
            const bb_entry *e = loc ? r->local : r->remote;
            mt = ui_meta_track(&g.api, e->path, e->size, !loc, !g.running && g.dlg == DLG_NONE);
        } else {
            ui_meta_track(NULL, NULL, 0, false, false);
        }
        if (mt && mt->has_cover) ui_meta_draw_cover(mt, 22, 52, 100, 140);
        else ui_cover(22, 52, 100, 140, row_name(r));
        char title[160], sz[24], ext[8];
        if (mt && mt->title[0]) {
            fit(title, sizeof title, mt->title, 60);
            ui_text_wrap(COLX, 46, COLW, 0.52f, ui_color_ink(), title);
            if (mt->author[0]) ui_text_fit(COLX, 77, 0.42f, ui_color_muted(), mt->author, COLW);
        } else {
            title_short(row_name(r), title, sizeof title, 34);
            ui_text_wrap(COLX, 48, COLW, 0.6f, ui_color_ink(), title);
        }
        fmt_size(r->remote ? r->remote->size : r->local->size, sz, sizeof sz);
        upper_ext(row_name(r), ext, sizeof ext);
        float ew = ui_pill_w(0.42f, ext, 0);
        ui_pill(COLX, 100, 22, 0.42f, ext, ext_color(row_name(r)), ui_color_ink(), 0);
        ui_pill(COLX + ew + 6, 100, 22, 0.42f, sz, ui_color_card(), ui_color_muted(), 0);

        bool on_k = r->remote != NULL, on_l = r->local != NULL;
        const char *head, *sub;
        bool both = on_k && on_l;
        if (both) { head = "On both devices"; sub = "Nothing to copy. You can still delete it."; }
        else if (on_k) { head = "Not on your 3DS yet"; sub = "Tap Download on the bottom screen"; }
        else { head = "Not on your Kindle yet"; sub = "Tap Send to Kindle on the bottom screen"; }
        ui_card(COLX, 130, COLW, 42, both ? ui_color_mint() : ui_color_card());
        if (both) {
            ui_circle(COLX + 20, 151, 10, ui_color_mint_deep());
            ui_icon_check(COLX + 20, 151, 4.5f, ui_color_card());
        } else {
            ui_icon_alert(COLX + 20, 151, 10, ui_color_butter_deep(), ui_color_card());
        }
        ui_text_fit(COLX + 38, 134, 0.5f, ui_color_ink(), head, COLW - 46);
        ui_text_fit(COLX + 38, 152, 0.42f, ui_color_muted(), sub, COLW - 46);

        if (!both) {
            char dir[200];
            ui_card(COLX, 178, COLW, 38, ui_color_card());
            if (on_k) {
                shown_dir(g.cfg->books_dir, dir, sizeof dir);
                ui_text(COLX + 12, 181, 0.42f, ui_color_muted(), "Will be saved to");
            } else {
                shown_dir(g.kdir, dir, sizeof dir);
                ui_text(COLX + 12, 181, 0.42f, ui_color_muted(), "Will be sent to Kindle folder");
            }
            ui_text_fit(COLX + 12, 195, 0.48f, ui_color_ink(), dir, COLW - 24);
        }
    }
    footer_hint(g.tab == TAB_KINDLE ? "A: download   X: move   Y: delete   L/R: tabs   B: up"
                                    : "A: send   X: move or progress   Y: delete   L/R: tabs");
    ui_toast_draw();
}

static int checked_count(void)
{
    return (g.dbook.on_l && g.chk_l ? 1 : 0) + (g.dbook.on_k && g.chk_k ? 1 : 0);
}

static void check_card(float y, bool on, const char *head, const char *sub)
{
    if (on) ui_frame(8, y, 304, 44, 10, ui_color_danger_bg(), ui_color_danger());
    else ui_card(8, y, 304, 44, ui_color_card());
    ui_round_rect(22, y + 11, 22, 22, 6, on ? ui_color_danger() : ui_color_ink());
    if (on) ui_icon_check(33, y + 22, 6, ui_color_card());
    else ui_round_rect(24, y + 13, 18, 18, 4, ui_color_card());
    ui_head(58, y + 16, 0.5f, ui_color_ink(), head);
    ui_text_fit(58, y + 26, 0.38f, ui_color_muted(), sub, 240);
}

static float dialog_card_y(bool kindle_card)
{
    return (kindle_card && g.dbook.on_l) ? 98.0f : 46.0f;
}

static bool epub_name(const char *name);

static bool three_buttons(void)
{
    return g.dlg == DLG_COPY || (g.dlg == DLG_MOVE && epub_name(g.dbook.name));
}

#define SYNC_K_Y 50
#define SYNC_L_Y 94
#define DB_Y 196
#define DB_H 34

static void dlg_head(const char *title, const char *sub)
{
    ui_head(12, 16, 0.7f, ui_color_ink(), title);
    ui_text_fit(12, 30, 0.48f, ui_color_muted(), sub, 296);
}

static void hint(float y, const char *t) { ui_text(12, y, 0.42f, ui_color_muted(), t); }

static void draw_three_buttons(void)
{
    hint(150, "A: with progress   X: book only   B: cancel");
    ui_button(8, DB_Y, 84, DB_H, "Cancel", 0.6f, UI_BTN_QUIET);
    ui_button(98, DB_Y, 98, DB_H, "Book only", 0.6f, UI_BTN_SOFT);
    ui_button(202, DB_Y, 110, DB_H, "With progress", 0.55f, UI_BTN_PRIMARY);
}

static void sync_card(float y, u32 bg, bool kindle, double pct, const char *label)
{
    bool ok = pct >= 0;
    if (ok) ui_panel(8, y, 302, 38, 12, bg);
    else ui_round_rect(8, y, 304, 40, 12, ui_color_disabled());
    if (kindle) ui_kindle(20, y + 5, 28);
    else ui_3ds(18, y + 5, 28);
    ui_head(62, y + 20, 0.5f, ok ? ui_color_ink() : ui_color_muted(), label);
    char p[16];
    if (ok) snprintf(p, sizeof p, "%d%%", (int)(pct * 100 + 0.5));
    else snprintf(p, sizeof p, "?");
    ui_head_right(296, y + 20, 0.8f, ok ? ui_color_ink() : ui_color_muted(), p);
}

static void draw_progress_bottom(void)
{
    ui_select_bottom();
    ui_clear(ui_color_bg());
    char t[320], sub[340];
    title_of(g.dbook.name, t, sizeof t);
    if (g.dlg == DLG_COPY) {
        if (g.copy_n > 1) snprintf(sub, sizeof sub, "%d books in the queue", g.copy_n);
        else snprintf(sub, sizeof sub, "%s", t);
        dlg_head("Carry the reading progress?", sub);
        ui_card(8, 52, 304, 88, ui_color_card());
        const char *how = g.copy_down && g.copy_up
            ? "Your place is carried both ways: from KOReader to 3DSlibris when you download, and back when you send."
            : g.copy_up ? "Your place is read from 3DSlibris and written for KOReader on the Kindle."
                        : "Your place is read from KOReader on the Kindle and set in 3DSlibris.";
        ui_text_wrap(20, 60, 280, 0.42f, ui_color_ink(), how);
        ui_text_wrap(20, 108, 280, 0.36f, ui_color_muted(),
                     "EPUB only. It is matched by percentage, so it can be off by a few pages.");
        draw_three_buttons();
    } else if (g.dlg == DLG_NOPROG) {
        if (g.copy_n > 1) snprintf(sub, sizeof sub, "%d books cannot carry their progress", g.copy_n);
        else snprintf(sub, sizeof sub, "%s", t);
        dlg_head("Send only the book?", sub);
        ui_frame(8, 52, 304, 88, 12, ui_color_butter_bg(), ui_color_butter_deep());
        ui_icon_alert(30, 76, 10, ui_color_butter_deep(), ui_color_butter_bg());
        ui_text_wrap(50, 60, 250, 0.42f, ui_color_ink(), g.noprog_why);
        ui_text_wrap(20, 108, 280, 0.36f, ui_color_muted(),
                     g.dbook.on_k ? "The book itself is fine. Its reading position stays on the Kindle."
                                  : "The book itself is fine. Its reading position stays in 3DSlibris.");
        hint(150, "A: only the book   B: cancel");
        ui_button(8, DB_Y, 112, DB_H, "Cancel", 0.65f, UI_BTN_QUIET);
        ui_button_key(126, DB_Y, 186, DB_H, "Only the book", "A", 0.65f, UI_BTN_PRIMARY);
    } else {
        dlg_head("Which progress to keep?", t);
        char a[48], b[48];
        snprintf(a, sizeof a, "%s", g.sync_k >= 0 ? "Use the Kindle's" : "Kindle: none");
        snprintf(b, sizeof b, "%s", g.sync_l >= 0 ? "Use the 3DS's" : "3DS: none");
        sync_card(SYNC_K_Y, ui_color_butter(), true, g.sync_k, a);
        sync_card(SYNC_L_Y, ui_color_sky(), false, g.sync_l, b);
        ui_text_wrap(12, 142, 296, 0.36f, ui_color_muted(),
                     "The other device is changed to match; highlights and notes are not touched. X: Kindle's, Y: 3DS's.");
        if (g.sync_why[0]) ui_text_wrap(12, 168, 296, 0.36f, ui_color_danger(), g.sync_why);
        ui_button_key(8, DB_Y, 304, DB_H, "Cancel", "B", 0.65f, UI_BTN_QUIET);
    }
}

static void draw_dialog_bottom(void)
{
    if (g.dlg == DLG_COPY || g.dlg == DLG_NOPROG || g.dlg == DLG_SYNC) {
        draw_progress_bottom();
        return;
    }
    ui_select_bottom();
    ui_clear(ui_color_bg());
    char t[320], dir[200], sub[240];
    title_of(g.dbook.name, t, sizeof t);
    if (g.dlg == DLG_DELETE) {
        dlg_head("Where should it be deleted?", t);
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
        if (g.dbook.on_l && g.dbook.on_k) {
            hint(150, "Tap a card (or X / Y) to keep that copy. Pick at least one.");
            hint(164, "A: delete   B: cancel");
        } else {
            hint(100, "A: delete   B: cancel");
        }
        int n = checked_count();
        char lab[40];
        if (n > 0) snprintf(lab, sizeof lab, "Delete %d cop%s", n, n == 1 ? "y" : "ies");
        else snprintf(lab, sizeof lab, "Pick a copy");
        ui_button(8, DB_Y, 112, DB_H, "Cancel", 0.65f, UI_BTN_QUIET);
        ui_button_key(126, DB_Y, 186, DB_H, lab, n > 0 ? "A" : NULL, 0.65f, n > 0 ? UI_BTN_DANGER : UI_BTN_OFF);
    } else {
        dlg_head(g.dbook.on_k ? "Move to the 3DS?" : "Move to the Kindle?", t);
        ui_card(8, 52, 304, 82, ui_color_card());
        ui_text_wrap(20, 60, 280, 0.42f, ui_color_ink(), "The book is copied and checked first. Only then is the original deleted.");
        if (g.dbook.on_k) ui_text_wrap(20, 90, 280, 0.36f, ui_color_muted(), "Its reading progress on the Kindle is deleted too.");
        shown_dir(g.dbook.on_k ? g.cfg->books_dir : g.kdir, dir, sizeof dir);
        snprintf(sub, sizeof sub, "To: %s", dir);
        ui_text_fit(20, 110, 0.42f, ui_color_ink(), sub, 280);
        if (three_buttons()) {
            draw_three_buttons();
        } else {
            hint(150, "A: move   B: cancel");
            ui_button(8, DB_Y, 112, DB_H, "Cancel", 0.65f, UI_BTN_QUIET);
            ui_button_key(126, DB_Y, 186, DB_H, "Move", "A", 0.65f, UI_BTN_PRIMARY);
        }
    }
}

static void presence_card(float x, bool on, const char *yes, const char *no)
{
    ui_card(x, 100, 120, 28, on ? ui_color_mint() : ui_color_card());
    if (on) {
        ui_icon_check(x + 15, 114, 4.5f, ui_color_mint_deep());
        ui_text_vcenter(x + 28, 114, 0.42f, ui_color_ink(), yes);
    } else {
        ui_icon_cross(x + 15, 114, 4, ui_color_muted());
        ui_text_vcenter(x + 28, 114, 0.42f, ui_color_muted(), no);
    }
}

static void draw_dialog_top(void)
{
    const char *head = g.dlg == DLG_DELETE ? "Delete book" : g.dlg == DLG_MOVE ? "Move book" : "Reading progress";
    top_chrome(head, g.dlg == DLG_DELETE ? ui_color_danger_bg() : ui_color_bg());
    ui_cover(22, 54, 86, 122, g.dbook.name);
    char t[160];
    title_short(g.dbook.name, t, sizeof t, 34);
    ui_text_wrap(COLX, 48, COLW, 0.6f, ui_color_ink(), t);
    presence_card(COLX, g.dbook.on_l, "On your 3DS", "Not on 3DS");
    presence_card(COLX + 126, g.dbook.on_k, "On your Kindle", "Not on Kindle");
    if (g.dlg == DLG_DELETE) {
        ui_frame(COLX, 138, COLW, 60, 12, ui_color_card(), ui_color_danger());
        ui_icon_alert(COLX + 22, 168, 11, ui_color_danger(), ui_color_danger_bg());
        ui_head(COLX + 42, 154, 0.55f, ui_color_danger(), "This can't be undone");
        ui_text_wrap(COLX + 42, 166, COLW - 54, 0.36f, ui_color_ink(),
                     "The file is removed from the devices you tick on the bottom screen.");
    } else if (g.dlg == DLG_MOVE) {
        char dir[200], line[240];
        shown_dir(g.dbook.on_k ? g.cfg->books_dir : g.kdir, dir, sizeof dir);
        snprintf(line, sizeof line, "Folder: %s", dir);
        ui_card(COLX, 138, COLW, 46, ui_color_card());
        ui_head(COLX + 12, 152, 0.5f, ui_color_ink(), g.dbook.on_k ? "Moving to your 3DS" : "Moving to your Kindle");
        ui_text_fit(COLX + 12, 164, 0.4f, ui_color_muted(), line, COLW - 24);
    } else if (g.dlg == DLG_SYNC) {
        ui_card(COLX, 138, COLW, 62, ui_color_card());
        ui_head(COLX + 12, 152, 0.5f, ui_color_ink(), "How far you have read");
        char l1[16], l2[16];
        snprintf(l1, sizeof l1, "%d%%", g.sync_k >= 0 ? (int)(g.sync_k * 100 + 0.5) : 0);
        snprintf(l2, sizeof l2, "%d%%", g.sync_l >= 0 ? (int)(g.sync_l * 100 + 0.5) : 0);
        ui_text(COLX + 12, 163, 0.34f, ui_color_muted(), "Kindle");
        bar_wave(COLX + 54, 164, COLW - 66 - 36, 12, g.sync_k >= 0 ? (float)g.sync_k : 0, ui_color_butter());
        ui_text_right(COLX + COLW - 10, 163, 0.4f, ui_color_ink(), g.sync_k >= 0 ? l1 : "?");
        ui_text(COLX + 12, 182, 0.34f, ui_color_muted(), "3DS");
        bar_wave(COLX + 54, 183, COLW - 66 - 36, 12, g.sync_l >= 0 ? (float)g.sync_l : 0, ui_color_sky());
        ui_text_right(COLX + COLW - 10, 182, 0.4f, ui_color_ink(), g.sync_l >= 0 ? l2 : "?");
    } else if (g.dlg == DLG_NOPROG) {
        ui_frame(COLX, 138, COLW, 46, 12, ui_color_butter_bg(), ui_color_butter_deep());
        ui_icon_alert(COLX + 22, 161, 10, ui_color_butter_deep(), ui_color_butter_bg());
        ui_head(COLX + 42, 152, 0.5f, ui_color_ink(), "Progress cannot go along");
        ui_text_fit(COLX + 42, 164, 0.38f, ui_color_muted(), "The book can still be copied on its own.", COLW - 54);
    } else {
        ui_card(COLX, 138, COLW, 46, ui_color_card());
        ui_head(COLX + 12, 152, 0.5f, ui_color_ink(), "Where you stopped reading");
        ui_text_fit(COLX + 12, 164, 0.4f, ui_color_muted(), "It can travel with the book.", COLW - 24);
    }
    ui_toast_draw();
}

#define QROW_Y0 34
#define QROW_PITCH 38
#define QROW_H 34

/* The worker thread mutates the queue: draw from a per-frame copy. */
static job qv[MAX_JOBS];
static int qv_active;

static void qsnap(void)
{
    LightLock_Lock(&g.lock);
    memcpy(qv, g.q, sizeof(job) * (size_t)g.nq);
    qv_active = g.active;
    LightLock_Unlock(&g.lock);
}

static int queue_first_visible(void)
{
    if (g.nq <= 3) return 0;
    if (!g.running) {
        int most = g.nq - 3;
        return g.qtop < 0 ? 0 : (g.qtop > most ? most : g.qtop);
    }
    int first = qv_active - 1;
    if (first < 0) first = 0;
    if (first > g.nq - 3) first = g.nq - 3;
    return first;
}

static void draw_job_row(const job *j, float y)
{
    bool active = (j->st == J_ACTIVE);
    const float cy = y + QROW_H / 2.0f, tx = 50;
    float tmax = 298 - tx;
    if (active) ui_frame(8, y, 304, QROW_H, 10, j->to_kindle ? ui_color_butter_bg() : ui_color_sky_bg(), ui_color_ink());
    else ui_card(8, y, 304, QROW_H, ui_color_card());
    char t[320], sz[24], sub[160];
    title_of(j->b.name, t, sizeof t);
    fmt_size(j->to_kindle ? j->b.lsize : j->b.ksize, sz, sizeof sz);
    sub[0] = '\0';
    switch (j->st) {
    case J_DONE:
        ui_circle(28, cy, 10, ui_color_mint_deep());
        ui_icon_check(28, cy, 4.5f, ui_color_card());
        snprintf(sub, sizeof sub, "%s - %s", j->note, sz);
        break;
    case J_QUEUED:
        ui_icon_clock(28, cy, 9, ui_color_muted());
        ui_circle(292, cy, 11, ui_color_disabled());
        ui_icon_cross(292, cy, 4, ui_color_ink());
        tmax = 276 - tx - 6;
        snprintf(sub, sizeof sub, "Waiting - will %s - %s", j->to_kindle ? "send to Kindle" : "download", sz);
        break;
    case J_FAILED:
    case J_CANCELLED:
        ui_circle(28, cy, 10, j->st == J_FAILED ? ui_color_danger() : ui_color_muted());
        ui_icon_cross(28, cy, 4.5f, ui_color_card());
        snprintf(sub, sizeof sub, "%s", j->note);
        break;
    case J_ACTIVE: {
        char a[24], p[8];
        fmt_size(j->done, a, sizeof a);
        snprintf(sub, sizeof sub, "%s - %s of %s", j->to_kindle ? "Sending to Kindle" : "Downloading from Kindle", a, sz);
        int pct = j->total > 0 ? (int)(j->done * 100 / j->total) : 0;
        snprintf(p, sizeof p, "%d%%", pct);
        ui_circle(28, y + 14, 10, j->to_kindle ? ui_color_butter() : ui_color_sky());
        ui_icon_arrow(28, y + 14, 4.5f, !j->to_kindle, ui_color_ink());
        ui_head_right(300, y + 12, 0.5f, ui_color_ink(), p);
        tmax = 300 - ui_head_width(0.5f, p) - 8 - tx;
        float frac = j->total > 0 ? (float)((double)j->done / (double)j->total) : 0.0f;
        ui_round_rect(20, y + 26, 280, 5, 2.5f, ui_color_card());
        if (frac > 0.01f) ui_round_rect(20, y + 26, 280.0f * frac < 5 ? 5 : 280.0f * frac, 5, 2.5f, ui_color_ink());
        break;
    }
    }
    float ty = active ? y + 2 : y + 4;
    ui_text_fit(tx, ty, active ? 0.46f : 0.5f, ui_color_ink(), t, tmax);
    ui_text_fit(tx, ty + (active ? 13.5f : 15.0f), active ? 0.36f : 0.42f, ui_color_muted(), sub, tmax);
}

static void draw_queue_bottom(void)
{
    ui_select_bottom();
    ui_clear(ui_color_bg());
    ui_head(12, 18, 0.7f, ui_color_ink(), "Transfer queue");
    int first = queue_first_visible();
    if (g.nq > 3) {
        char pos[48];
        snprintf(pos, sizeof pos, "%d-%d of %d", first + 1, first + 3, g.nq);
        ui_text_right(308, 20 - 15.5f * 0.45f, 0.45f, ui_color_muted(), pos);
    }
    for (int k = 0; k < 3 && first + k < g.nq; k++) draw_job_row(&qv[first + k], (float)(QROW_Y0 + k * QROW_PITCH));

    char note[200] = "";
    if (g.running) {
        snprintf(note, sizeof note, "B or Cancel all stops the queue. Books already finished stay where they are.");
    } else {
        bool dl = false, up = false;
        for (int i = 0; i < g.nq; i++) {
            if (qv[i].st != J_DONE) continue;
            if (qv[i].to_kindle) up = true;
            else dl = true;
        }
        if (dl) strcat(note, "Downloaded books appear in 3DSlibris next time you open it. ");
        if (up) strcat(note, "Books sent to the Kindle may need a library refresh. ");
        if (g.nq > 3) strcat(note, "D-pad scrolls the list.");
    }
    if (note[0]) {
        ui_card(8, 150, 304, 40, ui_color_card());
        ui_text_wrap(18, 156, 284, 0.42f, ui_color_ink(), note);
    }
    ui_button(8, DB_Y, 130, DB_H, "Cancel all", 0.65f, g.running ? UI_BTN_DANGER_SOFT : UI_BTN_OFF);
    ui_button_key(144, DB_Y, 168, DB_H, "Back to library", g.running ? NULL : "A", 0.65f, g.running ? UI_BTN_OFF : UI_BTN_PRIMARY);
}

static void draw_queue_top(void)
{
    const job *j = (qv_active >= 0 && qv_active < g.nq) ? &qv[qv_active] : NULL;
    char pill[48];
    u32 bg = (j && j->to_kindle) ? ui_color_butter_bg() : ui_color_sky_bg();
    if (g.running) {
        snprintf(pill, sizeof pill, "Transferring...");
        top_chrome(pill, bg);
    } else {
        int ok = 0, bad = 0;
        for (int i = 0; i < g.nq; i++) {
            if (qv[i].st == J_DONE) ok++;
            else if (qv[i].st == J_FAILED) bad++;
        }
        (void)ok;
        snprintf(pill, sizeof pill, "%s", bad ? "Finished with errors" : "All done");
        top_chrome(pill, bad ? ui_color_danger_bg() : ui_color_mint());
    }
    if (!j) { ui_toast_draw(); return; }
    ui_cover(22, 52, 86, 120, j->b.name);
    char t[160];
    title_short(j->b.name, t, sizeof t, 34);
    ui_pill(QX, 48, 22, 0.42f, j->to_kindle ? "Sending to Kindle" : "Downloading from Kindle", ui_color_card(),
            ui_color_ink(), 0);
    ui_text_wrap(QX, 76, QW, 0.55f, ui_color_ink(), t);
    if (g.running) {
        float frac = j->total > 0 ? (float)((double)j->done / (double)j->total) : 0.0f;
        char p[8];
        snprintf(p, sizeof p, "%d%%", (int)(ui_clamp01(frac) * 100));
        ui_head(QX, 124, 1.25f, ui_color_ink(), p);
        const float by = 156;
        bar_wave(QX, by, QW, 14, frac, j->to_kindle ? ui_color_butter() : ui_color_sky_deep());
        float bx = QX + 2 + (QW - 4) * ui_clamp01(frac);
        ui_book(bx, by - 11 - 3.0f * fabsf(sinf(ui_sec() * 6.0f)), 0.7f, 12.0f * sinf(ui_sec() * 3.0f),
                j->to_kindle ? ui_color_butter() : ui_color_blush());
        char a[24], b[24], line[64];
        fmt_size(j->done, a, sizeof a);
        fmt_size(j->total, b, sizeof b);
        snprintf(line, sizeof line, "%s of %s", a, b);
        ui_text(QX, 176, 0.42f, ui_color_ink(), line);
        double secs = (double)(ui_ms() - j->t0) / 1000.0;
        if (secs > 1.0 && j->done > 0) {
            double rate = (double)j->done / secs;
            char r[24], l[80];
            fmt_size((int64_t)rate, r, sizeof r);
            snprintf(l, sizeof l, "%s/s - about %d s left", r, (int)((double)(j->total - j->done) / rate) + 1);
            ui_text_right(QX + QW, 176, 0.42f, ui_color_muted(), l);
        }
        ui_card(QX, 198, QW, 28, ui_color_card());
        ui_icon_wifi(QX + 10, 207, true, ui_color_sky_deep());
        ui_text_fit(QX + 32, 212 - 15.5f * 0.4f, 0.4f, ui_color_ink(), "Keep Wi-Fi on until this finishes.", QW - 40);
    } else {
        bool ok = j->st == J_DONE;
        u32 col = ok ? ui_color_mint_deep() : (j->st == J_FAILED ? ui_color_danger() : ui_color_muted());
        ui_circle(QX + 14, 140, 13, col);
        if (ok) ui_icon_check(QX + 14, 140, 6, ui_color_card());
        else ui_icon_cross(QX + 14, 140, 6, ui_color_card());
        ui_text_wrap(QX + 36, 128, QW - 36, 0.5f, ok ? ui_color_ink() : col, j->note);
    }
    ui_toast_draw();
}

static void draw_queue_frame(void)
{
    qsnap();
    ui_frame_begin();
    draw_queue_top();
    draw_queue_bottom();
    ui_frame_end();
}

static void note_change(void)
{
    static int last_dlg = -1, last_tab = -1, last_filter = -1;
    static char last_dir[BB_PATH_MAX_LEN + 1];
    if ((int)g.dlg != last_dlg || g.tab != last_tab || g.filter != last_filter || strcmp(last_dir, g.kdir) != 0) {
        if (last_dlg != -1) ui_transition();
        last_dlg = (int)g.dlg;
        last_tab = g.tab;
        last_filter = g.filter;
        snprintf(last_dir, sizeof last_dir, "%s", g.kdir);
    }
}

static void draw_screen(void)
{
    note_change();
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

/*
 * 3DSlibris learns a book's page count only after opening it once (page cache). Until then a download
 * keeps the progress in PENDING_PATH, applied on the next screen open unless the book was read meanwhile.
 */
#define PENDING_DIR "sdmc:/3ds/bookbridge"
#define PENDING_PATH PENDING_DIR "/progress.pending"
#define PENDING_MAX_LINES 32
#define DSL_XML_MAX (1024 * 1024)

static bool epub_name(const char *name) { return ext_is(name, "epub"); }

#define AMBIGUOUS_MSG "3DSlibris saved this book in more than one page layout, so the page cannot be worked out reliably."

static bool dsl_base(char *out, size_t n)
{
    static const char *const cand[2] = {"sdmc:/config/3dslibris", "sdmc:/3ds/3dslibris"};
    bb_fs *fs = bb_platform_fs();
    for (int i = 0; i < 2; i++) {
        char p[BB_DIR_MAX + 32];
        snprintf(p, sizeof p, "%s/3dslibris.xml", cand[i]);
        if (fs->exists(fs->ctx, p)) {
            snprintf(out, n, "%s", cand[i]);
            return true;
        }
    }
    return false;
}

static void split_path(const char *path, char *folder, size_t n, const char **file)
{
    const char *s = strrchr(path, '/');
    snprintf(folder, n, "%.*s", s ? (int)(s - path) : 0, path);
    *file = s ? s + 1 : path;
}

static bb_status dsl_find_pages(const char *base, const char *title, uint32_t *pages, char *epc, size_t epc_n)
{
    if (!title[0]) return BB_ERR_NOT_FOUND;
    char dir[BB_DIR_MAX + 32];
    snprintf(dir, sizeof dir, "%s/cache/epub", base);
    bb_entry_list l;
    bb_entry_list_init(&l);
    if (bb_platform_list_dir(dir, &l) != BB_OK) {
        bb_entry_list_free(&l);
        return BB_ERR_NOT_FOUND;
    }
    bb_fs *fs = bb_platform_fs();
    bb_status result = BB_ERR_NOT_FOUND;
    int64_t best_mt = -1;
    uint32_t best_ver = 0;
    bool ambiguous = false;
    for (size_t i = 0; i < l.count; i++) {
        const bb_entry *e = &l.items[i];
        size_t nl = strlen(e->name);
        uint32_t pg = 0, ver = 0;
        if (e->type != BB_ENTRY_FILE || nl < 5 || strcmp(e->name + nl - 4, ".epc") != 0) continue;
        if (bb_dsl_epc_probe(fs, e->path, title, &pg, &ver) != BB_OK) continue;
        int64_t mt = bb_platform_mtime(e->path);
        /* One cache per layout, old releases left odd page counts: prefer newest format, then file; flag ties with different counts. */
        bool better = result != BB_OK || ver > best_ver || (ver == best_ver && mt > best_mt);
        if (better) {
            best_ver = ver;
            best_mt = mt;
            *pages = pg;
            snprintf(epc, epc_n, "%s", e->path);
            result = BB_OK;
            ambiguous = false;
        } else if (ver == best_ver && mt == best_mt && pg != *pages) {
            ambiguous = true;
        }
    }
    bb_entry_list_free(&l);
    return (result == BB_OK && ambiguous) ? BB_ERR_CONFLICT : result;
}

static uint32_t dsl_page_for(const char *epc, uint32_t pages, double pct)
{
    uint32_t *st = NULL, np = 0, page;
    if (bb_dsl_epc_starts(bb_platform_fs(), epc, &st, &np) == BB_OK && np == pages) page = bb_progress_to_page_w(pct, st, np);
    else page = bb_progress_to_page(pct, pages);
    free(st);
    return page;
}

static double dsl_pct_for(const char *epc, uint32_t pages, uint32_t page)
{
    uint32_t *st = NULL, np = 0;
    double pct;
    if (bb_dsl_epc_starts(bb_platform_fs(), epc, &st, &np) == BB_OK && np == pages) pct = bb_progress_from_page_w(page, st, np);
    else pct = bb_progress_from_page(page, pages);
    free(st);
    return pct;
}

static bb_status dsl_title(const char *base, const char *book_path, char *out, size_t n)
{
    char mp[BB_DIR_MAX + 48], *data = NULL;
    size_t len = 0;
    snprintf(mp, sizeof mp, "%s/cache/covers/manifest.txt", base);
    bb_status r = bb_progress_read_file(bb_platform_fs(), mp, 262144, &data, &len);
    if (r != BB_OK) return r;
    r = bb_dsl_manifest_title(data, len, book_path, out, n);
    free(data);
    return r;
}

/* *page = 0 when it has none. BB_ERR_NOT_FOUND if the book is not listed. */
static bb_status dsl_read_page(const char *base, const char *book_path, uint32_t *page)
{
    char xp[BB_DIR_MAX + 32], folder[BB_DIR_MAX + 8], *xml = NULL;
    const char *file;
    size_t len = 0;
    snprintf(xp, sizeof xp, "%s/3dslibris.xml", base);
    split_path(book_path, folder, sizeof folder, &file);
    bb_status r = bb_progress_read_file(bb_platform_fs(), xp, DSL_XML_MAX, &xml, &len);
    if (r != BB_OK) return r;
    r = bb_dsl_xml_get_page(xml, len, file, folder, page);
    free(xml);
    return r;
}

/* 3DSlibris must not be running: it rewrites the file when it closes. */
static bb_status dsl_write_page(const char *base, const char *book_path, uint32_t page)
{
    char xp[BB_DIR_MAX + 32], bak[BB_DIR_MAX + 64], folder[BB_DIR_MAX + 8], *xml = NULL, *out = NULL;
    const char *file;
    size_t len = 0, out_len = 0;
    bb_fs *fs = bb_platform_fs();
    snprintf(xp, sizeof xp, "%s/3dslibris.xml", base);
    snprintf(bak, sizeof bak, "%s/3dslibris.xml.bookbridge.bak", base);
    split_path(book_path, folder, sizeof folder, &file);
    bb_status r = bb_progress_read_file(fs, xp, DSL_XML_MAX, &xml, &len);
    if (r != BB_OK) return r;
    r = bb_dsl_xml_set_page(xml, len, file, folder, page, &out, &out_len);
    if (r == BB_OK) {
        if (!fs->exists(fs->ctx, bak)) (void)bb_progress_write_file(fs, bak, xml, len); /* backup only once: keeps the original */
        r = bb_progress_write_file(fs, xp, out, out_len);
    }
    free(xml);
    free(out);
    return r;
}

static bb_status pending_add(double pct, const char *book_path)
{
    bb_fs *fs = bb_platform_fs();
    char *old = NULL, *neu;
    size_t old_len = 0, o = 0;
    (void)bb_platform_mkdirs(PENDING_DIR);
    if (bb_progress_read_file(fs, PENDING_PATH, 32768, &old, &old_len) != BB_OK) {
        old = NULL;
        old_len = 0;
    }
    if (!(pct >= 0.0)) pct = 0.0; /* also catches NaN */
    if (pct > 1.0) pct = 1.0;
    size_t neu_cap = old_len + strlen(book_path) + 64;
    neu = malloc(neu_cap);
    if (!neu) {
        free(old);
        return BB_ERR_NOMEM;
    }
    int lines = 0;
    for (size_t pos = 0; pos < old_len;) {
        size_t eol = pos;
        while (eol < old_len && old[eol] != '\n') eol++;
        const char *tab = memchr(old + pos, '\t', eol - pos);
        bool same = tab && (size_t)(eol - (size_t)(tab + 1 - old)) == strlen(book_path) &&
                    memcmp(tab + 1, book_path, strlen(book_path)) == 0;
        if (tab && !same) {
            memcpy(neu + o, old + pos, eol - pos);
            o += eol - pos;
            neu[o++] = '\n';
            lines++;
        }
        pos = eol + 1;
    }
    o += (size_t)sprintf(neu + o, "%.6f\t%s\n", pct, book_path);
    lines++;
    size_t skip = 0;
    for (; lines > PENDING_MAX_LINES; lines--) {
        while (skip < o && neu[skip] != '\n') skip++;
        skip++;
    }
    bb_status r = bb_progress_write_file(fs, PENDING_PATH, neu + skip, o - skip);
    free(old);
    free(neu);
    return r;
}

/* Returns how many were applied. Lines for deleted or already-read books are dropped; the rest wait. */
static int pending_apply(void)
{
    bb_fs *fs = bb_platform_fs();
    char base[BB_DIR_MAX + 8], *data = NULL;
    size_t len = 0;
    if (bb_progress_read_file(fs, PENDING_PATH, 32768, &data, &len) != BB_OK) return 0;
    /* a rewritten short "0<TAB>x" line grows by up to 8 bytes */
    size_t keep_cap = len * 4 + 64;
    char *keep = malloc(keep_cap);
    if (!keep || !dsl_base(base, sizeof base)) {
        free(keep);
        free(data);
        return 0;
    }
    size_t kept = 0;
    int applied = 0;
    for (size_t pos = 0; pos < len;) {
        size_t eol = pos;
        while (eol < len && data[eol] != '\n') eol++;
        char line[700];
        size_t ll = eol - pos < sizeof line - 1 ? eol - pos : sizeof line - 1;
        memcpy(line, data + pos, ll);
        line[ll] = '\0';
        pos = eol + 1;
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = '\0';
        const char *path = tab + 1;
        double pct = strtod(line, NULL);
        if (!(pct >= 0.0)) pct = 0.0; /* also catches NaN */
        if (pct > 1.0) pct = 1.0;
        if (!fs->exists(fs->ctx, path)) continue;
        char title[256], epc[BB_DIR_MAX + 64];
        uint32_t pages = 0, cur = 0;
        if (dsl_title(base, path, title, sizeof title) != BB_OK || dsl_find_pages(base, title, &pages, epc, sizeof epc) != BB_OK) {
            kept += (size_t)sprintf(keep + kept, "%.6f\t%s\n", pct, path);
            continue;
        }
        bb_status r = dsl_read_page(base, path, &cur);
        if ((r == BB_OK && cur <= 1) || r == BB_ERR_NOT_FOUND) {
            if (dsl_write_page(base, path, dsl_page_for(epc, pages, pct)) == BB_OK) applied++;
        }
    }
    if (kept) (void)bb_progress_write_file(fs, PENDING_PATH, keep, kept);
    else fs->remove(fs->ctx, PENDING_PATH);
    free(keep);
    free(data);
    return applied;
}

typedef struct fetch_job { const char *mp; bb_kr_meta *m; bb_status r; } fetch_job;
static void fetch_task(void *c)
{
    fetch_job *j = c;
    j->r = bb_kr_fetch(&g.api, j->mp, j->m);
}
static bb_status fetch_busy(const char *mp, bb_kr_meta *m, const char *name)
{
    fetch_job j = {mp, m, BB_ERR_NETWORK};
    ui_busy_run("Reading your place...", name, fetch_task, &j);
    return j.r;
}

typedef struct write_job { const char *mp; double pct; bb_status r; } write_job;
static void write_task(void *c)
{
    write_job *j = c;
    j->r = bb_kr_write(&g.api, j->mp, j->pct);
}

typedef struct list_job { bb_entry_list *l; bb_status r; } list_job;
static void list_task(void *c)
{
    list_job *j = c;
    j->r = bb_api_list(&g.api, g.kdir, j->l);
}

static void why_set(char *why, size_t n, const char *msg) { snprintf(why, n, "%s", msg); }

/* Kindle -> 3DS also works when 3DSlibris has not paginated the book (PM_LATER). */
static bool prog_prepare(job *j, char *why, size_t why_n)
{
    char base[BB_DIR_MAX + 8];
    if (!epub_name(j->b.name)) { why_set(why, why_n, "Only EPUB books can carry reading progress."); return false; }
    if (!dsl_base(base, sizeof base)) {
        why_set(why, why_n, "3DSlibris has no settings on the SD card yet. Open 3DSlibris once.");
        return false;
    }
    if (!j->to_kindle) {
        char mp[BB_PATH_MAX_LEN + 1];
        bb_kr_meta m;
        if (bb_kr_meta_path(j->b.kpath, mp, sizeof mp) != BB_OK) { why_set(why, why_n, "Unexpected Kindle path."); return false; }
        bb_status r = fetch_busy(mp, &m, j->b.name);
        if (r == BB_ERR_NOT_FOUND) { why_set(why, why_n, "The Kindle has no reading progress for this book yet."); return false; }
        if (r != BB_OK) {
            snprintf(why, why_n, "Could not read it from the Kindle (%s).", bb_status_str(r));
            return false;
        }
        j->pct = m.percent;
        j->pages = 0;
        char epc[BB_DIR_MAX + 64];
        bb_status fr = dsl_find_pages(base, m.title, &j->pages, epc, sizeof epc);
        if (fr == BB_ERR_CONFLICT) { why_set(why, why_n, AMBIGUOUS_MSG); return false; }
        j->pmode = (fr == BB_OK) ? PM_NOW : PM_LATER;
        if (j->pmode == PM_NOW) j->page = dsl_page_for(epc, j->pages, j->pct);
        return true;
    }
    char title[256], epc[BB_DIR_MAX + 64];
    uint32_t page = 0;
    if (dsl_title(base, j->b.lpath, title, sizeof title) != BB_OK) {
        why_set(why, why_n, "3DSlibris has not listed this book yet. Open it there once.");
        return false;
    }
    bb_status fr = dsl_find_pages(base, title, &j->pages, epc, sizeof epc);
    if (fr != BB_OK) {
        why_set(why, why_n, fr == BB_ERR_CONFLICT ? AMBIGUOUS_MSG : "3DSlibris has not paginated this book yet. Open it there once.");
        return false;
    }
    if (dsl_read_page(base, j->b.lpath, &page) != BB_OK || page == 0) {
        why_set(why, why_n, "3DSlibris has no reading position for this book.");
        return false;
    }
    j->pct = dsl_pct_for(epc, j->pages, page);
    j->pmode = PM_NOW;
    return true;
}

static bool prog_apply(job *j, const char *remote, char *why, size_t why_n)
{
    if (j->to_kindle) {
        char mp[BB_PATH_MAX_LEN + 1];
        if (bb_kr_meta_path(remote, mp, sizeof mp) != BB_OK) { why_set(why, why_n, "unexpected Kindle path"); return false; }
        bb_status r = bb_kr_write(&g.api, mp, j->pct);
        if (r != BB_OK) { snprintf(why, why_n, "Kindle: %s", bb_status_str(r)); return false; }
        return true;
    }
    if (j->pmode == PM_LATER) {
        if (pending_add(j->pct, j->got) != BB_OK) { why_set(why, why_n, "could not save it for later"); return false; }
        return true;
    }
    char base[BB_DIR_MAX + 8];
    if (!dsl_base(base, sizeof base) || dsl_write_page(base, j->got, j->page) != BB_OK) {
        why_set(why, why_n, "could not edit the 3DSlibris settings");
        return false;
    }
    return true;
}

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
    list_job lj = {&g.kl, BB_ERR_NETWORK};
    ui_busy_run("Loading the Kindle...", g.kdir, list_task, &lj);
    bb_status r = lj.r;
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
        bb_entry_list_free(&g.ll);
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

/* UI side only: the worker only ever looks at g.cancel_all. */
static void poll_input(void)
{
    hidScanInput();
    if (!aptMainLoop()) g.cancel_all = true;
    if (hidKeysHeld() & KEY_B) g.cancel_all = true;
    if (hidKeysDown() & KEY_TOUCH) {
        touchPosition tp;
        hidTouchRead(&tp);
        if (ui_in(tp.px, tp.py, 8, DB_Y, 130, DB_H)) g.cancel_all = true;
        int first = queue_first_visible();
        LightLock_Lock(&g.lock);
        for (int k = 0; k < 3 && first + k < g.nq; k++) {
            job *j = &g.q[first + k];
            float y = (float)(QROW_Y0 + k * QROW_PITCH);
            if (j->st == J_QUEUED && ui_in(tp.px, tp.py, 272, y, 40, QROW_H)) {
                j->st = J_CANCELLED;
                snprintf(j->note, sizeof j->note, "Removed from the queue");
            }
        }
        LightLock_Unlock(&g.lock);
    }
}

static bool x_cancelled(void *ctx)
{
    (void)ctx;
    if (g.inline_run) poll_input();
    return g.cancel_all;
}

static void x_progress(int64_t done, int64_t total, void *ctx)
{
    job *j = ctx;
    LightLock_Lock(&g.lock);
    j->done = done;
    if (total > 0) j->total = total; /* libcurl reports 0 before an upload starts */
    LightLock_Unlock(&g.lock);
    if (g.inline_run) {
        static u64 last_ms;
        u64 now = osGetTime();
        if (now - last_ms < 100) return; /* a vsync per redraw would throttle the transfer */
        last_ms = now;
        poll_input();
        draw_queue_frame();
    }
}

static bool x_progress_up(int64_t done, int64_t total, void *ctx)
{
    if (g.inline_run) poll_input();
    if (g.cancel_all) return false;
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

static bb_status job_download(job *j)
{
    if (!bb_platform_wifi_connected()) return BB_ERR_NETWORK;
    if (bb_platform_mkdirs(g.cfg->books_dir) != BB_OK) return BB_ERR_IO;
    bb_transfer_hooks hooks = {x_cancelled, x_progress, j};
    j->got[0] = '\0';
    return bb_transfer_download(&g.api, bb_platform_fs(), j->b.kpath, j->b.ksize, g.cfg->books_dir,
                                j->b.name, NULL, &hooks, j->got, sizeof j->got);
}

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

/* Any failure (including a Kindle too slow to hash a big file) keeps the 3DS copy. */
static bool upload_verified(const job *j, const char *remote)
{
    char want[BB_SHA256_HEX_LEN], have[BB_SHA256_HEX_LEN];
    if (bb_transfer_hash_file(bb_platform_fs(), j->b.lpath, want) != BB_OK) return false;
    if (bb_api_checksum_sha256(&g.api, remote, have) != BB_OK) return false;
    return strcmp(want, have) == 0;
}

/* KOReader shares one "<stem>.sdr" between Title.epub and Title.pdf. True too when that cannot be told. */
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
    /* best effort; kept if a sibling format still needs it */
    if (bb_library_sdr_path(b->kpath, sdr, sizeof sdr) == BB_OK && bb_name_is_sdr(base_name(sdr)) &&
        !sdr_shared(b, sdr))
        (void)bb_api_delete(&g.api, sdr, true);
    return true;
}

typedef struct del_job { const book *b; bool ok; } del_job;
static void del_task(void *c)
{
    del_job *j = c;
    j->ok = delete_kindle(j->b);
}

static bool delete_local(const book *b)
{
    bb_fs *fs = bb_platform_fs();
    return fs->remove(fs->ctx, b->lpath) == BB_OK;
}

static void run_job(job *j)
{
    char remote[BB_PATH_MAX_LEN + 1] = "", note[sizeof j->note];
    jstate st;
    bb_status r = j->to_kindle ? job_upload(j, remote, sizeof remote) : job_download(j);
    if (r == BB_OK) {
        st = J_DONE;
        snprintf(note, sizeof note, "%s", j->to_kindle ? "Sent to Kindle" : "Saved to 3DS");
        /* if progress fails, a move keeps the original (it holds the progress) */
        char why[80] = "", tail[56] = "";
        bool prog_ok = true;
        if (j->progress) {
            prog_ok = prog_apply(j, remote, why, sizeof why);
            if (prog_ok) snprintf(tail, sizeof tail, ", %s", j->pmode == PM_LATER && !j->to_kindle ? "progress saved for later" : "progress carried");
            else snprintf(tail, sizeof tail, ", progress failed");
        }
        if (j->move && !prog_ok) {
            snprintf(note, sizeof note, "Copied; progress failed (%s), original kept", why);
        } else {
            if (j->move && !j->to_kindle) {
                if (delete_kindle(&j->b)) snprintf(note, sizeof note, "Moved to 3DS");
                else snprintf(note, sizeof note, "Copied; Kindle copy not deleted");
            } else if (j->move) {
                if (!upload_verified(j, remote)) snprintf(note, sizeof note, "Sent; not verified, 3DS copy kept");
                else if (delete_local(&j->b)) snprintf(note, sizeof note, "Moved to Kindle");
                else snprintf(note, sizeof note, "Sent; 3DS copy not deleted");
            }
            size_t n = strlen(note);
            if (tail[0] && n + strlen(tail) < sizeof note) memcpy(note + n, tail, strlen(tail) + 1);
            if (!prog_ok && why[0]) snprintf(note + strlen(note), sizeof note - strlen(note), " (%s)", why);
        }
    } else if (r == BB_ERR_CANCELLED) {
        st = J_CANCELLED;
        snprintf(note, sizeof note, "Cancelled");
    } else {
        st = J_FAILED;
        snprintf(note, sizeof note, "%s", r == BB_ERR_CONFLICT && j->to_kindle ? "Already on the Kindle" : bb_status_str(r));
    }
    LightLock_Lock(&g.lock);
    j->st = st;
    snprintf(j->note, sizeof j->note, "%s", note);
    LightLock_Unlock(&g.lock);
}

static void queue_worker(void *ctx)
{
    (void)ctx;
    for (int i = 0; i < g.nq; i++) {
        job *j = &g.q[i];
        bool run;
        LightLock_Lock(&g.lock);
        g.active = i;
        run = j->st == J_QUEUED;
        if (run && g.cancel_all) {
            j->st = J_CANCELLED;
            snprintf(j->note, sizeof j->note, "Cancelled");
            run = false;
        } else if (run) {
            j->st = J_ACTIVE;
            j->done = 0;
            j->total = j->to_kindle ? j->b.lsize : j->b.ksize;
            j->t0 = osGetTime();
        }
        LightLock_Unlock(&g.lock);
        if (run) run_job(j);
    }
}

static job *queued_job(const char *src)
{
    for (int i = 0; i < g.nq; i++)
        if (g.q[i].st == J_QUEUED && strcmp(job_src(&g.q[i]), src) == 0) return &g.q[i];
    return NULL;
}

static bool queue_add(const book *b, bool move)
{
    if (b->on_k == b->on_l) { set_fail("It is already on both devices."); return false; }
    bool to_kindle = b->on_l;
    job *old = queued_job(to_kindle ? b->lpath : b->kpath);
    if (old) { /* a Move upgrades a queued plain copy */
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
    snprintf(j->dest, sizeof j->dest, "%s", g.kdir);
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

static bool queue_run(void)
{
    g.running = true;
    g.cancel_all = false;
    g.inline_run = false;
    ui_transition();
    ui_meta_quiesce();
    bb_worker *w = bb_worker_start(queue_worker, NULL);
    if (w) {
        while (!bb_worker_done(w)) {
            poll_input();
            draw_queue_frame();
        }
        bb_worker_join(w);
    } else {
        g.inline_run = true;
        draw_queue_frame();
        queue_worker(NULL);
        g.inline_run = false;
    }
    g.running = false;
    ui_transition();
    if (!aptMainLoop()) { /* HOME / close was requested: no more network calls, no results screen */
        g.nq = 0;
        g.active = 0;
        return true;
    }
    g.active = g.nq - 1;
    g.qtop = 0;
    int ok = 0;
    for (int i = g.nq - 1; i >= 0; i--)
        if (g.q[i].st == J_FAILED) { g.active = i; g.qtop = i; }
    for (int i = 0; i < g.nq; i++)
        if (g.q[i].st == J_DONE) ok++;
    if (g.qtop > g.nq - 3) g.qtop = g.nq > 3 ? g.nq - 3 : 0;
    char summary[40];
    snprintf(summary, sizeof summary, "%d of %d transferred.", ok, g.nq);

    refresh(true, true);
    if (!g.status_is_error || osGetTime() >= g.status_until) set_status(summary); /* a fresh reload error wins */
    bool quit = false;
    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown();
        if (down & (KEY_A | KEY_B)) break;
        if (down & KEY_START) { quit = true; break; }
        if (g.nq > 3) {
            int most = g.nq - 3;
            if ((down & KEY_DUP) && g.qtop > 0) g.qtop--;
            if ((down & KEY_DDOWN) && g.qtop < most) g.qtop++;
        }
        if (down & KEY_TOUCH) {
            touchPosition tp;
            hidTouchRead(&tp);
            if (ui_in(tp.px, tp.py, 144, DB_Y, 168, DB_H)) break;
        }
        draw_queue_frame();
    }
    if (!aptMainLoop()) quit = true;
    g.nq = 0;
    g.active = 0;
    return quit;
}

static void run_delete(void)
{
    int done = 0, want = checked_count();
    if (g.dbook.on_l && g.chk_l) {
        if (delete_local(&g.dbook)) done++;
    }
    if (g.dbook.on_k && g.chk_k) {
        del_job dj = {&g.dbook, false};
        ui_busy_run("Deleting from the Kindle...", g.dbook.name, del_task, &dj);
        if (dj.ok) done++;
    }
    char msg[80];
    snprintf(msg, sizeof msg, "Deleted %d of %d cop%s.", done, want, want == 1 ? "y" : "ies");
    if (done == want) set_status(msg);
    else set_fail(msg);
    refresh(true, true);
}

static void open_dialog(dlg_kind k)
{
    if (!snapshot(cur(), &g.dbook)) { set_fail("Select a book first."); return; }
    if (k == DLG_MOVE && !can_copy(cur())) { set_fail("It is already on both devices."); return; }
    g.dlg = k;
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
    if (at_root()) return;
    char child[BB_NAME_MAX_LEN + 1];
    snprintf(child, sizeof child, "%.*s", BB_NAME_MAX_LEN, base_name(g.kdir));
    path_parent(g.kdir);
    detach_rows();
    snprintf(g.sel, sizeof g.sel, "%s", child);
    g.sel_dir = true;
    g.top = 0;
    refresh(true, false);
}

static bool open_copy_dialog(void)
{
    int n = 0;
    bool down = false, up = false;
    book first;
    for (int i = 0; i < g.nq; i++) {
        const job *j = &g.q[i];
        if (j->st != J_QUEUED || j->asked || !epub_name(j->b.name)) continue;
        if (n++ == 0) first = j->b;
        if (j->to_kindle) up = true;
        else down = true;
    }
    if (n == 0) return false;
    g.dbook = first;
    g.copy_n = n;
    g.copy_down = down;
    g.copy_up = up;
    g.dlg = DLG_COPY;
    return true;
}

static void apply_choice(bool want, bool *quit)
{
    dlg_kind k = g.dlg;
    g.dlg = DLG_NONE;
    if (k == DLG_MOVE && !queue_add(&g.dbook, true)) return;
    int bad = 0;
    book failed;
    for (int i = 0; i < g.nq; i++) {
        job *j = &g.q[i];
        if (j->st != J_QUEUED || j->asked) continue;
        j->asked = true;
        j->progress = false;
        if (!want || !epub_name(j->b.name)) continue;
        char why[160];
        if (prog_prepare(j, why, sizeof why)) continue;
        if (bad++ == 0) {
            failed = j->b;
            snprintf(g.noprog_why, sizeof g.noprog_why, "%s", why);
        }
    }
    if (bad) {
        g.dbook = failed;
        g.copy_n = bad;
        g.dlg = DLG_NOPROG;
        return;
    }
    *quit = queue_run();
}

/* Cancelling clears "asked" so the question comes again later. */
static void noprog_choice(bool only_book, bool *quit)
{
    g.dlg = DLG_NONE;
    if (only_book) {
        *quit = queue_run();
        return;
    }
    for (int i = 0; i < g.nq; i++) {
        if (g.q[i].st != J_QUEUED) continue;
        g.q[i].asked = false;
        g.q[i].progress = false;
    }
}

static void open_sync(void)
{
    const bb_row *r = cur();
    book b;
    if (!can_sync(r) || !snapshot(r, &b)) { set_fail("Select an EPUB that is on both devices."); return; }
    if (!need_wifi()) return;
    g.dbook = b;
    g.sync_k = g.sync_l = -1;
    g.sync_pages = 0;
    g.sync_why[0] = '\0';
    char base[BB_DIR_MAX + 8], title[256] = "", mp[BB_PATH_MAX_LEN + 1];
    if (!dsl_base(base, sizeof base)) {
        snprintf(g.sync_why, sizeof g.sync_why, "3DSlibris has no settings on the SD card yet.");
    } else {
        bb_kr_meta m;
        if (bb_kr_meta_path(b.kpath, mp, sizeof mp) == BB_OK && fetch_busy(mp, &m, b.name) == BB_OK) {
            g.sync_k = m.percent;
            snprintf(title, sizeof title, "%s", m.title);
        }
        char t3[256];
        if (dsl_title(base, b.lpath, t3, sizeof t3) == BB_OK) snprintf(title, sizeof title, "%s", t3);
        uint32_t page = 0;
        bb_status fr = dsl_find_pages(base, title, &g.sync_pages, g.sync_epc, sizeof g.sync_epc);
        if (fr != BB_OK) g.sync_pages = 0;
        if (fr == BB_OK && dsl_read_page(base, b.lpath, &page) == BB_OK && page > 0)
            g.sync_l = dsl_pct_for(g.sync_epc, g.sync_pages, page);
        if (g.sync_k < 0) snprintf(g.sync_why, sizeof g.sync_why, "The Kindle has no reading progress for this book.");
        else if (g.sync_pages == 0) snprintf(g.sync_why, sizeof g.sync_why, "%s", fr == BB_ERR_CONFLICT ? "More than one page layout in 3DSlibris: cannot tell the page." : "3DSlibris has not paginated this book: open it there once.");
        else if (g.sync_l < 0) snprintf(g.sync_why, sizeof g.sync_why, "3DSlibris has no reading position for this book yet.");
    }
    g.dlg = DLG_SYNC;
}

static void sync_apply(bool kindle_wins)
{
    char msg[120], base[BB_DIR_MAX + 8];
    if ((kindle_wins && g.sync_k < 0) || (!kindle_wins && g.sync_l < 0)) return;
    g.dlg = DLG_NONE;
    if (!dsl_base(base, sizeof base)) { set_fail("3DSlibris settings not found."); return; }
    if (kindle_wins) {
        if (g.sync_pages) {
            uint32_t page = dsl_page_for(g.sync_epc, g.sync_pages, g.sync_k);
            if (dsl_write_page(base, g.dbook.lpath, page) == BB_OK) {
                snprintf(msg, sizeof msg, "3DS now at page %u of %u.", (unsigned)page, (unsigned)g.sync_pages);
                set_status(msg);
            } else {
                set_fail("Could not edit the 3DSlibris settings.");
            }
        } else if (pending_add(g.sync_k, g.dbook.lpath) == BB_OK) {
            set_status("Saved: it is applied once 3DSlibris has opened the book.");
        } else {
            set_fail("Could not save the progress.");
        }
        return;
    }
    char mp[BB_PATH_MAX_LEN + 1];
    if (bb_kr_meta_path(g.dbook.kpath, mp, sizeof mp) != BB_OK) { set_fail("Unexpected Kindle path."); return; }
    write_job wj = {mp, g.sync_l, BB_ERR_NETWORK};
    ui_busy_run("Writing your place...", g.dbook.name, write_task, &wj);
    bb_status r = wj.r;
    if (r == BB_OK) set_status("Kindle progress updated.");
    else set_error("Could not write the Kindle progress", r);
}

static void open_move_or_sync(void)
{
    if (can_sync(cur())) open_sync();
    else open_dialog(DLG_MOVE);
}

static bool primary_action(void)
{
    const bb_row *r = cur();
    book b;
    if (can_copy(r) && snapshot(r, &b) && !is_queued(r)) queue_add(&b, false);
    if (pending_jobs() == 0) return false;
    if (open_copy_dialog()) return false;
    return queue_run();
}

static void toggle_queue(const bb_row *r)
{
    book b;
    if (!can_copy(r) || !snapshot(r, &b)) return;
    if (is_queued(r)) queue_remove_queued(row_src(r));
    else queue_add(&b, false);
}

static const bb_row *row_at(int y)
{
    if (y < LIST_Y || y >= LIST_Y + ROWS * ROW_PITCH) return NULL;
    size_t idx = g.top + (size_t)((y - LIST_Y) / ROW_PITCH);
    return idx < g.nvis ? &g.rows[g.vis[idx]] : NULL;
}

static bool tap_list(int x, int y, bool *quit)
{
    if (ui_in(x, y, 8, 6, 60, 28)) return true;
    if (ui_in(x, y, 74, 6, 82, 28)) { if (g.tab != TAB_KINDLE) switch_view(TAB_KINDLE, g.filter); return false; }
    if (ui_in(x, y, 156, 6, 82, 28)) { if (g.tab != TAB_3DS) switch_view(TAB_3DS, g.filter); return false; }
    if (ui_in(x, y, 244, 6, 68, 28)) { refresh(true, true); return false; }
    if (g.tab == TAB_KINDLE && ui_in(x, y, 8, 38, 28, 22)) { go_up(); return false; }
    if (g.tab == TAB_3DS && y >= 38 && y < 60) {
        for (int f = 0; f < F_COUNT; f++)
            if (x >= g.chip_x[f] && x < g.chip_x[f] + g.chip_w[f]) { switch_view(TAB_3DS, f); return false; }
        return false;
    }
    const bb_row *r = row_at(y);
    if (r && x >= LIST_X && x < LIST_X + LIST_W) {
        g.cursor = g.top + (size_t)((y - LIST_Y) / ROW_PITCH);
        if (r->dir) open_folder(r);
        else if (x >= LIST_X + LIST_W - 36) toggle_queue(r);
        return false;
    }
    if (ui_in(x, y, B1_X, BTN_Y, B1_W, BTN_H)) *quit = primary_action();
    else if (ui_in(x, y, B2_X, BTN_Y, B2_W, BTN_H)) open_move_or_sync();
    else if (ui_in(x, y, B3_X, BTN_Y, B3_W, BTN_H)) open_dialog(DLG_DELETE);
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
        g.dlg = k;
        apply_choice(false, quit);
    }
}

static void tap_dialog(int x, int y, bool *quit)
{
    if (g.dlg == DLG_SYNC) {
        if (ui_in(x, y, 8, DB_Y, 304, DB_H)) g.dlg = DLG_NONE;
        else if (ui_in(x, y, 8, SYNC_K_Y, 304, 40)) sync_apply(true);
        else if (ui_in(x, y, 8, SYNC_L_Y, 304, 40)) sync_apply(false);
        return;
    }
    if (g.dlg == DLG_NOPROG) {
        if (ui_in(x, y, 8, DB_Y, 112, DB_H)) noprog_choice(false, quit);
        else if (ui_in(x, y, 126, DB_Y, 186, DB_H)) noprog_choice(true, quit);
        return;
    }
    if (three_buttons()) {
        if (ui_in(x, y, 8, DB_Y, 84, DB_H)) g.dlg = DLG_NONE;
        else if (ui_in(x, y, 98, DB_Y, 98, DB_H)) apply_choice(false, quit);
        else if (ui_in(x, y, 202, DB_Y, 110, DB_H)) apply_choice(true, quit);
        return;
    }
    if (ui_in(x, y, 8, DB_Y, 112, DB_H)) { g.dlg = DLG_NONE; return; }
    if (ui_in(x, y, 126, DB_Y, 186, DB_H)) { confirm_dialog(quit); return; }
    if (g.dlg != DLG_DELETE) return;
    if (g.dbook.on_l && ui_in(x, y, 8, dialog_card_y(false), 304, 44)) g.chk_l = !g.chk_l;
    if (g.dbook.on_k && ui_in(x, y, 8, dialog_card_y(true), 304, 44)) g.chk_k = !g.chk_k;
}

static bool repeat(bool down_now, bool held, int *count)
{
    if (down_now) { *count = 0; return true; }
    if (!held) { *count = 0; return false; }
    return ++*count > 18 && (*count % 3) == 0;
}

bool browser_run(const bb_config *cfg)
{
    memset(&g, 0, sizeof g);
    ui_meta_clear();
    LightLock_Init(&g.lock);
    g.cfg = cfg;
    if (bb_api_init(&g.api, bb_platform_http(), cfg->base_url, cfg->token, false) != BB_OK) return false;
    snprintf(g.kdir, sizeof g.kdir, "%s", cfg->kindle_dir);
    const char *h = strstr(cfg->base_url, "://");
    snprintf(g.host, sizeof g.host, "%.*s", (int)sizeof g.host - 1, h ? h + 3 : cfg->base_url);
    char *colon = strchr(g.host, ':');
    if (colon) *colon = '\0';
    refresh(true, true);
    int applied = pending_apply();
    if (applied) {
        char msg[80];
        snprintf(msg, sizeof msg, "Reading progress set for %d book%s in 3DSlibris.", applied, applied == 1 ? "" : "s");
        set_status(msg);
    }

    bool quit = true; /* also true when the HOME menu ends aptMainLoop() */
    int up_count = 0, down_count = 0;
    struct { bool active, moved, in_list; int sx, sy, ly, acc; } t = {0};

    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown(), held = hidKeysHeld(), up = hidKeysUp();
        bool leave = false, app_quit = false;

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
                while (t.acc >= ROW_PITCH) { scroll_window(-1); t.acc -= ROW_PITCH; }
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

        if (g.dlg != DLG_NONE) {
            if (down & KEY_B) {
                if (g.dlg == DLG_NOPROG) noprog_choice(false, &app_quit);
                else g.dlg = DLG_NONE;
            } else if (down & KEY_A) {
                if (g.dlg == DLG_NOPROG) noprog_choice(true, &app_quit);
                else if (g.dlg == DLG_SYNC) { /* needs a choice: X or Y */ }
                else if (three_buttons()) apply_choice(true, &app_quit);
                else confirm_dialog(&app_quit);
            } else if (g.dlg == DLG_SYNC) {
                if (down & KEY_X) sync_apply(true);
                else if (down & KEY_Y) sync_apply(false);
            } else if ((down & KEY_X) && three_buttons()) {
                apply_choice(false, &app_quit);
            }
            if (app_quit) { quit = true; break; }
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
        if (down & KEY_X) open_move_or_sync();
        if (down & KEY_Y) open_dialog(DLG_DELETE);
        if ((down & KEY_B) && g.tab == TAB_KINDLE) go_up();
        draw_screen();
    }

    bb_entry_list_free(&g.kl);
    bb_entry_list_free(&g.ll);
    free(g.rows);
    free(g.vis);
    ui_meta_clear();
    bb_api_wipe(&g.api);
    return quit;
}
