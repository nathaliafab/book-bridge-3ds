/* SPDX-License-Identifier: LicenseRef-TBD
 * Entry point and connect screen.
 */
#include <3ds.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "config.h"
#include "net_policy.h"
#include "platform/3ds/platform.h"
#include "secret.h"
#include "ui/browser.h"
#include "ui/busy.h"
#include "ui/scan.h"
#include "ui/ui.h"
#include "ui/updater.h"
#include "url.h"
#include "zenfm_api.h"

#define APP_DIR "sdmc:/3ds/bookbridge"
#define CONFIG_PATH APP_DIR "/config.json"
#define CONFIG_TMP APP_DIR "/config.json.tmp"
#define INTRO_MARK APP_DIR "/intro.seen"
#define DEFAULT_PORT "54321"

/* Default 3dsx stack is small; JSON parsing and path buffers need more headroom. */
u32 __stacksize__ = 256 * 1024;

static bb_config g_cfg;
static bool g_quit;
static bool g_help;
static int g_help_page; /* settings: 0 = the logo, 1 = safety notes, 2 = how to connect */
static bool g_intro;

static bool ask_trust(const char *host, const char *fingerprint, bool changed);

static void set_status(const char *msg, bool is_error)
{
    if (!msg[0]) { ui_toast_clear(); return; }
    ui_toast(msg, is_error ? UI_TOAST_ERROR : UI_TOAST_INFO, is_error ? 9000 : 5000);
}

static void set_ok(const char *msg) { ui_toast(msg, UI_TOAST_OK, 4500); }

static void go_help(bool on)
{
    if (g_help != on) ui_transition();
    g_help = on;
}

typedef struct probe_job { const char *url; char *pin, *fp, *why; size_t why_n; bb_status r; } probe_job;
static void probe_task(void *c)
{
    probe_job *j = c;
    j->r = bb_platform_probe_pin(j->url, j->pin, j->fp, j->why, j->why_n);
}
static bb_status probe_busy(char *pin, char *fp, char *why, size_t why_n)
{
    probe_job j = {g_cfg.base_url, pin, fp, why, why_n, BB_ERR_NETWORK};
    ui_busy_run("Checking the certificate...", "This can take up to 40 seconds.", probe_task, &j);
    return j.r;
}

typedef struct pair_job { const char *pw; char *token; size_t n; bb_status r; } pair_job;
static void pair_task(void *c)
{
    pair_job *j = c;
    j->r = bb_api_pair(bb_platform_http(), g_cfg.base_url, false, j->pw, "Book Bridge 3DS", 90L * 24 * 3600, j->token, j->n);
}

typedef struct health_job { bb_api *api; bb_status r; } health_job;
static void health_task(void *c)
{
    health_job *j = c;
    j->r = bb_api_health(j->api, NULL, 0);
    if (j->r == BB_OK) {
        int64_t used, total;
        j->r = bb_api_usage(j->api, &used, &total); /* needs a valid token, so this checks it too */
    }
}

enum { CFG_NONE = 0, CFG_OK = 1, CFG_UNREADABLE = -1 };

/* Older plain-text files are still read; *migrate asks the caller to re-save them sealed. */
static int load_config(bool *migrate)
{
    *migrate = false;
    FILE *f = fopen(CONFIG_PATH, "rb");
    if (!f) f = fopen(CONFIG_TMP, "rb"); /* a save was interrupted between remove() and rename() */
    if (!f) return CFG_NONE;
    char raw[BB_CONFIG_MAX_BYTES + BB_SEAL_OVERHEAD + 1], plain[BB_CONFIG_MAX_BYTES + 1];
    size_t n = fread(raw, 1, sizeof raw - 1, f);
    fclose(f);
    const char *json = raw;
    size_t jn = n;
    int result = CFG_UNREADABLE;
    bool readable = true;
    if (n >= 4 && memcmp(raw, BB_SEAL_MAGIC, 4) == 0) {
        readable = bb_platform_unseal(raw, n, plain, BB_CONFIG_MAX_BYTES, &jn) == BB_OK; /* another 3DS, or damaged */
        json = plain;
    } else {
        *migrate = true;
    }
    if (readable && bb_config_parse(json, jn, false, &g_cfg) == BB_OK) result = CFG_OK;
    else *migrate = false;
    bb_secure_zero(raw, sizeof raw);
    bb_secure_zero(plain, sizeof plain);
    return result;
}

/* Writes a temp file first so a crash cannot leave a half-written config (and lose the tokens). */
static bool save_config(void)
{
    char buf[BB_CONFIG_MAX_BYTES], sealed[BB_CONFIG_MAX_BYTES + BB_SEAL_OVERHEAD];
    if (bb_config_serialize(&g_cfg, buf, sizeof buf) != BB_OK) return false;
    size_t sn = 0;
    bool ok = bb_platform_seal(buf, strlen(buf), sealed, sizeof sealed, &sn) == BB_OK; /* never fall back to plain text */
    bb_secure_zero(buf, sizeof buf);
    ok = ok && bb_platform_mkdirs(APP_DIR) == BB_OK;
    if (ok) {
        FILE *f = fopen(CONFIG_TMP, "wb");
        ok = f && fwrite(sealed, 1, sn, f) == sn;
        if (f && fclose(f) != 0) ok = false;
    }
    if (!ok) { remove(CONFIG_TMP); return false; }
    remove(CONFIG_PATH); /* FAT: rename() does not replace an existing file */
    return rename(CONFIG_TMP, CONFIG_PATH) == 0;
}

/* Saves as soon as address and token are both usable, so a failed Connect never costs a retyped token. */
static void save_if_complete(void)
{
    if (bb_config_validate(&g_cfg, false) == BB_OK) (void)save_config();
}

static bool is_https(const char *url)
{
    return strncmp(url, "https://", 8) == 0;
}

static void host_of(const char *url, char *out, size_t n);

/* https Kindles are trusted by pinned public key, confirmed on first use. False = do not connect. */
static bool ensure_trust(void)
{
    if (!is_https(g_cfg.base_url)) { bb_platform_http_set_pin(""); return true; }
    if (g_cfg.pin[0]) { bb_platform_http_set_pin(g_cfg.pin); return true; }
    char pin[BB_PIN_LEN], fp[BB_FP_LEN], host[64], why[96];
    if (probe_busy(pin, fp, why, sizeof why) != BB_OK) {
        char msg[160];
        snprintf(msg, sizeof msg, "Could not read the Kindle's certificate: %s", why);
        set_status(msg, true);
        go_help(false);
        return false;
    }
    host_of(g_cfg.base_url, host, sizeof host);
    if (!ask_trust(host, fp, false)) { set_status("Not trusted. Nothing was sent to the Kindle.", true); return false; }
    snprintf(g_cfg.pin, sizeof g_cfg.pin, "%s", pin);
    bb_platform_http_set_pin(g_cfg.pin);
    save_if_complete();
    return true;
}

/* After a failed https request: if the Kindle now shows another key, say so and let the person decide. */
static bool offer_new_certificate(void)
{
    char pin[BB_PIN_LEN], fp[BB_FP_LEN], host[64], why[96];
    if (probe_busy(pin, fp, why, sizeof why) != BB_OK || strcmp(pin, g_cfg.pin) == 0) return false;
    host_of(g_cfg.base_url, host, sizeof host);
    if (!ask_trust(host, fp, true)) { set_status("Certificate not trusted. Connection refused.", true); return true; }
    snprintf(g_cfg.pin, sizeof g_cfg.pin, "%s", pin);
    bb_platform_http_set_pin(g_cfg.pin);
    save_if_complete();
    set_ok("New certificate trusted. Tap Connect.");
    return true;
}

static void host_of(const char *url, char *out, size_t n)
{
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    size_t i = 0;
    for (; p[i] && p[i] != ':' && p[i] != '/' && i + 1 < n; i++) out[i] = p[i];
    out[i] = '\0';
}

static bool dir_exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

/* 3DSlibris keeps books in a "books" sub-folder of its book dir; prefer it if present and unchanged. */
static void pick_books_dir(void)
{
    if (strcmp(g_cfg.books_dir, BB_DEFAULT_BOOKS_DIR) == 0 && dir_exists(BB_DEFAULT_BOOKS_DIR "/books"))
        snprintf(g_cfg.books_dir, sizeof g_cfg.books_dir, "%s", BB_DEFAULT_BOOKS_DIR "/books");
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
    set_ok("Token set. Tap Connect.");
    save_if_complete();
}

static void apply_base_url(const char *url, const char *how)
{
    if (strcmp(url, g_cfg.base_url) != 0) {
        char host[64];
        host_of(url, host, sizeof host);
        bb_config_stash_active(&g_cfg);
        snprintf(g_cfg.base_url, sizeof g_cfg.base_url, "%s", url);
        snprintf(g_cfg.name, sizeof g_cfg.name, "Kindle at %.20s", host);
    }
    set_status(how, false);
    if (g_cfg.token[0] == '\0') action_change_token();
}

static void action_edit_address(void)
{
    char typed[64];
    if (!bb_platform_keyboard("Kindle address, e.g. 192.168.0.42", "", false, typed, sizeof typed)) return;
    char url[sizeof g_cfg.base_url];
    if (!bb_net_base_url_from_text(typed, url, sizeof url)) {
        set_status("Use your Kindle's address on this network, like 192.168.0.42", true);
        return;
    }
    apply_base_url(url, "Address set.");
}

/* ZenFM shows a QR code with its address (https://<ip>:<port>); the token is not in it. */
static void action_scan_qr(void)
{
    char text[256];
    scan_result r = scan_qr(text, sizeof text);
    if (r == SCAN_NO_CAMERA) { set_status("Could not start the camera.", true); return; }
    if (r != SCAN_OK) return;
    char url[sizeof g_cfg.base_url];
    if (!bb_net_base_url_from_text(text, url, sizeof url)) {
        set_status("That QR code is not a Kindle address on your network.", true);
        return;
    }
    apply_base_url(url, "Address read from the QR code.");
}

static void action_pair(void)
{
    if (g_cfg.base_url[0] == '\0') { set_status("Enter the Kindle address first.", true); return; }
    if (!bb_platform_wifi_connected()) { set_status("Wi-Fi is off.", true); return; }
    if (!ensure_trust()) return; /* an unknown https certificate is confirmed BEFORE the password is typed */
    char pw[128], host[64], hint[128];
    host_of(g_cfg.base_url, host, sizeof host);
    if (is_https(g_cfg.base_url)) {
        snprintf(hint, sizeof hint, "ZenFM password for %.40s (sent encrypted)", host);
    } else { /* the password travels unencrypted: say where it is going before it is typed */
        snprintf(hint, sizeof hint, "ZenFM password for %.40s (sent once, unencrypted)", host);
    }
    if (!bb_platform_keyboard(hint, "", true, pw, sizeof pw)) return;
    go_help(false);
    char token[BB_TOKEN_MAX_LEN + 1];
    pair_job pj = {pw, token, sizeof token, BB_ERR_NETWORK};
    ui_busy_run("Getting a token...", "This can take up to 40 seconds.", pair_task, &pj);
    bb_status r = pj.r;
    bb_secure_zero(pw, sizeof pw);
    if (r == BB_OK) {
        snprintf(g_cfg.token, sizeof g_cfg.token, "%s", token);
        set_ok("Paired. Tap Connect.");
        save_if_complete();
    } else {
        set_status(bb_status_help(r), true);
    }
    bb_secure_zero(token, sizeof token);
}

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
    snprintf(field, BB_DIR_MAX, "%s", v);
    set_ok("Folder set. It is saved when you connect.");
}

static void action_connect(void)
{
    if (g_cfg.base_url[0] == '\0') { set_status("Enter the Kindle address first.", true); return; }
    if (g_cfg.token[0] == '\0') { set_status("Enter the API token first (tap Edit).", true); return; }
    if (!bb_platform_wifi_connected()) { set_status("Wi-Fi is off. Connect to your home network.", true); return; }
    if (!ensure_trust()) return;
    bb_api api;
    bb_status r = bb_api_init(&api, bb_platform_http(), g_cfg.base_url, g_cfg.token, false);
    if (r != BB_OK) { set_status(bb_status_str(r), true); return; }
    health_job hj = {&api, BB_ERR_NETWORK};
    ui_busy_run("Connecting to the Kindle...", "This can take up to 40 seconds.", health_task, &hj);
    r = hj.r;
    bb_api_wipe(&api);
    if (r != BB_OK) {
        if (r == BB_ERR_NETWORK && is_https(g_cfg.base_url) && offer_new_certificate()) return;
        set_status(bb_status_help(r), true);
        return;
    }
    if (!save_config()) set_status("Connected, but could not save settings.", true);
    else set_status("", false);
    ui_transition();
    if (browser_run(&g_cfg)) g_quit = true;
    else { ui_transition(); set_status("Disconnected.", false); }
}

static void dismiss_intro(void)
{
    g_intro = false;
    ui_transition();
    if (bb_platform_mkdirs(APP_DIR) != BB_OK) return;
    FILE *f = fopen(INTRO_MARK, "wb");
    if (f) fclose(f);
}

#define SEL_Y 8
#define SEL_H 52
#define TOKEN_Y 66
#define TOKEN_H 30
#define RECENT_Y0 116
#define RECENT_PITCH 26
#define RECENT_H 23
#define CONNECT_Y 172
#define CONNECT_H 34
#define FOOT_Y 210
#define FOOT_H 26
#define SCAN_Y 84
#define SCAN_H 44
#define TYPE_Y 136
#define TYPE_H 34

#define SET_Y0 8
#define SET_PITCH 29
#define SET_H 26
#define SET_ROWS 6
#define SET_CLOSE_Y 196

static bool first_run_home(void) { return g_cfg.base_url[0] == '\0'; }

static void pressed(float x, float y, float w, float h, float r)
{
    if (ui_touching(x, y, w, h)) ui_round_rect(x, y, w, h, r, ui_alpha(ui_color_ink(), 0.08f));
}

static void number_dot(float cx, float cy, float r, int n, u32 fill)
{
    ui_circle(cx, cy, r, fill);
    char num[2] = {(char)('0' + n), 0};
    ui_head_center(cx - r, 2 * r, cy, r > 11 ? 0.6f : 0.52f, ui_color_ink(), num);
}

static void numbered_card(float y, float h, int n, u32 dot, const char *text)
{
    ui_card(12, y, 376, h, ui_color_card());
    number_dot(32, y + h / 2, 11, n, dot);
    bool two = ui_text_width(0.42f, text) > 330.0f;
    ui_text_wrap(54, y + h / 2 - (two ? 12.5f : 6.5f), 330, 0.42f, ui_color_ink(), text);
}

static void top_header(const char *title)
{
    ui_select_top();
    ui_clear(ui_color_bg());
    ui_logo(12, 9, 34, false);
    ui_head(54, 22, 0.8f, ui_color_ink(), title);
}

static void text_center_fit(float cy, float scale, u32 col, const char *t, float maxw)
{
    if (ui_text_width(scale, t) <= maxw) ui_text_center_v(0, UI_TOP_W, cy, scale, col, t);
    else ui_text_fit((UI_TOP_W - maxw) / 2, cy - 15.5f * scale, scale, col, t, maxw);
}

static void wifi_pill(void)
{
    bool on = bb_platform_wifi_connected();
    const char *t = on ? "Wi-Fi" : "No Wi-Fi";
    float w = ui_pill_w(0.42f, t, 18);
    ui_pill(UI_TOP_W - 10 - w, 8, 22, 0.42f, t, on ? ui_color_sky_bg() : ui_color_danger_bg(),
            on ? ui_color_sky_deep() : ui_color_danger(), 18);
    ui_icon_wifi(UI_TOP_W - 10 - w + 7, 12, on, on ? ui_color_sky_deep() : ui_color_danger());
}

static void step_tile(float x, float y, int n, const char *l1, const char *sub)
{
    ui_card(x, y, 124, 92, ui_color_card());
    number_dot(x + 62, y + 24, 13, n, n == 1 ? ui_color_butter() : (n == 2 ? ui_color_blush() : ui_color_sky()));
    ui_head_center(x, 124, y + 56, 0.5f, ui_color_ink(), l1);
    ui_text_center_v(x, 124, y + 76, 0.36f, ui_color_muted(), sub);
}

static void draw_top_home(void)
{
    ui_select_top();
    ui_clear(ui_color_bg());
    if (first_run_home()) {
        ui_head_center(0, UI_TOP_W, 38, 1.0f, ui_color_ink(), "Let's find your Kindle");
        step_tile(8, 66, 1, "Start ZenFM", "KOReader > ZenFM");
        step_tile(138, 66, 2, "Add its address", "Scan its QR code");
        step_tile(268, 66, 3, "Tap Connect", "Send, move, delete");
        ui_text_center_v(0, UI_TOP_W, 182, 0.4f, ui_color_muted(), "Works with DRM-free books only (EPUB, PDF, MOBI)");
        ui_water(214);
    } else {
        bool ready = g_cfg.token[0] != '\0';
        ui_hero(88, 0.12f);
        ui_head_center(0, UI_TOP_W, 160, 0.9f, ui_color_ink(), ready ? "Ready to connect" : "Almost there");
        if (ready) text_center_fit(183, 0.45f, ui_color_muted(), g_cfg.name[0] ? g_cfg.name : "Kindle", 340);
        else ui_text_center_v(0, UI_TOP_W, 183, 0.45f, ui_color_muted(), "Add the API token to continue.");
        ui_water(214);
    }
    wifi_pill();
}

static void draw_top_intro(void)
{
    top_header("Before you start");
    numbered_card(48, 36, 1, ui_color_butter(), "A jailbroken Kindle with KOReader and the ZenFM plugin.");
    numbered_card(90, 36, 2, ui_color_blush(), "ZenFM running (HTTPS is its default setting).");
    numbered_card(132, 36, 3, ui_color_sky(), "Both devices on the SAME home Wi-Fi.");
    ui_card(12, 178, 376, 46, ui_color_butter_bg());
    ui_icon_alert(34, 201, 10, ui_color_butter_deep(), ui_color_butter_bg());
    ui_text_wrap(54, 188, 330, 0.42f, ui_color_ink(),
                 "Only DRM-free books work. Books bought in the Amazon store are protected and cannot be opened.");
}

static void draw_top_safety(void)
{
    static const char *const notes[4] = {
        "Use this only on your home Wi-Fi. HTTPS pins your Kindle's certificate; plain HTTP is not encrypted.",
        "The token is saved encrypted on the SD card; only this 3DS can open it. It lets this 3DS manage files on your Kindle.",
        "If you lose the card, revoke the token in ZenFM.",
        "Deleting is permanent. Nothing is deleted without confirmation."};
    top_header("Safety notes");
    for (int i = 0; i < 4; i++) {
        float y = 44.0f + (float)i * 38.0f;
        bool last = i == 3;
        ui_card(12, y, 376, 34, last ? ui_color_danger_bg() : ui_color_card());
        ui_icon_alert(32, y + 17, 9, last ? ui_color_danger() : ui_color_butter_deep(), last ? ui_color_danger_bg() : ui_color_card());
        bool two = ui_text_width(0.4f, notes[i]) > 330.0f;
        ui_text_wrap(52, y + (two ? 4.5f : 10.5f), 332, 0.4f, ui_color_ink(), notes[i]);
    }
}

static void draw_top_howto(void)
{
    static const char *const steps[4] = {
        "On the Kindle, open KOReader > ZenFM and start the server.",
        "Note the address ZenFM shows (it has a QR code). HTTPS is its default.",
        "Here: tap Scan QR to read the code, or Edit to type the address.",
        "Tap Edit next to API token, or use Get a token with the ZenFM password."};
    top_header("How to connect");
    for (int i = 0; i < 4; i++)
        numbered_card(44.0f + (float)i * 38.0f, 34, i + 1, i % 2 ? ui_color_blush() : ui_color_sky(), steps[i]);
    ui_text_center_v(0, UI_TOP_W, 206, 0.38f, ui_color_muted(), "Keys: A connect, X address, Y token, L scan QR, START exit");
}

static void draw_top_splash(void)
{
    ui_select_top();
    ui_clear(ui_color_bg());
    ui_logo(142, 30, 116, true);
    ui_head_center(0, UI_TOP_W, 128, 1.1f, ui_color_ink(), "Book Bridge");
    ui_text_center_v(0, UI_TOP_W, 156, 0.45f, ui_color_muted(), "Books from your Kindle to your 3DS, over Wi-Fi.");
    ui_water(200);
}

static void draw_top(void)
{
    if (g_help) {
        if (g_help_page == 1) draw_top_safety();
        else if (g_help_page == 2) draw_top_howto();
        else draw_top_splash();
    } else if (g_intro) {
        draw_top_intro();
    } else {
        draw_top_home();
    }
    ui_toast_draw();
}

static void chevron_edit(float right_x, float cy, u32 col)
{
    ui_icon_chevron(right_x - 4, cy, 4.5f, true, col);
}

static void draw_selector(void)
{
    char host[64] = "", port[48];
    host_of(g_cfg.base_url, host, sizeof host);
    const char *pc = strrchr(g_cfg.base_url, ':');
    snprintf(port, sizeof port, "%s - port %s", is_https(g_cfg.base_url) ? "https" : "http",
             (pc && pc[1] >= '0' && pc[1] <= '9') ? pc + 1 : DEFAULT_PORT);
    ui_card(8, SEL_Y, 304, SEL_H, ui_color_butter_bg());
    ui_kindle(20, SEL_Y + 6, 40);
    ui_text_fit(66, SEL_Y + 17 - 15.5f * 0.6f, 0.6f, ui_color_ink(), host, 178);
    ui_text_fit(66, SEL_Y + 37 - 15.5f * 0.45f, 0.45f, ui_color_muted(), port, 178);
    ui_round_rect(250, SEL_Y + 14, 54, 24, 12, ui_color_card());
    ui_head_center(250, 54, SEL_Y + 26, 0.55f, ui_color_ink(), "Edit");
    pressed(8, SEL_Y, 304, SEL_H, 10);
}

static void draw_token_row(void)
{
    bool set = g_cfg.token[0] != '\0';
    if (set) ui_card(8, TOKEN_Y, 304, TOKEN_H, ui_color_card());
    else ui_frame(8, TOKEN_Y, 304, TOKEN_H, 10, ui_color_blush_bg(), ui_color_blush());
    ui_icon_lock(24, TOKEN_Y + 14, 6, set ? ui_color_butter() : ui_color_blush());
    ui_head(40, TOKEN_Y + TOKEN_H / 2, 0.52f, ui_color_ink(), "API token");
    if (set) ui_text_right(282, TOKEN_Y + TOKEN_H / 2 - 15.5f * 0.5f, 0.5f, ui_color_muted(), "************");
    else ui_head_right(282, TOKEN_Y + TOKEN_H / 2, 0.52f, ui_color_ink(), "Add token");
    chevron_edit(304, TOKEN_Y + TOKEN_H / 2, ui_color_muted());
    pressed(8, TOKEN_Y, 304, TOKEN_H, 10);
}

static int recent_rows(const char *names[BB_MAX_RECENT], const char *urls[BB_MAX_RECENT])
{
    for (int i = 0; i < g_cfg.n_recent && i < BB_MAX_RECENT; i++) {
        names[i] = g_cfg.recent[i].name;
        urls[i] = g_cfg.recent[i].base_url;
    }
    return g_cfg.n_recent < BB_MAX_RECENT ? g_cfg.n_recent : BB_MAX_RECENT;
}

static void foot_tile(float x, float w, int kind, const char *label)
{
    float dy = ui_tile(x, FOOT_Y, w, FOOT_H, ui_color_card(), NULL);
    float cy = FOOT_Y + FOOT_H / 2 + dy, sc = ui_head_fit(0.64f, w - 42, label), tw = ui_head_width(sc, label), gx = x + (w - (tw + 28)) / 2;
    if (kind == 0) ui_icon_camera(gx + 10, cy, 9.5f, ui_color_blush());
    else if (kind == 1) ui_icon_gear(gx + 10, cy, 8.5f, ui_color_lav());
    else ui_icon_arrow_right(gx + 10, cy, 7.5f, ui_color_muted());
    ui_head(gx + 28, cy, sc, ui_color_ink(), label);
}

static void draw_bottom_home(void)
{
    if (first_run_home()) {
        ui_head_center(0, UI_BOT_W, 26, 0.8f, ui_color_ink(), "Add your Kindle");
        ui_text_center_v(0, UI_BOT_W, 54, ui_text_fit_scale(0.5f, 304, "Use ZenFM's QR code, or type the address."), ui_color_muted(), "Use ZenFM's QR code, or type the address.");
        ui_button_key(8, SCAN_Y, 304, SCAN_H, "Scan QR code", "L", 0.85f, UI_BTN_PRIMARY);
        ui_button_key(8, TYPE_Y, 304, TYPE_H, "Type the address instead", "X", 0.65f, UI_BTN_SOFT);
    } else {
        draw_selector();
        draw_token_row();
        const char *names[BB_MAX_RECENT], *urls[BB_MAX_RECENT];
        int n = recent_rows(names, urls);
        if (n > 0) ui_head(14, 108, 0.5f, ui_color_muted(), "Recent");
        for (int i = 0; i < n; i++) {
            float y = RECENT_Y0 + (float)i * RECENT_PITCH, cy = y + RECENT_H / 2.0f;
            char h[64];
            host_of(urls[i], h, sizeof h);
            ui_card(8, y, 304, RECENT_H, ui_color_card());
            ui_circle(24, cy, 5, ui_color_sky());
            float hw = ui_text_width(0.45f, h);
            if (hw > 110) hw = 110;
            ui_text_fit(304 - hw, cy - 15.5f * 0.45f, 0.45f, ui_color_muted(), h, hw);
            ui_text_fit(38, cy - 15.5f * 0.5f, 0.5f, ui_color_ink(), names[i], 304 - hw - 10 - 38);
            pressed(8, y, 304, RECENT_H, 10);
        }
        bool ready = g_cfg.token[0] != '\0';
        ui_button_key(8, CONNECT_Y, 304, CONNECT_H, "Connect", ready ? "A" : NULL, 0.85f, ready ? UI_BTN_PRIMARY : UI_BTN_OFF);
    }
    foot_tile(8, 96, 0, "Scan QR");
    foot_tile(112, 96, 1, "Settings");
    foot_tile(216, 96, 2, "Exit");
}

static void draw_bottom_intro(void)
{
    ui_logo(118, 14, 84, true);
    ui_head_center(0, UI_BOT_W, 86, 0.95f, ui_color_ink(), "Welcome");
    ui_text_wrap(24, 104, 272, 0.46f, ui_color_muted(),
                 "Next you add your Kindle's address and an API token. Tap Help to see how.");
    ui_button_key(8, 158, 304, 38, "Continue", "A", 0.8f, UI_BTN_PRIMARY);
    ui_button_key(8, 204, 304, 28, "Help", "Y", 0.6f, UI_BTN_SOFT);
}

static void settings_row(int i, const char *label, const char *value, bool alert, bool selected)
{
    float y = SET_Y0 + (float)i * SET_PITCH, cy = y + SET_H / 2.0f;
    if (selected) ui_frame(8, y, 304, SET_H, 10, ui_color_butter_bg(), ui_color_ink());
    else ui_card(8, y, 304, SET_H, ui_color_card());
    ui_head(18, cy, 0.62f, ui_color_ink(), label);
    float lw = ui_head_width(0.62f, label);
    if (value) ui_text_fit_start(18 + lw + 10, cy - 15.5f * 0.55f, 0.55f, alert ? ui_color_danger() : ui_color_muted(), value, 278 - (18 + lw + 10));
    chevron_edit(304, cy, ui_color_muted());
    pressed(8, y, 304, SET_H, 10);
}

static void draw_bottom_settings(void)
{
    const char *books = strncmp(g_cfg.books_dir, "sdmc:/", 6) == 0 ? g_cfg.books_dir + 6 : g_cfg.books_dir;
    settings_row(0, "Kindle folder", g_cfg.kindle_dir, false, false);
    settings_row(1, "3DS books", books, false, false);
    settings_row(2, "API token", g_cfg.token[0] ? "************" : "not set", !g_cfg.token[0], false);
    settings_row(3, "Token from password", NULL, false, false);
    settings_row(4, "Safety notes", NULL, false, g_help_page == 1);
    settings_row(5, "How it works", NULL, false, g_help_page == 2);
    ui_button_key(8, SET_CLOSE_Y, 304, 34, "Close", "B", 0.75f, UI_BTN_PRIMARY);
}

#define TRUST_YES_Y 112
#define TRUST_YES_H 44
#define TRUST_NO_Y 164
#define TRUST_NO_H 36

static void draw_trust(const char *host, const char *fingerprint, bool changed)
{
    ui_frame_begin();
    ui_select_top();
    ui_clear(ui_color_bg());
    u32 accent = changed ? ui_color_danger() : ui_color_ink();
    float bob = 2.0f * sinf(ui_sec() * 3.0f);
    if (changed) ui_icon_alert(200, 36 + bob, 17, ui_color_danger(), ui_color_danger_bg());
    else ui_icon_lock(200, 34 + bob, 17, ui_color_butter());
    ui_head_center(0, UI_TOP_W, 76, 0.95f, accent, changed ? "Certificate changed" : "Trust this Kindle?");
    ui_text_center_v(0, UI_TOP_W, 100, 0.45f, ui_color_muted(), host);
    ui_card(24, 114, 352, 66, changed ? ui_color_danger_bg() : ui_color_sky_bg());
    ui_text_wrap(36, 121, 328, 0.42f, ui_color_ink(),
                 changed ? "This Kindle now shows a DIFFERENT certificate than the one you trusted. That happens when "
                           "ZenFM was reset or reinstalled, but it can also mean someone is intercepting your connection."
                         : "First time over HTTPS. Book Bridge will remember this Kindle's certificate and refuse any "
                           "other one from now on.");
    ui_card(24, 188, 352, 44, ui_color_card());
    ui_text_center_v(24, 352, 199, 0.38f, ui_color_muted(), "Certificate fingerprint");
    ui_text_center_v(24, 352, 218, 0.62f, ui_color_ink(), fingerprint);
    ui_select_bottom();
    ui_clear(ui_color_bg());
    ui_head_center(0, UI_BOT_W, 30, 0.7f, ui_color_ink(), "Is this your Kindle?");
    ui_text_wrap(24, 52, 272, 0.42f, ui_color_muted(),
                 changed ? "Only continue if you just reset ZenFM or know why this changed."
                         : "Check that this is your Kindle's address before you trust it.");
    ui_button_key(8, TRUST_YES_Y, 304, TRUST_YES_H, changed ? "Trust the new certificate" : "Trust this Kindle", "A",
                  changed ? 0.6f : 0.7f, changed ? UI_BTN_DANGER : UI_BTN_PRIMARY);
    ui_button_key(8, TRUST_NO_Y, 304, TRUST_NO_H, "Cancel", "B", 0.6f, UI_BTN_QUIET);
    ui_frame_end();
}

static bool ask_trust(const char *host, const char *fingerprint, bool changed)
{
    ui_transition();
    bool answer = false;
    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown();
        if (down & KEY_A) { answer = true; break; }
        if (down & KEY_B) break;
        if (down & KEY_TOUCH) {
            touchPosition tp;
            hidTouchRead(&tp);
            if (ui_in(tp.px, tp.py, 8, TRUST_YES_Y, 304, TRUST_YES_H)) { answer = true; break; }
            if (ui_in(tp.px, tp.py, 8, TRUST_NO_Y, 304, TRUST_NO_H)) break;
        }
        draw_trust(host, fingerprint, changed);
    }
    ui_transition();
    return answer;
}

static void draw(void)
{
    ui_frame_begin();
    draw_top();
    ui_select_bottom();
    ui_clear(ui_color_bg());
    if (g_help) draw_bottom_settings();
    else if (g_intro) draw_bottom_intro();
    else draw_bottom_home();
    ui_frame_end();
}

static void tap_help(int x, int y)
{
    for (int i = 0; i < SET_ROWS; i++) {
        if (!ui_in(x, y, 8, SET_Y0 + (float)i * SET_PITCH, 304, SET_H)) continue;
        if (i == 0) action_edit_folder(true);
        else if (i == 1) action_edit_folder(false);
        else if (i == 2) action_change_token();
        else if (i == 3) action_pair();
        else { int page = i == 4 ? 1 : 2; g_help_page = g_help_page == page ? 0 : page; ui_transition(); }
        return;
    }
    if (ui_in(x, y, 8, SET_CLOSE_Y, 304, 34)) go_help(false);
}

static void tap_intro(int x, int y)
{
    if (ui_in(x, y, 8, 158, 304, 38)) dismiss_intro();
    else if (ui_in(x, y, 8, 204, 304, 28)) go_help(true);
}

static void tap_main(int x, int y)
{
    if (first_run_home()) {
        if (ui_in(x, y, 8, SCAN_Y, 304, SCAN_H)) action_scan_qr();
        else if (ui_in(x, y, 8, TYPE_Y, 304, TYPE_H)) action_edit_address();
    } else {
        if (ui_in(x, y, 8, SEL_Y, 304, SEL_H)) { action_edit_address(); return; }
        if (ui_in(x, y, 8, TOKEN_Y, 304, TOKEN_H)) { action_change_token(); return; }
        const char *names[BB_MAX_RECENT], *urls[BB_MAX_RECENT];
        int n = recent_rows(names, urls);
        for (int i = 0; i < n; i++) {
            if (!ui_in(x, y, 8, RECENT_Y0 + (float)i * RECENT_PITCH, 304, RECENT_H)) continue;
            if (bb_config_use_recent(&g_cfg, i) == BB_OK) {
                ui_transition();
                set_ok("Switched Kindle. Tap Connect.");
                save_if_complete();
            }
            return;
        }
        if (ui_in(x, y, 8, CONNECT_Y, 304, CONNECT_H)) { action_connect(); return; }
    }
    if (ui_in(x, y, 8, FOOT_Y, 96, FOOT_H)) action_scan_qr();
    else if (ui_in(x, y, 112, FOOT_Y, 96, FOOT_H)) go_help(true);
    else if (ui_in(x, y, 216, FOOT_Y, 96, FOOT_H)) g_quit = true;
}

int main(void)
{
    if (!ui_init() || !bb_platform_init()) {
        ui_exit();
        return 1;
    }
    g_quit = bb_updater_run();
    bb_config_defaults(&g_cfg);
    bool migrate = false;
    int loaded = load_config(&migrate);
    if (loaded == CFG_OK) {
        set_status("Saved settings found. Tap Connect.", false);
        if (migrate) (void)save_config();
    } else if (loaded == CFG_UNREADABLE) {
        set_status("Saved settings can't be opened here (made on another 3DS, or damaged). Add your Kindle again.", true);
    }
    pick_books_dir();
    FILE *seen = fopen(INTRO_MARK, "rb");
    g_intro = (seen == NULL);
    if (seen) fclose(seen);

    while (aptMainLoop() && !g_quit) {
        hidScanInput();
        u32 down = hidKeysDown();
        if (down & KEY_START) break;
        if (down & KEY_TOUCH) {
            touchPosition tp;
            hidTouchRead(&tp);
            if (g_help) tap_help(tp.px, tp.py);
            else if (g_intro) tap_intro(tp.px, tp.py);
            else tap_main(tp.px, tp.py);
        }
        if (down & KEY_SELECT) go_help(!g_help);
        if (g_help) {
            if (down & KEY_B) go_help(false);
            if (down & (KEY_L | KEY_R)) { g_help_page = (g_help_page + ((down & KEY_L) ? 2 : 1)) % 3; ui_transition(); }
        } else if (g_intro) {
            if (down & KEY_A) dismiss_intro();
            if (down & KEY_Y) go_help(true);
        } else {
            if (down & KEY_A) action_connect();
            if (down & KEY_X) action_edit_address();
            if (down & KEY_Y) action_change_token();
            if (down & KEY_L) action_scan_qr();
        }
        draw();
    }
    bb_exit_watchdog(); /* from here on, a hang in cleanup ends the process after 4 s */
    bb_exit_log("shutdown: begin");
    bb_secure_zero(&g_cfg, sizeof g_cfg);
    bb_platform_exit();
    bb_exit_log("shutdown: ui");
    ui_exit();
    bb_exit_log("shutdown: done");
    return 0;
}
