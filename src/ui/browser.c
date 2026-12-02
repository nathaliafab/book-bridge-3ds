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
#include "progress.h"
#include "transfer.h"
#include "ui.h"
#include "url.h"
#include "zenfm_api.h"

/* ---- bottom-screen layout (320x240). Button rectangles are written out in draw_* and again in tap_*:
 *      change both together. ---- */
#define ROWS 5
#define ROW_PITCH 30
#define ROW_H 28
#define LIST_X 12
#define LIST_Y 60
#define LIST_W 286
#define BTN_Y 214
#define BTN_H 24
#define MAX_JOBS 12

enum { TAB_KINDLE, TAB_3DS };
enum { F_ALL, F_EPUB, F_PDF, F_NOTK, F_COUNT };
/* DLG_COPY: carry the reading progress too?  DLG_NOPROG: it cannot be carried, send only the book?
 * DLG_SYNC: a book on both devices, which progress wins? */
typedef enum dlg_kind { DLG_NONE, DLG_DELETE, DLG_MOVE, DLG_COPY, DLG_NOPROG, DLG_SYNC } dlg_kind;
enum { PM_NOW, PM_LATER }; /* progress goes into 3DSlibris right after the copy, or when its page cache exists */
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
    bool asked;    /* the user was asked about reading progress for this job */
    bool progress; /* ...and wants it carried (and it was checked to be possible) */
    int pmode;     /* PM_NOW or PM_LATER */
    double pct;    /* the reading position, 0..1 */
    uint32_t pages;/* total pages in 3DSlibris, when known */
    uint32_t page; /* the page to set in 3DSlibris (PM_NOW, Kindle to 3DS) */
    char got[320]; /* path of the downloaded file on the SD card */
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
    int copy_n;                     /* queued jobs the progress question is about */
    bool copy_down, copy_up;        /* ...of which downloads / uploads */
    char noprog_why[160];           /* why the progress cannot be carried */
    double sync_k, sync_l;          /* progress on the Kindle / in 3DSlibris, < 0 = unknown */
    uint32_t sync_pages;            /* total pages in 3DSlibris for the synced book, 0 = unknown */
    char sync_epc[BB_DIR_MAX + 64]; /* the page cache used for that book */
    char sync_why[100];             /* what is missing when one of them is unknown */
    job q[MAX_JOBS];
    int nq, active;
    bool running, cancel_all;
    char status[160];
    bool status_is_error;
    u64 status_until;               /* osGetTime() after which the message is no longer shown */
    int qtop;                       /* first job shown on the queue results screen */
    float chip_x[F_COUNT], chip_w[F_COUNT]; /* filter chips as last drawn (their width follows their text) */
} g;

/* ------------------------------------------------------------------ small helpers */

/* A message is shown in the top screen's footer for 7 s, then the key hints come back. */
#define STATUS_MS 7000

static void show_status(const char *msg, bool is_error)
{
    snprintf(g.status, sizeof g.status, "%s", msg);
    g.status_is_error = is_error;
    g.status_until = osGetTime() + STATUS_MS;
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

/* An EPUB that is on both devices: its reading position can be synced. */
static bool can_sync(const bb_row *r)
{
    return r && !r->dir && r->remote && r->local && ext_is(r->local->name, "epub");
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

#define COLX 142 /* top screen: the column to the right of the cover */
#define COLW 246
#define QX 128   /* top screen of the queue: column to the right of the smaller cover */
#define QW 260

static bool at_root(void) { return g.kdir[0] == '\0' || strcmp(g.kdir, "/") == 0; }

/* Green bar with the logo and title; a pill on the right with a coloured dot (green = fine, red = errors). */
static void top_frame(const char *title, const char *pill, u32 dot)
{
    ui_select_top();
    ui_clear(ui_color_bg());
    ui_rect(0, 0, UI_TOP_W, 32, ui_color_primary());
    ui_logo(14, 8, 32, ui_color_card(), ui_color_tint());
    char p[96];
    fit(p, sizeof p, pill, 32);
    float pw = ui_pill_w(0.4f, p, 14), px = 388 - pw;
    ui_pill(px, 5, 22, 0.4f, p, ui_color_tint(), ui_color_primary(), 14);
    ui_circle(px + 12, 16, 4, dot);
    ui_text_fit(56, 16 - 15.5f * 0.7f, 0.7f, ui_color_card(), title, px - 64);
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
    ui_round_rect(x + 5, y + 5, w, h, 6, ui_rgb(0xD5, 0xDB, 0xD8)); /* soft shadow */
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

static void upper_ext(const char *name, char *ext, size_t n)
{
    snprintf(ext, n, "%s", ext_of(name));
    for (char *p = ext; *p; p++)
        if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
    if (!ext[0]) snprintf(ext, n, "?");
}

static void draw_badge(float x, float y, const char *name)
{
    char ext[8];
    upper_ext(name, ext, sizeof ext);
    ui_round_rect(x, y, 34, 17, 4, ext_is(name, "pdf") ? ui_rgb(0x7B, 0x2D, 0x3B) : ui_color_dark());
    ui_text_center_v(x, 34, y + 8.5f, 0.36f, ui_color_card(), ext);
}

/* ------------------------------------------------------------------ drawing: busy + library */

/* Full-screen message while a blocking call runs (the screen cannot animate: the call blocks). */
static void draw_busy(const char *what, const char *name)
{
    ui_frame_begin();
    top_frame(what, g.host, ui_color_primary());
    ui_text_fit(14, 90, 0.6f, ui_color_ink(), name, 372);
    ui_select_bottom();
    ui_clear(ui_color_bg());
    ui_text_center_v(0, UI_BOT_W, 112, 0.55f, ui_color_ink(), "Please wait...");
    ui_text_center_v(0, UI_BOT_W, 134, 0.4f, ui_color_muted(), "This can take a few seconds.");
    ui_frame_end();
}

static void draw_row(const bb_row *r, float y, bool sel, bool queued)
{
    ui_card(LIST_X, y, LIST_W, ROW_H, sel ? ui_color_tint() : ui_color_card(), sel ? ui_color_primary() : ui_color_line());
    const float x = LIST_X, rx = LIST_X + LIST_W, cy = y + ROW_H / 2.0f;
    if (r->dir) {
        ui_icon_folder(x + 10, cy - 9, 24, ui_color_primary());
        ui_text_fit(x + 48, cy - 15.5f * 0.5f, 0.5f, ui_color_ink(), r->remote->name, LIST_W - 48 - 30);
        ui_icon_chevron(rx - 16, cy, 5, true, ui_color_primary());
        return;
    }
    draw_badge(x + 8, cy - 8.5f, row_name(r));
    char title[320], sz[24];
    title_of(row_name(r), title, sizeof title);
    fmt_size(g.tab == TAB_KINDLE ? r->remote->size : r->local->size, sz, sizeof sz);

    bool other = (g.tab == TAB_KINDLE) ? (r->local != NULL) : (r->remote != NULL);
    const char *tag = g.tab == TAB_KINDLE ? "On 3DS" : "On Kindle";
    float pw = other ? ui_pill_w(0.36f, tag, 12) : 0;
    float right = other ? rx - 8 - pw - 8 : rx - 30 - 8; /* the title stops here */
    ui_text_fit(x + 48, y + 2, 0.44f, ui_color_ink(), title, right - (x + 48));
    ui_text(x + 48, y + 15, 0.36f, ui_color_muted(), sz);
    if (other) {
        float px = rx - 8 - pw;
        ui_pill(px, cy - 9.5f, 19, 0.36f, tag, ui_color_tint(), ui_color_primary(), 12);
        ui_icon_check(px + 10, cy, 3.5f, ui_color_primary());
    } else {
        ui_circle(rx - 20, cy, 10, ui_color_primary());
        ui_circle(rx - 20, cy, 8, queued ? ui_color_primary() : ui_color_card());
        if (queued) ui_icon_check(rx - 20, cy, 4, ui_color_card());
        else ui_icon_arrow(rx - 20, cy, 4, g.tab == TAB_KINDLE, ui_color_primary());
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

static size_t chip_count(int f)
{
    switch (f) {
    case F_EPUB: return g.n_epub;
    case F_PDF:  return g.n_pdf;
    case F_NOTK: return g.n_notk;
    default:     return g.n_l;
    }
}

/* Where the main button, Move and Delete sit (drawn here, tested in tap_list). */
#define B1_X 12
#define B1_W 118
#define B2_X 134
#define B2_W 88
#define B3_X 226
#define B3_W 82

static void draw_bottom_list(void)
{
    ui_select_bottom();
    ui_clear(ui_color_bg());

    /* row 1: Back, tabs, Reload */
    ui_button(12, 4, 52, 24, "Back", 0.4f, UI_BTN_OUTLINE);
    ui_icon_chevron(21, 16, 4, false, ui_color_ink());
    ui_card(68, 4, 162, 24, ui_color_card(), ui_color_line());
    char lab[40];
    snprintf(lab, sizeof lab, "Kindle %u", (unsigned)g.n_k);
    if (g.tab == TAB_KINDLE) ui_round_rect(71, 7, 76, 18, 9, ui_color_primary());
    ui_text_center_v(71, 76, 16, 0.43f, g.tab == TAB_KINDLE ? ui_color_card() : ui_color_ink(), lab);
    snprintf(lab, sizeof lab, "3DS %u", (unsigned)g.n_l);
    if (g.tab == TAB_3DS) ui_round_rect(151, 7, 76, 18, 9, ui_color_primary());
    ui_text_center_v(151, 76, 16, 0.43f, g.tab == TAB_3DS ? ui_color_card() : ui_color_ink(), lab);
    ui_button(234, 4, 74, 24, "Reload", 0.4f, UI_BTN_OUTLINE);

    /* row 2: Kindle = up + breadcrumb, 3DS = filter chips (as wide as their text) */
    if (g.tab == TAB_KINDLE) {
        bool root = at_root();
        ui_card(12, 32, 28, 24, root ? ui_color_disabled() : ui_color_card(), ui_color_line());
        ui_icon_arrow(26, 44, 5, false, root ? ui_color_muted() : ui_color_ink());
        char bc[200];
        breadcrumb(g.kdir, bc, sizeof bc);
        ui_card(44, 32, 264, 24, ui_color_card(), ui_color_line());
        ui_text_fit_start(52, 44 - 15.5f * 0.42f, 0.42f, ui_color_ink(), bc, 248); /* keeps the current folder */
    } else {
        float x = 12;
        for (int f = 0; f < F_COUNT; f++) {
            char c[40];
            snprintf(c, sizeof c, "%s %u", chip_name[f], (unsigned)chip_count(f));
            float w = ui_text_width(0.4f, c) + 18;
            g.chip_x[f] = x;
            g.chip_w[f] = w;
            bool on = (g.filter == f);
            ui_round_rect(x, 33, w, 22, 11, on ? ui_color_dark() : ui_color_line());
            if (!on) ui_round_rect(x + 1.5f, 34.5f, w - 3, 19, 9.5f, ui_color_card());
            ui_text_center_v(x, w, 44, 0.4f, on ? ui_color_card() : ui_color_ink(), c);
            x += w + 5;
        }
    }

    /* the list */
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
        ui_text_center_v(0, UI_BOT_W, 108, 0.5f, ui_color_muted(), l1);
        ui_text_center_v(0, UI_BOT_W, 130, 0.42f, ui_color_muted(), l2);
    }
    if (g.nvis > ROWS) { /* scroll bar, flush with the right edge of the buttons */
        float track = ROWS * ROW_PITCH - 3, th = track * (float)ROWS / (float)g.nvis;
        float ty = LIST_Y + (track - th) * (float)g.top / (float)(g.nvis - ROWS);
        ui_rect(304, LIST_Y, 4, track, ui_color_line());
        ui_round_rect(304, ty, 4, th < 10 ? 10 : th, 2, ui_color_primary());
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
    bool sync = can_sync(r); /* on both devices: the middle button syncs the reading progress */
    const char *move_lab = can_copy(r) ? (r->remote ? "Move to 3DS" : "Move to Kindle") : sync ? "Progress" : "Move";
    ui_button(B1_X, BTN_Y, B1_W, BTN_H, main_lab, 0.45f, can_go ? UI_BTN_PRIMARY : UI_BTN_OFF);
    ui_button(B2_X, BTN_Y, B2_W, BTN_H, move_lab, 0.4f, can_copy(r) || sync ? UI_BTN_OUTLINE : UI_BTN_OFF);
    ui_button(B3_X, BTN_Y, B3_W, BTN_H, "Delete", 0.45f, is_book ? UI_BTN_DANGER_OUTLINE : UI_BTN_OFF);
}

static void draw_top_list(void)
{
    char pill[80];
    if (g.tab == TAB_KINDLE) snprintf(pill, sizeof pill, "Connected - %s", g.host);
    else snprintf(pill, sizeof pill, "SD card - %u book%s", (unsigned)g.n_l, g.n_l == 1 ? "" : "s");
    top_frame(g.tab == TAB_KINDLE ? "Kindle library" : "3DS library", pill, ui_color_primary());

    const bb_row *r = cur();
    if (!r) {
        ui_text_center_v(0, UI_TOP_W, 110, 0.6f, ui_color_muted(), "Nothing selected");
    } else if (r->dir) {
        char nm[160];
        fit(nm, sizeof nm, r->remote->name, 56);
        ui_icon_folder(40, 62, 64, ui_color_primary());
        ui_text_wrap(124, 62, 264, 0.7f, ui_color_ink(), nm);
        ui_text_wrap(124, 116, 264, 0.5f, ui_color_muted(), "A folder on the Kindle. Tap it or press A to open.");
    } else {
        draw_cover(22, 46, 100, 140, row_name(r));
        char title[160], sz[24], ext[8];
        title_short(row_name(r), title, sizeof title, 34);
        ui_text_wrap(COLX, 42, COLW, 0.6f, ui_color_ink(), title);
        fmt_size(r->remote ? r->remote->size : r->local->size, sz, sizeof sz);
        upper_ext(row_name(r), ext, sizeof ext);
        ui_pill(COLX, 100, 22, 0.42f, ext, ui_color_dark(), ui_color_card(), 0);
        float ex = COLX + ui_pill_w(0.42f, ext, 0) + 6, sw = ui_pill_w(0.42f, sz, 0);
        ui_round_rect(ex, 100, sw, 22, 11, ui_color_line());
        ui_round_rect(ex + 2, 102, sw - 4, 18, 9, ui_color_card());
        ui_text_vcenter(ex + 8, 111, 0.42f, ui_color_ink(), sz);

        bool on_k = r->remote != NULL, on_l = r->local != NULL;
        const char *head, *sub;
        bool both = on_k && on_l;
        if (both) { head = "On both devices"; sub = "Nothing to copy. You can still delete it."; }
        else if (on_k) { head = "Not on your 3DS yet"; sub = "Tap Download on the bottom screen"; }
        else { head = "Not on your Kindle yet"; sub = "Tap Send to Kindle on the bottom screen"; }
        ui_card(COLX, 128, COLW, 40, ui_color_card(), ui_color_line());
        if (both) {
            ui_circle(COLX + 18, 148, 9, ui_color_primary());
            ui_icon_check(COLX + 18, 148, 4, ui_color_card());
        } else {
            ui_icon_alert(COLX + 18, 148, 9, ui_color_warn());
        }
        ui_text_fit(COLX + 34, 133, 0.5f, ui_color_ink(), head, COLW - 42);
        ui_text_fit(COLX + 34, 150, 0.38f, ui_color_muted(), sub, COLW - 42);

        if (!both) { /* where it will go: only when a copy is actually possible */
            char dir[200];
            ui_card(COLX, 174, COLW, 40, ui_color_card(), ui_color_line());
            if (on_k) {
                shown_dir(g.cfg->books_dir, dir, sizeof dir);
                ui_text(COLX + 12, 178, 0.38f, ui_color_muted(), "Will be saved to");
            } else {
                shown_dir(g.kdir, dir, sizeof dir);
                ui_text(COLX + 12, 178, 0.38f, ui_color_muted(), "Will be sent to Kindle folder");
            }
            ui_text_fit(COLX + 12, 192, 0.5f, ui_color_ink(), dir, COLW - 24);
        }
    }
    /* a message shows for a few seconds; the rest of the time the footer lists the keys */
    if (g.status[0] && osGetTime() < g.status_until) {
        char st[80];
        fit(st, sizeof st, g.status, 62);
        ui_text_center_v(0, UI_TOP_W, 229, 0.42f, g.status_is_error ? ui_color_danger() : ui_color_primary(), st);
    } else {
        ui_text_center_v(0, UI_TOP_W, 229, 0.4f, ui_color_muted(),
                         g.tab == TAB_KINDLE ? "A: download   X: move   Y: delete   L/R: tabs   B: up"
                                             : "A: send   X: move or progress   Y: delete   L/R: tabs");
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
    ui_text_fit(64, y + 25, 0.38f, ui_color_muted(), sub, 232);
}

static float dialog_card_y(bool kindle_card)
{
    /* the 3DS card comes first; a missing card leaves no gap */
    return (kindle_card && g.dbook.on_l) ? 98.0f : 46.0f;
}

static bool epub_name(const char *name); /* defined with the progress helpers below */

/* Move/Copy with a reading-progress choice: Cancel | Book only | With progress. */
static bool three_buttons(void)
{
    return g.dlg == DLG_COPY || (g.dlg == DLG_MOVE && epub_name(g.dbook.name));
}

static void draw_three_buttons(void)
{
    ui_text(14, 150, 0.38f, ui_color_muted(), "A: with progress   X: book only   B: cancel");
    ui_button(12, 196, 84, 30, "Cancel", 0.5f, UI_BTN_OUTLINE);
    ui_button(100, 196, 98, 30, "Book only", 0.5f, UI_BTN_OUTLINE);
    ui_button(202, 196, 106, 30, "With progress", 0.5f, UI_BTN_PRIMARY);
}

/* Bottom screen of the three reading-progress dialogs. */
static void draw_progress_bottom(void)
{
    ui_select_bottom();
    ui_clear(ui_color_bg());
    char t[320], sub[340];
    title_of(g.dbook.name, t, sizeof t);
    if (g.dlg == DLG_COPY) {
        ui_text(14, 6, 0.6f, ui_color_ink(), "Carry the reading progress?");
        if (g.copy_n > 1) snprintf(sub, sizeof sub, "%d books in the queue", g.copy_n);
        else snprintf(sub, sizeof sub, "%s", t);
        ui_text_fit(14, 28, 0.42f, ui_color_muted(), sub, 292);
        ui_card(12, 52, 296, 88, ui_color_card(), ui_color_line());
        const char *how = g.copy_down && g.copy_up
            ? "Your place is carried both ways: from KOReader to 3DSlibris when you download, and back when you send."
            : g.copy_up ? "Your place is read from 3DSlibris and written for KOReader on the Kindle."
                        : "Your place is read from KOReader on the Kindle and set in 3DSlibris.";
        ui_text_wrap(24, 60, 272, 0.42f, ui_color_ink(), how);
        ui_text_wrap(24, 108, 272, 0.38f, ui_color_muted(),
                     "EPUB only. It is matched by percentage, so it can be off by a few pages.");
        draw_three_buttons();
    } else if (g.dlg == DLG_NOPROG) {
        ui_text(14, 6, 0.6f, ui_color_ink(), "Send only the book?");
        if (g.copy_n > 1) snprintf(sub, sizeof sub, "%d books cannot carry their progress", g.copy_n);
        else snprintf(sub, sizeof sub, "%s", t);
        ui_text_fit(14, 28, 0.42f, ui_color_muted(), sub, 292);
        ui_card(12, 52, 296, 88, ui_color_card(), ui_color_line());
        ui_icon_alert(32, 76, 10, ui_color_warn());
        ui_text_wrap(52, 60, 246, 0.42f, ui_color_ink(), g.noprog_why);
        ui_text_wrap(24, 108, 272, 0.38f, ui_color_muted(),
                     g.dbook.on_k ? "The book itself is fine. Its reading position stays on the Kindle."
                                  : "The book itself is fine. Its reading position stays in 3DSlibris.");
        ui_text(14, 150, 0.38f, ui_color_muted(), "A: only the book   B: cancel");
        ui_button(12, 196, 112, 30, "Cancel", 0.55f, UI_BTN_OUTLINE);
        ui_button(132, 196, 176, 30, "Only the book", 0.55f, UI_BTN_PRIMARY);
    } else { /* DLG_SYNC */
        char a[48], b[48];
        if (g.sync_k >= 0) snprintf(a, sizeof a, "Use the Kindle's (%d%%)", (int)(g.sync_k * 100 + 0.5));
        else snprintf(a, sizeof a, "Kindle: no progress");
        if (g.sync_l >= 0) snprintf(b, sizeof b, "Use the 3DS's (%d%%)", (int)(g.sync_l * 100 + 0.5));
        else snprintf(b, sizeof b, "3DS: no progress");
        ui_text(14, 6, 0.6f, ui_color_ink(), "Which progress to keep?");
        ui_text_fit(14, 28, 0.42f, ui_color_muted(), t, 292);
        ui_button(12, 52, 296, 38, a, 0.55f, g.sync_k >= 0 ? UI_BTN_PRIMARY : UI_BTN_OFF);
        ui_button(12, 96, 296, 38, b, 0.55f, g.sync_l >= 0 ? UI_BTN_PRIMARY : UI_BTN_OFF);
        ui_text_wrap(14, 142, 292, 0.38f, ui_color_muted(),
                     "The other device is changed to match; highlights and notes are not touched. X: Kindle's, Y: 3DS's.");
        if (g.sync_why[0]) ui_text_wrap(14, 168, 292, 0.38f, ui_color_danger(), g.sync_why);
        ui_button(12, 196, 296, 30, "Cancel", 0.55f, UI_BTN_OUTLINE);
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
        ui_text(14, 6, 0.6f, ui_color_ink(), "Where should it be deleted?");
        ui_text_fit(14, 28, 0.42f, ui_color_muted(), t, 292);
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
            ui_text(14, 150, 0.38f, ui_color_muted(), "Tap a card (or X / Y) to keep that copy. Pick at least one.");
            ui_text(14, 164, 0.38f, ui_color_muted(), "A: delete   B: cancel");
        } else {
            ui_text(14, 100, 0.38f, ui_color_muted(), "A: delete   B: cancel");
        }
        int n = checked_count();
        char lab[40];
        if (n > 0) snprintf(lab, sizeof lab, "Delete %d cop%s", n, n == 1 ? "y" : "ies");
        else snprintf(lab, sizeof lab, "Pick a copy");
        ui_button(12, 196, 112, 30, "Cancel", 0.55f, UI_BTN_OUTLINE);
        ui_button(132, 196, 176, 30, lab, 0.55f, n > 0 ? UI_BTN_DANGER : UI_BTN_OFF);
    } else {
        ui_text(14, 6, 0.6f, ui_color_ink(), g.dbook.on_k ? "Move to the 3DS?" : "Move to the Kindle?");
        ui_text_fit(14, 28, 0.42f, ui_color_muted(), t, 292);
        ui_card(12, 52, 296, 82, ui_color_card(), ui_color_line());
        ui_text_wrap(24, 60, 272, 0.42f, ui_color_ink(), "The book is copied and checked first. Only then is the original deleted.");
        if (g.dbook.on_k) ui_text_wrap(24, 90, 272, 0.38f, ui_color_muted(), "Its reading progress on the Kindle is deleted too.");
        shown_dir(g.dbook.on_k ? g.cfg->books_dir : g.kdir, dir, sizeof dir);
        snprintf(sub, sizeof sub, "To: %s", dir);
        ui_text_fit(24, 110, 0.42f, ui_color_ink(), sub, 272);
        if (three_buttons()) {
            draw_three_buttons();
        } else {
            ui_text(14, 150, 0.38f, ui_color_muted(), "A: move   B: cancel");
            ui_button(12, 196, 112, 30, "Cancel", 0.55f, UI_BTN_OUTLINE);
            ui_button(132, 196, 176, 30, "Move", 0.55f, UI_BTN_PRIMARY);
        }
    }
}

/* One of the two "is it on this device?" cards under the title. */
static void presence_card(float x, bool on, const char *yes, const char *no)
{
    ui_card(x, 100, 120, 28, ui_color_card(), ui_color_line());
    if (on) {
        ui_icon_check(x + 15, 114, 4.5f, ui_color_primary());
        ui_text_vcenter(x + 28, 114, 0.42f, ui_color_ink(), yes);
    } else {
        ui_icon_cross(x + 15, 114, 4, ui_color_muted());
        ui_text_vcenter(x + 28, 114, 0.42f, ui_color_muted(), no);
    }
}

static void draw_dialog_top(void)
{
    char pill[80];
    snprintf(pill, sizeof pill, "Connected - %s", g.host);
    const char *head = g.dlg == DLG_DELETE ? "Delete book" : g.dlg == DLG_MOVE ? "Move book" : "Reading progress";
    top_frame(head, pill, g.dlg == DLG_NOPROG ? ui_color_warn() : ui_color_primary());
    draw_cover(22, 52, 86, 122, g.dbook.name);
    char t[160];
    title_short(g.dbook.name, t, sizeof t, 34);
    ui_text_wrap(COLX, 42, COLW, 0.6f, ui_color_ink(), t);
    presence_card(COLX, g.dbook.on_l, "On your 3DS", "Not on 3DS");
    presence_card(COLX + 126, g.dbook.on_k, "On your Kindle", "Not on Kindle");
    if (g.dlg == DLG_DELETE) {
        ui_card(COLX, 138, COLW, 60, ui_color_danger_bg(), ui_color_danger());
        ui_icon_alert(COLX + 20, 168, 10, ui_color_danger());
        ui_text(COLX + 40, 144, 0.55f, ui_color_danger(), "This can't be undone");
        ui_text_wrap(COLX + 40, 164, COLW - 50, 0.38f, ui_color_ink(),
                     "The file is removed from the devices you tick on the bottom screen.");
    } else if (g.dlg == DLG_MOVE) {
        char dir[200], line[240];
        shown_dir(g.dbook.on_k ? g.cfg->books_dir : g.kdir, dir, sizeof dir);
        snprintf(line, sizeof line, "Folder: %s", dir);
        ui_card(COLX, 138, COLW, 46, ui_color_card(), ui_color_line());
        ui_text(COLX + 12, 143, 0.5f, ui_color_ink(), g.dbook.on_k ? "Moving to your 3DS" : "Moving to your Kindle");
        ui_text_fit(COLX + 12, 163, 0.4f, ui_color_muted(), line, COLW - 24);
    } else if (g.dlg == DLG_SYNC) {
        char k[24], l[24], line[80];
        if (g.sync_k >= 0) snprintf(k, sizeof k, "%d%%", (int)(g.sync_k * 100 + 0.5));
        else snprintf(k, sizeof k, "?");
        if (g.sync_l >= 0) snprintf(l, sizeof l, "%d%%", (int)(g.sync_l * 100 + 0.5));
        else snprintf(l, sizeof l, "?");
        snprintf(line, sizeof line, "Kindle %s    3DS %s", k, l);
        ui_card(COLX, 138, COLW, 46, ui_color_card(), ui_color_line());
        ui_text(COLX + 12, 143, 0.5f, ui_color_ink(), "How far you have read");
        ui_text_fit(COLX + 12, 163, 0.45f, ui_color_primary(), line, COLW - 24);
    } else if (g.dlg == DLG_NOPROG) {
        ui_card(COLX, 138, COLW, 46, ui_color_card(), ui_color_line());
        ui_icon_alert(COLX + 20, 161, 10, ui_color_warn());
        ui_text_fit(COLX + 40, 143, 0.5f, ui_color_ink(), "Progress cannot go along", COLW - 52);
        ui_text_fit(COLX + 40, 163, 0.4f, ui_color_muted(), "The book can still be copied on its own.", COLW - 52);
    } else { /* DLG_COPY */
        ui_card(COLX, 138, COLW, 46, ui_color_card(), ui_color_line());
        ui_text(COLX + 12, 143, 0.5f, ui_color_ink(), "Where you stopped reading");
        ui_text_fit(COLX + 12, 163, 0.4f, ui_color_muted(), "It can travel with the book.", COLW - 24);
    }
}

/* ------------------------------------------------------------------ drawing: queue */

#define QROW_Y0 28
#define QROW_PITCH 40
#define QROW_H 36

static int queue_first_visible(void)
{
    if (g.nq <= 3) return 0;
    if (!g.running) { /* the results screen is scrolled with the D-pad */
        int most = g.nq - 3;
        return g.qtop < 0 ? 0 : (g.qtop > most ? most : g.qtop);
    }
    int first = g.active - 1;
    if (first < 0) first = 0;
    if (first > g.nq - 3) first = g.nq - 3;
    return first;
}

static void draw_job_row(const job *j, float y)
{
    bool active = (j->st == J_ACTIVE);
    const float cy = y + QROW_H / 2.0f, tx = 50;
    float tmax = 298 - tx; /* text may reach this wide */
    ui_card(12, y, 296, QROW_H, active ? ui_color_tint() : ui_color_card(), active ? ui_color_primary() : ui_color_line());
    char t[320], sz[24], sub[160];
    title_of(j->b.name, t, sizeof t);
    fmt_size(j->to_kindle ? j->b.lsize : j->b.ksize, sz, sizeof sz);
    sub[0] = '\0';
    switch (j->st) {
    case J_DONE:
        ui_circle(30, cy, 9, ui_color_primary());
        ui_icon_check(30, cy, 4, ui_color_card());
        snprintf(sub, sizeof sub, "%s - %s", j->note, sz);
        break;
    case J_QUEUED:
        ui_icon_clock(30, cy, 9, ui_color_muted());
        ui_circle(284, cy, 11, ui_color_line());
        ui_circle(284, cy, 9, ui_color_card());
        ui_icon_cross(284, cy, 4, ui_color_ink());
        tmax = 270 - tx - 6; /* stops before the X */
        snprintf(sub, sizeof sub, "Waiting - will %s - %s", j->to_kindle ? "send to Kindle" : "download", sz);
        break;
    case J_FAILED:
    case J_CANCELLED:
        ui_circle(30, cy, 9, j->st == J_FAILED ? ui_color_danger() : ui_color_muted());
        ui_icon_cross(30, cy, 4, ui_color_card());
        snprintf(sub, sizeof sub, "%s", j->note);
        break;
    case J_ACTIVE: {
        char a[24], p[8];
        fmt_size(j->done, a, sizeof a);
        snprintf(sub, sizeof sub, "%s - %s of %s", j->to_kindle ? "Sending to Kindle" : "Downloading from Kindle", a, sz);
        int pct = j->total > 0 ? (int)(j->done * 100 / j->total) : 0;
        snprintf(p, sizeof p, "%d%%", pct);
        ui_circle(30, y + 14, 9, ui_color_primary());
        ui_icon_arrow(30, y + 14, 4, !j->to_kindle, ui_color_card());
        ui_text_right(298, y + 1, 0.5f, ui_color_primary(), p);
        tmax = 298 - ui_text_width(0.5f, p) - 8 - tx;
        ui_rect(24, y + 28, 272, 5, ui_color_card());
        ui_rect(24, y + 28, j->total > 0 ? 272.0f * (float)((double)j->done / (double)j->total) : 0.0f, 5, ui_color_primary());
        break;
    }
    }
    /* active rows leave the bottom for the progress bar; the others centre their two lines */
    float ty = active ? y + 1 : y + 5;
    ui_text_fit(tx, ty, 0.46f, ui_color_ink(), t, tmax);
    ui_text_fit(tx, ty + (active ? 14.5f : 14.0f), 0.36f, ui_color_muted(), sub, tmax);
}

static void draw_queue_bottom(void)
{
    ui_select_bottom();
    ui_clear(ui_color_bg());
    ui_text(14, 6, 0.6f, ui_color_ink(), "Transfer queue");
    int first = queue_first_visible();
    if (g.nq > 3) {
        char pos[48];
        snprintf(pos, sizeof pos, "%d-%d of %d", first + 1, first + 3, g.nq);
        ui_text_right(308, 10, 0.4f, ui_color_muted(), pos);
    }
    for (int k = 0; k < 3 && first + k < g.nq; k++) draw_job_row(&g.q[first + k], (float)(QROW_Y0 + k * QROW_PITCH));

    /* what to expect: only what applies to this queue */
    char note[200] = "";
    if (g.running) {
        snprintf(note, sizeof note, "B or Cancel all stops the queue. Books already finished stay where they are.");
    } else {
        bool dl = false, up = false;
        for (int i = 0; i < g.nq; i++) {
            if (g.q[i].st != J_DONE) continue;
            if (g.q[i].to_kindle) up = true;
            else dl = true;
        }
        if (dl) strcat(note, "Downloaded books appear in 3DSlibris next time you open it. ");
        if (up) strcat(note, "Books sent to the Kindle may need a library refresh. ");
        if (g.nq > 3) strcat(note, "D-pad scrolls the list.");
    }
    if (note[0]) {
        ui_card(12, 150, 296, 42, ui_color_card(), ui_color_line());
        ui_text_wrap(22, 156, 276, 0.36f, ui_color_ink(), note);
    }
    ui_button(12, 196, 130, 30, "Cancel all", 0.55f, g.running ? UI_BTN_OUTLINE : UI_BTN_OFF);
    ui_button(150, 196, 158, 30, "Back to library", 0.55f, g.running ? UI_BTN_OFF : UI_BTN_PRIMARY);
}

static void draw_queue_top(void)
{
    char pill[48];
    u32 dot = ui_color_primary();
    if (g.running) {
        snprintf(pill, sizeof pill, "%d of %d in queue", g.active + 1, g.nq);
        top_frame("Transferring...", pill, dot);
    } else {
        int ok = 0, bad = 0;
        for (int i = 0; i < g.nq; i++) {
            if (g.q[i].st == J_DONE) ok++;
            else if (g.q[i].st == J_FAILED) bad++;
        }
        snprintf(pill, sizeof pill, "%d done, %d failed", ok, bad);
        if (bad) dot = ui_color_danger();
        top_frame(bad ? "Finished with errors" : "All done", pill, dot);
    }
    const job *j = (g.active >= 0 && g.active < g.nq) ? &g.q[g.active] : NULL;
    if (!j) return;
    draw_cover(22, 48, 86, 120, j->b.name);
    char t[160];
    title_short(j->b.name, t, sizeof t, 34);
    ui_pill(QX, 44, 22, 0.42f, j->to_kindle ? "Sending to Kindle" : "Downloading from Kindle", ui_color_tint(),
            ui_color_primary(), 0);
    ui_text_wrap(QX, 70, QW, 0.6f, ui_color_ink(), t);
    if (g.running) {
        int pct = j->total > 0 ? (int)(j->done * 100 / j->total) : 0;
        char p[8];
        snprintf(p, sizeof p, "%d%%", pct);
        ui_text(QX, 108, 1.4f, ui_color_primary(), p);
        float frac = j->total > 0 ? (float)((double)j->done / (double)j->total) : 0.0f;
        ui_round_rect(QX, 152, QW, 12, 6, ui_color_tint());
        if (frac > 0.02f) ui_round_rect(QX, 152, QW * frac, 12, 6, ui_color_primary());
        char a[24], b[24], line[64];
        fmt_size(j->done, a, sizeof a);
        fmt_size(j->total, b, sizeof b);
        snprintf(line, sizeof line, "%s of %s", a, b);
        ui_text(QX, 168, 0.42f, ui_color_ink(), line);
        double secs = (double)(osGetTime() - j->t0) / 1000.0;
        if (secs > 1.0 && j->done > 0) {
            double rate = (double)j->done / secs;
            char r[24], l[80];
            fmt_size((int64_t)rate, r, sizeof r);
            snprintf(l, sizeof l, "%s/s - about %d s left", r, (int)((double)(j->total - j->done) / rate) + 1);
            ui_text_right(QX + QW, 168, 0.42f, ui_color_muted(), l);
        }
        ui_card(QX, 190, QW, 28, ui_color_card(), ui_color_line());
        ui_icon_wifi(QX + 10, 199, true, ui_color_primary());
        ui_text_fit(QX + 32, 204 - 15.5f * 0.4f, 0.4f, ui_color_ink(), "Keep Wi-Fi on until this finishes.", QW - 40);
    } else {
        bool ok = j->st == J_DONE;
        u32 col = ok ? ui_color_primary() : (j->st == J_FAILED ? ui_color_danger() : ui_color_muted());
        ui_circle(QX + 12, 134, 11, col);
        if (ok) ui_icon_check(QX + 12, 134, 5, ui_color_card());
        else ui_icon_cross(QX + 12, 134, 5, ui_color_card());
        ui_text_wrap(QX + 32, 125, QW - 32, 0.5f, ok ? ui_color_ink() : col, j->note);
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

/* ------------------------------------------------------------------ reading progress */

/*
 * Progress travels as a fraction of the book (see core/progress.h). Only EPUB.
 * 3DSlibris needs the book's total number of pages, which it knows only after opening the book once
 * (its page cache). Until then a download keeps the progress in PENDING_PATH, and it is applied the
 * next time this screen opens, as long as the book has not been read in 3DSlibris in the meantime.
 */
#define PENDING_DIR "sdmc:/3ds/bookbridge"
#define PENDING_PATH PENDING_DIR "/progress.pending" /* lines: percent <TAB> path of the book on the SD card */
#define PENDING_MAX_LINES 32
#define DSL_XML_MAX (1024 * 1024)

static bool epub_name(const char *name) { return ext_is(name, "epub"); }

#define AMBIGUOUS_MSG "3DSlibris saved this book in more than one page layout, so the page cannot be worked out reliably."

/* 3DSlibris lives in sdmc:/config/3dslibris or sdmc:/3ds/3dslibris: whichever has its settings file. */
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

/* "sdmc:/a/b/Book.epub" -> folder "sdmc:/a/b", file = pointer to "Book.epub". */
static void split_path(const char *path, char *folder, size_t n, const char **file)
{
    const char *s = strrchr(path, '/');
    snprintf(folder, n, "%.*s", s ? (int)(s - path) : 0, path);
    *file = s ? s + 1 : path;
}

/* Total pages of the book called title: the newest page cache that belongs to it. */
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
        /*
         * A book keeps one cache per layout it was ever read in, and old releases left caches with other
         * page counts. Prefer the newest format, then the newest file. If that cannot tell two caches
         * with different page counts apart, say so instead of guessing: a wrong total moves the page a lot.
         */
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

/* Page (1-based) for a reading position, following the amount of text when the cache allows it. */
static uint32_t dsl_page_for(const char *epc, uint32_t pages, double pct)
{
    uint32_t *st = NULL, np = 0, page;
    if (bb_dsl_epc_starts(bb_platform_fs(), epc, &st, &np) == BB_OK && np == pages) page = bb_progress_to_page_w(pct, st, np);
    else page = bb_progress_to_page(pct, pages);
    free(st);
    return page;
}

/* The reading position (0..1) of a page, the other way round. */
static double dsl_pct_for(const char *epc, uint32_t pages, uint32_t page)
{
    uint32_t *st = NULL, np = 0;
    double pct;
    if (bb_dsl_epc_starts(bb_platform_fs(), epc, &st, &np) == BB_OK && np == pages) pct = bb_progress_from_page_w(page, st, np);
    else pct = bb_progress_from_page(page, pages);
    free(st);
    return pct;
}

/* 3DSlibris's own title for a book on the SD card (from its cover manifest). */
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

/* 3DSlibris's page (1-based) for a book; *page = 0 when it has none. BB_ERR_NOT_FOUND if the book is not listed. */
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

/* Sets the page in 3DSlibris's settings (it must not be running: it rewrites the file when it closes). */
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
        if (!fs->exists(fs->ctx, bak)) (void)bb_progress_write_file(fs, bak, xml, len); /* once: the original */
        r = bb_progress_write_file(fs, xp, out, out_len);
    }
    free(xml);
    free(out);
    return r;
}

/* Remembers progress for a book 3DSlibris has not paginated yet (replacing an older entry for it). */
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
    for (size_t pos = 0; pos < old_len;) { /* keep the other books' lines */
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
    size_t skip = 0; /* too many: the oldest lines go first */
    for (; lines > PENDING_MAX_LINES; lines--) {
        while (skip < o && neu[skip] != '\n') skip++;
        skip++;
    }
    bb_status r = bb_progress_write_file(fs, PENDING_PATH, neu + skip, o - skip);
    free(old);
    free(neu);
    return r;
}

/*
 * Applies the pending progress whose book 3DSlibris has paginated by now. Lines for books that were
 * deleted, or already read in 3DSlibris, are dropped; the rest wait. Returns how many were applied.
 */
static int pending_apply(void)
{
    bb_fs *fs = bb_platform_fs();
    char base[BB_DIR_MAX + 8], *data = NULL;
    size_t len = 0;
    if (bb_progress_read_file(fs, PENDING_PATH, 32768, &data, &len) != BB_OK) return 0;
    /* every kept line is rewritten as "%.6f	<path>
": a short "0	x" line grows by up to 8 bytes */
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
        if (!fs->exists(fs->ctx, path)) continue; /* the book is gone */
        char title[256], epc[BB_DIR_MAX + 64];
        uint32_t pages = 0, cur = 0;
        if (dsl_title(base, path, title, sizeof title) != BB_OK || dsl_find_pages(base, title, &pages, epc, sizeof epc) != BB_OK) {
            kept += (size_t)sprintf(keep + kept, "%.6f\t%s\n", pct, path); /* not paginated yet: wait */
            continue;
        }
        bb_status r = dsl_read_page(base, path, &cur);
        if ((r == BB_OK && cur <= 1) || r == BB_ERR_NOT_FOUND) {
            if (dsl_write_page(base, path, dsl_page_for(epc, pages, pct)) == BB_OK) applied++;
        } /* else: already being read in 3DSlibris, leave its position alone */
    }
    if (kept) (void)bb_progress_write_file(fs, PENDING_PATH, keep, kept);
    else fs->remove(fs->ctx, PENDING_PATH);
    free(keep);
    free(data);
    return applied;
}

static void why_set(char *why, size_t n, const char *msg) { snprintf(why, n, "%s", msg); }

/*
 * Checks that the job's reading progress can be carried and reads it. On false, why says what is
 * missing. Kindle -> 3DS also works when 3DSlibris has not paginated the book (PM_LATER).
 */
static bool prog_prepare(job *j, char *why, size_t why_n)
{
    char base[BB_DIR_MAX + 8];
    if (!epub_name(j->b.name)) { why_set(why, why_n, "Only EPUB books can carry reading progress."); return false; }
    if (!dsl_base(base, sizeof base)) {
        why_set(why, why_n, "3DSlibris has no settings on the SD card yet. Open 3DSlibris once.");
        return false;
    }
    if (!j->to_kindle) { /* Kindle -> 3DS */
        char mp[BB_PATH_MAX_LEN + 1];
        bb_kr_meta m;
        if (bb_kr_meta_path(j->b.kpath, mp, sizeof mp) != BB_OK) { why_set(why, why_n, "Unexpected Kindle path."); return false; }
        draw_busy("Reading progress", j->b.name);
        bb_status r = bb_kr_fetch(&g.api, mp, &m);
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
    /* 3DS -> Kindle */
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

/* Carries the progress after the book arrived. False (with why) when it did not work. */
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
    j->got[0] = '\0'; /* the final path, for the reading progress */
    return bb_transfer_download(&g.api, bb_platform_fs(), j->b.kpath, j->b.ksize, g.cfg->books_dir,
                                j->b.name, NULL, &hooks, j->got, sizeof j->got);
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
        /* the reading position goes after the book; if it fails, a move keeps the original (it holds the progress) */
        char why[80] = "", tail[56] = "";
        bool prog_ok = true;
        if (j->progress) {
            prog_ok = prog_apply(j, remote, why, sizeof why);
            if (prog_ok) snprintf(tail, sizeof tail, ", %s", j->pmode == PM_LATER && !j->to_kindle ? "progress saved for later" : "progress carried");
            else snprintf(tail, sizeof tail, ", progress failed");
        }
        if (j->move && !prog_ok) {
            snprintf(j->note, sizeof j->note, "Copied; progress failed (%s), original kept", why);
        } else {
            if (j->move && !j->to_kindle) {
                if (delete_kindle(&j->b)) snprintf(j->note, sizeof j->note, "Moved to 3DS");
                else snprintf(j->note, sizeof j->note, "Copied; Kindle copy not deleted");
            } else if (j->move) {
                if (!upload_verified(j, remote)) snprintf(j->note, sizeof j->note, "Sent; not verified, 3DS copy kept");
                else if (delete_local(&j->b)) snprintf(j->note, sizeof j->note, "Moved to Kindle");
                else snprintf(j->note, sizeof j->note, "Sent; 3DS copy not deleted");
            }
            size_t n = strlen(j->note);
            if (tail[0] && n + strlen(tail) < sizeof j->note) memcpy(j->note + n, tail, strlen(tail) + 1);
            if (!prog_ok && why[0]) snprintf(j->note + strlen(j->note), sizeof j->note - strlen(j->note), " (%s)", why);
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
    /* the results screen starts on the first failure (or the last job): that is what needs attention */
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

    refresh(true, true); /* shows what changed */
    if (!g.status_is_error || osGetTime() >= g.status_until) set_status(summary); /* a fresh reload error wins */
    bool quit = false;
    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown();
        if (down & (KEY_A | KEY_B)) break;
        if (down & KEY_START) { quit = true; break; }
        if (g.nq > 3) { /* the results list is longer than the 3 rows on screen */
            int most = g.nq - 3;
            if ((down & KEY_DUP) && g.qtop > 0) g.qtop--;
            if ((down & KEY_DDOWN) && g.qtop < most) g.qtop++;
        }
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
    if (at_root()) return;
    char child[BB_NAME_MAX_LEN + 1];
    snprintf(child, sizeof child, "%.*s", BB_NAME_MAX_LEN, base_name(g.kdir));
    path_parent(g.kdir);
    detach_rows();
    snprintf(g.sel, sizeof g.sel, "%s", child); /* land on the folder we just left */
    g.sel_dir = true;
    g.top = 0;
    refresh(true, false);
}

/* ---- reading-progress questions ---- */

/* Opens "carry the reading progress?" when queued EPUB jobs have not been asked yet. False if none. */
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

/*
 * The answer to "carry the progress?" (also from the Move dialog). With progress, each EPUB is checked
 * first; if any cannot carry it the user is told why and asked whether to send only the books.
 */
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

/* "Only the book" runs the queue without progress for the jobs that could not carry it; cancelling asks again later. */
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

/* "Progress" button for an EPUB that is on both devices: reads both positions and lets the user pick one. */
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
        draw_busy("Reading progress", b.name);
        bb_kr_meta m;
        if (bb_kr_meta_path(b.kpath, mp, sizeof mp) == BB_OK && bb_kr_fetch(&g.api, mp, &m) == BB_OK) {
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

/* Makes the other device match: kindle_wins sets the 3DS position from the Kindle's, else the reverse. */
static void sync_apply(bool kindle_wins)
{
    char msg[120], base[BB_DIR_MAX + 8];
    if ((kindle_wins && g.sync_k < 0) || (!kindle_wins && g.sync_l < 0)) return; /* nothing to copy from */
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
    draw_busy("Writing progress", g.dbook.name);
    if (bb_kr_meta_path(g.dbook.kpath, mp, sizeof mp) != BB_OK) { set_fail("Unexpected Kindle path."); return; }
    bb_status r = bb_kr_write(&g.api, mp, g.sync_l);
    if (r == BB_OK) set_status("Kindle progress updated.");
    else set_error("Could not write the Kindle progress", r);
}

/* X and the middle button: move a book that is on one device, sync the progress of one that is on both. */
static void open_move_or_sync(void)
{
    if (can_sync(cur())) open_sync();
    else open_dialog(DLG_MOVE);
}

/* Main button: queue the selected book (if needed) and run the queue. Returns true to quit. */
static bool primary_action(void)
{
    const bb_row *r = cur();
    book b;
    if (can_copy(r) && snapshot(r, &b) && !is_queued(r)) queue_add(&b, false);
    if (pending_jobs() == 0) return false;
    if (open_copy_dialog()) return false; /* an EPUB is waiting for the "carry the progress?" answer */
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
    if (ui_in(x, y, 12, 4, 52, 24)) return true;
    if (ui_in(x, y, 68, 4, 81, 24)) { if (g.tab != TAB_KINDLE) switch_view(TAB_KINDLE, g.filter); return false; }
    if (ui_in(x, y, 149, 4, 81, 24)) { if (g.tab != TAB_3DS) switch_view(TAB_3DS, g.filter); return false; }
    if (ui_in(x, y, 234, 4, 74, 24)) { refresh(true, true); return false; }
    if (g.tab == TAB_KINDLE && ui_in(x, y, 12, 32, 28, 24)) { go_up(); return false; }
    if (g.tab == TAB_3DS && y >= 33 && y < 55) {
        for (int f = 0; f < F_COUNT; f++)
            if (x >= g.chip_x[f] && x < g.chip_x[f] + g.chip_w[f]) { switch_view(TAB_3DS, f); return false; }
        return false;
    }
    const bb_row *r = row_at(y);
    if (r && x >= LIST_X && x < LIST_X + LIST_W) {
        g.cursor = g.top + (size_t)((y - LIST_Y) / ROW_PITCH);
        if (r->dir) open_folder(r);
        else if (x >= LIST_X + LIST_W - 36) toggle_queue(r); /* the circle on the right */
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
        if (ui_in(x, y, 12, 196, 296, 30)) g.dlg = DLG_NONE;
        else if (ui_in(x, y, 12, 52, 296, 38)) sync_apply(true);
        else if (ui_in(x, y, 12, 96, 296, 38)) sync_apply(false);
        return;
    }
    if (g.dlg == DLG_NOPROG) {
        if (ui_in(x, y, 12, 196, 112, 30)) noprog_choice(false, quit);
        else if (ui_in(x, y, 132, 196, 176, 30)) noprog_choice(true, quit);
        return;
    }
    if (three_buttons()) { /* Cancel | Book only | With progress */
        if (ui_in(x, y, 12, 196, 84, 30)) g.dlg = DLG_NONE;
        else if (ui_in(x, y, 100, 196, 98, 30)) apply_choice(false, quit);
        else if (ui_in(x, y, 202, 196, 106, 30)) apply_choice(true, quit);
        return;
    }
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
    int applied = pending_apply(); /* progress kept for books 3DSlibris had not paginated yet */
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
    bb_api_wipe(&g.api);
    return quit;
}
