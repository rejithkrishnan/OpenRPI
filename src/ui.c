/*
 * Remote PKG Installer NextGen
 * Copyright (c) 2025-present AldySan and contributors.
 * Licensed under the GNU General Public License v3.0. See LICENSE for details.
 */
#include "ui.h"
#include "diag.h"
#include "font.h"
#include "icon.h"
#include "installer.h"
#include "log.h"
#include "netmon.h"
#include "server.h"
#include "storage.h"
#include "taskman.h"
#include "util.h"
#include "version.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Palette: own neutrals on a PS4-adjacent blue-black, one teal accent,
 * three status hues. All text/surface pairs pass WCAG AA (>= 4.5:1). */

/* Panel colors (4 components, for rect fills). */
#define COL_BG      0x0B, 0x12, 0x20, 0xFF   /* canvas, darkest surface */
#define COL_PANEL   0x11, 0x1A, 0x2C, 0xFF   /* card surface */
#define COL_PANEL2  0x16, 0x23, 0x3A, 0xFF   /* status strip, selected card */
#define COL_TRACK   0x1B, 0x2C, 0x46, 0xFF   /* progress bar groove */
#define COL_BORDER  0x2E, 0x41, 0x60, 0xFF   /* quiet blue boundary */

/* Text colors (0xRRGGBB, single value for font_draw). */
#define TXT_TEXT    0xEAF0F8u   /* soft cool white */
#define TXT_DIM     0x9AACC4u   /* blue-tinted gray, secondary */
#define TXT_ACCENT  0x39D2C0u   /* teal, clear of the status hues */
#define TXT_GREEN   0x3FB950u   /* completed */
#define TXT_RED     0xF85149u   /* failed */
#define TXT_YELLOW  0xD29922u   /* paused / waiting */

/* PS4 button badge accent colors. */
#define COL_BTN_CROSS    0x4C, 0x9A, 0xFF, 0xFF
#define COL_BTN_CIRCLE   0xF8, 0x51, 0x49, 0xFF
#define COL_BTN_SQUARE   0xE8, 0x6E, 0xB5, 0xFF
#define COL_BTN_TRIANGLE 0x3F, 0xB9, 0x50, 0xFF
#define COL_BTN_NEUTRAL  0x9A, 0xAC, 0xC4, 0xFF

#define UI_SCALE     2
#define UI_SCALE_SM  1
#define UI_W         1920
#define UI_H         1080
#define UI_MARGIN    64
#define UI_CONTENT_W (UI_W - 2 * UI_MARGIN)

#define UI_HEADER_H  88
#define UI_STATUS_H  58
#define UI_FOOTER_H  64
#define UI_CARD_H    176
#define UI_CARD_GAP  16
#define UI_MAX_JOBS  32

/* Pkg info presentation. */
#define UI_ICON_BOX     112  /* icon box in a card */
#define UI_ICON_BIG     128  /* icon box in the details panel */
#define UI_DETAIL_H     264  /* expandable details panel height */
#define UI_FILTER_H     42   /* filter bar height in Transfers view */
#define UI_ICON_CACHE   16   /* decoded icon textures kept around */

#define UI_LOG_VISIBLE   20   /* lines shown in the Activity Log tab */
#define UI_TOAST_MS      2600
#define UI_CONFIRM_MS    3000

enum ui_tab {
    TAB_TRANSFERS = 0,
    TAB_LOG       = 1,
    TAB_INFO      = 2,
    TAB_COUNT     = 3
};

enum ui_filter {
    FILTER_ALL      = 0,
    FILTER_ACTIVE   = 1,
    FILTER_FINISHED = 2,
    FILTER_COUNT    = 3
};

static int s_tab = TAB_TRANSFERS;
static int s_filter = FILTER_ALL;
static int s_selected = 0;
static int s_scroll = 0;
static int s_log_scroll = 0;        /* lines scrolled back from the newest */
static Uint32 s_last_action = 0;
static bool s_details = false;      /* TRI: expand selected card's pkg info */
static int s_confirm_stop_id = -1;
static Uint32 s_confirm_stop_at = 0;
static SDL_Renderer* s_renderer = NULL;

/* Brief status toast for controller feedback. */
static char s_toast_msg[128] = "";
static uint32_t s_toast_col = TXT_ACCENT;
static Uint32 s_toast_until = 0;

/* Icon textures keyed by job id + path; one decode per frame so a batch
 * of new jobs cannot stall the render loop. */
struct icon_slot {
    int job_id;
    char path[64];
    SDL_Texture* tex;
    int w, h;
    bool tried;
    uint32_t last_used;
};
static struct icon_slot s_icon_cache[UI_ICON_CACHE];
static uint32_t s_frame_seq = 0;
static int s_icon_budget = 0;

static void fill_rect(SDL_Renderer* r, int x, int y, int w, int h,
                      int cr, int cg, int cb, int ca)
{
    (void)ca;
    SDL_SetRenderDrawColor(r, (Uint8)cr, (Uint8)cg, (Uint8)cb, 0xFF);
    SDL_RenderFillRect(r, &(SDL_Rect){ x, y, w, h });
}

static void draw_rect(SDL_Renderer* r, int x, int y, int w, int h,
                      int cr, int cg, int cb, int ca)
{
    (void)ca;
    SDL_SetRenderDrawColor(r, (Uint8)cr, (Uint8)cg, (Uint8)cb, 0xFF);
    SDL_RenderDrawRect(r, &(SDL_Rect){ x, y, w, h });
}

static void draw_rect_thick(SDL_Renderer* r, int x, int y, int w, int h,
                            int t, int cr, int cg, int cb, int ca)
{
    int i;
    for (i = 0; i < t; ++i) {
        draw_rect(r, x + i, y + i, w - 2 * i, h - 2 * i, cr, cg, cb, ca);
    }
}

static void set_toast_ms(uint32_t col, const char* msg, Uint32 duration_ms)
{
    snprintf(s_toast_msg, sizeof(s_toast_msg), "%s", msg ? msg : "");
    s_toast_col = col;
    s_toast_until = SDL_GetTicks() + duration_ms;
}

static void set_toast(uint32_t col, const char* msg)
{
    set_toast_ms(col, msg, UI_TOAST_MS);
}

static uint32_t state_text_color(task_state_t state)
{
    switch (state) {
        case TASK_STATE_RUNNING:
        case TASK_STATE_REGISTERED:
            return TXT_ACCENT;
        case TASK_STATE_COMPLETED:
            return TXT_GREEN;
        case TASK_STATE_PAUSED:
        case TASK_STATE_PREPARING:
        case TASK_STATE_PENDING:
            return TXT_YELLOW;
        case TASK_STATE_FAILED:
            return TXT_RED;
        default:
            return TXT_DIM;
    }
}

static void color_to_rgb(uint32_t c, int* r, int* g, int* b)
{
    *r = (int)((c >> 16) & 0xFF);
    *g = (int)((c >> 8) & 0xFF);
    *b = (int)(c & 0xFF);
}

static const char* state_name(task_state_t state)
{
    switch (state) {
        case TASK_STATE_PENDING: return "PENDING";
        case TASK_STATE_PREPARING: return "PREPARING";
        case TASK_STATE_REGISTERED: return "STARTING";
        case TASK_STATE_RUNNING: return "DOWNLOADING";
        case TASK_STATE_PAUSED: return "PAUSED";
        case TASK_STATE_COMPLETED: return "COMPLETED";
        case TASK_STATE_ALREADY_INSTALLED: return "INSTALLED";
        case TASK_STATE_FAILED: return "FAILED";
        case TASK_STATE_STOPPED: return "STOPPED";
        default: return "UNKNOWN";
    }
}

/* One human line for the error codes documented in this codebase;
 * undocumented codes keep the hex-only form, nothing is invented. */
static const char* error_hint(int error)
{
    switch ((uint32_t)error) {
        case 0x80990088u: /* SCE_BGFT_ERROR_SAME_APPLICATION_ALREADY_INSTALLED (bgft.h) */
            return "Already installed";
        case 0x80990015u:
            return "App already installed or running";
        case 0x80990004u:
            return "Insufficient storage space";
        case 0x80431064u:
            return "Source host unreachable or refused";
        case 0x80010002u: /* ENXIO: BGFT not initialized / no foreground user (bgft.c) */
            return "Transfer service unavailable";
        case 0x80010016u: /* EINVAL: action not valid for this transfer state */
            return "Not valid in this state";
        default:
            return NULL;
    }
}

static void format_eta(uint32_t rest_sec, char* out, size_t outsz)
{
    if (rest_sec == 0 || rest_sec >= 0xFFFFFFF0u) {
        snprintf(out, outsz, "--:--");
    } else if (rest_sec >= 3600) {
        snprintf(out, outsz, "%uh%02um", rest_sec / 3600, (rest_sec % 3600) / 60);
    } else {
        snprintf(out, outsz, "%02u:%02u", rest_sec / 60, rest_sec % 60);
    }
}

static void format_elapsed(uint64_t elapsed_ms, task_state_t state,
                           char* out, size_t outsz)
{
    uint64_t sec;

    if (elapsed_ms == 0 &&
        (state == TASK_STATE_PENDING || state == TASK_STATE_UNKNOWN)) {
        snprintf(out, outsz, "--");
        return;
    }
    sec = elapsed_ms / 1000u;
    if (sec >= 3600u) {
        snprintf(out, outsz, "%lluh%02llum%02llus",
                 (unsigned long long)(sec / 3600u),
                 (unsigned long long)((sec % 3600u) / 60u),
                 (unsigned long long)(sec % 60u));
    } else {
        snprintf(out, outsz, "%02llu:%02llu",
                 (unsigned long long)(sec / 60u),
                 (unsigned long long)(sec % 60u));
    }
}

static void format_speed(double bps, char* out, size_t outsz)
{
    if (bps <= 0.0) {
        snprintf(out, outsz, "--");
    } else if (bps >= 1024.0 * 1024.0) {
        snprintf(out, outsz, "%.1f MB/s", bps / (1024.0 * 1024.0));
    } else if (bps >= 1024.0) {
        snprintf(out, outsz, "%.0f KB/s", bps / 1024.0);
    } else {
        snprintf(out, outsz, "%.0f B/s", bps);
    }
}

static uint64_t task_remaining_bytes(const task_info_t* t)
{
    uint64_t total = t->package_size > 0 ? t->package_size : t->length_total;
    if (total <= t->transferred_total) {
        return 0;
    }
    return total - t->transferred_total;
}

static bool task_is_active_state(task_state_t st)
{
    return st == TASK_STATE_RUNNING || st == TASK_STATE_REGISTERED ||
           st == TASK_STATE_PREPARING || st == TASK_STATE_PENDING;
}

static bool task_is_terminal_state(task_state_t st)
{
    return st == TASK_STATE_COMPLETED || st == TASK_STATE_ALREADY_INSTALLED ||
           st == TASK_STATE_FAILED || st == TASK_STATE_STOPPED;
}

static bool task_matches_filter(const task_info_t* t, int filter)
{
    switch (filter) {
        case FILTER_ACTIVE:
            return task_is_active_state(t->state) || t->state == TASK_STATE_PAUSED;
        case FILTER_FINISHED:
            return task_is_terminal_state(t->state);
        case FILTER_ALL:
        default:
            return true;
    }
}

static const char* filter_name(int filter)
{
    switch (filter) {
        case FILTER_ACTIVE:   return "ACTIVE";
        case FILTER_FINISHED: return "FINISHED";
        case FILTER_ALL:
        default:              return "ALL";
    }
}

static const char* friendly_type(const task_info_t* t)
{
    if (t->is_patch || strcmp(t->content_type, "PS4DP") == 0) {
        return "Patch";
    }
    if (strcmp(t->content_type, "PS4AC") == 0 ||
        strcmp(t->content_type, "PS4AL") == 0) {
        return "DLC";
    }
    if (strcmp(t->content_type, "PS4GD") == 0) {
        return "Game";
    }
    if (t->content_type[0] != '\0') {
        return "App";
    }
    return "-";
}

static void parse_source_host(const char* url, char* out, size_t outsz)
{
    const char* p;
    const char* end;
    const char* at;
    size_t len;

    if (!out || outsz == 0) {
        return;
    }
    out[0] = '\0';
    if (!url || !url[0]) {
        snprintf(out, outsz, "-");
        return;
    }
    p = strstr(url, "://");
    p = p ? (p + 3) : url;
    end = strpbrk(p, "/?#");
    if (!end) {
        end = p + strlen(p);
    }
    at = memchr(p, '@', (size_t)(end - p));
    if (at) {
        p = at + 1;
    }
    len = (size_t)(end - p);
    if (len == 0) {
        snprintf(out, outsz, "-");
        return;
    }
    if (len >= outsz) {
        len = outsz - 1;
    }
    memcpy(out, p, len);
    out[len] = '\0';
}

/* Job list snapshot */

struct ui_jobs {
    task_info_t items[UI_MAX_JOBS];
    int count;
};

/* 32-entry snapshot (~85 KB), too large for the PS4 render-thread stack
 * (kernel default size, undocumented); all callers run on that thread. */
static struct ui_jobs s_jobs;
static uint64_t s_jobs_gen = 0;

static bool ui_collect_cb(const task_info_t* t, void* arg);
static void ui_collect(struct ui_jobs* jobs);

static struct ui_jobs* ui_snapshot(void)
{
    uint64_t gen = taskman_generation();
    if (gen != s_jobs_gen) {
        ui_collect(&s_jobs);
        s_jobs_gen = gen;
    }
    return &s_jobs;
}

static void ui_collect(struct ui_jobs* jobs)
{
    jobs->count = 0;
    taskman_foreach(ui_collect_cb, jobs);
}

static bool ui_collect_cb(const task_info_t* t, void* arg)
{
    struct ui_jobs* jobs = (struct ui_jobs*)arg;
    if (jobs->count < UI_MAX_JOBS) {
        jobs->items[jobs->count++] = *t;
    }
    return true;
}

static int collect_filtered(const struct ui_jobs* all, int* indices, int max_indices)
{
    int count = 0;
    int i;

    for (i = 0; i < all->count && count < max_indices; ++i) {
        if (task_matches_filter(&all->items[i], s_filter)) {
            indices[count++] = i;
        }
    }
    return count;
}

/* Pkg icon cache + info helpers */

/* BGFT-facing icon path is /user/data/...; the app reads the same file
 * through its own /data/... mount. */
static const char* icon_local_path(const char* p)
{
    if (strncmp(p, "/user/data/", 11) == 0) {
        return p + 5;
    }
    return p;
}

/* Returns the job's icon texture (NULL while not yet decoded / none).
 * Decodes at most one new icon per frame (see s_icon_budget). */
static SDL_Texture* icon_texture(const task_info_t* t, int* out_w, int* out_h)
{
    struct icon_slot* slot = NULL;
    struct icon_slot* victim = &s_icon_cache[0];
    int i;

    if (!t->has_icon || t->icon_path[0] == '\0') {
        return NULL;
    }

    for (i = 0; i < UI_ICON_CACHE; ++i) {
        struct icon_slot* s = &s_icon_cache[i];
        if (s->job_id == t->id && strcmp(s->path, t->icon_path) == 0) {
            slot = s;
            break;
        }
        if (s->last_used < victim->last_used) {
            victim = s;
        }
    }
    if (!slot) {
        /* Take the LRU slot; never-used slots win so a fresh cache fills
         * in order, and the re-key below is mandatory (the victim still
         * carries its old key). */
        slot = victim;
        if (slot->tex) {
            SDL_DestroyTexture(slot->tex);
        }
        slot->job_id = t->id;
        snprintf(slot->path, sizeof(slot->path), "%s", t->icon_path);
        slot->tex = NULL;
        slot->tried = false;
    }

    if (!slot->tried) {
        if (s_icon_budget <= 0) {
            return NULL; /* next frame */
        }
        --s_icon_budget;
        slot->tried = true;
        slot->tex = icon_load(s_renderer, icon_local_path(t->icon_path),
                              &slot->w, &slot->h);
    }

    slot->last_used = s_frame_seq;
    if (out_w) {
        *out_w = slot->w;
    }
    if (out_h) {
        *out_h = slot->h;
    }
    return slot->tex;
}

/* Draws an icon (aspect-fit) inside a bordered box; "PKG" placeholder
 * when there is no decodable icon. */
static void draw_icon_box(SDL_Renderer* r, SDL_Texture* tex, int tw, int th,
                          int x, int y, int box)
{
    fill_rect(r, x, y, box, box, COL_PANEL2);
    draw_rect(r, x, y, box, box, COL_BORDER);

    if (tex) {
        int max_w = box - 12;
        int max_h = box - 12;
        int w = max_w;
        int h = max_h;
        if ((int64_t)tw * max_h > (int64_t)th * max_w) {
            h = (int)(((int64_t)th * max_w + tw / 2) / (tw ? tw : 1));
        } else {
            w = (int)(((int64_t)tw * max_h + th / 2) / (th ? th : 1));
        }
        if (w > 0 && h > 0) {
            SDL_Rect dst = { x + (box - w) / 2, y + (box - h) / 2, w, h };
            SDL_RenderCopy(r, tex, NULL, &dst);
        }
    } else {
        const char* s = "PKG";
        font_draw(r, x + (box - 3 * font_advance(UI_SCALE_SM)) / 2,
                  y + (box - font_height(UI_SCALE_SM)) / 2,
                  UI_SCALE_SM, TXT_DIM, s);
    }
}

/* "IV0000-CUSA01234_00-XXXXXXXXXXXXXXXX" -> "CUSA01234". */
static void title_id_from_content_id(const char* cid, char* out, size_t outsz)
{
    const char* d1;
    const char* d2;

    out[0] = '\0';
    if (!cid[0]) {
        return;
    }
    d1 = strchr(cid, '-');
    if (!d1) {
        snprintf(out, outsz, "%s", cid);
        return;
    }
    d2 = strchr(d1 + 1, '-');
    if (!d2) {
        snprintf(out, outsz, "%s", d1 + 1);
        return;
    }
    snprintf(out, outsz, "%.*s", (int)(d2 - (d1 + 1)), d1 + 1);
}

/* One "KEY value" row; returns the y of the next row. */
static int draw_kv(SDL_Renderer* r, int x, int y, const char* key,
                   const char* value, uint32_t value_col)
{
    int ex = font_draw(r, x, y, UI_SCALE_SM, TXT_DIM, key);
    font_draw(r, ex + 16, y, UI_SCALE_SM, value_col, value);
    return y + font_height(UI_SCALE_SM) + 12;
}

/* Draws a pill-shaped PS4 button badge + label, returning the next x. */
static int draw_btn_hint(SDL_Renderer* r, int x, int y,
                         int br, int bg, int bb, int ba,
                         const char* key, const char* label)
{
    int key_w = (int)strlen(key) * font_advance(UI_SCALE_SM);
    int pill_w = key_w + 18;
    int pill_h = 34;
    int text_y = y + (pill_h - font_height(UI_SCALE_SM)) / 2;

    fill_rect(r, x, y, pill_w, pill_h, COL_PANEL2);
    draw_rect_thick(r, x, y, pill_w, pill_h, 2, br, bg, bb, ba);
    font_draw(r, x + 9, text_y, UI_SCALE_SM, TXT_TEXT, key);

    x += pill_w + 10;
    x = font_draw(r, x, text_y, UI_SCALE_SM, TXT_DIM, label);
    return x + 28;
}

/* Panels */

static void draw_header(SDL_Renderer* r, int job_count)
{
    char tab_buf[32];
    int rx = UI_W - UI_MARGIN;
    int tab_y = 22;
    int tab_h = 46;
    int i;

    fill_rect(r, 0, 0, UI_W, UI_HEADER_H, COL_PANEL);
    fill_rect(r, 0, UI_HEADER_H - 3, UI_W, 3, 0x39, 0xD2, 0xC0, 0xFF);

    /* Title placed clear of the top-left flight recorder HUD (y=4..25). */
    font_draw(r, UI_MARGIN, 30, UI_SCALE, TXT_ACCENT, "OPEN");
    font_draw(r, UI_MARGIN + 4 * font_advance(UI_SCALE), 30, UI_SCALE, TXT_TEXT,
              "RPI");

    {
        char ver[24];
        snprintf(ver, sizeof(ver), "v%s", APP_VERSION);
        font_draw(r, UI_MARGIN + 7 * font_advance(UI_SCALE) + 16, 44,
                  UI_SCALE_SM, TXT_DIM, ver);
    }

    /* Right-aligned tab bar: [L1]  TRANSFERS (N)   LOG   INFO  [R1] */
    {
        int r1_w = 2 * font_advance(UI_SCALE_SM) + 18;
        rx -= r1_w;
        fill_rect(r, rx, tab_y + 6, r1_w, 34, COL_PANEL2);
        draw_rect(r, rx, tab_y + 6, r1_w, 34, COL_BORDER);
        font_draw(r, rx + 9, tab_y + 12, UI_SCALE_SM, TXT_DIM, "R1");
        rx -= 14;
    }

    for (i = TAB_COUNT - 1; i >= 0; --i) {
        int tw;
        bool active = (s_tab == i);
        if (i == TAB_TRANSFERS) {
            snprintf(tab_buf, sizeof(tab_buf), "TRANSFERS (%d)", job_count);
        } else if (i == TAB_LOG) {
            snprintf(tab_buf, sizeof(tab_buf), "ACTIVITY LOG");
        } else {
            snprintf(tab_buf, sizeof(tab_buf), "INFO & GUIDE");
        }
        tw = (int)strlen(tab_buf) * font_advance(UI_SCALE_SM) + 32;
        rx -= tw;

        if (active) {
            fill_rect(r, rx, tab_y, tw, tab_h, COL_PANEL2);
            draw_rect(r, rx, tab_y, tw, tab_h, 0x39, 0xD2, 0xC0, 0xFF);
            fill_rect(r, rx, tab_y + tab_h - 4, tw, 4, 0x39, 0xD2, 0xC0, 0xFF);
            font_draw(r, rx + 16, tab_y + (tab_h - font_height(UI_SCALE_SM)) / 2,
                      UI_SCALE_SM, TXT_ACCENT, tab_buf);
        } else {
            fill_rect(r, rx, tab_y, tw, tab_h, COL_BG);
            draw_rect(r, rx, tab_y, tw, tab_h, COL_BORDER);
            font_draw(r, rx + 16, tab_y + (tab_h - font_height(UI_SCALE_SM)) / 2,
                      UI_SCALE_SM, TXT_DIM, tab_buf);
        }
        rx -= 10;
    }

    {
        int l1_w = 2 * font_advance(UI_SCALE_SM) + 18;
        rx -= l1_w + 4;
        fill_rect(r, rx, tab_y + 6, l1_w, 34, COL_PANEL2);
        draw_rect(r, rx, tab_y + 6, l1_w, 34, COL_BORDER);
        font_draw(r, rx + 9, tab_y + 12, UI_SCALE_SM, TXT_DIM, "L1");
    }
}

static void draw_status(SDL_Renderer* r, const struct ui_jobs* jobs)
{
    char ip[16];
    char free_str[32];
    char total_str[32];
    char stor_buf[96];
    char counts_buf[48];
    char dl_buf[48];
    uint64_t free_b = 0;
    uint64_t total_b = 0;
    uint64_t queued_rem = 0;
    double total_speed = 0.0;
    bool has_free = false;
    bool has_total = false;
    bool space_warn = false;
    int y = UI_HEADER_H;
    int text_y = y + (UI_STATUS_H - font_height(UI_SCALE)) / 2;
    int sm_y = y + (UI_STATUS_H - font_height(UI_SCALE_SM)) / 2;
    int active = 0;
    int rx = UI_W - UI_MARGIN;
    int i;

    for (i = 0; i < jobs->count; ++i) {
        const task_info_t* t = &jobs->items[i];
        if (task_is_active_state(t->state)) {
            ++active;
            if (t->speed_bps > 0.0) {
                total_speed += t->speed_bps;
            }
        }
        if (!task_is_terminal_state(t->state)) {
            queued_rem += task_remaining_bytes(t);
        }
    }

    fill_rect(r, 0, y, UI_W, UI_STATUS_H, COL_PANEL2);
    fill_rect(r, 0, y + UI_STATUS_H - 2, UI_W, 2, COL_BORDER);

    if (netmon_is_up() && netmon_get_ip(ip, sizeof(ip))) {
        bool srv = server_is_running();
        if (srv) {
            fill_rect(r, UI_MARGIN, y + 21, 16, 16, 0x3F, 0xB9, 0x50, 0xFF);
            font_draw(r, UI_MARGIN + 28, text_y, UI_SCALE, TXT_GREEN, "ONLINE");
            font_drawf(r, UI_MARGIN + 28 + 7 * font_advance(UI_SCALE), text_y,
                       UI_SCALE, TXT_TEXT, "%s:%d", ip, server_port());
        } else {
            fill_rect(r, UI_MARGIN, y + 21, 16, 16, 0xD2, 0x99, 0x22, 0xFF);
            font_draw(r, UI_MARGIN + 28, text_y, UI_SCALE, TXT_YELLOW, "STARTING");
            font_drawf(r, UI_MARGIN + 28 + 9 * font_advance(UI_SCALE), text_y,
                       UI_SCALE, TXT_TEXT, "%s", ip);
        }
    } else {
        fill_rect(r, UI_MARGIN, y + 21, 16, 16, 0xD2, 0x99, 0x22, 0xFF);
        font_draw(r, UI_MARGIN + 28, text_y, UI_SCALE, TXT_YELLOW,
                  "OFFLINE - waiting for network link...");
    }

    has_free = storage_get_free(&free_b);
    has_total = storage_get_total(&total_b) && total_b > 0;
    if (has_free) {
        util_format_size(free_b, free_str, sizeof(free_str));
        if (queued_rem > free_b) {
            space_warn = true;
        }
    } else {
        snprintf(free_str, sizeof(free_str), "n/a");
    }
    if (has_total) {
        util_format_size(total_b, total_str, sizeof(total_str));
    } else {
        snprintf(total_str, sizeof(total_str), "n/a");
    }

    snprintf(counts_buf, sizeof(counts_buf), "ACTIVE %d   JOBS %d", active, jobs->count);
    rx -= (int)strlen(counts_buf) * font_advance(UI_SCALE_SM);
    font_draw(r, rx, sm_y, UI_SCALE_SM, TXT_DIM, counts_buf);
    rx -= 3 * font_advance(UI_SCALE_SM);

    snprintf(stor_buf, sizeof(stor_buf), "FREE %s / %s", free_str, total_str);
    rx -= (int)strlen(stor_buf) * font_advance(UI_SCALE_SM);
    font_draw(r, rx, sm_y, UI_SCALE_SM, space_warn ? TXT_RED : TXT_DIM, stor_buf);

    if (total_speed > 0.0) {
        char spd[32];
        format_speed(total_speed, spd, sizeof(spd));
        snprintf(dl_buf, sizeof(dl_buf), "DL %s", spd);
        rx -= 3 * font_advance(UI_SCALE_SM) +
              (int)strlen(dl_buf) * font_advance(UI_SCALE_SM);
        font_draw(r, rx, sm_y, UI_SCALE_SM, TXT_ACCENT, dl_buf);
    }
}

static int draw_card(SDL_Renderer* r, const task_info_t* t, int y, bool selected,
                     bool expanded)
{
    char title[256];
    char line[256];
    char size_str[48];
    char rem_str[48];
    char speed_str[48];
    char eta_str[16];
    char pct_str[16];
    char ver_str[24];
    char piece_str[48];
    char fw_str[32];
    char host_str[96];
    char host_meta[104];
    const char* ftype = friendly_type(t);
    uint64_t rem_b = task_remaining_bytes(t);
    uint32_t state_col = state_text_color(t->state);
    int sr, sg, sb;
    int x = UI_MARGIN;
    int w = UI_CONTENT_W;
    int tx = x + 24 + UI_ICON_BOX + 28;
    int stat_w = 380;
    int stat_x = x + w - stat_w - 24;
    int main_w = stat_x - tx - 28;
    int bar_y;
    SDL_Texture* icon_tex;
    int icon_w = 0;
    int icon_h = 0;

    color_to_rgb(state_col, &sr, &sg, &sb);
    util_format_size(t->package_size, size_str, sizeof(size_str));
    util_format_size(rem_b, rem_str, sizeof(rem_str));
    parse_source_host(t->url, host_str, sizeof(host_str));

    if (selected) {
        fill_rect(r, x, y, w, UI_CARD_H, COL_PANEL2);
        draw_rect_thick(r, x, y, w, UI_CARD_H, 2, 0x39, 0xD2, 0xC0, 0xFF);
        fill_rect(r, x, y, 8, UI_CARD_H, 0x39, 0xD2, 0xC0, 0xFF);
    } else {
        fill_rect(r, x, y, w, UI_CARD_H, COL_PANEL);
        draw_rect(r, x, y, w, UI_CARD_H, COL_BORDER);
    }

    /* Icon. */
    icon_tex = icon_texture(t, &icon_w, &icon_h);
    draw_icon_box(r, icon_tex, icon_w, icon_h, x + 24, y + (UI_CARD_H - UI_ICON_BOX) / 2,
                  UI_ICON_BOX);

    /* Title. */
    snprintf(title, sizeof(title), "%s", t->title[0] ? t->title : "(untitled)");
    font_fit(title, sizeof(title), main_w, UI_SCALE);
    font_draw(r, tx, y + 16, UI_SCALE, TXT_TEXT, title);

    /* Metadata line: job #, content id, friendly type, version, size, piece, fw, host. */
    if (t->app_ver[0]) {
        snprintf(ver_str, sizeof(ver_str), "  v%s", t->app_ver);
    } else {
        ver_str[0] = '\0';
    }
    if (t->piece_count > 1) {
        uint32_t ptot = (t->num_total > 0) ? t->num_total : t->piece_count;
        uint32_t pidx = (t->state == TASK_STATE_COMPLETED) ? ptot : (t->num_index + 1);
        if (pidx > ptot) {
            pidx = ptot;
        }
        if (t->length > 0 && !task_is_terminal_state(t->state)) {
            int ppct = (int)((t->transferred * 100u) / t->length);
            if (ppct > 100) {
                ppct = 100;
            }
            snprintf(piece_str, sizeof(piece_str), "   Piece %u/%u (%d%%)",
                     pidx, ptot, ppct);
        } else {
            snprintf(piece_str, sizeof(piece_str), "   Piece %u/%u", pidx, ptot);
        }
    } else {
        piece_str[0] = '\0';
    }
    if (t->system_ver[0]) {
        snprintf(fw_str, sizeof(fw_str), "   FW %s", t->system_ver);
    } else {
        fw_str[0] = '\0';
    }
    if (t->url[0] && strcmp(host_str, "-") != 0) {
        snprintf(host_meta, sizeof(host_meta), "   %s", host_str);
    } else {
        host_meta[0] = '\0';
    }

    snprintf(line, sizeof(line), "Job #%d   %s   %s%s   %s%s%s%s",
             t->id,
             t->content_id[0] ? t->content_id : "-",
             ftype,
             ver_str, size_str, piece_str, fw_str, host_meta);
    font_fit(line, sizeof(line), main_w, UI_SCALE_SM);
    font_draw(r, tx, y + 66, UI_SCALE_SM, TXT_DIM, line);

    /* Progress bar. */
    bar_y = y + 98;
    fill_rect(r, tx, bar_y, main_w, 20, COL_TRACK);
    draw_rect(r, tx, bar_y, main_w, 20, COL_BORDER);
    if (t->percent > 0) {
        int fill_w = (main_w * t->percent) / 100;
        if (fill_w > main_w) {
            fill_w = main_w;
        }
        fill_rect(r, tx, bar_y, fill_w, 20, sr, sg, sb, 0xFF);
    }

    /* Bottom status / phase / error line inside card. */
    {
        bool confirm_armed = (selected && s_confirm_stop_id == t->id &&
                              (SDL_GetTicks() - s_confirm_stop_at) <= UI_CONFIRM_MS);
        const char* phase = NULL;
        char phase_buf[64];

        if (!task_is_terminal_state(t->state)) {
            if (t->local_copy_percent > 0) {
                snprintf(phase_buf, sizeof(phase_buf), "Installing / copying (%d%%)",
                         t->local_copy_percent);
                phase = phase_buf;
            } else if (t->preparing_percent > 0 && t->preparing_percent < 100) {
                snprintf(phase_buf, sizeof(phase_buf), "Preparing pkg (%d%%)",
                         t->preparing_percent);
                phase = phase_buf;
            }
        }

        if (t->error) {
            const char* hint = error_hint(t->error);
            if (hint) {
                snprintf(line, sizeof(line), "Error: %s (0x%08X)",
                         hint, (uint32_t)t->error);
            } else {
                snprintf(line, sizeof(line), "Error: 0x%08X", (uint32_t)t->error);
            }
            font_fit(line, sizeof(line), main_w, UI_SCALE_SM);
            font_draw(r, tx, y + 134, UI_SCALE_SM, TXT_RED, line);
        } else if (confirm_armed) {
            snprintf(line, sizeof(line),
                     "Press O again within 3s to confirm stopping this transfer");
            font_fit(line, sizeof(line), main_w, UI_SCALE_SM);
            font_draw(r, tx, y + 134, UI_SCALE_SM, TXT_YELLOW, line);
        } else if (phase && selected) {
            if (t->state == TASK_STATE_PAUSED) {
                snprintf(line, sizeof(line), "%s  |  X Resume   O Stop   TRI %s",
                         phase, expanded ? "Hide Details" : "Details");
            } else if (t->state == TASK_STATE_RUNNING || t->state == TASK_STATE_REGISTERED) {
                snprintf(line, sizeof(line), "%s  |  X Pause   O Stop   TRI %s",
                         phase, expanded ? "Hide Details" : "Details");
            } else {
                snprintf(line, sizeof(line), "%s  |  TRI %s",
                         phase, expanded ? "Hide Details" : "Details");
            }
            font_fit(line, sizeof(line), main_w, UI_SCALE_SM);
            font_draw(r, tx, y + 134, UI_SCALE_SM, TXT_ACCENT, line);
        } else if (phase) {
            if (t->package_size > 0 || t->length_total > 0) {
                snprintf(line, sizeof(line), "%s   (%s left)", phase, rem_str);
            } else {
                snprintf(line, sizeof(line), "%s", phase);
            }
            font_fit(line, sizeof(line), main_w, UI_SCALE_SM);
            font_draw(r, tx, y + 134, UI_SCALE_SM, TXT_YELLOW, line);
        } else if (selected) {
            if (t->state == TASK_STATE_RUNNING || t->state == TASK_STATE_REGISTERED) {
                snprintf(line, sizeof(line),
                         "Selected - X Pause   O Stop   TRI %s   (%s left)",
                         expanded ? "Hide Details" : "Details", rem_str);
            } else if (t->state == TASK_STATE_PAUSED) {
                snprintf(line, sizeof(line),
                         "Selected - X Resume   O Stop   TRI %s   (%s left)",
                         expanded ? "Hide Details" : "Details", rem_str);
            } else if (task_is_terminal_state(t->state)) {
                snprintf(line, sizeof(line),
                         "Selected - [ ] Re-transfer   L2 Clear Done   TRI %s",
                         expanded ? "Hide Details" : "Details");
            } else {
                snprintf(line, sizeof(line),
                         "Selected - preparing transfer...   TRI %s",
                         expanded ? "Hide Details" : "Details");
            }
            font_fit(line, sizeof(line), main_w, UI_SCALE_SM);
            font_draw(r, tx, y + 134, UI_SCALE_SM, TXT_ACCENT, line);
        } else if (t->transferred_total > 0 && (t->package_size > 0 || t->length_total > 0)) {
            char done_str[32];
            util_format_size(t->transferred_total, done_str, sizeof(done_str));
            snprintf(line, sizeof(line), "%s of %s transferred (%s left)",
                     done_str, size_str, rem_str);
            font_fit(line, sizeof(line), main_w, UI_SCALE_SM);
            font_draw(r, tx, y + 134, UI_SCALE_SM, TXT_DIM, line);
        } else if (t->package_size > 0) {
            snprintf(line, sizeof(line), "%s remaining", rem_str);
            font_fit(line, sizeof(line), main_w, UI_SCALE_SM);
            font_draw(r, tx, y + 134, UI_SCALE_SM, TXT_DIM, line);
        }
    }

    /* Right column: state pill + full-size percent, speed, ETA. */
    {
        const char* st = state_name(t->state);
        int pill_w = (int)strlen(st) * font_advance(UI_SCALE_SM) + 24;
        int pill_x = stat_x;
        int pill_y = y + 18;
        fill_rect(r, pill_x, pill_y, pill_w, 32, COL_BG);
        draw_rect(r, pill_x, pill_y, pill_w, 32, sr, sg, sb, 0xFF);
        font_draw(r, pill_x + 12, pill_y + 6, UI_SCALE_SM, state_col, st);
    }

    snprintf(pct_str, sizeof(pct_str), "%d%%", t->percent);
    font_draw(r, x + w - 24 - (int)strlen(pct_str) * font_advance(UI_SCALE),
              y + 14, UI_SCALE, TXT_TEXT, pct_str);

    format_speed(t->speed_bps, speed_str, sizeof(speed_str));
    font_draw(r, x + w - 24 - (int)strlen(speed_str) * font_advance(UI_SCALE),
              y + 66, UI_SCALE, TXT_TEXT, speed_str);

    format_eta(t->rest_sec_total, eta_str, sizeof(eta_str));
    {
        char eta_line[32];
        snprintf(eta_line, sizeof(eta_line), "ETA %s", eta_str);
        font_draw(r, x + w - 24 - (int)strlen(eta_line) * font_advance(UI_SCALE),
                  y + 116, UI_SCALE, TXT_DIM, eta_line);
    }

    if (!expanded) {
        return UI_CARD_H;
    }

    /* Expandable details panel: full pkg information */
    {
        char val[600];
        char title_id[24];
        char done_str[32];
        char avg_str[32];
        char peak_str[32];
        char elapsed_str[32];
        int dy = y + UI_CARD_H;
        int dx = x + 24 + UI_ICON_BIG + 32;
        int dw = w - (dx - x) - 24;
        int col_w = (dw - 32) / 2;
        int val_max = col_w - 11 * font_advance(UI_SCALE_SM) - 16;
        int x2 = dx + col_w + 32;
        int ry = dy + 20;

        fill_rect(r, x, dy, w, UI_DETAIL_H, COL_PANEL);
        draw_rect(r, x, dy, w, UI_DETAIL_H,
                  selected ? 0x39 : 0x2E, selected ? 0xD2 : 0x41,
                  selected ? 0xC0 : 0x60, 0xFF);
        if (selected) {
            fill_rect(r, x, dy, 8, UI_DETAIL_H, 0x39, 0xD2, 0xC0, 0xFF);
        }

        draw_icon_box(r, icon_tex, icon_w, icon_h, x + 24,
                      dy + (UI_DETAIL_H - UI_ICON_BIG) / 2, UI_ICON_BIG);

        /* Left column. */
        if (t->content_type[0]) {
            snprintf(val, sizeof(val), "%s (%s)", ftype, t->content_type);
        } else {
            snprintf(val, sizeof(val), "%s", ftype);
        }
        ry = draw_kv(r, dx, ry, "TYPE      ", val, TXT_TEXT);

        snprintf(val, sizeof(val), "%s", t->app_ver[0] ? t->app_ver : "-");
        ry = draw_kv(r, dx, ry, "VERSION   ", val, TXT_TEXT);

        snprintf(val, sizeof(val), "%s", t->system_ver[0] ? t->system_ver : "-");
        ry = draw_kv(r, dx, ry, "REQ FW    ", val, TXT_TEXT);

        title_id_from_content_id(t->content_id, title_id, sizeof(title_id));
        snprintf(val, sizeof(val), "%s", title_id[0] ? title_id : "-");
        ry = draw_kv(r, dx, ry, "TITLE ID  ", val, TXT_TEXT);

        snprintf(val, sizeof(val), "%s", t->content_id[0] ? t->content_id : "-");
        font_fit(val, sizeof(val), val_max, UI_SCALE_SM);
        draw_kv(r, dx, ry, "CONTENT ID", val, TXT_TEXT);

        /* Right column. */
        ry = dy + 20;
        util_format_size(t->transferred_total, done_str, sizeof(done_str));
        snprintf(val, sizeof(val), "%s / %s (Left %s)",
                 done_str, size_str, rem_str);
        font_fit(val, sizeof(val), val_max, UI_SCALE_SM);
        ry = draw_kv(r, x2, ry, "SIZE       ", val, TXT_TEXT);

        format_speed(t->avg_speed_bps, avg_str, sizeof(avg_str));
        format_speed(t->peak_speed_bps, peak_str, sizeof(peak_str));
        snprintf(val, sizeof(val), "%s (Avg %s, Peak %s)",
                 speed_str, avg_str, peak_str);
        font_fit(val, sizeof(val), val_max, UI_SCALE_SM);
        ry = draw_kv(r, x2, ry, "SPEED      ", val, TXT_TEXT);

        format_elapsed(t->elapsed_ms, t->state, elapsed_str, sizeof(elapsed_str));
        snprintf(val, sizeof(val), "Elapsed %s  (ETA %s)", elapsed_str, eta_str);
        font_fit(val, sizeof(val), val_max, UI_SCALE_SM);
        ry = draw_kv(r, x2, ry, "TIME       ", val, TXT_TEXT);

        if (t->piece_count > 1) {
            uint32_t ptot = (t->num_total > 0) ? t->num_total : t->piece_count;
            uint32_t pidx = (t->state == TASK_STATE_COMPLETED) ? ptot : (t->num_index + 1);
            if (pidx > ptot) {
                pidx = ptot;
            }
            if (t->length > 0 && !task_is_terminal_state(t->state)) {
                char pdone[32], plen[32];
                int ppct = (int)((t->transferred * 100u) / t->length);
                if (ppct > 100) {
                    ppct = 100;
                }
                util_format_size(t->transferred, pdone, sizeof(pdone));
                util_format_size(t->length, plen, sizeof(plen));
                snprintf(val, sizeof(val), "Piece %u/%u (%d%%, %s/%s)",
                         pidx, ptot, ppct, pdone, plen);
            } else {
                snprintf(val, sizeof(val), "Piece %u/%u", pidx, ptot);
            }
        } else {
            snprintf(val, sizeof(val), "1/1 (single PKG)");
        }
        font_fit(val, sizeof(val), val_max, UI_SCALE_SM);
        ry = draw_kv(r, x2, ry, "PIECE      ", val, TXT_TEXT);

        snprintf(val, sizeof(val), "%s", host_str);
        font_fit(val, sizeof(val), val_max, UI_SCALE_SM);
        draw_kv(r, x2, ry, "SOURCE HOST", val, TXT_TEXT);

        /* Source URL (full width) */
        ry = dy + UI_DETAIL_H - font_height(UI_SCALE_SM) - 20;
        if (t->piece_count > 1) {
            snprintf(val, sizeof(val), "%s  (+%u more)",
                     t->url[0] ? t->url : "-", t->piece_count - 1);
        } else {
            snprintf(val, sizeof(val), "%s", t->url[0] ? t->url : "-");
        }
        font_fit(val, sizeof(val), dw - 11 * font_advance(UI_SCALE_SM), UI_SCALE_SM);
        font_draw(r, dx, ry, UI_SCALE_SM, TXT_DIM, "SOURCE     ");
        font_draw(r, dx + 11 * font_advance(UI_SCALE_SM), ry, UI_SCALE_SM,
                  TXT_TEXT, val);
    }
    return UI_CARD_H + UI_DETAIL_H;
}

static void draw_empty_transfers(SDL_Renderer* r, int top_y)
{
    char ip[16];
    char addr[64];
    int box_w = 1280;
    int box_h = 540;
    int bx = (UI_W - box_w) / 2;
    int by = top_y + 40;
    int cx = bx + 56;
    int cy = by + 48;
    int step_h = font_height(UI_SCALE) + 20;

    fill_rect(r, bx, by, box_w, box_h, COL_PANEL);
    draw_rect(r, bx, by, box_w, box_h, COL_BORDER);
    fill_rect(r, bx, by, box_w, 4, 0x39, 0xD2, 0xC0, 0xFF);

    font_draw(r, cx, cy, UI_SCALE, TXT_TEXT, "Ready to Receive Packages");
    cy += step_h + 8;

    if (netmon_is_up() && netmon_get_ip(ip, sizeof(ip))) {
        snprintf(addr, sizeof(addr), "http://%s:%d/", ip, server_port());
        font_draw(r, cx, cy, UI_SCALE, TXT_DIM, "Web UI / API:");
        font_draw(r, cx + 14 * font_advance(UI_SCALE), cy, UI_SCALE,
                  TXT_ACCENT, addr);
    } else {
        font_draw(r, cx, cy, UI_SCALE, TXT_YELLOW,
                  "Waiting for network connection...");
    }

    cy += step_h + 24;
    fill_rect(r, cx, cy, box_w - 112, 2, COL_BORDER);
    cy += 28;

    font_draw(r, cx, cy, UI_SCALE, TXT_DIM,
              "1. Open the Web UI URL above or a PKG sender app.");
    cy += step_h;
    font_draw(r, cx, cy, UI_SCALE, TXT_DIM,
              "2. Submit direct PKG URLs or a ref_pkg_url manifest.");
    cy += step_h;
    font_draw(r, cx, cy, UI_SCALE, TXT_DIM,
              "3. Start an install - progress will appear here.");
    cy += step_h + 24;

    font_draw(r, cx, cy, UI_SCALE_SM, TXT_DIM,
              "Tip: Press R1 to view the Activity Log or Info & Guide.");
}

static void draw_empty_filtered(SDL_Renderer* r, int top_y, int total_jobs)
{
    char msg[96];
    int box_w = 1040;
    int box_h = 260;
    int bx = (UI_W - box_w) / 2;
    int by = top_y + 80;
    int cx = bx + 56;
    int cy = by + 56;
    int step_h = font_height(UI_SCALE) + 20;

    fill_rect(r, bx, by, box_w, box_h, COL_PANEL);
    draw_rect(r, bx, by, box_w, box_h, COL_BORDER);
    fill_rect(r, bx, by, box_w, 4, 0x39, 0xD2, 0xC0, 0xFF);

    snprintf(msg, sizeof(msg), "No %s jobs to display (%d total)",
             filter_name(s_filter), total_jobs);
    font_draw(r, cx, cy, UI_SCALE, TXT_TEXT, msg);
    cy += step_h + 12;

    font_draw(r, cx, cy, UI_SCALE_SM, TXT_DIM,
              "Press R2 to cycle filter (ALL / ACTIVE / FINISHED).");
}

static void draw_filter_bar(SDL_Renderer* r, int y, int filtered_count,
                            int total_count)
{
    int x = UI_MARGIN;
    int pill_h = 34;
    int text_y = y + (pill_h - font_height(UI_SCALE_SM)) / 2;
    char count_buf[64];
    int i;

    x = font_draw(r, x, text_y, UI_SCALE_SM, TXT_DIM, "FILTER:");
    x += 16;

    for (i = 0; i < FILTER_COUNT; ++i) {
        const char* name = filter_name(i);
        int pw = (int)strlen(name) * font_advance(UI_SCALE_SM) + 24;
        bool active = (s_filter == i);
        if (active) {
            fill_rect(r, x, y, pw, pill_h, COL_PANEL2);
            draw_rect_thick(r, x, y, pw, pill_h, 2, 0x39, 0xD2, 0xC0, 0xFF);
            font_draw(r, x + 12, text_y, UI_SCALE_SM, TXT_ACCENT, name);
        } else {
            fill_rect(r, x, y, pw, pill_h, COL_BG);
            draw_rect(r, x, y, pw, pill_h, COL_BORDER);
            font_draw(r, x + 12, text_y, UI_SCALE_SM, TXT_DIM, name);
        }
        x += pw + 10;
    }

    x += 8;
    draw_btn_hint(r, x, y, COL_BTN_NEUTRAL, "R2", "Cycle");

    snprintf(count_buf, sizeof(count_buf), "Showing %d of %d (%s)",
             filtered_count, total_count, filter_name(s_filter));
    font_draw(r, UI_W - UI_MARGIN - (int)strlen(count_buf) * font_advance(UI_SCALE_SM),
              text_y, UI_SCALE_SM, TXT_DIM, count_buf);
}

static int job_card_height(int idx)
{
    return UI_CARD_H + ((idx == s_selected && s_details) ? UI_DETAIL_H : 0);
}

static void draw_transfers_tab(SDL_Renderer* r, const struct ui_jobs* jobs)
{
    int indices[UI_MAX_JOBS];
    int fcount = collect_filtered(jobs, indices, UI_MAX_JOBS);
    int top_y = UI_HEADER_H + UI_STATUS_H + 16;
    int bottom_y = UI_H - UI_FOOTER_H - 16;
    int cards_top = top_y;
    int y;
    int i;
    int last_drawn = -1;

    if (jobs->count == 0 && s_filter == FILTER_ALL) {
        s_selected = 0;
        s_scroll = 0;
        draw_empty_transfers(r, top_y);
        return;
    }

    draw_filter_bar(r, top_y, fcount, jobs->count);
    cards_top = top_y + UI_FILTER_H + 8;

    if (fcount == 0) {
        s_selected = 0;
        s_scroll = 0;
        draw_empty_filtered(r, cards_top, jobs->count);
        return;
    }

    if (s_selected >= fcount) {
        s_selected = fcount - 1;
    }
    if (s_selected < 0) {
        s_selected = 0;
    }
    if (s_scroll > s_selected) {
        s_scroll = s_selected;
    }
    if (s_scroll < 0) {
        s_scroll = 0;
    }

    /* Advance s_scroll if needed so the selected card (plus details) fits. */
    while (s_scroll < s_selected) {
        int sum_h = 0;
        for (i = s_scroll; i <= s_selected; ++i) {
            sum_h += job_card_height(i);
            if (i < s_selected) {
                sum_h += UI_CARD_GAP;
            }
        }
        if (cards_top + sum_h <= bottom_y) {
            break;
        }
        ++s_scroll;
    }

    y = cards_top;
    for (i = s_scroll; i < fcount; ++i) {
        int h = job_card_height(i);
        if (y + h > bottom_y) {
            break;
        }
        draw_card(r, &jobs->items[indices[i]], y, i == s_selected,
                  i == s_selected && s_details);
        y += h + UI_CARD_GAP;
        last_drawn = i;
    }

    if (s_scroll > 0 || last_drawn + 1 < fcount) {
        char nav[64];
        snprintf(nav, sizeof(nav), "Cards %d-%d of %d",
                 s_scroll + 1, last_drawn + 1, fcount);
        font_draw(r, UI_W - UI_MARGIN - (int)strlen(nav) * font_advance(UI_SCALE_SM),
                  bottom_y - 22, UI_SCALE_SM, TXT_DIM, nav);
    }
}

static void draw_log_tab(SDL_Renderer* r)
{
    char entry[LOG_RING_ENTRY_MAX];
    char meta[64];
    int top_y = UI_HEADER_H + UI_STATUS_H + 20;
    int panel_h = UI_H - UI_FOOTER_H - top_y - 20;
    int count = log_ring_count();
    int max_scroll = count > UI_LOG_VISIBLE ? count - UI_LOG_VISIBLE : 0;
    int first;
    int last;
    int line_h = font_height(UI_SCALE_SM) + 12;
    int y;
    int i;

    if (s_log_scroll > max_scroll) {
        s_log_scroll = max_scroll;
    }
    if (s_log_scroll < 0) {
        s_log_scroll = 0;
    }

    first = max_scroll - s_log_scroll;
    last = first + UI_LOG_VISIBLE;
    if (last > count) {
        last = count;
    }

    fill_rect(r, UI_MARGIN, top_y, UI_CONTENT_W, panel_h, COL_PANEL);
    draw_rect(r, UI_MARGIN, top_y, UI_CONTENT_W, panel_h, COL_BORDER);

    font_draw(r, UI_MARGIN + 28, top_y + 18, UI_SCALE, TXT_ACCENT, "ACTIVITY LOG");
    if (count > 0) {
        snprintf(meta, sizeof(meta), "Entries %d-%d of %d",
                 first + 1, last, count);
    } else {
        snprintf(meta, sizeof(meta), "0 entries");
    }
    font_draw(r, UI_W - UI_MARGIN - 28 - (int)strlen(meta) * font_advance(UI_SCALE_SM),
              top_y + 28, UI_SCALE_SM, TXT_DIM, meta);

    fill_rect(r, UI_MARGIN + 28, top_y + 70, UI_CONTENT_W - 56, 2, COL_BORDER);

    y = top_y + 90;
    if (count == 0) {
        font_draw(r, UI_MARGIN + 28, y, UI_SCALE, TXT_DIM,
                  "No activity recorded yet.");
        return;
    }

    for (i = first; i < last; ++i) {
        if (!log_ring_get(i, entry, sizeof(entry))) {
            break;
        }
        font_fit(entry, sizeof(entry), UI_CONTENT_W - 56, UI_SCALE_SM);
        if (strncmp(entry, "ERROR", 5) == 0) {
            font_draw(r, UI_MARGIN + 28, y, UI_SCALE_SM, TXT_RED, entry);
        } else if (strncmp(entry, "WARN", 4) == 0) {
            font_draw(r, UI_MARGIN + 28, y, UI_SCALE_SM, TXT_YELLOW, entry);
        } else {
            font_draw(r, UI_MARGIN + 28, y, UI_SCALE_SM, TXT_TEXT, entry);
        }
        y += line_h;
    }
}

static void draw_info_tab(SDL_Renderer* r, const struct ui_jobs* jobs)
{
    char ip[16];
    char buf[128];
    char free_str[32];
    char total_str[32];
    char rem_str[32];
    uint64_t free_b = 0;
    uint64_t total_b = 0;
    uint64_t queued_rem = 0;
    bool has_free = false;
    bool has_total = false;
    bool space_warn = false;
    int top_y = UI_HEADER_H + UI_STATUS_H + 20;
    int panel_h = UI_H - UI_FOOTER_H - top_y - 20;
    int gap = 36;
    int col_w = (UI_CONTENT_W - gap) / 2;
    int x1 = UI_MARGIN;
    int x2 = UI_MARGIN + col_w + gap;
    int ry;
    int active = 0, paused = 0, done = 0, failed = 0;
    int i;
    bool net_up = netmon_is_up() && netmon_get_ip(ip, sizeof(ip));

    for (i = 0; i < jobs->count; ++i) {
        const task_info_t* t = &jobs->items[i];
        if (!task_is_terminal_state(t->state)) {
            queued_rem += task_remaining_bytes(t);
        }
        switch (t->state) {
            case TASK_STATE_RUNNING:
            case TASK_STATE_REGISTERED:
            case TASK_STATE_PREPARING:
            case TASK_STATE_PENDING:
                ++active;
                break;
            case TASK_STATE_PAUSED:
                ++paused;
                break;
            case TASK_STATE_COMPLETED:
            case TASK_STATE_ALREADY_INSTALLED:
                ++done;
                break;
            case TASK_STATE_FAILED:
                ++failed;
                break;
            default:
                break;
        }
    }

    /* Left panel: System & Network */
    fill_rect(r, x1, top_y, col_w, panel_h, COL_PANEL);
    draw_rect(r, x1, top_y, col_w, panel_h, COL_BORDER);
    font_draw(r, x1 + 28, top_y + 20, UI_SCALE, TXT_ACCENT, "SYSTEM & NETWORK");
    fill_rect(r, x1 + 28, top_y + 72, col_w - 56, 2, COL_BORDER);

    ry = top_y + 96;
    ry = draw_kv(r, x1 + 28, ry, "NETWORK    ",
                 net_up ? "Connected" : "Offline",
                 net_up ? TXT_GREEN : TXT_YELLOW);
    ry = draw_kv(r, x1 + 28, ry, "PS4 IP     ",
                 net_up ? ip : "n/a", TXT_TEXT);
    snprintf(buf, sizeof(buf), "%d", server_port());
    ry = draw_kv(r, x1 + 28, ry, "HTTP PORT  ", buf, TXT_TEXT);
    ry = draw_kv(r, x1 + 28, ry, "API SERVER ",
                 server_is_running() ? "Running" : "Stopped",
                 server_is_running() ? TXT_GREEN : TXT_YELLOW);

    has_free = storage_get_free(&free_b);
    has_total = storage_get_total(&total_b) && total_b > 0;
    if (has_free) {
        util_format_size(free_b, free_str, sizeof(free_str));
        if (queued_rem > free_b) {
            space_warn = true;
        }
    } else {
        snprintf(free_str, sizeof(free_str), "n/a");
    }
    if (has_total) {
        util_format_size(total_b, total_str, sizeof(total_str));
    } else {
        snprintf(total_str, sizeof(total_str), "n/a");
    }
    snprintf(buf, sizeof(buf), "FREE %s / %s", free_str, total_str);
    ry = draw_kv(r, x1 + 28, ry, "STORAGE    ", buf,
                 space_warn ? TXT_RED : TXT_TEXT);

    /* Visual storage usage bar + queued remaining warning */
    {
        int bar_w = col_w - 56;
        int bar_h = 18;
        int br = 0x39, bg = 0xD2, bb = 0xC0;

        fill_rect(r, x1 + 28, ry, bar_w, bar_h, COL_TRACK);
        draw_rect(r, x1 + 28, ry, bar_w, bar_h, COL_BORDER);
        if (has_free && has_total && total_b > 0) {
            uint64_t used_b = (total_b > free_b) ? (total_b - free_b) : 0;
            int used_pct = (int)((used_b * 100u) / total_b);
            int fill_w = (int)((uint64_t)bar_w * used_b / total_b);
            if (fill_w > bar_w) {
                fill_w = bar_w;
            }
            if (space_warn) {
                br = 0xF8; bg = 0x51; bb = 0x49; /* TXT_RED */
            } else if (used_pct >= 90) {
                br = 0xD2; bg = 0x99; bb = 0x22; /* TXT_YELLOW */
            }
            if (fill_w > 0) {
                fill_rect(r, x1 + 28, ry, fill_w, bar_h, br, bg, bb, 0xFF);
            }
        }
        ry += bar_h + 10;

        util_format_size(queued_rem, rem_str, sizeof(rem_str));
        if (space_warn) {
            snprintf(buf, sizeof(buf),
                     "WARNING: Queued %s exceeds free space (%s)",
                     rem_str, free_str);
            font_fit(buf, sizeof(buf), bar_w, UI_SCALE_SM);
            font_draw(r, x1 + 28, ry, UI_SCALE_SM, TXT_RED, buf);
        } else if (has_free && has_total) {
            uint64_t used_b = (total_b > free_b) ? (total_b - free_b) : 0;
            int used_pct = (int)((used_b * 100u) / total_b);
            snprintf(buf, sizeof(buf), "Used %d%%   |   Queued remaining: %s",
                     used_pct, rem_str);
            font_fit(buf, sizeof(buf), bar_w, UI_SCALE_SM);
            font_draw(r, x1 + 28, ry, UI_SCALE_SM, TXT_DIM, buf);
        } else {
            snprintf(buf, sizeof(buf), "Queued remaining: %s", rem_str);
            font_draw(r, x1 + 28, ry, UI_SCALE_SM, TXT_DIM, buf);
        }
        ry += font_height(UI_SCALE_SM) + 14;
    }

    snprintf(buf, sizeof(buf), "%d total (%d active, %d paused, %d done, %d failed)",
             jobs->count, active, paused, done, failed);
    ry = draw_kv(r, x1 + 28, ry, "QUEUE      ", buf, TXT_TEXT);

    ry += 20;
    font_draw(r, x1 + 28, ry, UI_SCALE_SM, TXT_ACCENT, "WEB UI & API ENDPOINTS");
    ry += 32;
    {
        const char* host = net_up ? ip : "<PS4-IP>";
        int port = server_port();

        snprintf(buf, sizeof(buf), "WEB   http://%s:%d/", host, port);
        font_draw(r, x1 + 28, ry, UI_SCALE_SM, TXT_ACCENT, buf);
        ry += 30;
        snprintf(buf, sizeof(buf), "GET   http://%s:%d/api/v2/system", host, port);
        font_draw(r, x1 + 28, ry, UI_SCALE_SM, TXT_TEXT, buf);
        ry += 30;
        snprintf(buf, sizeof(buf), "GET   http://%s:%d/api/v2/tasks", host, port);
        font_draw(r, x1 + 28, ry, UI_SCALE_SM, TXT_TEXT, buf);
        ry += 30;
        snprintf(buf, sizeof(buf), "POST  http://%s:%d/api/install", host, port);
        font_draw(r, x1 + 28, ry, UI_SCALE_SM, TXT_TEXT, buf);
    }

    /* Right panel: Controller Guide */
    fill_rect(r, x2, top_y, col_w, panel_h, COL_PANEL);
    draw_rect(r, x2, top_y, col_w, panel_h, COL_BORDER);
    font_draw(r, x2 + 28, top_y + 20, UI_SCALE, TXT_ACCENT, "CONTROLLER GUIDE");
    fill_rect(r, x2 + 28, top_y + 72, col_w - 56, 2, COL_BORDER);

    ry = top_y + 98;
    draw_btn_hint(r, x2 + 28, ry, COL_BTN_NEUTRAL, "D-PAD", "Select transfer or scroll log");
    ry += 56;
    draw_btn_hint(r, x2 + 28, ry, COL_BTN_NEUTRAL, "L1/R1", "Switch between tabs");
    ry += 56;
    draw_btn_hint(r, x2 + 28, ry, COL_BTN_NEUTRAL, "L2", "Clear finished jobs");
    ry += 56;
    draw_btn_hint(r, x2 + 28, ry, COL_BTN_NEUTRAL, "R2", "Cycle filter (ALL / ACTIVE / FINISHED)");
    ry += 56;
    draw_btn_hint(r, x2 + 28, ry, COL_BTN_CROSS, "X", "Pause or resume selected transfer");
    ry += 56;
    draw_btn_hint(r, x2 + 28, ry, COL_BTN_CIRCLE, "O", "Stop transfer (press twice to confirm)");
    ry += 56;
    draw_btn_hint(r, x2 + 28, ry, COL_BTN_SQUARE, "[ ]", "Re-transfer finished or failed job");
    ry += 56;
    draw_btn_hint(r, x2 + 28, ry, COL_BTN_TRIANGLE, "TRI", "Expand or hide package details");
    ry += 56;
    draw_btn_hint(r, x2 + 28, ry, COL_BTN_NEUTRAL, "OPT", "Exit application");
}

static void draw_toast(SDL_Renderer* r)
{
    Uint32 now = SDL_GetTicks();
    int tw;
    int bx;
    int by = UI_H - UI_FOOTER_H - 54;
    int tr, tg, tb;

    if (s_toast_msg[0] == '\0' || now >= s_toast_until) {
        return;
    }

    color_to_rgb(s_toast_col, &tr, &tg, &tb);
    tw = (int)strlen(s_toast_msg) * font_advance(UI_SCALE_SM) + 40;
    if (tw > UI_CONTENT_W) {
        tw = UI_CONTENT_W;
    }
    bx = UI_MARGIN;

    fill_rect(r, bx, by, tw, 40, COL_PANEL2);
    draw_rect_thick(r, bx, by, tw, 40, 2, tr, tg, tb, 0xFF);
    font_draw(r, bx + 20, by + 10, UI_SCALE_SM, s_toast_col, s_toast_msg);
}

static void draw_footer(SDL_Renderer* r, const struct ui_jobs* jobs)
{
    int y = UI_H - UI_FOOTER_H;
    int hy = y + (UI_FOOTER_H - 34) / 2;
    int x = UI_MARGIN;

    fill_rect(r, 0, y, UI_W, UI_FOOTER_H, COL_PANEL);
    fill_rect(r, 0, y, UI_W, 2, COL_BORDER);

    if (s_tab == TAB_TRANSFERS) {
        int indices[UI_MAX_JOBS];
        int fcount = collect_filtered(jobs, indices, UI_MAX_JOBS);
        if (fcount > 0 && s_selected >= 0 && s_selected < fcount) {
            const task_info_t* t = &jobs->items[indices[s_selected]];
            bool confirm_armed = (s_confirm_stop_id == t->id &&
                                  (SDL_GetTicks() - s_confirm_stop_at) <= UI_CONFIRM_MS);
            x = draw_btn_hint(r, x, hy, COL_BTN_NEUTRAL, "D-PAD", "Select");
            if (t->state == TASK_STATE_PAUSED) {
                x = draw_btn_hint(r, x, hy, COL_BTN_CROSS, "X", "Resume");
                x = draw_btn_hint(r, x, hy, COL_BTN_CIRCLE, "O",
                                  confirm_armed ? "Confirm Stop" : "Stop");
            } else if (t->state == TASK_STATE_RUNNING || t->state == TASK_STATE_REGISTERED) {
                x = draw_btn_hint(r, x, hy, COL_BTN_CROSS, "X", "Pause");
                x = draw_btn_hint(r, x, hy, COL_BTN_CIRCLE, "O",
                                  confirm_armed ? "Confirm Stop" : "Stop");
            } else if (task_is_terminal_state(t->state)) {
                x = draw_btn_hint(r, x, hy, COL_BTN_SQUARE, "[ ]", "Re-transfer");
            }
            x = draw_btn_hint(r, x, hy, COL_BTN_TRIANGLE, "TRI",
                              s_details ? "Hide Details" : "Details");
        }
        x = draw_btn_hint(r, x, hy, COL_BTN_NEUTRAL, "L2", "Clear Done");
        x = draw_btn_hint(r, x, hy, COL_BTN_NEUTRAL, "R2", "Filter");
    } else if (s_tab == TAB_LOG) {
        x = draw_btn_hint(r, x, hy, COL_BTN_NEUTRAL, "D-PAD", "Scroll");
    }

    x = draw_btn_hint(r, x, hy, COL_BTN_NEUTRAL, "L1/R1", "Switch Tab");
    draw_btn_hint(r, x, hy, COL_BTN_NEUTRAL, "OPT", "Exit");
}

/* Actions */

/* Runs the install pipeline off the UI thread: prepare does network
 * round-trips (header/entry/sfo/icon fetches, one probe per piece). */
struct retry_ctx {
    char url[TASK_URL_MAX];
    bool is_ref;
};

static void* retry_thread(void* arg)
{
    struct retry_ctx* ctx = (struct retry_ctx*)arg;
    install_result_t result;
    char err[256] = "";

    /* Runs the full install pipeline (remote pkg/SFO parsing, BGFT
     * registration) off the UI thread. A fault in here takes the app
     * down cleanly through the crash handler with the journal written,
     * instead of resuming on possibly corrupted state. */
    if (ctx->is_ref) {
        if (!installer_install_ref_pkg_url(ctx->url, &result, err, sizeof(err))) {
            LOG_WARN("ui: re-transfer failed: %s", err);
        }
    } else {
        const char* one[1] = { ctx->url };
        if (!installer_install_direct(one, 1, &result, err, sizeof(err))) {
            LOG_WARN("ui: re-transfer failed: %s", err);
        }
    }
    free(ctx);
    return NULL;
}

static const task_info_t* selected_snapshot(void)
{
    const struct ui_jobs* jobs = ui_snapshot();
    int indices[UI_MAX_JOBS];
    int fcount = collect_filtered(jobs, indices, UI_MAX_JOBS);

    if (s_selected < 0 || s_selected >= fcount) {
        return NULL;
    }
    return &jobs->items[indices[s_selected]];
}

static void action_pause_resume(void)
{
    const task_info_t* t = selected_snapshot();
    int error = 0;

    if (!t) {
        return;
    }
    if (t->state == TASK_STATE_PAUSED) {
        if (taskman_resume(t->id, &error)) {
            set_toast(TXT_ACCENT, "Resumed transfer");
        } else {
            LOG_WARN("ui: resume job %d failed: 0x%08X", t->id, error);
            set_toast(TXT_RED, "Resume failed (check Activity Log)");
        }
    } else if (t->state == TASK_STATE_RUNNING || t->state == TASK_STATE_REGISTERED) {
        if (taskman_pause(t->id, &error)) {
            set_toast(TXT_YELLOW, "Paused transfer");
        } else {
            LOG_WARN("ui: pause job %d failed: 0x%08X", t->id, error);
            set_toast(TXT_RED, "Pause failed (check Activity Log)");
        }
    } else {
        set_toast(TXT_DIM, "Pause/Resume only applies to active transfers");
    }
}

static void action_stop(void)
{
    const task_info_t* t = selected_snapshot();
    Uint32 now = SDL_GetTicks();
    int error = 0;

    if (!t) {
        s_confirm_stop_id = -1;
        return;
    }
    if (t->state == TASK_STATE_RUNNING || t->state == TASK_STATE_PAUSED ||
        t->state == TASK_STATE_REGISTERED) {
        if (s_confirm_stop_id == t->id &&
            (now - s_confirm_stop_at) <= UI_CONFIRM_MS) {
            s_confirm_stop_id = -1;
            if (taskman_stop_task(t->id, &error)) {
                set_toast(TXT_YELLOW, "Stopped transfer");
            } else {
                LOG_WARN("ui: stop job %d failed: 0x%08X", t->id, error);
                set_toast(TXT_RED, "Stop failed (check Activity Log)");
            }
        } else {
            s_confirm_stop_id = t->id;
            s_confirm_stop_at = now;
            set_toast_ms(TXT_YELLOW, "Press O again to confirm stopping...",
                         UI_CONFIRM_MS);
        }
    } else {
        s_confirm_stop_id = -1;
        set_toast(TXT_DIM, "Stop only applies to active or paused transfers");
    }
}

static void action_clear_finished(void)
{
    char msg[64];
    int cleared;

    s_confirm_stop_id = -1;
    cleared = taskman_clear_finished();
    snprintf(msg, sizeof(msg), "Cleared %d finished job(s)", cleared);
    set_toast(cleared > 0 ? TXT_ACCENT : TXT_DIM, msg);
}

static void action_cycle_filter(void)
{
    char msg[48];

    s_confirm_stop_id = -1;
    s_filter = (s_filter + 1) % FILTER_COUNT;
    s_selected = 0;
    s_scroll = 0;
    snprintf(msg, sizeof(msg), "Filter: %s", filter_name(s_filter));
    set_toast(TXT_ACCENT, msg);
}

static void action_retry(void)
{
    const task_info_t* t = selected_snapshot();
    struct retry_ctx* ctx;
    pthread_t tid;

    if (!t) {
        return;
    }
    switch (t->state) {
        case TASK_STATE_COMPLETED:
        case TASK_STATE_FAILED:
        case TASK_STATE_STOPPED:
        case TASK_STATE_ALREADY_INSTALLED:
            break;
        default:
            set_toast(TXT_DIM, "Re-transfer is only for finished or failed jobs");
            return;
    }
    if (t->url[0] == '\0') {
        set_toast(TXT_RED, "No source URL available for re-transfer");
        return;
    }

    ctx = (struct retry_ctx*)malloc(sizeof(*ctx));
    if (!ctx) {
        return;
    }
    snprintf(ctx->url, sizeof(ctx->url), "%s", t->url);
    ctx->is_ref = t->is_ref;

    LOG_INFO("ui: re-transferring '%s'", t->title[0] ? t->title : t->url);
    if (pthread_create(&tid, NULL, retry_thread, ctx) == 0) {
        pthread_detach(tid);
        set_toast(TXT_ACCENT, "Re-transfer started");
    } else {
        free(ctx);
        LOG_WARN("ui: unable to start re-transfer");
        set_toast(TXT_RED, "Unable to start re-transfer");
    }
}

void ui_handle_button(int button)
{
    Uint32 now = SDL_GetTicks();

    if (now - s_last_action < 100) {
        return; /* debounce */
    }
    s_last_action = now;

    switch (button) {
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
            s_confirm_stop_id = -1;
            s_tab = (s_tab + TAB_COUNT - 1) % TAB_COUNT;
            break;
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
            s_confirm_stop_id = -1;
            s_tab = (s_tab + 1) % TAB_COUNT;
            break;
        case SDL_CONTROLLER_BUTTON_BACK:
            action_clear_finished();
            break;
        case SDL_CONTROLLER_BUTTON_GUIDE:
            action_cycle_filter();
            break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
            s_confirm_stop_id = -1;
            if (s_tab > 0) {
                --s_tab;
            }
            break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
            s_confirm_stop_id = -1;
            if (s_tab < TAB_COUNT - 1) {
                ++s_tab;
            }
            break;
        case SDL_CONTROLLER_BUTTON_DPAD_UP:
            s_confirm_stop_id = -1;
            if (s_tab == TAB_TRANSFERS) {
                if (s_selected > 0) {
                    --s_selected;
                }
            } else if (s_tab == TAB_LOG) {
                int count = log_ring_count();
                int max_scroll = count > UI_LOG_VISIBLE ? count - UI_LOG_VISIBLE : 0;
                if (s_log_scroll < max_scroll) {
                    ++s_log_scroll;
                }
            }
            break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
            s_confirm_stop_id = -1;
            if (s_tab == TAB_TRANSFERS) {
                int indices[UI_MAX_JOBS];
                int fcount = collect_filtered(ui_snapshot(), indices, UI_MAX_JOBS);
                if (s_selected + 1 < fcount) {
                    ++s_selected;
                }
            } else if (s_tab == TAB_LOG) {
                if (s_log_scroll > 0) {
                    --s_log_scroll;
                }
            }
            break;
        case SDL_CONTROLLER_BUTTON_A:
            s_confirm_stop_id = -1;
            if (s_tab == TAB_TRANSFERS) {
                action_pause_resume();
            }
            break;
        case SDL_CONTROLLER_BUTTON_B:
            if (s_tab == TAB_TRANSFERS) {
                action_stop();
            }
            break;
        case SDL_CONTROLLER_BUTTON_X:
            s_confirm_stop_id = -1;
            if (s_tab == TAB_TRANSFERS) {
                action_retry();
            }
            break;
        case SDL_CONTROLLER_BUTTON_Y:
            s_confirm_stop_id = -1;
            if (s_tab == TAB_TRANSFERS) {
                s_details = !s_details;
            }
            break;
        default:
            break;
    }
}

bool ui_init(SDL_Renderer* renderer)
{
    s_renderer = renderer;
    return font_init(renderer);
}

void ui_fini(void)
{
    int i;
    for (i = 0; i < UI_ICON_CACHE; ++i) {
        if (s_icon_cache[i].tex) {
            SDL_DestroyTexture(s_icon_cache[i].tex);
        }
        s_icon_cache[i].tex = NULL;
        s_icon_cache[i].tried = false;
        s_icon_cache[i].job_id = -1;
    }
    font_fini();
}

void ui_frame(SDL_Renderer* r)
{
    char hud[64];
    const struct ui_jobs* jobs = ui_snapshot();

    ++s_frame_seq;
    s_icon_budget = 1; /* at most one icon decode per frame */

    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(r, 0x0B, 0x12, 0x20, 0xFF);
    SDL_RenderClear(r);

    draw_header(r, jobs->count);
    draw_status(r, jobs);

    if (s_tab == TAB_TRANSFERS) {
        draw_transfers_tab(r, jobs);
    } else if (s_tab == TAB_LOG) {
        draw_log_tab(r);
    } else {
        draw_info_tab(r, jobs);
    }

    draw_toast(r);
    draw_footer(r, jobs);

    /* Flight recorder HUD: always visible, drawn last so it stays on top.
     * On a crashing console the last on-screen step plus uptime pinpoints
     * the dying subsystem in any phone video of the failure. */
    diag_hud(hud, sizeof(hud));
    font_draw(r, 12, 4, UI_SCALE_SM, TXT_DIM, hud);

    SDL_RenderPresent(r);
}
