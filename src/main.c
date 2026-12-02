/* SPDX-License-Identifier: LicenseRef-TBD
 *
 * Entry point and connect screen. After a successful connection the library screen
 * (ui/browser.c) takes over until the user leaves it.
 */
#include <3ds.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "config.h"
#include "net_policy.h"
#include "platform/3ds/platform.h"
#include "secret.h"
#include "ui/browser.h"
#include "ui/scan.h"
#include "ui/ui.h"
#include "url.h"
#include "zenfm_api.h"

#define APP_DIR "sdmc:/3ds/bookbridge"
#define CONFIG_PATH APP_DIR "/config.json"
#define CONFIG_TMP APP_DIR "/config.json.tmp"
#define INTRO_MARK APP_DIR "/intro.seen" /* exists once the first-run screen was dismissed */
#define DEFAULT_PORT "54321"

/* Default 3dsx stack is small; JSON parsing and path buffers need more headroom. */
u32 __stacksize__ = 256 * 1024;

static char g_status[160] = "";
static bool g_status_is_error;
static bb_config g_cfg;
static bool g_quit;
static bool g_help;
static bool g_help_safety;
static bool g_intro; /* the first-run "Before you start" screen */

static void draw(void);
static bool ask_trust(const char *host, const char *fingerprint, bool changed);
static void busy(const char *what);

static void set_status(const char *msg, bool is_error)
{
    snprintf(g_status, sizeof g_status, "%s", msg);
    g_status_is_error = is_error;
}

/* ------------------------------------------------------------------ config file */

enum { CFG_NONE = 0, CFG_OK = 1, CFG_UNREADABLE = -1 };

/*
 * The file is sealed (see platform.h). A plain-text one from an older version is still read, and
 * *migrate tells the caller to save it again, sealed.
 */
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

/* ------------------------------------------------------------------ https trust */

static bool is_https(const char *url)
{
    return strncmp(url, "https://", 8) == 0;
}

static void host_of(const char *url, char *out, size_t n);

/*
 * A Kindle on https is trusted by its public key. The first time we see it the person confirms it; later
 * connections must present the same key. Hands the pin to the transport either way. False = do not connect.
 */
static bool ensure_trust(void)
{
    if (!is_https(g_cfg.base_url)) { bb_platform_http_set_pin(""); return true; }
    if (g_cfg.pin[0]) { bb_platform_http_set_pin(g_cfg.pin); return true; }
    busy("Checking the Kindle's certificate...");
    char pin[BB_PIN_LEN], fp[BB_FP_LEN], host[64], why[96];
    if (bb_platform_probe_pin(g_cfg.base_url, pin, fp, why, sizeof why) != BB_OK) {
        char msg[160];
        snprintf(msg, sizeof msg, "Could not read the Kindle's certificate: %s", why);
        set_status(msg, true);
        g_help = false; /* the status line lives on the main page */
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
    if (bb_platform_probe_pin(g_cfg.base_url, pin, fp, why, sizeof why) != BB_OK || strcmp(pin, g_cfg.pin) == 0) return false;
    host_of(g_cfg.base_url, host, sizeof host);
    if (!ask_trust(host, fp, true)) { set_status("Certificate not trusted. Connection refused.", true); return true; }
    snprintf(g_cfg.pin, sizeof g_cfg.pin, "%s", pin);
    bb_platform_http_set_pin(g_cfg.pin);
    save_if_complete();
    set_status("New certificate trusted. Tap Connect.", false);
    return true;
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

static bool dir_exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

/*
 * 3DSlibris reads sdmc:/3ds/3dslibris/book/, and its library keeps books in a "books" sub-folder
 * (its own files sit next to it). If that sub-folder exists and the folder was never changed, use it.
 */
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
    set_status("Token set. Tap Connect.", false);
    save_if_complete();
}

/* Makes url the active Kindle. A different address keeps the old Kindle under "recent". */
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
    if (g_cfg.token[0] == '\0') action_change_token(); /* a new Kindle needs its own token */
}

static void action_edit_address(void)
{
    char typed[64];
    if (!bb_platform_keyboard("Kindle address, e.g. 192.168.0.42", "", false, typed, sizeof typed)) return;
    char url[sizeof g_cfg.base_url];
    if (!bb_net_base_url_from_text(typed, url, sizeof url)) { /* https unless "http://" is typed */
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
    busy("Getting a token from the Kindle...");
    g_help = false; /* the result is shown on the main page */
    char token[BB_TOKEN_MAX_LEN + 1];
    bb_status r = bb_api_pair(bb_platform_http(), g_cfg.base_url, false, pw, "Book Bridge 3DS",
                              90L * 24 * 3600, token, sizeof token);
    bb_secure_zero(pw, sizeof pw);
    if (r == BB_OK) {
        snprintf(g_cfg.token, sizeof g_cfg.token, "%s", token);
        set_status("Paired. Tap Connect.", false);
        save_if_complete();
    } else {
        set_status(bb_status_help(r), true);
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
    snprintf(field, BB_DIR_MAX, "%s", v);
    set_status("Folder set. It is saved when you connect.", false);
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
    busy("Connecting to the Kindle...");
    r = bb_api_health(&api, NULL, 0);
    if (r == BB_OK) {
        int64_t used, total;
        r = bb_api_usage(&api, &used, &total); /* needs a valid token, so this checks it too */
    }
    bb_api_wipe(&api);
    if (r != BB_OK) {
        if (r == BB_ERR_NETWORK && is_https(g_cfg.base_url) && offer_new_certificate()) return;
        set_status(bb_status_help(r), true);
        return;
    }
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

/* Three rows (active + 2 recent) must end above the Connect button: 104 + 2*26 + 23 = 179 < 184. */
#define ROW_Y0 104
#define ROW_PITCH 26
#define ROW_H 23
#define CONNECT_Y 184
#define CONNECT_H 24
#define FOOT_Y 212
#define FOOT_H 24
#define STEP_Y 164 /* top screen: the three step cards */

/* An e-reader like a Kindle Voyage: dark bezel, a page with a heading and text, a bookmark ribbon. */
static void draw_kindle(float x, float y)
{
    u32 body = ui_rgb(0x1B, 0x25, 0x24), page = ui_rgb(0xF7, 0xF4, 0xEA);
    u32 ink = ui_rgb(0x33, 0x38, 0x36), soft = ui_rgb(0xB9, 0xB2, 0x9E);
    ui_round_rect(x + 4, y + 4, 64, 94, 9, ui_rgb(0xCF, 0xD8, 0xD5)); /* soft shadow */
    ui_round_rect(x, y, 64, 94, 9, body);
    ui_rect(x + 6, y + 7, 52, 68, page);
    ui_rect(x + 20, y + 13, 24, 3, ink); /* chapter heading */
    for (int i = 0; i < 8; i++)
        ui_rect(x + 11, y + 23 + (float)i * 6.0f, (i == 7) ? 22.0f : 42.0f, 2, soft);
    ui_rect(x + 46, y + 7, 7, 13, ui_color_primary()); /* bookmark */
    ui_rect(x + 46, y + 18, 3, 3, page);
    ui_rect(x + 50, y + 18, 3, 3, page);
    ui_rect(x + 2, y + 32, 2, 20, ui_rgb(0x55, 0x5E, 0x5C)); /* page-turn bars */
    ui_rect(x + 60, y + 32, 2, 20, ui_rgb(0x55, 0x5E, 0x5C));
}

/* A New 3DS XL clamshell: dark top shell, red bottom shell, screens, D-pad and buttons. */
static void draw_3ds(float x, float y)
{
    u32 dark = ui_rgb(0x33, 0x4A, 0x4D), dark2 = ui_rgb(0x2A, 0x3B, 0x3E);
    u32 glass = ui_rgb(0xC6, 0xDE, 0xE4), red = ui_rgb(0xF0, 0x4A, 0x4E), red2 = ui_rgb(0xD9, 0x2F, 0x48);
    ui_round_rect(x + 4, y + 4, 120, 93, 8, ui_rgb(0xCF, 0xD8, 0xD5)); /* soft shadow */
    ui_round_rect(x, y, 120, 46, 8, dark);
    ui_rect(x + 28, y + 4, 64, 38, ui_rgb(0x14, 0x1E, 0x20));
    ui_rect(x + 30, y + 6, 60, 34, glass);
    for (int i = 0; i < 2; i++) { /* speaker dots */
        ui_circle(x + 13, y + 15 + (float)i * 12, 3, glass);
        ui_circle(x + 107, y + 15 + (float)i * 12, 3, glass);
    }
    ui_rect(x + 4, y + 46, 112, 3, dark2); /* hinge */
    ui_round_rect(x, y + 49, 120, 44, 8, red);
    ui_rect(x + 34, y + 53, 52, 36, red2);
    ui_rect(x + 36, y + 55, 48, 32, glass);
    ui_rect(x + 9, y + 68, 22, 7, dark); /* D-pad */
    ui_rect(x + 16.5f, y + 61, 7, 21, dark);
    ui_circle(x + 100, y + 64, 3.5f, dark); /* face buttons */
    ui_circle(x + 108, y + 71, 3.5f, dark);
    ui_circle(x + 100, y + 78, 3.5f, dark);
    ui_circle(x + 92, y + 71, 3.5f, dark);
}

/* Three lines of text, vertically centred in the card: l2 may be NULL. Text is cut to fit the card. */
static void step_card(float x, int n, const char *l1, const char *l2, const char *sub)
{
    const float cy = STEP_Y + 26, tx = x + 34, tw = 124 - 34 - 6;
    ui_card(x, STEP_Y, 124, 52, ui_color_card(), ui_color_line());
    ui_circle(x + 17, cy, 10, ui_color_primary());
    char num[2] = {(char)('0' + n), 0};
    ui_text_center_v(x + 7, 20, cy, 0.5f, ui_color_card(), num);
    float y = l2 ? STEP_Y + 8 : STEP_Y + 14; /* the block is 38 px high with l2, 26 px without */
    ui_text_fit(tx, y, 0.4f, ui_color_ink(), l1, tw);
    y += 12;
    if (l2) {
        ui_text_fit(tx, y, 0.4f, ui_color_ink(), l2, tw);
        y += 12;
    }
    ui_text_fit(tx, y + 2, 0.36f, ui_color_muted(), sub, tw);
}

/* A card with the number in a circle and wrapped text. */
static void numbered_card(float y, float h, int n, u32 color, const char *text)
{
    ui_card(12, y, 376, h, ui_color_card(), ui_color_line());
    ui_circle(32, y + h / 2, 10, color);
    char num[2] = {(char)('0' + n), 0};
    ui_text_center_v(22, 20, y + h / 2, 0.5f, ui_color_card(), num);
    bool two = ui_text_width(0.42f, text) > 330.0f;
    ui_text_wrap(52, y + h / 2 - (two ? 12.5f : 6.5f), 330, 0.42f, ui_color_ink(), text);
}

/* "Edit >" link, right-aligned at right_x. */
static void edit_link(float right_x, float cy)
{
    ui_icon_chevron(right_x - 3, cy, 4, true, ui_color_primary());
    ui_text_right(right_x - 10, cy - 7.75f, 0.5f, ui_color_primary(), "Edit");
}

/* ---- first-run screen and safety notes ---- */

static void top_header(const char *title)
{
    ui_select_top();
    ui_clear(ui_color_bg());
    ui_rect(0, 0, UI_TOP_W, 32, ui_color_primary());
    ui_logo(14, 8, 32, ui_color_card(), ui_color_tint());
    ui_text_vcenter(56, 16, 0.7f, ui_color_card(), title);
}

/* Shown while a network call blocks the app (up to ~40 s): both screens, on any page. */
static void busy(const char *what)
{
    ui_frame_begin();
    top_header("Please wait");
    ui_text_center(0, UI_TOP_W, 100, 0.6f, ui_color_ink(), what);
    ui_text_center(0, UI_TOP_W, 130, 0.42f, ui_color_muted(), "This can take up to 40 seconds.");
    ui_select_bottom();
    ui_clear(ui_color_bg());
    ui_text_center(0, UI_BOT_W, 110, 0.5f, ui_color_muted(), "Working...");
    ui_frame_end();
}

/* Both screens ask one question. A (or the big button) = yes, B (or Cancel) = no. */
static bool ask_trust(const char *host, const char *fingerprint, bool changed)
{
    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown();
        if (down & KEY_A) return true;
        if (down & KEY_B) return false;
        if (down & KEY_TOUCH) {
            touchPosition tp;
            hidTouchRead(&tp);
            if (ui_in(tp.px, tp.py, 12, 150, 296, 36)) return true;
            if (ui_in(tp.px, tp.py, 12, 196, 296, 30)) return false;
        }
        ui_frame_begin();
        top_header(changed ? "Certificate changed" : "Trust this Kindle?");
        ui_text(14, 42, 0.6f, ui_color_ink(), host);
        ui_text_wrap(14, 70, 372, 0.45f, changed ? ui_color_danger() : ui_color_ink(),
                     changed ? "This Kindle now shows a DIFFERENT certificate than the one you trusted. That happens when "
                               "ZenFM was reset or reinstalled, but it can also mean someone is intercepting your connection."
                             : "First time over HTTPS. Book Bridge will remember this Kindle's certificate and refuse any "
                               "other one from now on.");
        ui_text(14, 150, 0.42f, ui_color_muted(), "Certificate fingerprint");
        ui_text(14, 166, 0.65f, ui_color_ink(), fingerprint);
        ui_text_center(0, UI_TOP_W, 214, 0.4f, ui_color_muted(), "Trust it only on your home Wi-Fi.");
        ui_select_bottom();
        ui_clear(ui_color_bg());
        ui_text_wrap(14, 16, 292, 0.45f, ui_color_muted(),
                     changed ? "Only continue if you just reset ZenFM or know why this changed."
                             : "Check that this is your Kindle's address before you trust it.");
        ui_button(12, 150, 296, 36, changed ? "A: Trust the new certificate" : "A: Trust this Kindle", 0.55f,
                  changed ? UI_BTN_DANGER : UI_BTN_PRIMARY);
        ui_button(12, 196, 296, 30, "B: Cancel", 0.55f, UI_BTN_OUTLINE);
        ui_frame_end();
    }
    return false;
}

static void draw_top_intro(void)
{
    top_header("Before you start");
    ui_text(14, 40, 0.5f, ui_color_ink(), "Book Bridge moves books between a Kindle and this 3DS.");
    ui_text(14, 62, 0.45f, ui_color_muted(), "You need:");
    numbered_card(80, 30, 1, ui_color_primary(), "A jailbroken Kindle with KOReader and the ZenFM plugin.");
    numbered_card(114, 30, 2, ui_color_primary(), "ZenFM running (HTTPS is its default setting).");
    numbered_card(148, 30, 3, ui_color_primary(), "Both devices on the SAME home Wi-Fi.");
    ui_card(12, 186, 376, 44, ui_color_card(), ui_color_line());
    ui_icon_alert(32, 208, 10, ui_color_warn());
    ui_text_wrap(52, 195, 330, 0.42f, ui_color_ink(),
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
        float y = 42.0f + (float)i * 45.0f;
        ui_card(12, y, 376, 40, ui_color_card(), ui_color_line());
        ui_icon_alert(32, y + 20, 10, i == 3 ? ui_color_danger() : ui_color_warn());
        bool two = ui_text_width(0.42f, notes[i]) > 330.0f;
        ui_text_wrap(52, y + (two ? 7.5f : 13.5f), 330, 0.42f, ui_color_ink(), notes[i]);
    }
}

/* Help page 1: how to connect, then the keys. */
static void draw_top_howto(void)
{
    static const char *const steps[4] = {
        "On the Kindle, open KOReader > ZenFM and start the server.",
        "Note the address ZenFM shows (it has a QR code). HTTPS is its default.",
        "Here: tap Scan QR to read the code, or Edit to type the address.",
        "Tap Edit next to API token, or use Get a token with the ZenFM password."};
    top_header("How to connect");
    for (int i = 0; i < 4; i++) numbered_card(40.0f + (float)i * 42.0f, 38, i + 1, ui_color_primary(), steps[i]);
    ui_text_center(0, UI_TOP_W, 212, 0.4f, ui_color_muted(), "Keys: A connect, X address, Y token, L scan QR, START exit");
    ui_text_center(0, UI_TOP_W, 226, 0.4f, ui_color_muted(), "Books are verified (size + SHA-256) before they appear.");
}

static void draw_bottom_intro(void)
{
    ui_text(14, 6, 0.6f, ui_color_ink(), "Welcome");
    ui_text_wrap(14, 40, 292, 0.45f, ui_color_muted(),
                 "Next you add your Kindle's address and an API token. Tap Help to see how.");
    ui_button(12, 120, 296, 40, "A: Continue", 0.65f, UI_BTN_PRIMARY);
    ui_button(12, 172, 296, 30, "Y: Help", 0.55f, UI_BTN_OUTLINE);
}

static void dismiss_intro(void)
{
    g_intro = false;
    if (bb_platform_mkdirs(APP_DIR) != BB_OK) return;
    FILE *f = fopen(INTRO_MARK, "wb");
    if (f) fclose(f);
}

/* A 3 px arrow along y with a round head at x1; points right when x1 > x0. */
static void arrow_h(float x0, float x1, float y)
{
    float d = x1 > x0 ? 1.0f : -1.0f;
    u32 c = ui_color_primary();
    ui_line(x0, y, x1, y, 3, c);
    ui_line(x1, y, x1 - d * 6, y - 5, 3, c);
    ui_line(x1, y, x1 - d * 6, y + 5, 3, c);
    ui_circle(x1, y, 1.5f, c);
}

static void draw_top(void)
{
    if (g_help) {
        if (g_help_safety) draw_top_safety();
        else draw_top_howto();
        return;
    }
    if (g_intro) { draw_top_intro(); return; }
    top_header("Book Bridge");
    bool wifi = bb_platform_wifi_connected();
    const char *wl = wifi ? "Wi-Fi connected" : "No Wi-Fi";
    float pw = ui_pill_w(0.4f, wl, 18);
    ui_pill(388 - pw, 5, 22, 0.4f, wl, ui_color_tint(), ui_color_primary(), 18);
    ui_icon_wifi(388 - pw + 8, 11, wifi, wifi ? ui_color_primary() : ui_color_muted());

    draw_kindle(70, 38);
    draw_3ds(240, 38);
    /* books go both ways: the pair is centred between the devices (x 134..240) and on their middle (y 85) */
    ui_icon_wifi(180, 63, true, ui_color_primary());
    arrow_h(169, 205, 85);
    arrow_h(205, 169, 103);
    if (g_status[0]) { /* two lines between the pictures and the step cards; it replaces the labels */
        char st[152];
        snprintf(st, sizeof st, "%s", g_status);
        ui_text_wrap(14, 139, 372, 0.38f, g_status_is_error ? ui_color_danger() : ui_color_primary(), st);
    } else {
        ui_text_center(54, 96, 136, 0.5f, ui_color_ink(), "Kindle");
        ui_text_center(240, 120, 136, 0.5f, ui_color_ink(), "3DS");
    }
    step_card(8, 1, "Start ZenFM on", "your Kindle", "KOReader > ZenFM");
    step_card(138, 2, "Add its address", "and token", "Use its QR code");
    step_card(268, 3, "Tap Connect", NULL, "Send, move, delete");
    ui_text_center(0, UI_TOP_W, 222, 0.4f, ui_color_muted(), "Works with DRM-free books only (EPUB, PDF, MOBI)");
}

static void draw_bottom_main(void)
{
    char host[64] = "", port[32];
    host_of(g_cfg.base_url, host, sizeof host);
    const char *pc = g_cfg.base_url[0] ? strrchr(g_cfg.base_url, ':') : NULL;
    snprintf(port, sizeof port, "%s port %s", is_https(g_cfg.base_url) ? "https" : "http",
             (pc && pc[1] >= '0' && pc[1] <= '9') ? pc + 1 : DEFAULT_PORT);
    float port_w = ui_text_width(0.42f, port);
    ui_text(14, 4, 0.45f, ui_color_muted(), "Kindle address");
    ui_card(12, 22, 224, 32, ui_color_card(), ui_color_primary());
    if (host[0]) ui_text_fit(24, 38 - 15.5f * 0.65f, 0.65f, ui_color_ink(), host, 226 - port_w - 10 - 24);
    else ui_text(24, 38 - 15.5f * 0.65f, 0.65f, ui_color_warn(), "(not set)");
    ui_text_right(226, 38 - 15.5f * 0.42f, 0.42f, ui_color_muted(), port);
    ui_card(242, 22, 66, 32, ui_color_tint(), ui_color_primary());
    ui_text_center_v(242, 66, 38, 0.5f, ui_color_primary(), "Edit");

    ui_card(12, 60, 296, 26, ui_color_card(), ui_color_line());
    ui_text_vcenter(22, 73, 0.5f, g_cfg.token[0] ? ui_color_ink() : ui_color_warn(),
                    g_cfg.token[0] ? "API token  ************" : "API token  (not set)");
    edit_link(298, 73);

    ui_text(14, 88, 0.42f, ui_color_muted(), "Recent connections");
    conn_row rows[1 + BB_MAX_RECENT];
    int n = conn_rows(rows);
    for (int i = 0; i < n; i++) {
        float y = ROW_Y0 + (float)i * ROW_PITCH, cy = y + ROW_H / 2.0f;
        bool on = rows[i].active;
        ui_card(12, y, 296, ROW_H, on ? ui_color_tint() : ui_color_card(), on ? ui_color_primary() : ui_color_line());
        ui_circle(30, cy, 7, on ? ui_color_primary() : ui_color_muted());
        ui_circle(30, cy, 5, on ? ui_color_primary() : ui_color_card());
        if (on) ui_icon_check(30, cy, 3.5f, ui_color_card());
        char h[64];
        host_of(rows[i].url, h, sizeof h);
        float hw = ui_text_width(0.42f, h);
        if (hw > 120) hw = 120;
        ui_text_fit(298 - hw, cy - 15.5f * 0.42f, 0.42f, ui_color_muted(), h, hw);
        ui_text_fit(46, cy - 15.5f * 0.5f, 0.5f, ui_color_ink(), rows[i].name, 298 - hw - 8 - 46);
    }
    if (n == 0) ui_text(14, 110, 0.45f, ui_color_muted(), "No Kindle yet: tap Scan QR or Edit.");

    bool ready = g_cfg.base_url[0] && g_cfg.token[0]; /* when not ready, a tap still explains what is missing */
    ui_button(12, CONNECT_Y, 296, CONNECT_H, "Connect", 0.65f, ready ? UI_BTN_PRIMARY : UI_BTN_OFF);
    ui_button(12, FOOT_Y, 84, FOOT_H, "Help", 0.45f, UI_BTN_OUTLINE);
    ui_button(104, FOOT_Y, 112, FOOT_H, "Scan QR", 0.45f, UI_BTN_OUTLINE);
    ui_button(224, FOOT_Y, 84, FOOT_H, "Exit", 0.45f, UI_BTN_OUTLINE);
}

static void draw_bottom_help(void)
{
    ui_text(14, 6, 0.6f, ui_color_ink(), "Help & settings");
    ui_text(14, 30, 0.42f, ui_color_muted(), "Kindle folder shown first");
    ui_card(12, 44, 296, 24, ui_color_card(), ui_color_line());
    ui_text_fit(22, 56 - 15.5f * 0.45f, 0.45f, ui_color_ink(), g_cfg.kindle_dir, 228);
    edit_link(298, 56);
    const char *books = strncmp(g_cfg.books_dir, "sdmc:/", 6) == 0 ? g_cfg.books_dir + 6 : g_cfg.books_dir;
    ui_text(14, 74, 0.42f, ui_color_muted(), "3DS books folder (where 3DSlibris looks)");
    ui_card(12, 88, 296, 24, ui_color_card(), ui_color_line());
    ui_text_fit(22, 100 - 15.5f * 0.45f, 0.45f, ui_color_ink(), books, 228);
    edit_link(298, 100);
    ui_button(12, 120, 296, 26, "Get a token with the ZenFM password", 0.42f, UI_BTN_OUTLINE);
    ui_button(12, 154, 296, 26, g_help_safety ? "Show how to connect" : "Show safety notes", 0.42f, UI_BTN_OUTLINE);
    ui_button(12, 200, 296, 30, "Close", 0.6f, UI_BTN_PRIMARY);
}

static void draw(void)
{
    ui_frame_begin();
    draw_top();
    ui_select_bottom();
    ui_clear(ui_color_bg());
    if (g_help) draw_bottom_help();
    else if (g_intro) draw_bottom_intro();
    else draw_bottom_main();
    ui_frame_end();
}

/* ------------------------------------------------------------------ touch */

static void tap_help(int x, int y)
{
    if (ui_in(x, y, 12, 44, 296, 24)) action_edit_folder(true);
    else if (ui_in(x, y, 12, 88, 296, 24)) action_edit_folder(false);
    else if (ui_in(x, y, 12, 120, 296, 26)) action_pair();
    else if (ui_in(x, y, 12, 154, 296, 26)) g_help_safety = !g_help_safety;
    else if (ui_in(x, y, 12, 200, 296, 30)) g_help = false;
}

static void tap_intro(int x, int y)
{
    if (ui_in(x, y, 12, 120, 296, 40)) dismiss_intro();
    else if (ui_in(x, y, 12, 172, 296, 30)) g_help = true;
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
            { set_status("Switched Kindle. Tap Connect.", false); save_if_complete(); }
        return;
    }
    if (ui_in(x, y, 12, CONNECT_Y, 296, CONNECT_H)) action_connect();
    else if (ui_in(x, y, 12, FOOT_Y, 84, FOOT_H)) g_help = true;
    else if (ui_in(x, y, 104, FOOT_Y, 112, FOOT_H)) action_scan_qr();
    else if (ui_in(x, y, 224, FOOT_Y, 84, FOOT_H)) g_quit = true;
}

int main(void)
{
    if (!ui_init() || !bb_platform_init()) {
        ui_exit();
        return 1;
    }
    bb_config_defaults(&g_cfg);
    bool migrate = false;
    int loaded = load_config(&migrate);
    if (loaded == CFG_OK) {
        set_status("Saved settings found. Tap Connect.", false);
        if (migrate) (void)save_config(); /* an older plain-text file becomes a sealed one */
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
        if (down & KEY_SELECT) g_help = !g_help;
        if (g_help) {
            if (down & KEY_B) g_help = false;
            if (down & (KEY_L | KEY_R)) g_help_safety = !g_help_safety;
        } else if (g_intro) {
            if (down & KEY_A) dismiss_intro();
            if (down & KEY_Y) g_help = true;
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
