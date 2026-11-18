/* SPDX-License-Identifier: LicenseRef-TBD
 *
 * Entry point and connect screen. After a successful connection the library screen
 * (ui/browser.c) takes over until the user leaves it.
 * STATUS: NOT YET COMPILED ON A 3DS. Networking runs on the UI thread (see browser.c).
 */
#include <3ds.h>
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "net_policy.h"
#include "platform/3ds/platform.h"
#include "secret.h"
#include "ui/browser.h"
#include "ui/ui.h"
#include "url.h"
#include "zenfm_api.h"

#define APP_DIR "sdmc:/3ds/bookbridge"
#define CONFIG_PATH APP_DIR "/config.json"
#define CONFIG_TMP APP_DIR "/config.json.tmp"
#define DEFAULT_PORT "54321"

/* Default 3dsx stack is small; JSON parsing and path buffers need more headroom. */
u32 __stacksize__ = 256 * 1024;

static char g_status[160] = "";
static bool g_status_is_error;
static bb_config g_cfg;
static bool g_quit;
static bool g_help; /* "Help & settings" shown on the bottom screen */

static void set_status(const char *msg, bool is_error)
{
    snprintf(g_status, sizeof g_status, "%s", msg);
    g_status_is_error = is_error;
}

/* ------------------------------------------------------------------ config file */

static bool load_config(void)
{
    FILE *f = fopen(CONFIG_PATH, "rb");
    if (!f) f = fopen(CONFIG_TMP, "rb"); /* a save was interrupted between remove() and rename() */
    if (!f) return false;
    char buf[BB_CONFIG_MAX_BYTES + 1];
    size_t n = fread(buf, 1, BB_CONFIG_MAX_BYTES, f);
    fclose(f);
    bool ok = bb_config_parse(buf, n, false, &g_cfg) == BB_OK;
    bb_secure_zero(buf, sizeof buf);
    return ok;
}

/* Writes a temp file first so a crash cannot leave a half-written config (and lose the tokens). */
static bool save_config(void)
{
    char buf[BB_CONFIG_MAX_BYTES];
    if (bb_config_serialize(&g_cfg, buf, sizeof buf) != BB_OK) return false;
    bool ok = bb_platform_mkdirs(APP_DIR) == BB_OK;
    if (ok) {
        size_t n = strlen(buf);
        FILE *f = fopen(CONFIG_TMP, "wb");
        ok = f && fwrite(buf, 1, n, f) == n;
        if (f && fclose(f) != 0) ok = false;
    }
    bb_secure_zero(buf, sizeof buf);
    if (!ok) { remove(CONFIG_TMP); return false; }
    remove(CONFIG_PATH); /* FAT: rename() does not replace an existing file */
    return rename(CONFIG_TMP, CONFIG_PATH) == 0;
}

/* ------------------------------------------------------------------ actions */

/* "http://192.168.0.42:54321" -> "192.168.0.42" */
static void host_of(const char *url, char *out, size_t n)
{
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    size_t i = 0;
    for (; p[i] && p[i] != ':' && p[i] != '/' && i + 1 < n; i++) out[i] = p[i];
    out[i] = '\0';
}

static void action_change_token(void)
{
    if (g_cfg.base_url[0] == '\0') { set_status("Enter the Kindle address first.", true); return; }
    char tok[BB_TOKEN_MAX_LEN + 1];
    if (!bb_platform_keyboard("Paste your ZenFM API token", "", true, tok, sizeof tok)) return;
    if (!bb_token_is_valid(tok)) {
        set_status("That does not look like a token.", true);
        bb_secure_zero(tok, sizeof tok);
        return;
    }
    snprintf(g_cfg.token, sizeof g_cfg.token, "%s", tok);
    bb_secure_zero(tok, sizeof tok);
    set_status("Token set. Tap Connect.", false);
}

static void action_edit_address(void)
{
    char host[64];
    if (!bb_platform_keyboard("Kindle address, e.g. 192.168.0.42", "", false, host, sizeof host)) return;
    char url[sizeof g_cfg.base_url];
    if (snprintf(url, sizeof url, "http://%s:%s", host, DEFAULT_PORT) >= (int)sizeof url) {
        set_status("That address is too long.", true);
        return;
    }
    bb_net_verdict v = bb_net_check_base_url(url, false);
    if (v != BB_NET_OK) { set_status(bb_net_verdict_str(v), true); return; }
    if (strcmp(url, g_cfg.base_url) != 0) {
        bb_config_stash_active(&g_cfg); /* a different Kindle: keep the old one in "recent" */
        strcpy(g_cfg.base_url, url);    /* length checked above */
        snprintf(g_cfg.name, sizeof g_cfg.name, "Kindle at %.20s", host); /* name field is 32 bytes */
    }
    set_status("Address set.", false);
    if (g_cfg.token[0] == '\0') action_change_token(); /* a new Kindle needs its own token */
}

static void action_pair(void)
{
    if (g_cfg.base_url[0] == '\0') { set_status("Enter the Kindle address first.", true); return; }
    if (!bb_platform_wifi_connected()) { set_status("Wi-Fi is off.", true); return; }
    char pw[128];
    if (!bb_platform_keyboard("ZenFM owner password (used once, not stored)", "", true, pw, sizeof pw)) return;
    set_status("Pairing...", false);
    char token[BB_TOKEN_MAX_LEN + 1];
    bb_status r = bb_api_pair(bb_platform_http(), g_cfg.base_url, false, pw, "Book Bridge 3DS",
                              90L * 24 * 3600, token, sizeof token);
    bb_secure_zero(pw, sizeof pw);
    if (r == BB_OK) {
        snprintf(g_cfg.token, sizeof g_cfg.token, "%s", token);
        set_status("Paired. Tap Connect.", false);
    } else {
        set_status(bb_status_str(r), true);
    }
    bb_secure_zero(token, sizeof token);
}

/* Edits the Kindle folder (remote path) or the 3DS books folder (sdmc:/ path). */
static void action_edit_folder(bool kindle)
{
    char *field = kindle ? g_cfg.kindle_dir : g_cfg.books_dir;
    char v[BB_DIR_MAX];
    if (!bb_platform_keyboard(kindle ? "Kindle folder, e.g. /documents"
                                     : "3DS books folder, e.g. sdmc:/3ds/3dslibris/book",
                              field, false, v, sizeof v))
        return;
    size_t n = strlen(v);
    while (n > 1 && v[n - 1] == '/') v[--n] = '\0';
    if (!(kindle ? bb_path_is_valid(v) : bb_local_dir_is_valid(v))) {
        set_status(kindle ? "Folder must start with / (no '..')." : "Folder must start with sdmc:/ (no '..').", true);
        return;
    }
    strcpy(field, v); /* v is shorter than BB_DIR_MAX, same size as the field */
    set_status("Folder set. It is saved when you connect.", false);
}

static void action_connect(void)
{
    if (g_cfg.base_url[0] == '\0') { set_status("Enter the Kindle address first.", true); return; }
    if (g_cfg.token[0] == '\0') { set_status("Enter the API token first (Change).", true); return; }
    if (!bb_platform_wifi_connected()) { set_status("Wi-Fi is off. Connect to your home network.", true); return; }
    bb_api api;
    bb_status r = bb_api_init(&api, bb_platform_http(), g_cfg.base_url, g_cfg.token, false);
    if (r != BB_OK) { set_status(bb_status_str(r), true); return; }
    set_status("Connecting...", false);
    r = bb_api_health(&api, NULL, 0);
    if (r == BB_OK) {
        int64_t used, total;
        r = bb_api_usage(&api, &used, &total); /* needs a valid token, so this checks it too */
    }
    bb_api_wipe(&api);
    if (r != BB_OK) { set_status(bb_status_str(r), true); return; }
    if (!save_config()) set_status("Connected, but could not save settings.", true);
    else set_status("", false);
    if (browser_run(&g_cfg)) g_quit = true;
    else set_status("Disconnected.", false);
}

/* ------------------------------------------------------------------ drawing */

/* The list under "Recent connections": the active Kindle first, then the saved ones. */
typedef struct conn_row {
    const char *name;
    const char *url;
    bool active;
    int recent_idx; /* index into g_cfg.recent, -1 for the active one */
} conn_row;

static int conn_rows(conn_row out[1 + BB_MAX_RECENT])
{
    int n = 0;
    if (g_cfg.base_url[0]) out[n++] = (conn_row){g_cfg.name[0] ? g_cfg.name : "Kindle", g_cfg.base_url, true, -1};
    for (int i = 0; i < g_cfg.n_recent; i++)
        out[n++] = (conn_row){g_cfg.recent[i].name, g_cfg.recent[i].base_url, false, i};
    return n;
}

/* Three rows (active + 2 recent) must end above the Connect button: 104 + 2*28 + 25 = 185 < 190. */
#define ROW_Y0 104
#define ROW_PITCH 28
#define ROW_H 25
#define CONNECT_Y 190
#define CONNECT_H 26
#define FOOT_Y 220
#define FOOT_H 18

static void draw_kindle(float x, float y)
{
    ui_round_rect(x, y, 56, 84, 7, ui_color_dark());
    ui_rect(x + 6, y + 6, 44, 72, ui_rgb(0xF3, 0xEE, 0xE4));
    for (int i = 0; i < 8; i++)
        ui_rect(x + 10, y + 12 + (float)i * 8, (i % 3 == 1) ? 22.0f : 34.0f, 3, ui_rgb(0xBD, 0xB3, 0x9E));
}

static void draw_3ds(float x, float y)
{
    u32 shell = ui_rgb(0xBF, 0xE8, 0xD8), screen = ui_rgb(0x14, 0x3D, 0x36);
    ui_round_rect(x, y, 124, 48, 8, shell);
    ui_round_rect(x + 10, y + 6, 104, 36, 4, ui_color_dark());
    ui_rect(x + 18, y + 9, 88, 30, screen);
    for (int i = 0; i < 4; i++)
        ui_rect(x + 24, y + 13 + (float)i * 6, (i == 0) ? 30.0f : 60.0f, 3, ui_rgb(0x6F, 0xCF, 0xB0));
    ui_round_rect(x, y + 52, 124, 42, 8, shell);
    ui_rect(x + 36, y + 56, 52, 32, ui_color_dark());
    ui_rect(x + 38, y + 58, 48, 28, ui_color_card());
    ui_rect(x + 41, y + 62, 42, 5, ui_color_line());
    ui_rect(x + 41, y + 70, 42, 5, ui_color_line());
    ui_rect(x + 41, y + 78, 42, 5, ui_color_primary());
}

static void step_card(float x, int n, const char *l1, const char *l2, const char *sub)
{
    ui_card(x, 168, 124, 52, ui_color_card(), ui_color_line());
    ui_circle(x + 18, 194, 11, ui_color_primary());
    char num[2] = {(char)('0' + n), 0};
    ui_text_center(x + 7, 22, 184, 0.5f, ui_color_card(), num);
    ui_text(x + 36, 172, 0.4f, ui_color_ink(), l1);
    if (l2) ui_text(x + 36, 184, 0.4f, ui_color_ink(), l2);
    ui_text(x + 36, l2 ? 198 : 190, 0.34f, ui_color_muted(), sub);
}

static void draw_top(void)
{
    ui_select_top();
    ui_clear(ui_color_bg());
    ui_rect(0, 0, UI_TOP_W, 32, ui_color_primary());
    ui_text(14, 4, 0.7f, ui_color_card(), "Book Bridge");
    bool wifi = bb_platform_wifi_connected();
    ui_round_rect(282, 5, 112, 22, 11, ui_color_tint());
    ui_icon_wifi(292, 11, wifi ? ui_color_primary() : ui_color_muted());
    ui_text(312, 8, 0.4f, ui_color_primary(), wifi ? "Wi-Fi connected" : "No Wi-Fi");

    draw_kindle(64, 46);
    ui_text_center(54, 76, 134, 0.5f, ui_color_ink(), "Kindle");
    ui_line(150, 88, 186, 88, 3, ui_color_primary()); /* books go both ways */
    ui_line(186, 88, 180, 83, 3, ui_color_primary());
    ui_line(186, 88, 180, 93, 3, ui_color_primary());
    ui_line(214, 108, 178, 108, 3, ui_color_primary());
    ui_line(178, 108, 184, 103, 3, ui_color_primary());
    ui_line(178, 108, 184, 113, 3, ui_color_primary());
    ui_icon_wifi(173, 62, ui_color_primary());
    draw_3ds(236, 42);
    ui_text_center(236, 124, 134, 0.5f, ui_color_ink(), "3DS");

    if (g_status[0]) ui_text_center(0, UI_TOP_W, 148, 0.45f, g_status_is_error ? ui_color_danger() : ui_color_primary(), g_status);
    step_card(8, 1, "Start the server on", "your Kindle", "KOReader > File browser > ZenFM");
    step_card(138, 2, "Enter its address", "and API token", "Turn on ZenFM's HTTP mode first");
    step_card(268, 3, "Tap Connect", NULL, "Browse, send, move, delete");
    ui_text_center(0, UI_TOP_W, 226, 0.4f, ui_color_muted(), "Works with DRM-free books only (EPUB, PDF, MOBI)");
}

static void draw_bottom_main(void)
{
    char host[64] = "";
    host_of(g_cfg.base_url, host, sizeof host);
    ui_text(14, 4, 0.45f, ui_color_muted(), "Kindle address");
    ui_card(12, 22, 224, 32, ui_color_card(), ui_color_primary());
    ui_text(24, 27, 0.65f, ui_color_ink(), host[0] ? host : "(not set)");
    ui_text_right(226, 32, 0.42f, ui_color_muted(), "port " DEFAULT_PORT);
    ui_card(242, 22, 66, 32, ui_color_tint(), ui_color_primary());
    ui_text_center(242, 66, 30, 0.5f, ui_color_primary(), "Edit");

    ui_card(12, 60, 296, 26, ui_color_card(), ui_color_line());
    ui_text(22, 65, 0.5f, ui_color_ink(), g_cfg.token[0] ? "API token  ************" : "API token  (not set)");
    ui_text_right(298, 65, 0.5f, ui_color_primary(), "Change >");

    ui_text(14, 92, 0.45f, ui_color_muted(), "Recent connections");
    conn_row rows[1 + BB_MAX_RECENT];
    int n = conn_rows(rows);
    for (int i = 0; i < n; i++) {
        float y = ROW_Y0 + (float)i * ROW_PITCH;
        ui_card(12, y, 296, ROW_H, rows[i].active ? ui_color_tint() : ui_color_card(),
                rows[i].active ? ui_color_primary() : ui_color_line());
        ui_circle(30, y + 12, 8, rows[i].active ? ui_color_primary() : ui_color_muted());
        ui_circle(30, y + 12, 6, rows[i].active ? ui_color_primary() : ui_color_card());
        if (rows[i].active) ui_icon_check(30, y + 12, 4, ui_color_card());
        char nm[BB_NAME_LEN + 4], h[64];
        snprintf(nm, sizeof nm, "%s", rows[i].name);
        host_of(rows[i].url, h, sizeof h);
        ui_text(46, y + 4, 0.5f, ui_color_ink(), nm);
        ui_text_right(298, y + 6, 0.42f, ui_color_muted(), h);
    }
    if (n == 0) ui_text(14, 118, 0.45f, ui_color_muted(), "No Kindle yet: tap Edit to add one.");

    ui_button(12, CONNECT_Y, 296, CONNECT_H, "Connect", 0.65f, UI_BTN_PRIMARY);
    ui_button(12, FOOT_Y, 84, FOOT_H, "Help", 0.42f, UI_BTN_OUTLINE);
    ui_button(224, FOOT_Y, 84, FOOT_H, "Exit", 0.42f, UI_BTN_OUTLINE);
}

static void draw_bottom_help(void)
{
    ui_text(14, 6, 0.6f, ui_color_ink(), "Help & settings");
    ui_text(14, 30, 0.42f, ui_color_muted(), "Kindle folder shown first");
    ui_card(12, 44, 296, 24, ui_color_card(), ui_color_line());
    ui_text(22, 48, 0.45f, ui_color_ink(), g_cfg.kindle_dir);
    ui_text_right(298, 48, 0.45f, ui_color_primary(), "Edit >");
    ui_text(14, 74, 0.42f, ui_color_muted(), "3DS books folder (where 3DSlibris looks)");
    ui_card(12, 88, 296, 24, ui_color_card(), ui_color_line());
    ui_text(22, 92, 0.42f, ui_color_ink(), g_cfg.books_dir);
    ui_text_right(298, 92, 0.45f, ui_color_primary(), "Edit >");
    ui_button(12, 122, 296, 26, "Get a token by pairing with the ZenFM password", 0.4f, UI_BTN_OUTLINE);
    ui_text(14, 156, 0.38f, ui_color_muted(), "Buttons: A connect, X address, Y token, SELECT help, START exit.");
    ui_text(14, 170, 0.38f, ui_color_muted(), "Books are verified (size + SHA-256) before they appear.");
    ui_button(12, 200, 296, 30, "Close", 0.6f, UI_BTN_PRIMARY);
}

static void draw(void)
{
    ui_frame_begin();
    draw_top();
    ui_select_bottom();
    ui_clear(ui_color_bg());
    if (g_help) draw_bottom_help();
    else draw_bottom_main();
    ui_frame_end();
}

/* ------------------------------------------------------------------ touch */

static void tap_help(int x, int y)
{
    if (ui_in(x, y, 12, 44, 296, 24)) action_edit_folder(true);
    else if (ui_in(x, y, 12, 88, 296, 24)) action_edit_folder(false);
    else if (ui_in(x, y, 12, 122, 296, 26)) action_pair();
    else if (ui_in(x, y, 12, 200, 296, 30)) g_help = false;
}

static void tap_main(int x, int y)
{
    if (ui_in(x, y, 242, 22, 66, 32) || ui_in(x, y, 12, 22, 224, 32)) { action_edit_address(); return; }
    if (ui_in(x, y, 12, 60, 296, 26)) { action_change_token(); return; }
    conn_row rows[1 + BB_MAX_RECENT];
    int n = conn_rows(rows);
    for (int i = 0; i < n; i++) {
        if (!ui_in(x, y, 12, ROW_Y0 + (float)i * ROW_PITCH, 296, ROW_H)) continue;
        if (!rows[i].active && bb_config_use_recent(&g_cfg, rows[i].recent_idx) == BB_OK)
            set_status("Switched Kindle. Tap Connect.", false);
        return;
    }
    if (ui_in(x, y, 12, CONNECT_Y, 296, CONNECT_H)) action_connect();
    else if (ui_in(x, y, 12, FOOT_Y, 84, FOOT_H)) g_help = true;
    else if (ui_in(x, y, 224, FOOT_Y, 84, FOOT_H)) g_quit = true;
}

int main(void)
{
    if (!ui_init() || !bb_platform_init()) {
        ui_exit();
        return 1;
    }
    bb_config_defaults(&g_cfg);
    if (load_config()) set_status("Saved settings found. Tap Connect.", false);

    while (aptMainLoop() && !g_quit) {
        hidScanInput();
        u32 down = hidKeysDown();
        if (down & KEY_START) break;
        if (down & KEY_TOUCH) {
            touchPosition tp;
            hidTouchRead(&tp);
            if (g_help) tap_help(tp.px, tp.py);
            else tap_main(tp.px, tp.py);
        }
        if (down & KEY_SELECT) g_help = !g_help;
        if (!g_help) {
            if (down & KEY_A) action_connect();
            if (down & KEY_X) action_edit_address();
            if (down & KEY_Y) action_change_token();
        }
        draw();
    }
    bb_secure_zero(&g_cfg, sizeof g_cfg);
    bb_platform_exit();
    ui_exit();
    return 0;
}
