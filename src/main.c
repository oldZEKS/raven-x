#include <Raven.h>

#include "paths.h"
#include "curl_import.h"
#include "session_dpapi.h"
#include "store.h"
#include "http_winhttp.h"
#include "tx_id.h"
#include "graphql.h"
#include "media_cache.h"
#include "media_upload.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#endif

typedef enum StageMode {
    STAGE_FEED    = 0,
    STAGE_SEARCH  = 1,
    STAGE_COMPOSE = 2,
    STAGE_WEBVIEW = 3
} StageMode;

typedef struct AppState {
    XAppPaths      paths;
    XSession       session;
    XGraphQLConfig gql;
    XTxIdState     tx_state;
    XStore        *store;
    XHttpClient   *http;
    XViewer        viewer;
    bool           viewer_ok;

    Rid            window;
    Rid            main_stage;
    Rid            feed_scroll;
    Rid            feed_list;
    Rid            feed_cards_box;
    Rid            feed_footer_box;
    Rid            active_video_slot;
    Rid            search_host;
    Rid            search_input;
    Rid            compose_host;
    Rid            viewer_host;
    Rid            top_bar;
    Rid            compose_editor;
    Rid            compose_attach_lbl;
    Rid            status_label;
    Rid            toast_host;
    Rid            loading_strip;
    Rid            cache_stats;
    Rid            left_action_host;
    Rid            subtab_row;
    Rid            subtab_1;
    Rid            subtab_2;
    Rid            subtab_1_bar;
    Rid            subtab_2_bar;
    Rid            nav_btns[5];
    int            active_nav;

    StageMode      stage_mode;
    XFeedKind      active_feed;
    XTimelinePage  current_page;
    uint32_t       render_gen;
    uint32_t       nav_gen;
    int            visible_limit;
    bool           data_saver;
    bool           fetch_in_flight;

    /* Repost / Quote action sheet state */
    bool           repost_sheet_open;
    bool           compose_open;
    bool           settings_open;
    bool           viewer_open;
    bool           edit_profile_open;
    Rid            edit_name_input;
    Rid            edit_bio_input;
    XTweet         detail_tweet;
    size_t         repost_sheet_idx;

    /* Composer state */
    char           reply_to_id[32];
    char           reply_to_handle[64];
    char           reply_to_text[512];
    char           quote_url[256];
    char           quote_preview[512];
    char           attached_file[512];

    /* Cached SVG icon textures */
    Rid            ic_reply, ic_repost, ic_repost_on, ic_heart, ic_heart_on;
    Rid            ic_bookmark, ic_bookmark_on, ic_image, ic_video, ic_share, ic_compose;
    Rid            ic_grok, ic_back, ic_verified, ic_views, ic_import;
} AppState;

static AppState g_app;

static void on_raven_error(RError code, RSeverity severity, const char *detail) {
    (void)severity;
    fprintf(stderr, "[raven] %s: %s\n", Rerror_to_string(code), detail ? detail : "");
}

static void load_icons(void) {
    g_app.ic_reply       = Rtexture_create_from_file("ui/icons/reply.svg");
    g_app.ic_repost      = Rtexture_create_from_file("ui/icons/repost.svg");
    g_app.ic_repost_on   = Rtexture_create_from_file("ui/icons/repost_active.svg");
    g_app.ic_heart       = Rtexture_create_from_file("ui/icons/heart.svg");
    g_app.ic_heart_on    = Rtexture_create_from_file("ui/icons/heart_active.svg");
    g_app.ic_bookmark    = Rtexture_create_from_file("ui/icons/bookmark.svg");
    g_app.ic_bookmark_on = Rtexture_create_from_file("ui/icons/bookmark_active.svg");
    g_app.ic_image       = Rtexture_create_from_file("ui/icons/image.svg");
    g_app.ic_video       = Rtexture_create_from_file("ui/icons/video.svg");
    g_app.ic_share       = Rtexture_create_from_file("ui/icons/share.svg");
    g_app.ic_compose     = Rtexture_create_from_file("ui/icons/compose.svg");
    g_app.ic_grok        = Rtexture_create_from_file("ui/icons/grok.svg");
    g_app.ic_back        = Rtexture_create_from_file("ui/icons/back.svg");
    g_app.ic_verified    = Rtexture_create_from_file("ui/icons/verified.svg");
    g_app.ic_views       = Rtexture_create_from_file("ui/icons/views.svg");
    g_app.ic_import      = Rtexture_create_from_file("ui/icons/import.svg");
}

static void wrap_text(const char *src, char *dst, size_t dst_sz, int max_cols) {
    if (!src || !dst || dst_sz == 0) return;
    size_t o = 0; int col = 0; size_t last_sp = 0; bool has_sp = false;
    for (const unsigned char *p = (const unsigned char *)src; *p && o + 2 < dst_sz; ++p) {
        if (*p == '\r') continue;
        if (*p == '\n') { dst[o++] = '\n'; col = 0; has_sp = false; continue; }
        if (*p == ' ' || *p == '\t') { last_sp = o; has_sp = true; }
        dst[o++] = (char)*p;
        if ((*p & 0xC0) != 0x80) col++;
        if (col >= max_cols) {
            if (has_sp && last_sp > 0) { dst[last_sp] = '\n'; col = (int)(o - last_sp - 1); has_sp = false; }
            else { dst[o++] = '\n'; col = 0; has_sp = false; }
        }
    }
    dst[o] = '\0';
}

/* UTF-8 display-column truncation (CJK/emoji count as 2 cols) so headers never clip off-screen */
static void truncate_utf8_cols(const char *src, char *dst, size_t dst_sz, int max_cols) {
    if (!dst || dst_sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t o = 0;
    int cols = 0;
    const unsigned char *p = (const unsigned char *)src;
    while (*p && o + 4 < dst_sz) {
        if (*p == '\r' || *p == '\n') { p++; continue; }
        size_t clen = 1;
        int cw = 1;
        if ((*p & 0x80) == 0) { clen = 1; cw = 1; }
        else if ((*p & 0xE0) == 0xC0) { clen = 2; cw = 1; }
        else if ((*p & 0xF0) == 0xE0) { clen = 3; cw = 2; }
        else if ((*p & 0xF8) == 0xF0) { clen = 4; cw = 2; }
        /* Ensure full UTF-8 sequence exists */
        bool valid = true;
        for (size_t k = 1; k < clen; ++k) if (!p[k]) valid = false;
        if (!valid) break;
        if (cols + cw > max_cols) {
            if (o + 4 < dst_sz) { memcpy(dst + o, "\xE2\x80\xA6", 3); o += 3; }
            break;
        }
        if (o + clen + 4 >= dst_sz) break;
        for (size_t k = 0; k < clen; ++k) dst[o++] = (char)p[k];
        cols += cw;
        p += clen;
    }
    dst[o] = '\0';
}

/* Collapse excessive blank lines & let Raven's native Rlabel_set_wrap(1) do pixel-accurate wrapping */
static void normalize_tweet_text(const char *src, char *dst, size_t dst_sz) {
    if (!dst || dst_sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') src++;
    size_t o = 0;
    int nl_run = 0;
    for (const char *p = src; *p && o + 1 < dst_sz; ++p) {
        if (*p == '\r') continue;
        if (*p == '\n') {
            nl_run++;
            if (nl_run > 2) continue;
        } else {
            nl_run = 0;
        }
        dst[o++] = *p;
    }
    while (o > 0 && (dst[o - 1] == ' ' || dst[o - 1] == '\t' || dst[o - 1] == '\n')) o--;
    dst[o] = '\0';
}

static bool make_preview(const char *wrapped, char *out, size_t out_sz, int max_lines, size_t max_chars) {
    int lines = 1; size_t o = 0;
    for (const char *p = wrapped; *p && o + 5 < out_sz; ++p) {
        if (*p == '\n') { lines++; if (lines > max_lines) { memcpy(out + o, "...", 4); return true; } }
        if (o >= max_chars && ((*p & 0xC0) != 0x80)) { memcpy(out + o, "...", 4); return true; }
        out[o++] = *p;
    }
    out[o] = '\0';
    return false;
}

static void format_short_time(const char *created_at, char *out, size_t out_sz) {
    static const char *MONS[] = {"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
    char dow[8], mon[8]; int day = 0, hh = 0, mm = 0, ss = 0, year = 0;
    if (sscanf(created_at, "%7s %7s %d %d:%d:%d %*s %d", dow, mon, &day, &hh, &mm, &ss, &year) != 7) {
        snprintf(out, out_sz, "%s", created_at); return;
    }
    int m = 0; for (int i = 0; i < 12; ++i) if (strcmp(mon, MONS[i]) == 0) { m = i; break; }
    struct tm t = {0}; t.tm_year = year - 1900; t.tm_mon = m; t.tm_mday = day;
    t.tm_hour = hh; t.tm_min = mm; t.tm_sec = ss;
#ifdef _WIN32
    time_t ts = _mkgmtime(&t);
#else
    time_t ts = timegm(&t);
#endif
    int64_t diff = (int64_t)time(NULL) - (int64_t)ts;
    if (diff < 60)         snprintf(out, out_sz, "now");
    else if (diff < 3600)  snprintf(out, out_sz, "%lldm", (long long)(diff / 60));
    else if (diff < 86400) snprintf(out, out_sz, "%lldh", (long long)(diff / 3600));
    else                   snprintf(out, out_sz, "%s %d", mon, day);
}

static void format_count(int32_t n, char *out, size_t out_sz) {
    if (n <= 0)            out[0] = '\0';
    else if (n >= 10000000) snprintf(out, out_sz, "%dM", n / 1000000);
    else if (n >= 1000000)  snprintf(out, out_sz, "%.1fM", n / 1000000.0);
    else if (n >= 10000)    snprintf(out, out_sz, "%dK", n / 1000);
    else if (n >= 1000)     snprintf(out, out_sz, "%.1fK", n / 1000.0);
    else                    snprintf(out, out_sz, "%d", n);
}

/* Exact count with thousands separators, like X's post detail ("3,119 Views") */
static void format_views_exact(int32_t n, char *out, size_t out_sz) {
    if (n <= 0) { out[0] = '\0'; return; }
    char digits[16];
    snprintf(digits, sizeof(digits), "%d", n);
    size_t len = strlen(digits), o = 0;
    for (size_t i = 0; i < len && o + 2 < out_sz; ++i) {
        if (i > 0 && (len - i) % 3 == 0) out[o++] = ',';
        out[o++] = digits[i];
    }
    out[o] = '\0';
}

/* "12:16 AM · Dec 8, 2026" in local time, from X's "Tue Dec 08 12:16:00 +0000 2026" */
static void format_full_time(const char *created_at, char *out, size_t out_sz) {
    static const char *MONS[] = {"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
    char dow[8], mon[8]; int day = 0, hh = 0, mm = 0, ss = 0, year = 0;
    if (sscanf(created_at, "%7s %7s %d %d:%d:%d %*s %d", dow, mon, &day, &hh, &mm, &ss, &year) != 7) {
        snprintf(out, out_sz, "%s", created_at);
        return;
    }
    int m = 0; for (int i = 0; i < 12; ++i) if (strcmp(mon, MONS[i]) == 0) { m = i; break; }
    struct tm t = {0};
    t.tm_year = year - 1900; t.tm_mon = m; t.tm_mday = day;
    t.tm_hour = hh; t.tm_min = mm; t.tm_sec = ss;
#ifdef _WIN32
    time_t ts = _mkgmtime(&t);
    struct tm lt;
    localtime_s(&lt, &ts);
#else
    time_t ts = timegm(&t);
    struct tm lt = *localtime(&ts);
#endif
    int hour12 = lt.tm_hour % 12; if (hour12 == 0) hour12 = 12;
    snprintf(out, out_sz, "%d:%02d %s · %s %d, %d",
             hour12, lt.tm_min, lt.tm_hour < 12 ? "AM" : "PM",
             MONS[lt.tm_mon], lt.tm_mday, lt.tm_year + 1900);
}

static void format_bytes(int64_t b, char *out, size_t out_sz) {
    if (b <= 0)              snprintf(out, out_sz, "Media");
    else if (b >= 1048576)   snprintf(out, out_sz, "%.1f MB", b / 1048576.0);
    else if (b >= 1024)      snprintf(out, out_sz, "%lld KB", (long long)(b / 1024));
    else                     snprintf(out, out_sz, "%lld B", (long long)b);
}

static uint32_t g_toast_gen = 0;

static void on_toast_expire_ui(void *user) {
    uint32_t gen = (uint32_t)(uintptr_t)user;
    if (gen == g_toast_gen && g_app.toast_host != R_INVALID_ID) {
        Rwidget_clear_children(g_app.toast_host);
    }
}

static void toast_timer_worker(void *user) {
#ifdef _WIN32
    Sleep(3000);
#endif
    Rtask_post(on_toast_expire_ui, user);
}

static void update_status(const char *msg) {
    if (g_app.toast_host == R_INVALID_ID) return;
    g_toast_gen++;
    Rwidget_clear_children(g_app.toast_host);
    if (!msg || !msg[0]) return;

    Rid pill = Rwidget_create(R_WIDGET_BORDER);
    Rborder_set_corner_radius(pill, 20, 20, 20, 20);
    Rwidget_set_color(pill, R_COLOR_PANEL, 0.09f, 0.10f, 0.12f, 0.94f);
    Rwidget_set_color(pill, R_COLOR_BORDER, 0.22f, 0.25f, 0.28f, 0.90f);
    Rid lbl = Rlabel_create(msg);
    Rslot_set_padding(lbl, 16, 8, 16, 8);
    Rwidget_set_color(lbl, R_COLOR_TEXT, 0.94f, 0.95f, 0.96f, 1.0f);
    Rwidget_add_child(pill, lbl);
    Rwidget_play_transition(pill, R_TRANSITION_FLY_UP, 0.0f);
    Rwidget_add_child(g_app.toast_host, pill);
    Rtask_run_async(toast_timer_worker, (void *)(uintptr_t)g_toast_gen);
}

/* iPhone-style activity hint: animated strip in the header + indeterminate taskbar progress. */
static void update_loading(bool on) {
    if (g_app.loading_strip != R_INVALID_ID) {
        Rwidget_set_visibility(g_app.loading_strip, on ? R_VISIBLE : R_COLLAPSED);
        if (on) Rwidget_play_transition(g_app.loading_strip, R_TRANSITION_DROP, 0.0f);
    }
    if (g_app.window != R_INVALID_ID)
        Rwindow_set_taskbar_progress(g_app.window, on ? R_TASKBAR_PROGRESS_INDETERMINATE : R_TASKBAR_PROGRESS_NONE, 0.0f);
}

/* In post/profile sub-views the main X header goes away (like the iPhone app). */
static void set_top_bar_visible(bool on) {
    if (g_app.top_bar != R_INVALID_ID)
        Rwidget_set_visibility(g_app.top_bar, on ? R_VISIBLE : R_COLLAPSED);
}


static Rid make_bold_label(const char *text) {
    char buf[300];
    size_t o = 0;
    buf[o++] = '*'; buf[o++] = '*';
    for (const char *p = text ? text : ""; *p && o + 4 < sizeof(buf); ++p) {
        if (*p == '*' || *p == '_' || *p == '`') continue;
        buf[o++] = *p;
    }
    buf[o++] = '*'; buf[o++] = '*';
    buf[o] = '\0';
    Rid lbl = Rlabel_create(buf);
    Rlabel_set_markdown(lbl, R_TRUE);
    Rwidget_set_color(lbl, R_COLOR_TEXT, 0.96f, 0.97f, 0.98f, 1.0f);
    return lbl;
}

static Rid make_icon_button_ex(Rid icon_tex, const char *label_txt, RButtonClickedCallback cb, void *user, Rid *out_img, Rid *out_lbl) {
    Rid btn = Rbutton_create("");
    Rid row = Rwidget_create(R_WIDGET_HBOX);
    Rpanel_set_spacing(row, 4);
    Rslot_set_valign(row, R_VALIGN_CENTER);
    if (icon_tex != R_INVALID_ID) {
        Rid img = Rwidget_create(R_WIDGET_IMAGE);
        Rimage_set_texture(img, icon_tex);
        Rwidget_add_child(row, img);
        if (out_img) *out_img = img;
    }
    if ((label_txt && label_txt[0]) || out_lbl) {
        Rid lbl = Rlabel_create(label_txt ? label_txt : "");
        Rwidget_set_color(lbl, R_COLOR_TEXT, 0.48f, 0.51f, 0.54f, 1.0f);
        Rwidget_add_child(row, lbl);
        if (out_lbl) *out_lbl = lbl;
    }
    Rwidget_add_child(btn, row);
    if (cb) Rbutton_set_clicked_callback(btn, cb, user);
    return btn;
}

static Rid make_icon_button(Rid icon_tex, const char *label_txt, RButtonClickedCallback cb, void *user) {    Rid btn = Rbutton_create("");
    Rid row = Rwidget_create(R_WIDGET_HBOX);
    Rpanel_set_spacing(row, 4);
    Rslot_set_valign(row, R_VALIGN_CENTER);
    if (icon_tex != R_INVALID_ID) {
        Rid img = Rwidget_create(R_WIDGET_IMAGE);
        Rimage_set_texture(img, icon_tex);
        Rwidget_add_child(row, img);
    }
    if (label_txt && label_txt[0]) Rwidget_add_child(row, Rlabel_create(label_txt));
    Rwidget_add_child(btn, row);
    if (cb) Rbutton_set_clicked_callback(btn, cb, user);
    return btn;
}

/* Forward declarations */
static void render_feed(const char *filter_text);
static void rebuild_overlay(void);
static void open_full_composer(void);
static void trigger_sync(bool load_older);
static void update_tab_emphasis(void);
static void update_left_header(void);
static void set_feed_tabs_visible(bool on);
/* Natural-width action item followed by a flexible spacer: prevents numbers like 12.1K and 1.5M from EVER overlapping */
static void add_action_slot(Rid acts, Rid w) {
    Rwidget_add_child(acts, w);
    Rid sp = Rlabel_create("");
    Rslot_set_fill(sp, 1.0f);
    Rwidget_add_child(acts, sp);
}

static void on_open_tweet_detail(Rid btn, void *user);
static void on_profile_clicked(Rid btn, void *user);
static void on_open_viewer_clicked(Rid btn, void *user);
static void on_open_quote_clicked(Rid btn, void *user);
static void on_ask_grok_clicked(Rid btn, void *user);
static int  g_reply_sort = 0;
static bool g_drafts_open = false;
static char g_compose_prefill[2048] = {0};
static XTimelinePage g_thread_orig = {0};
static void on_cycle_reply_sort(Rid btn, void *u);
static void on_viewer_avatar_clicked(Rid btn, void *u);
static void show_webview_stage(const char *url, const char *label);
static void update_nav_emphasis(int active);
static Rid  make_raven_icon(const char *name, int size);
static void open_profile_view_from_tweet(const XTweet *t);
static void on_view_quotes_clicked(Rid btn, void *u);
static void on_toggle_data_saver(Rid btn, void *user);
static void on_refresh_ids(Rid btn, void *user);
static void on_sign_out(Rid btn, void *user);
static void on_close_settings(Rid btn, void *user);
static void on_settings_import_curl(Rid btn, void *user);
static void on_paste_curl(Rid s, const char *a, void *u);
static void on_open_edit_profile(Rid btn, void *u);
static void on_save_profile(Rid btn, void *u);
static void on_cancel_edit_profile(Rid btn, void *u);
static void on_viewer_avatar_clicked(Rid btn, void *u);
static void on_open_bookmarks(Rid btn, void *u);
static void on_delete_tweet_clicked(Rid btn, void *user);
static void on_profile_mute(Rid btn, void *u);
static void on_profile_block(Rid btn, void *u);
static void on_search_product_tab(Rid btn, void *u);

/* --- Async Media Jobs (Avatar, Blurred Preview + HEAD Size, Full-Res Download) --- */
typedef enum MediaJobKind { MJOB_AVATAR, MJOB_BLUR_PREVIEW, MJOB_FULL_MEDIA } MediaJobKind;

typedef struct CardCtx {
    uint32_t gen;
    size_t   idx;
    Rid      media_slot;
    Rid      body_label;
    Rid      like_img;
    Rid      like_lbl;
    Rid      repost_img;
    Rid      repost_lbl;
    Rid      bmark_img;
    char     media_path[512];
    bool     media_is_video;
    bool     expanded;
} CardCtx;

static CardCtx g_cards[128];

typedef struct MediaJob {
    MediaJobKind kind;
    uint32_t     gen;
    Rid          target;
    Rid          size_badge;
    char         url[512];
    char         local_path[512];
    int64_t      full_bytes;
    int          avatar_px;
    bool         is_video;
    bool         ok;
    bool         openable;
    bool         persistent;
    size_t       idx;
} MediaJob;

/* --- UI-thread in-memory GPU texture + preview-size LRU cache --- */
#define TEX_CACHE_CAP 256
typedef struct TexCacheEntry {
    uint64_t key;
    Rid      tex;
    int64_t  full_bytes;
    uint32_t last_use;
} TexCacheEntry;

static TexCacheEntry g_tex_cache[TEX_CACHE_CAP];
static uint32_t      g_tex_use_clock = 1;

static uint64_t tex_cache_hash(MediaJobKind kind, int avatar_px, const char *url) {
    uint64_t h = 14695981039346656037ULL;
    h ^= (uint64_t)kind; h *= 1099511628211ULL;
    h ^= (uint64_t)(avatar_px > 0 ? avatar_px : 0); h *= 1099511628211ULL;
    if (url) {
        while (*url) { h ^= (unsigned char)*url++; h *= 1099511628211ULL; }
    }
    return h ? h : 1ULL;
}

static bool tex_cache_get(uint64_t key, Rid *out_tex, int64_t *out_bytes) {
    for (int i = 0; i < TEX_CACHE_CAP; ++i) {
        if (g_tex_cache[i].key == key && g_tex_cache[i].tex != R_INVALID_ID) {
            g_tex_cache[i].last_use = ++g_tex_use_clock;
            if (out_tex) *out_tex = g_tex_cache[i].tex;
            if (out_bytes) *out_bytes = g_tex_cache[i].full_bytes;
            return true;
        }
    }
    return false;
}

static void tex_cache_put(uint64_t key, Rid tex, int64_t full_bytes) {
    if (!key || tex == R_INVALID_ID) return;
    int victim = 0;
    uint32_t oldest = UINT32_MAX;
    for (int i = 0; i < TEX_CACHE_CAP; ++i) {
        if (g_tex_cache[i].key == key) {
            g_tex_cache[i].tex = tex;
            g_tex_cache[i].full_bytes = full_bytes;
            g_tex_cache[i].last_use = ++g_tex_use_clock;
            return;
        }
        if (g_tex_cache[i].key == 0) { victim = i; break; }
        if (g_tex_cache[i].last_use < oldest) { oldest = g_tex_cache[i].last_use; victim = i; }
    }
    g_tex_cache[victim].key = key;
    g_tex_cache[victim].tex = tex;
    g_tex_cache[victim].full_bytes = full_bytes;
    g_tex_cache[victim].last_use = ++g_tex_use_clock;
}

static void media_pool_push(MediaJob *job);

static void queue_avatar_or_cached(Rid target, const char *url, int avatar_px, bool persistent) {
    if (!url || !url[0] || target == R_INVALID_ID) return;
    int px = avatar_px > 0 ? avatar_px : 40;
    uint64_t key = tex_cache_hash(MJOB_AVATAR, px, url);
    Rid cached_tex = R_INVALID_ID;
    if (tex_cache_get(key, &cached_tex, NULL)) {
        Rimage_set_texture(target, cached_tex);
        return;
    }
    MediaJob *aj = (MediaJob *)calloc(1, sizeof(MediaJob));
    if (aj) {
        aj->kind = MJOB_AVATAR;
        aj->avatar_px = px;
        aj->gen = g_app.render_gen;
        aj->persistent = persistent;
        aj->target = target;
        snprintf(aj->url, sizeof(aj->url), "%s", url);
        media_pool_push(aj);
    }
}

static void queue_blur_or_cached(Rid target, Rid size_badge, const char *url, bool is_video) {
    if (!url || !url[0] || target == R_INVALID_ID) return;
    uint64_t key = tex_cache_hash(MJOB_BLUR_PREVIEW, is_video ? 1 : 0, url);
    Rid cached_tex = R_INVALID_ID;
    int64_t cached_bytes = -1;
    if (tex_cache_get(key, &cached_tex, &cached_bytes)) {
        Rimage_set_texture(target, cached_tex);
        if (size_badge != R_INVALID_ID) {
            char sz_txt[32];
            format_bytes(cached_bytes, sz_txt, sizeof(sz_txt));
            Rlabel_set_text(size_badge, sz_txt);
        }
        return;
    }
    MediaJob *bj = (MediaJob *)calloc(1, sizeof(MediaJob));
    if (bj) {
        bj->kind = MJOB_BLUR_PREVIEW;
        bj->gen = g_app.render_gen;
        bj->target = target;
        bj->size_badge = size_badge;
        bj->is_video = is_video;
        snprintf(bj->url, sizeof(bj->url), "%s", url);
        media_pool_push(bj);
    }
}

static void on_media_ready_ui(void *user) {
    MediaJob *job = (MediaJob *)user;
    if (job->ok && (job->gen == g_app.render_gen || job->persistent) && job->target != R_INVALID_ID) {
        if (job->kind == MJOB_AVATAR || job->kind == MJOB_BLUR_PREVIEW) {
            int kpx = (job->kind == MJOB_AVATAR) ? (job->avatar_px ? job->avatar_px : 40) : (job->is_video ? 1 : 0);
            uint64_t key = tex_cache_hash(job->kind, kpx, job->url);
            Rid tex = R_INVALID_ID;
            if (!tex_cache_get(key, &tex, NULL)) {
                tex = Rtexture_create_from_file_async(job->local_path);
                tex_cache_put(key, tex, job->full_bytes);
            }
            Rimage_set_texture(job->target, tex);
            if (job->kind == MJOB_BLUR_PREVIEW && job->size_badge != R_INVALID_ID) {
                char sz_txt[32];
                format_bytes(job->full_bytes, sz_txt, sizeof(sz_txt));
                Rlabel_set_text(job->size_badge, sz_txt);
            }
        } else if (job->kind == MJOB_FULL_MEDIA) {
            if (job->is_video && g_app.active_video_slot != R_INVALID_ID && g_app.active_video_slot != job->target) {
                Rwidget_clear_children(g_app.active_video_slot);
                Rid paused = Rlabel_create("Video closed to save memory");
                Rwidget_set_color(paused, R_COLOR_TEXT, 0.48f, 0.51f, 0.54f, 1.0f);
                Rslot_set_padding(paused, 8, 8, 8, 8);
                Rwidget_add_child(g_app.active_video_slot, paused);
                g_app.active_video_slot = R_INVALID_ID;
            }
            Rwidget_clear_children(job->target);
            Rid media;
            if (job->is_video) {
                Rid vov = Rwidget_create(R_WIDGET_OVERLAY);
                Rslot_set_halign(vov, R_HALIGN_FILL);
                Rwidget_set_attribute(vov, "Height", "340");
                Rid vid = Rvideo_view_create();
                Rvideo_view_set_controls(vid, R_TRUE);
                Rvideo_view_load_file(vid, job->local_path);
                Rslot_set_fill(vid, 1.0f);
                Rslot_set_halign(vid, R_HALIGN_FILL);
                Rwidget_set_attribute(vid, "Height", "340");
                Rwidget_add_child(vov, vid);
                g_app.active_video_slot = job->target;
                if (job->openable && job->idx < 128) {
                    CardCtx *c = &g_cards[job->idx];
                    snprintf(c->media_path, sizeof(c->media_path), "%s", job->local_path);
                    c->media_is_video = true;
                    Rid fpill = Rwidget_create(R_WIDGET_BORDER);
                    Rborder_set_corner_radius(fpill, 12, 12, 12, 12);
                    Rwidget_set_color(fpill, R_COLOR_PANEL, 0.0f, 0.0f, 0.0f, 0.72f);
                    Rwidget_set_color(fpill, R_COLOR_BORDER, 1.0f, 1.0f, 1.0f, 0.16f);
                    Rslot_set_halign(fpill, R_HALIGN_RIGHT);
                    Rslot_set_valign(fpill, R_VALIGN_TOP);
                    Rslot_set_padding(fpill, 0, 8, 8, 0);
                    Rid fbtn = Rbutton_create("?");
                    Rslot_set_padding(fbtn, 8, 4, 8, 4);
                    Rbutton_set_clicked_callback(fbtn, on_open_viewer_clicked, c);
                    Rwidget_add_child(fpill, fbtn);
                    Rwidget_add_child(vov, fpill);
                }
                media = vov;
                Rwidget_play_transition(media, R_TRANSITION_FADE, 0.0f);
                Rwidget_add_child(job->target, media);
            } else {
                Rid frame = Rwidget_create(R_WIDGET_BORDER);
                Rborder_set_corner_radius(frame, 12, 12, 12, 12);
                Rwidget_set_color(frame, R_COLOR_BORDER, 0.184f, 0.200f, 0.212f, 0.6f);
                Rslot_set_halign(frame, R_HALIGN_FILL);
                media = Rwidget_create(R_WIDGET_IMAGE);
                Rimage_set_texture(media, Rtexture_create_from_file_async(job->local_path));
                Rimage_set_stretch(media, R_STRETCH_FIT);
                Rslot_set_fill(media, 1.0f);
                Rslot_set_halign(media, R_HALIGN_FILL);
                Rwidget_add_child(frame, media);
                Rwidget_play_transition(frame, R_TRANSITION_FADE, 0.0f);
                if (job->openable && job->idx < 128) {
                    CardCtx *c = &g_cards[job->idx];
                    snprintf(c->media_path, sizeof(c->media_path), "%s", job->local_path);
                    c->media_is_video = false;
                    Rid open_btn = Rbutton_create("");
                    Rslot_set_halign(open_btn, R_HALIGN_FILL);
                    Rwidget_add_child(open_btn, frame);
                    Rbutton_set_clicked_callback(open_btn, on_open_viewer_clicked, c);
                    Rwidget_add_child(job->target, open_btn);
                } else {
                    Rwidget_add_child(job->target, frame);
                }
            }
        }
    }
    free(job);
}

/* --- Fullscreen media viewer --- */
static void on_close_viewer(Rid btn, void *u) {
    (void)btn; (void)u;
    g_app.viewer_open = false;
    if (g_app.viewer_host != R_INVALID_ID) Rwidget_clear_children(g_app.viewer_host);
}

static void on_escape(Rid s, const char *a, void *u) {
    (void)s; (void)a; (void)u;
    if (g_app.viewer_open) { on_close_viewer(R_INVALID_ID, NULL); return; }
    if (g_app.settings_open || g_app.compose_open || g_app.repost_sheet_open || g_app.edit_profile_open) {
        g_app.settings_open = false;
        g_app.compose_open = false;
        g_app.repost_sheet_open = false;
        g_app.edit_profile_open = false;
        g_drafts_open = false;
        rebuild_overlay();
    }
}

static char g_viewer_path[512] = {0};

static void on_open_viewer_external(Rid btn, void *u) {
    (void)btn; (void)u;
#ifdef _WIN32
    if (g_viewer_path[0]) ShellExecuteA(NULL, "open", g_viewer_path, NULL, NULL, SW_SHOWNORMAL);
#endif
}

static void open_media_viewer(const char *path, bool is_video) {
    if (!path || !path[0] || g_app.viewer_host == R_INVALID_ID) return;
    Rwidget_clear_children(g_app.viewer_host);

    Rid bg = Rwidget_create(R_WIDGET_BORDER);
    Rborder_set_corner_radius(bg, 0, 0, 0, 0);
    Rwidget_set_color(bg, R_COLOR_PANEL, 0.0f, 0.0f, 0.0f, 1.0f);
    Rwidget_set_color(bg, R_COLOR_BORDER, 0.0f, 0.0f, 0.0f, 0.0f);
    Rslot_set_fill(bg, 1.0f);
    Rslot_set_halign(bg, R_HALIGN_FILL);

    Rid ov = Rwidget_create(R_WIDGET_OVERLAY);
    Rslot_set_fill(ov, 1.0f);
    Rslot_set_halign(ov, R_HALIGN_FILL);
    Rwidget_add_child(bg, ov);

    Rid media = Rwidget_create(R_WIDGET_VBOX);
    Rslot_set_fill(media, 1.0f);
    Rslot_set_halign(media, R_HALIGN_FILL);
    Rslot_set_valign(media, R_VALIGN_CENTER);
    Rslot_set_padding(media, 8, 56, 8, 24);
    Rwidget_add_child(ov, media);

    if (is_video) {
        Rid vid = Rvideo_view_create();
        Rvideo_view_set_controls(vid, R_TRUE);
        Rvideo_view_load_file(vid, path);
        Rslot_set_fill(vid, 1.0f);
        Rslot_set_halign(vid, R_HALIGN_FILL);
        Rwidget_add_child(media, vid);
    } else {
        Rid img = Rwidget_create(R_WIDGET_IMAGE);
        Rimage_set_texture(img, Rtexture_create_from_file_async(path));
        Rimage_set_stretch(img, R_STRETCH_FIT);
        Rslot_set_fill(img, 1.0f);
        Rslot_set_halign(img, R_HALIGN_CENTER);
        Rslot_set_valign(img, R_VALIGN_CENTER);
        Rwidget_add_child(media, img);
    }

    /* Floating top-left close pill over pure black canvas */
    Rid top = Rwidget_create(R_WIDGET_HBOX);
    Rslot_set_halign(top, R_HALIGN_FILL);
    Rslot_set_valign(top, R_VALIGN_TOP);
    Rslot_set_padding(top, 16, 16, 16, 8);
    Rid cpill = Rwidget_create(R_WIDGET_BORDER);
    Rborder_set_corner_radius(cpill, 16, 16, 16, 16);
    Rwidget_set_color(cpill, R_COLOR_PANEL, 0.12f, 0.13f, 0.15f, 0.88f);
    Rwidget_set_color(cpill, R_COLOR_BORDER, 1.0f, 1.0f, 1.0f, 0.14f);
    Rid close = Rbutton_create("✕");
    Rslot_set_padding(close, 12, 8, 12, 8);
    Rbutton_set_clicked_callback(close, on_close_viewer, NULL);
    Rwidget_add_child(cpill, close);
    Rwidget_add_child(top, cpill);
    Rwidget_add_child(ov, top);

    Rwidget_play_transition(bg, R_TRANSITION_FADE, 0.0f);
    g_app.viewer_open = true;
    Rwidget_add_child(g_app.viewer_host, bg);
}

static void on_open_viewer_clicked(Rid btn, void *user) {
    (void)btn;
    CardCtx *c = (CardCtx *)user;
    if (!c || c->gen != g_app.render_gen || !c->media_path[0]) return;
    if (c->media_is_video && c->media_slot != R_INVALID_ID) {
        Rwidget_clear_children(c->media_slot);
        if (g_app.active_video_slot == c->media_slot) g_app.active_video_slot = R_INVALID_ID;
    }
    open_media_viewer(c->media_path, c->media_is_video);
}

static void media_worker(void *user) {
    MediaJob *job = (MediaJob *)user;
    if (job->kind == MJOB_AVATAR) {
        job->ok = x_media_cache_resolve(g_app.store, g_app.http, g_app.paths.media_dir,
                                        job->url, job->avatar_px ? job->avatar_px : 40, job->local_path, sizeof(job->local_path));
    } else if (job->kind == MJOB_BLUR_PREVIEW) {
        job->ok = x_media_cache_blurred_preview(g_app.store, g_app.http, g_app.paths.media_dir,
                                                job->url, job->is_video,
                                                job->local_path, sizeof(job->local_path),
                                                &job->full_bytes);
    } else {
        job->ok = x_media_cache_resolve(g_app.store, g_app.http, g_app.paths.media_dir,
                                        job->url, 0, job->local_path, sizeof(job->local_path));
    }
    Rtask_post(on_media_ready_ui, job);
}

/* --- Bounded media worker pool: at most MEDIA_POOL_THREADS downloads/decodes at once,
       so a feed render with 80+ avatars and previews never floods the shared pool. --- */
#define MEDIA_POOL_THREADS 3
#define MEDIA_QUEUE_CAP     256
static MediaJob *g_media_queue[MEDIA_QUEUE_CAP];
static int g_media_head, g_media_tail, g_media_count;
static CRITICAL_SECTION g_media_lock;
static CONDITION_VARIABLE g_media_cv;
static bool g_media_stop;

static void media_pool_push(MediaJob *job) {
    if (!job) return;
    EnterCriticalSection(&g_media_lock);
    if (g_media_count < MEDIA_QUEUE_CAP) {
        g_media_queue[g_media_tail] = job;
        g_media_tail = (g_media_tail + 1) % MEDIA_QUEUE_CAP;
        g_media_count++;
        WakeConditionVariable(&g_media_cv);
    } else {
        free(job);
    }
    LeaveCriticalSection(&g_media_lock);
}

static volatile LONG g_active_render_gen = 0;

static void media_pool_purge_stale(uint32_t current_gen) {
    InterlockedExchange(&g_active_render_gen, (LONG)current_gen);
    EnterCriticalSection(&g_media_lock);
    int kept = 0;
    MediaJob *tmp[MEDIA_QUEUE_CAP];
    for (int i = 0; i < g_media_count; ++i) {
        MediaJob *j = g_media_queue[(g_media_head + i) % MEDIA_QUEUE_CAP];
        if (j->persistent || j->gen == current_gen) {
            tmp[kept++] = j;
        } else {
            free(j);
        }
    }
    for (int i = 0; i < kept; ++i) g_media_queue[i] = tmp[i];
    g_media_head = 0;
    g_media_tail = kept % MEDIA_QUEUE_CAP;
    g_media_count = kept;
    LeaveCriticalSection(&g_media_lock);
}

static void bump_render_gen(void) {
    g_app.render_gen++;
    g_app.nav_gen++;
    g_app.active_video_slot = R_INVALID_ID;
    g_app.feed_cards_box = R_INVALID_ID;
    g_app.feed_footer_box = R_INVALID_ID;
    media_pool_purge_stale(g_app.render_gen);
}

static DWORD WINAPI media_pool_thread(LPVOID param) {
    (void)param;
#ifdef _WIN32
    HRESULT com_hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    bool com_ok = SUCCEEDED(com_hr);
#endif
    for (;;) {
        EnterCriticalSection(&g_media_lock);
        while (g_media_count == 0 && !g_media_stop) {
            SleepConditionVariableCS(&g_media_cv, &g_media_lock, INFINITE);
        }
        if (g_media_stop && g_media_count == 0) {
            LeaveCriticalSection(&g_media_lock);
            break;
        }
        MediaJob *job = g_media_queue[g_media_head];
        g_media_head = (g_media_head + 1) % MEDIA_QUEUE_CAP;
        g_media_count--;
        LeaveCriticalSection(&g_media_lock);

        uint32_t cur_gen = (uint32_t)InterlockedCompareExchange(&g_active_render_gen, 0, 0);
        if (!job->persistent && cur_gen != 0 && job->gen != cur_gen) {
            free(job);
            continue;
        }
        media_worker(job);
    }
#ifdef _WIN32
    if (com_ok) CoUninitialize();
#endif
    return 0;
}

static void media_pool_start(void) {
    InitializeCriticalSection(&g_media_lock);
    InitializeConditionVariable(&g_media_cv);
    for (int i = 0; i < MEDIA_POOL_THREADS; ++i) {
        HANDLE h = CreateThread(NULL, 0, media_pool_thread, NULL, 0, NULL);
        if (h) CloseHandle(h);
    }
}

static void media_pool_stop(void) {
    EnterCriticalSection(&g_media_lock);
    g_media_stop = true;
    WakeAllConditionVariable(&g_media_cv);
    LeaveCriticalSection(&g_media_lock);
}

static void on_toggle_show_more(Rid btn, void *user) {
    CardCtx *c = (CardCtx *)user;
    if (!c || c->gen != g_app.render_gen || c->idx >= g_app.current_page.count) return;
    const XTweet *t = &g_app.current_page.tweets[c->idx];
    c->expanded = !c->expanded;
    char wrapped[4608];
    normalize_tweet_text(t->text, wrapped, sizeof(wrapped));
    if (c->expanded) {
        Rlabel_set_text(c->body_label, wrapped);
        Rbutton_set_text(btn, "Show less");
    } else {
        char preview[512];
        make_preview(wrapped, preview, sizeof(preview), 5, 220);
        Rlabel_set_text(c->body_label, preview);
        Rbutton_set_text(btn, "Show more");
    }
    Rwidget_play_transition(c->body_label, R_TRANSITION_FADE, 0.0f);
}

static void on_load_media_clicked(Rid btn, void *user) {
    CardCtx *c = (CardCtx *)user;
    if (!c || c->gen != g_app.render_gen || c->idx >= g_app.current_page.count) return;
    const XTweet *t = &g_app.current_page.tweets[c->idx];
    if (!t->media_url[0]) return;
    Rbutton_set_text(btn, "Loading...");
    MediaJob *job = (MediaJob *)calloc(1, sizeof(MediaJob));
    if (!job) return;
    job->kind = MJOB_FULL_MEDIA;
    job->gen = c->gen;
    job->target = c->media_slot;
    job->idx = c->idx;
    job->openable = true;
    job->is_video = (t->media_type == X_MEDIA_VIDEO);
    snprintf(job->url, sizeof(job->url), "%s", t->media_url);
    media_pool_push(job);
}

/* --- Mutations --- */
typedef enum MutKind { MUT_LIKE, MUT_REPOST, MUT_BOOKMARK, MUT_POST, MUT_DELETE } MutKind;
typedef struct MutJob {
    MutKind kind;
    char    tweet_id[32];
    char    text[2048];
    char    quote_url[256];
    char    media_path[512];
    bool    target_state;
    int     http_status;
    bool    ok;
} MutJob;

static void on_mut_done_ui(void *user) {
    MutJob *mj = (MutJob *)user;
    update_loading(false);
    if (mj->kind == MUT_POST) {
        if (mj->ok) {
            update_status("Posted!");
            g_app.attached_file[0] = '\0';
            g_app.reply_to_id[0] = '\0';
            g_app.reply_to_handle[0] = '\0';
            g_app.quote_url[0] = '\0';
            g_app.quote_preview[0] = '\0';
            g_app.compose_open = false;
            set_top_bar_visible(true);
            set_feed_tabs_visible(true);
            render_feed(NULL);
            rebuild_overlay();
            trigger_sync(false);
        } else {
            char msg[96];
            snprintf(msg, sizeof(msg), "Post failed (HTTP %d)", mj->http_status);
            update_status(msg);
        }
    } else if (mj->kind == MUT_DELETE) {
        if (mj->ok) {
            x_store_delete_tweet(g_app.store, mj->tweet_id);
            update_status("Post deleted");
            set_top_bar_visible(true);
            set_feed_tabs_visible(true);
            render_feed(NULL);
        } else {
            char msg[96]; snprintf(msg, sizeof(msg), "Delete failed (HTTP %d)", mj->http_status);
            update_status(msg);
        }
    } else if (!mj->ok) {
        char msg[96];
        snprintf(msg, sizeof(msg), "Action failed (HTTP %d)", mj->http_status);
        update_status(msg);
    }
    free(mj);
}

static void mut_worker(void *user) {
    MutJob *mj = (MutJob *)user;
    if (!g_app.tx_state.initialized)
        x_tx_id_bootstrap(g_app.http, g_app.paths.tx_cache_path, &g_app.tx_state);
    if (!g_app.gql.favorite_tweet_id[0] || !g_app.gql.create_tweet_id[0]) {
        if (x_graphql_discover_ids(g_app.http, &g_app.gql))
            x_graphql_save_config(g_app.paths.graphql_cache_path, &g_app.gql);
    }
    switch (mj->kind) {
        case MUT_LIKE:
            mj->ok = x_graphql_toggle_like(g_app.http, &g_app.gql, &g_app.session,
                                           &g_app.tx_state, mj->tweet_id, mj->target_state, &mj->http_status);
            break;
        case MUT_REPOST:
            mj->ok = x_graphql_toggle_repost(g_app.http, &g_app.gql, &g_app.session,
                                             &g_app.tx_state, mj->tweet_id, mj->target_state, &mj->http_status);
            break;
        case MUT_BOOKMARK:
            mj->ok = x_graphql_toggle_bookmark(g_app.http, &g_app.gql, &g_app.session,
                                               &g_app.tx_state, mj->tweet_id, mj->target_state, &mj->http_status);
            break;
        case MUT_DELETE:
            mj->ok = x_graphql_delete_tweet(g_app.http, &g_app.gql, &g_app.session,
                                            &g_app.tx_state, mj->tweet_id, &mj->http_status);
            break;
        case MUT_POST:
            {
                char media_id[32] = {0};
                if (mj->media_path[0]) {
                    XMediaUploadResult up;
                    memset(&up, 0, sizeof(up));
                    if (!x_media_upload_file(g_app.http, &g_app.session, &g_app.gql, mj->media_path, &up)) {
                        mj->ok = false;
                        mj->http_status = up.http_status;
                        break;
                    }
                    snprintf(media_id, sizeof(media_id), "%s", up.media_id);
                }
                mj->ok = x_graphql_create_tweet(g_app.http, &g_app.gql, &g_app.session,
                                                &g_app.tx_state, mj->text, mj->tweet_id,
                                                mj->quote_url, media_id, &mj->http_status);
            }
            break;
    }
    Rtask_post(on_mut_done_ui, mj);
}

static void on_like_clicked(Rid btn, void *user) {
    CardCtx *c = (CardCtx *)user;
    if (!c || c->gen != g_app.render_gen || c->idx >= g_app.current_page.count) return;
    XTweet *t = &g_app.current_page.tweets[c->idx];
    t->favorited = !t->favorited;
    t->like_count += t->favorited ? 1 : -1;
    if (t->like_count < 0) t->like_count = 0;
    Rwidget_play_transition(btn, R_TRANSITION_POP, 0.0f);
    x_store_update_interaction(g_app.store, t->id, t->favorited, t->like_count,
                               t->retweeted, t->retweet_count, t->bookmarked);
    if (c->like_img != R_INVALID_ID) Rimage_set_texture(c->like_img, t->favorited ? g_app.ic_heart_on : g_app.ic_heart);
    if (c->like_lbl != R_INVALID_ID) { char cl[16]; format_count(t->like_count, cl, sizeof(cl)); Rlabel_set_text(c->like_lbl, cl); }
    MutJob *mj = (MutJob *)calloc(1, sizeof(MutJob));
    if (mj) { mj->kind = MUT_LIKE; mj->target_state = t->favorited; snprintf(mj->tweet_id, sizeof(mj->tweet_id), "%s", t->id); Rtask_run_async(mut_worker, mj); }
}

/* Clicking Repost opens Repost / Quote / Cancel sheet */
static void on_repost_clicked(Rid btn, void *user) {
    (void)btn;
    CardCtx *c = (CardCtx *)user;
    if (!c || c->gen != g_app.render_gen || c->idx >= g_app.current_page.count) return;
    g_app.repost_sheet_open = true;
    g_app.repost_sheet_idx = c->idx;
    rebuild_overlay();
}

static void on_sheet_repost(Rid btn, void *u) {
    (void)btn; (void)u;
    g_app.repost_sheet_open = false;
    if (g_app.repost_sheet_idx < g_app.current_page.count) {
        XTweet *t = &g_app.current_page.tweets[g_app.repost_sheet_idx];
        t->retweeted = !t->retweeted;
        t->retweet_count += t->retweeted ? 1 : -1;
        if (t->retweet_count < 0) t->retweet_count = 0;
        x_store_update_interaction(g_app.store, t->id, t->favorited, t->like_count,
                                   t->retweeted, t->retweet_count, t->bookmarked);
        MutJob *mj = (MutJob *)calloc(1, sizeof(MutJob));
        if (mj) { mj->kind = MUT_REPOST; mj->target_state = t->retweeted; snprintf(mj->tweet_id, sizeof(mj->tweet_id), "%s", t->id); Rtask_run_async(mut_worker, mj); }
    }
    if (g_app.repost_sheet_idx < 128 && g_app.repost_sheet_idx < g_app.current_page.count) {
        CardCtx *c = &g_cards[g_app.repost_sheet_idx];
        const XTweet *t = &g_app.current_page.tweets[g_app.repost_sheet_idx];
        if (c->repost_img != R_INVALID_ID) Rimage_set_texture(c->repost_img, t->retweeted ? g_app.ic_repost_on : g_app.ic_repost);
        if (c->repost_lbl != R_INVALID_ID) { char crt[16]; format_count(t->retweet_count, crt, sizeof(crt)); Rlabel_set_text(c->repost_lbl, crt); }
    }
    rebuild_overlay();
}

static void on_sheet_quote(Rid btn, void *u) {
    (void)btn; (void)u;
    g_app.repost_sheet_open = false;
    if (g_app.repost_sheet_idx < g_app.current_page.count) {
        const XTweet *t = &g_app.current_page.tweets[g_app.repost_sheet_idx];
        g_app.reply_to_id[0] = '\0';
        g_app.reply_to_handle[0] = '\0';
        snprintf(g_app.quote_url, sizeof(g_app.quote_url), "https://x.com/%s/status/%s",
                 t->author_handle[0] ? t->author_handle : "i", t->id);
        snprintf(g_app.quote_preview, sizeof(g_app.quote_preview), "@%s: %.200s",
                 t->author_handle, t->text);
        open_full_composer();
    }
}

static void on_sheet_cancel(Rid btn, void *u) {
    (void)btn; (void)u;
    g_app.repost_sheet_open = false;
    rebuild_overlay();
}

static void on_bookmark_clicked(Rid btn, void *user) {
    CardCtx *c = (CardCtx *)user;
    if (!c || c->gen != g_app.render_gen || c->idx >= g_app.current_page.count) return;
    XTweet *t = &g_app.current_page.tweets[c->idx];
    t->bookmarked = !t->bookmarked;
    Rwidget_play_transition(btn, R_TRANSITION_POP, 0.0f);
    x_store_update_interaction(g_app.store, t->id, t->favorited, t->like_count,
                               t->retweeted, t->retweet_count, t->bookmarked);
    if (c->bmark_img != R_INVALID_ID) Rimage_set_texture(c->bmark_img, t->bookmarked ? g_app.ic_bookmark_on : g_app.ic_bookmark);
    update_status(t->bookmarked ? "Saved to Bookmarks" : "Removed from Bookmarks");
    MutJob *mj = (MutJob *)calloc(1, sizeof(MutJob));
    if (mj) { mj->kind = MUT_BOOKMARK; mj->target_state = t->bookmarked; snprintf(mj->tweet_id, sizeof(mj->tweet_id), "%s", t->id); Rtask_run_async(mut_worker, mj); }
}

static void on_reply_clicked(Rid btn, void *user) {
    (void)btn;
    CardCtx *c = (CardCtx *)user;
    if (!c || c->gen != g_app.render_gen || c->idx >= g_app.current_page.count) return;
    const XTweet *t = &g_app.current_page.tweets[c->idx];
    g_app.quote_url[0] = '\0';
    g_app.quote_preview[0] = '\0';
    snprintf(g_app.reply_to_id, sizeof(g_app.reply_to_id), "%s", t->id);
    snprintf(g_app.reply_to_handle, sizeof(g_app.reply_to_handle), "%s", t->author_handle);
    snprintf(g_app.reply_to_text, sizeof(g_app.reply_to_text), "%.240s", t->text);
    open_full_composer();
}

static void copy_text_to_clipboard(const char *text) {
#ifdef _WIN32
    if (!text || !text[0]) return;
    if (!OpenClipboard(NULL)) return;
    EmptyClipboard();
    size_t len = strlen(text) + 1;
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, len);
    if (hMem) {
        void *p = GlobalLock(hMem);
        if (p) { memcpy(p, text, len); GlobalUnlock(hMem); }
        SetClipboardData(CF_TEXT, hMem);
    }
    CloseClipboard();
#else
    (void)text;
#endif
}

static void on_share_clicked(Rid btn, void *user) {
    (void)btn;
    CardCtx *c = (CardCtx *)user;
    if (!c || c->gen != g_app.render_gen || c->idx >= g_app.current_page.count) return;
    const XTweet *t = &g_app.current_page.tweets[c->idx];
    char url[256];
    snprintf(url, sizeof(url), "https://x.com/%s/status/%s",
             t->author_handle[0] ? t->author_handle : "i", t->id);
    copy_text_to_clipboard(url);
    update_status("Link copied");
}

/* --- Compact Bottom-Docked Compose Card (leaves feed visible above!) --- */
static void on_delete_tweet_clicked(Rid btn, void *user) {
    (void)btn;
    if (!g_app.session.valid) { update_status("Import a session first"); return; }
    CardCtx *c = (CardCtx *)user;
    if (!c || c->gen != g_app.render_gen || c->idx >= g_app.current_page.count) return;
    const XTweet *t = &g_app.current_page.tweets[c->idx];
    update_status("Deleting post...");
    MutJob *mj = (MutJob *)calloc(1, sizeof(MutJob));
    if (mj) { mj->kind = MUT_DELETE; snprintf(mj->tweet_id, sizeof(mj->tweet_id), "%s", t->id); Rtask_run_async(mut_worker, mj); }
}

static void on_compose_back(Rid btn, void *u) {
    (void)btn; (void)u;
    g_app.compose_open = false;
    g_drafts_open = false;
    g_compose_prefill[0] = '\0';
    rebuild_overlay();
}

static void on_compose_attach_image(Rid btn, void *u) {
    (void)btn; (void)u;
    RFileDialogDesc desc = { .parent = g_app.window, .title = "Attach Image or Video" };
    const char *path = Rfile_dialog_open(&desc);
    if (path && path[0]) {
        snprintf(g_app.attached_file, sizeof(g_app.attached_file), "%s", path);
        if (g_app.compose_attach_lbl != R_INVALID_ID) {
            const char *base = strrchr(path, '\\');
            if (!base) base = strrchr(path, '/');
            base = base ? base + 1 : path;
            char msg[256]; snprintf(msg, sizeof(msg), "Attached: %s", base);
            Rlabel_set_text(g_app.compose_attach_lbl, msg);
            Rwidget_set_visibility(g_app.compose_attach_lbl, R_VISIBLE);
        }
    }
}

#define MAX_DRAFTS 12
static char g_draft_items[MAX_DRAFTS][1024];
static int  g_draft_count = 0;

static void drafts_file_path(char *out, size_t sz) {
#ifdef _WIN32
    snprintf(out, sz, "%s\\drafts.txt", g_app.paths.root_dir);
#else
    snprintf(out, sz, "%s/drafts.txt", g_app.paths.root_dir);
#endif
}

static void drafts_load_all(void) {
    g_draft_count = 0;
    char p[512]; drafts_file_path(p, sizeof(p));
    FILE *fp = fopen(p, "rb");
    if (!fp) return;
    char line[2048];
    while (g_draft_count < MAX_DRAFTS && fgets(line, sizeof(line), fp)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (len == 0) continue;
        /* Unescape \n -> newline */
        char *dst = g_draft_items[g_draft_count];
        size_t o = 0;
        for (size_t i = 0; i < len && o + 1 < sizeof(g_draft_items[0]); ++i) {
            if (line[i] == '\\' && i + 1 < len && line[i + 1] == 'n') { dst[o++] = '\n'; i++; }
            else if (line[i] == '\\' && i + 1 < len && line[i + 1] == '\\') { dst[o++] = '\\'; i++; }
            else dst[o++] = line[i];
        }
        dst[o] = '\0';
        g_draft_count++;
    }
    fclose(fp);
}

static void drafts_save_all(void) {
    char p[512]; drafts_file_path(p, sizeof(p));
    FILE *fp = fopen(p, "wb");
    if (!fp) return;
    for (int i = 0; i < g_draft_count; ++i) {
        for (const char *s = g_draft_items[i]; *s; ++s) {
            if (*s == '\n') fputs("\\n", fp);
            else if (*s == '\\') fputs("\\\\", fp);
            else if (*s != '\r') fputc(*s, fp);
        }
        fputc('\n', fp);
    }
    fclose(fp);
}

static void on_compose_toggle_drafts(Rid btn, void *u) {
    (void)btn; (void)u;
    if (g_app.compose_editor != R_INVALID_ID) {
        const char *md = Rrich_text_editor_get_markdown(g_app.compose_editor);
        snprintf(g_compose_prefill, sizeof(g_compose_prefill), "%s", md ? md : "");
    }
    drafts_load_all();
    g_drafts_open = !g_drafts_open;
    rebuild_overlay();
}

static void on_compose_save_draft(Rid btn, void *u) {
    (void)btn; (void)u;
    const char *src = g_compose_prefill;
    if (g_app.compose_editor != R_INVALID_ID) {
        const char *md = Rrich_text_editor_get_markdown(g_app.compose_editor);
        if (md && md[0]) src = md;
    }
    if (!src || !src[0]) { update_status("Write something to save as draft"); return; }
    drafts_load_all();
    if (g_draft_count < MAX_DRAFTS) {
        snprintf(g_draft_items[g_draft_count++], sizeof(g_draft_items[0]), "%s", src);
        drafts_save_all();
        update_status("Draft saved");
        g_drafts_open = true;
        rebuild_overlay();
    }
}

static void on_draft_load(Rid btn, void *u) {
    (void)btn;
    int idx = (int)(intptr_t)u;
    if (idx < 0 || idx >= g_draft_count) return;
    snprintf(g_compose_prefill, sizeof(g_compose_prefill), "%s", g_draft_items[idx]);
    g_drafts_open = false;
    rebuild_overlay();
}

static void on_draft_delete(Rid btn, void *u) {
    (void)btn;
    int idx = (int)(intptr_t)u;
    if (idx < 0 || idx >= g_draft_count) return;
    for (int i = idx; i + 1 < g_draft_count; ++i)
        snprintf(g_draft_items[i], sizeof(g_draft_items[0]), "%s", g_draft_items[i + 1]);
    g_draft_count--;
    drafts_save_all();
    rebuild_overlay();
}

static void on_compose_post(Rid btn, void *u) {
    (void)btn; (void)u;
    if (!g_app.session.valid) { update_status("Import a session first"); return; }
    if (g_app.compose_editor == R_INVALID_ID) return;
    const char *md = Rrich_text_editor_get_markdown(g_app.compose_editor);
    if (!md || !md[0]) { update_status("Write something first"); return; }
    update_loading(true);
    update_status("");
    MutJob *mj = (MutJob *)calloc(1, sizeof(MutJob));
    if (!mj) return;
    mj->kind = MUT_POST;
    snprintf(mj->text, sizeof(mj->text), "%s", md);
    snprintf(mj->tweet_id, sizeof(mj->tweet_id), "%s", g_app.reply_to_id);
    snprintf(mj->quote_url, sizeof(mj->quote_url), "%s", g_app.quote_url);
    snprintf(mj->media_path, sizeof(mj->media_path), "%s", g_app.attached_file);
    Rtask_run_async(mut_worker, mj);
}

static void on_fab_open(Rid btn, void *u) {
    (void)btn; (void)u;
    g_app.reply_to_id[0] = '\0'; g_app.reply_to_handle[0] = '\0';
    g_app.quote_url[0] = '\0'; g_app.quote_preview[0] = '\0'; g_app.attached_file[0] = '\0';
    open_full_composer();
}

static void open_full_composer(void) {
    g_app.repost_sheet_open = false;
    g_app.compose_open = true;
    rebuild_overlay();
}

static void on_clear_media_cache(Rid btn, void *u) {
    (void)btn; (void)u;
    if (g_app.store) x_store_media_clear(g_app.store);
    memset(g_tex_cache, 0, sizeof(g_tex_cache));
    update_status("Media cache cleared");
    rebuild_overlay();
}

static Rid make_sheet_card(Rid *out_box) {
    Rid sheet = Rwidget_create(R_WIDGET_BORDER);
    Rslot_set_halign(sheet, R_HALIGN_FILL);
    Rwidget_set_color(sheet, R_COLOR_PANEL, 0.06f, 0.07f, 0.08f, 0.98f);
    Rwidget_set_color(sheet, R_COLOR_BORDER, 0.184f, 0.200f, 0.212f, 1.0f);
    Rid box = Rwidget_create(R_WIDGET_VBOX);
    Rpanel_set_spacing(box, 12);
    Rslot_set_halign(box, R_HALIGN_FILL);
    Rslot_set_padding(box, 16, 16, 16, 16);
    Rwidget_add_child(sheet, box);
    if (out_box) *out_box = box;
    return sheet;
}

static void add_sheet_divider(Rid box) {
    Rid sep = Rwidget_create(R_WIDGET_BORDER);
    Rslot_set_halign(sep, R_HALIGN_FILL);
    Rslot_set_padding(sep, 0, 0, 0, 1);
    Rwidget_add_child(box, sep);
}

static void rebuild_overlay(void) {
    Rwidget_clear_children(g_app.compose_host);
    g_app.compose_editor = R_INVALID_ID;
    bool any_sheet = (g_app.compose_open || g_app.repost_sheet_open ||
                      g_app.settings_open || g_app.edit_profile_open);
    Rslot_set_halign(g_app.compose_host, any_sheet ? R_HALIGN_FILL : R_HALIGN_RIGHT);

    if (g_app.compose_open) {
        Rid box = R_INVALID_ID;
        Rid sheet = make_sheet_card(&box);

        Rid top = Rwidget_create(R_WIDGET_HBOX);
        Rpanel_set_spacing(top, 12);
        Rslot_set_halign(top, R_HALIGN_FILL);
        Rslot_set_valign(top, R_VALIGN_CENTER);
        Rwidget_add_child(top, make_icon_button(g_app.ic_back, "Cancel", on_compose_back, NULL));
        Rid sp = Rlabel_create(""); Rslot_set_fill(sp, 1.0f); Rwidget_add_child(top, sp);
        drafts_load_all();
        char dlabel[32];
        if (g_draft_count > 0) snprintf(dlabel, sizeof(dlabel), "Drafts (%d)", g_draft_count);
        else                   snprintf(dlabel, sizeof(dlabel), "Drafts");
        Rid dbtn = Rbutton_create(dlabel);
        Rslot_set_padding(dbtn, 8, 4, 8, 4);
        Rwidget_set_color(dbtn, R_COLOR_TEXT, g_drafts_open ? 0.114f : 0.45f, g_drafts_open ? 0.608f : 0.48f, g_drafts_open ? 0.941f : 0.51f, 1.0f);
        Rbutton_set_clicked_callback(dbtn, on_compose_toggle_drafts, NULL);
        Rwidget_add_child(top, dbtn);
        Rid pbtn = Rbutton_create(g_app.reply_to_id[0] ? "Reply" : "Post");
        Rslot_set_padding(pbtn, 12, 4, 12, 4);
        Rwidget_set_color(pbtn, R_COLOR_TEXT, 0.114f, 0.608f, 0.941f, 1.0f);
        Rbutton_set_clicked_callback(pbtn, on_compose_post, NULL);
        Rwidget_add_child(top, pbtn);
        Rwidget_add_child(box, top);

        if (g_app.reply_to_handle[0]) {
            char rh[96]; snprintf(rh, sizeof(rh), "Replying to @%s", g_app.reply_to_handle);
            Rid rhl = Rlabel_create(rh);
            Rwidget_set_color(rhl, R_COLOR_TEXT, 0.114f, 0.608f, 0.941f, 1.0f);
            Rwidget_add_child(box, rhl);
        } else if (g_app.quote_preview[0]) {
            char qp[128]; snprintf(qp, sizeof(qp), "Quoting %.90s...", g_app.quote_preview);
            Rid qpl = Rlabel_create(qp);
            Rwidget_set_color(qpl, R_COLOR_TEXT, 0.48f, 0.51f, 0.54f, 1.0f);
            Rwidget_add_child(box, qpl);
        }

        if (g_drafts_open) {
            Rid sv_btn = Rbutton_create("+ Save current text as draft");
            Rslot_set_halign(sv_btn, R_HALIGN_FILL);
            Rslot_set_padding(sv_btn, 0, 4, 0, 4);
            Rwidget_set_color(sv_btn, R_COLOR_TEXT, 0.114f, 0.608f, 0.941f, 1.0f);
            Rbutton_set_clicked_callback(sv_btn, on_compose_save_draft, NULL);
            Rwidget_add_child(box, sv_btn);
            if (g_draft_count == 0) {
                Rid empty = Rlabel_create("No saved drafts yet.");
                Rwidget_set_color(empty, R_COLOR_TEXT, 0.48f, 0.51f, 0.54f, 1.0f);
                Rwidget_add_child(box, empty);
            } else {
                for (int di = 0; di < g_draft_count; ++di) {
                    Rid drow = Rwidget_create(R_WIDGET_HBOX);
                    Rpanel_set_spacing(drow, 8);
                    Rslot_set_halign(drow, R_HALIGN_FILL);
                    Rslot_set_valign(drow, R_VALIGN_CENTER);
                    char prev[80];
                    truncate_utf8_cols(g_draft_items[di], prev, sizeof(prev), 34);
                    Rid lb = Rbutton_create(prev);
                    Rslot_set_fill(lb, 1.0f);
                    Rslot_set_padding(lb, 0, 4, 0, 4);
                    Rbutton_set_clicked_callback(lb, on_draft_load, (void *)(intptr_t)di);
                    Rwidget_add_child(drow, lb);
                    Rid db = Rbutton_create("✕");
                    Rslot_set_padding(db, 8, 4, 8, 4);
                    Rwidget_set_color(db, R_COLOR_TEXT, 0.95f, 0.35f, 0.35f, 1.0f);
                    Rbutton_set_clicked_callback(db, on_draft_delete, (void *)(intptr_t)di);
                    Rwidget_add_child(drow, db);
                    Rwidget_add_child(box, drow);
                }
            }
        } else {
            g_app.compose_editor = Rrich_text_editor_create();
            Rrich_text_editor_set_toolbar(g_app.compose_editor, R_FALSE);
            Rslot_set_halign(g_app.compose_editor, R_HALIGN_FILL);
            Rslot_set_padding(g_app.compose_editor, 0, 4, 0, 4);
            if (g_compose_prefill[0]) Rrich_text_editor_set_markdown(g_app.compose_editor, g_compose_prefill);
            Rwidget_add_child(box, g_app.compose_editor);
        }

        g_app.compose_attach_lbl = Rlabel_create("");
        Rwidget_set_color(g_app.compose_attach_lbl, R_COLOR_TEXT, 0.114f, 0.608f, 0.941f, 1.0f);
        Rwidget_set_visibility(g_app.compose_attach_lbl, R_COLLAPSED);
        Rwidget_add_child(box, g_app.compose_attach_lbl);

        add_sheet_divider(box);
        Rid bar = Rwidget_create(R_WIDGET_HBOX);
        Rpanel_set_spacing(bar, 12);
        Rslot_set_halign(bar, R_HALIGN_FILL);
        Rwidget_add_child(bar, make_icon_button(g_app.ic_image, "Attach media", on_compose_attach_image, NULL));
        Rwidget_add_child(box, bar);

        Rwidget_play_transition(sheet, R_TRANSITION_FLY_UP, 0.0f);
        Rwidget_add_child(g_app.compose_host, sheet);
        return;
    }

    if (g_app.repost_sheet_open) {
        Rid box = R_INVALID_ID;
        Rid sheet = make_sheet_card(&box);

        bool already = (g_app.repost_sheet_idx < g_app.current_page.count &&
                        g_app.current_page.tweets[g_app.repost_sheet_idx].retweeted);
        Rid rb = make_icon_button(g_app.ic_repost, already ? "Undo Repost" : "Repost", on_sheet_repost, NULL);
        Rslot_set_halign(rb, R_HALIGN_FILL); Rslot_set_padding(rb, 0, 4, 0, 4);
        Rwidget_add_child(box, rb);
        Rid qb = make_icon_button(g_app.ic_compose, "Quote", on_sheet_quote, NULL);
        Rslot_set_halign(qb, R_HALIGN_FILL); Rslot_set_padding(qb, 0, 4, 0, 4);
        Rwidget_add_child(box, qb);
        add_sheet_divider(box);
        Rid cancel = Rbutton_create("Cancel");
        Rslot_set_halign(cancel, R_HALIGN_FILL); Rslot_set_padding(cancel, 0, 4, 0, 4);
        Rwidget_set_color(cancel, R_COLOR_TEXT, 0.48f, 0.51f, 0.54f, 1.0f);
        Rbutton_set_clicked_callback(cancel, on_sheet_cancel, NULL);
        Rwidget_add_child(box, cancel);

        Rwidget_play_transition(sheet, R_TRANSITION_FLY_UP, 0.0f);
        Rwidget_add_child(g_app.compose_host, sheet);
        return;
    }

    if (g_app.settings_open) {
        Rid box = R_INVALID_ID;
        Rid sheet = make_sheet_card(&box);

        Rid hdr = Rwidget_create(R_WIDGET_HBOX);
        Rslot_set_halign(hdr, R_HALIGN_FILL);
        Rslot_set_valign(hdr, R_VALIGN_CENTER);
        Rwidget_add_child(hdr, make_bold_label("Settings"));
        Rid sp = Rlabel_create(""); Rslot_set_fill(sp, 1.0f); Rwidget_add_child(hdr, sp);
        Rid close = Rbutton_create("Done");
        Rwidget_set_color(close, R_COLOR_TEXT, 0.114f, 0.608f, 0.941f, 1.0f);
        Rbutton_set_clicked_callback(close, on_close_settings, NULL);
        Rwidget_add_child(hdr, close);
        Rwidget_add_child(box, hdr);
        add_sheet_divider(box);

        Rid ds_row = Rwidget_create(R_WIDGET_HBOX);
        Rpanel_set_spacing(ds_row, 8);
        Rslot_set_halign(ds_row, R_HALIGN_FILL);
        Rid ds_lbl = Rlabel_create("Data Saver");
        Rslot_set_fill(ds_lbl, 1.0f);
        Rwidget_add_child(ds_row, ds_lbl);
        Rid ds_btn = Rbutton_create(g_app.data_saver ? "On" : "Off");
        Rwidget_set_color(ds_btn, R_COLOR_TEXT, 0.114f, 0.608f, 0.941f, 1.0f);
        Rbutton_set_clicked_callback(ds_btn, on_toggle_data_saver, NULL);
        Rwidget_add_child(ds_row, ds_btn);
        Rwidget_add_child(box, ds_row);

        int64_t cbytes = 0, ccnt = 0;
        if (g_app.store) x_store_media_stats(g_app.store, &cbytes, &ccnt);
        char csz[32], clbl[64];
        format_bytes(cbytes > 0 ? cbytes : 0, csz, sizeof(csz));
        snprintf(clbl, sizeof(clbl), "Storage (%s)", cbytes > 0 ? csz : "0 B");
        Rid st_row = Rwidget_create(R_WIDGET_HBOX);
        Rpanel_set_spacing(st_row, 8);
        Rslot_set_halign(st_row, R_HALIGN_FILL);
        Rid st_lbl = Rlabel_create(clbl);
        Rslot_set_fill(st_lbl, 1.0f);
        Rwidget_add_child(st_row, st_lbl);
        Rid clr_btn = Rbutton_create("Clear cache");
        Rwidget_set_color(clr_btn, R_COLOR_TEXT, 0.114f, 0.608f, 0.941f, 1.0f);
        Rbutton_set_clicked_callback(clr_btn, on_clear_media_cache, NULL);
        Rwidget_add_child(st_row, clr_btn);
        Rwidget_add_child(box, st_row);

        Rid prof_btn = make_icon_button(R_INVALID_ID, "My Profile", on_viewer_avatar_clicked, NULL);
        Rslot_set_halign(prof_btn, R_HALIGN_FILL); Rslot_set_padding(prof_btn, 0, 4, 0, 4);
        Rwidget_add_child(box, prof_btn);

        Rid bm_btn = make_icon_button(g_app.ic_bookmark, "Bookmarks", on_open_bookmarks, NULL);
        Rslot_set_halign(bm_btn, R_HALIGN_FILL); Rslot_set_padding(bm_btn, 0, 4, 0, 4);
        Rwidget_add_child(box, bm_btn);

        Rid ids_btn = Rbutton_create("Refresh query IDs");
        Rslot_set_halign(ids_btn, R_HALIGN_FILL); Rslot_set_padding(ids_btn, 0, 4, 0, 4);
        Rbutton_set_clicked_callback(ids_btn, on_refresh_ids, NULL);
        Rwidget_add_child(box, ids_btn);

        Rid imp_btn = Rbutton_create("Import cURL from clipboard");
        Rslot_set_halign(imp_btn, R_HALIGN_FILL); Rslot_set_padding(imp_btn, 0, 4, 0, 4);
        Rbutton_set_clicked_callback(imp_btn, on_settings_import_curl, NULL);
        Rwidget_add_child(box, imp_btn);

        add_sheet_divider(box);
        Rid so_btn = Rbutton_create("Sign out");
        Rslot_set_halign(so_btn, R_HALIGN_FILL); Rslot_set_padding(so_btn, 0, 4, 0, 4);
        Rwidget_set_color(so_btn, R_COLOR_TEXT, 0.95f, 0.35f, 0.35f, 1.0f);
        Rbutton_set_clicked_callback(so_btn, on_sign_out, NULL);
        Rwidget_add_child(box, so_btn);

        Rwidget_play_transition(sheet, R_TRANSITION_FLY_UP, 0.0f);
        Rwidget_add_child(g_app.compose_host, sheet);
        return;
    }

    if (g_app.edit_profile_open) {
        Rid box = R_INVALID_ID;
        Rid sheet = make_sheet_card(&box);

        Rid hdr = Rwidget_create(R_WIDGET_HBOX);
        Rslot_set_halign(hdr, R_HALIGN_FILL);
        Rslot_set_valign(hdr, R_VALIGN_CENTER);
        Rid cancel = Rbutton_create("Cancel");
        Rwidget_set_color(cancel, R_COLOR_TEXT, 0.48f, 0.51f, 0.54f, 1.0f);
        Rbutton_set_clicked_callback(cancel, on_cancel_edit_profile, NULL);
        Rwidget_add_child(hdr, cancel);
        Rid sp1 = Rlabel_create(""); Rslot_set_fill(sp1, 1.0f); Rwidget_add_child(hdr, sp1);
        Rwidget_add_child(hdr, make_bold_label("Edit profile"));
        Rid sp2 = Rlabel_create(""); Rslot_set_fill(sp2, 1.0f); Rwidget_add_child(hdr, sp2);
        Rid save = Rbutton_create("Save");
        Rwidget_set_color(save, R_COLOR_TEXT, 0.114f, 0.608f, 0.941f, 1.0f);
        Rbutton_set_clicked_callback(save, on_save_profile, NULL);
        Rwidget_add_child(hdr, save);
        Rwidget_add_child(box, hdr);
        add_sheet_divider(box);

        Rid nl = Rlabel_create("Name");
        Rwidget_set_color(nl, R_COLOR_TEXT, 0.48f, 0.51f, 0.54f, 1.0f);
        Rwidget_add_child(box, nl);
        g_app.edit_name_input = Rwidget_create(R_WIDGET_TEXT_INPUT);
        Rslot_set_halign(g_app.edit_name_input, R_HALIGN_FILL);
        Rtext_input_set_text(g_app.edit_name_input, g_app.viewer.name);
        Rwidget_add_child(box, g_app.edit_name_input);

        Rid bl = Rlabel_create("Bio");
        Rwidget_set_color(bl, R_COLOR_TEXT, 0.48f, 0.51f, 0.54f, 1.0f);
        Rwidget_add_child(box, bl);
        g_app.edit_bio_input = Rwidget_create(R_WIDGET_TEXT_INPUT);
        Rslot_set_halign(g_app.edit_bio_input, R_HALIGN_FILL);
        Rtext_input_set_text(g_app.edit_bio_input, g_app.viewer.bio);
        Rwidget_add_child(box, g_app.edit_bio_input);

        Rwidget_play_transition(sheet, R_TRANSITION_FLY_UP, 0.0f);
        Rwidget_add_child(g_app.compose_host, sheet);
        return;
    }

    /* Floating Compose FAB (iPhone style: blue circle) */
    Rid fab = Rbutton_create("");
    Rid circle = Rwidget_create(R_WIDGET_BORDER);
    Rborder_set_corner_radius(circle, 28, 28, 28, 28);
    Rwidget_set_attribute(circle, "Width", "56");
    Rwidget_set_attribute(circle, "Height", "56");
    Rwidget_set_color(circle, R_COLOR_PANEL, 0.114f, 0.608f, 0.941f, 1.0f);
    Rid fic = Rwidget_create(R_WIDGET_IMAGE);
    Rimage_set_texture(fic, g_app.ic_compose);
    Rslot_set_halign(fic, R_HALIGN_CENTER);
    Rslot_set_valign(fic, R_VALIGN_CENTER);
    Rwidget_set_color(fic, R_COLOR_TEXT, 1.0f, 1.0f, 1.0f, 1.0f);
    Rwidget_add_child(circle, fic);
    Rwidget_add_child(fab, circle);
    Rbutton_set_clicked_callback(fab, on_fab_open, NULL);
    Rwidget_play_transition(fab, R_TRANSITION_POP, 0.0f);
    Rwidget_add_child(g_app.compose_host, fab);
}

/* --- Settings sheet --- */
static void on_open_settings(Rid s, const char *a, void *u) {
    (void)s; (void)a; (void)u;
    g_app.settings_open = true;
    g_app.compose_open = false;
    g_app.repost_sheet_open = false;
    rebuild_overlay();
}

static void on_close_settings(Rid btn, void *u) {
    (void)btn; (void)u;
    g_app.settings_open = false;
    rebuild_overlay();
}

static void on_toggle_data_saver(Rid btn, void *u) {
    (void)btn; (void)u;
    g_app.data_saver = !g_app.data_saver;
    g_app.settings_open = false;
    render_feed(NULL);
    rebuild_overlay();
}

static void on_sign_out(Rid btn, void *u) {
    (void)btn; (void)u;
    remove(g_app.paths.session_path);
    memset(&g_app.session, 0, sizeof(g_app.session));
    g_app.settings_open = false;
    update_left_header();
    update_status("Signed out");
    rebuild_overlay();
}

static void on_discover_done_ui(void *u) { (void)u; update_status("Query IDs refreshed"); }
static void on_discover_failed_ui(void *u) { (void)u; update_status("Query ID refresh failed"); }

static void discover_worker(void *u) {
    (void)u;
    bool ok = x_graphql_discover_ids(g_app.http, &g_app.gql);
    if (ok) x_graphql_save_config(g_app.paths.graphql_cache_path, &g_app.gql);
    Rtask_post(ok ? on_discover_done_ui : on_discover_failed_ui, NULL);
}

static void on_refresh_ids(Rid btn, void *u) {
    (void)btn; (void)u;
    update_status("Refreshing query IDs...");
    g_app.settings_open = false;
    rebuild_overlay();
    Rtask_run_async(discover_worker, NULL);
}

static void on_settings_import_curl(Rid btn, void *u) {
    (void)btn; (void)u;
    g_app.settings_open = false;
    rebuild_overlay();
    on_paste_curl(R_INVALID_ID, NULL, NULL);
}

/* --- Stage Helpers & Native Search/Explore --- */
static void ensure_feed_stage(void) {
    if (g_app.stage_mode == STAGE_FEED) return;
    g_app.stage_mode = STAGE_FEED;
    Rwidget_clear_children(g_app.main_stage);
    g_app.feed_scroll = Rwidget_create(R_WIDGET_SCROLL_BOX);
    Rslot_set_fill(g_app.feed_scroll, 1.0f);
    g_app.feed_list = Rwidget_create(R_WIDGET_VBOX);
    Rpanel_set_spacing(g_app.feed_list, 0);
    Rslot_set_halign(g_app.feed_list, R_HALIGN_FILL);
    Rslot_set_padding(g_app.feed_list, 0, 0, 0, 72);
    Rwidget_add_child(g_app.feed_scroll, g_app.feed_list);
    Rwidget_add_child(g_app.main_stage, g_app.feed_scroll);
    rebuild_overlay();
}

static void show_webview_stage(const char *url, const char *label) {
    if (!Rsystem_web_view_is_supported()) { update_status("WebView2 unavailable"); return; }
    g_app.stage_mode = STAGE_WEBVIEW;
    Rwidget_clear_children(g_app.compose_host);
    Rwidget_clear_children(g_app.main_stage);
    Rid wv = Rsystem_web_view_create();
    Rslot_set_fill(wv, 1.0f);
    Rsystem_web_view_load_url(wv, url);
    Rwidget_add_child(g_app.main_stage, wv);
    update_status(label);
}

static void on_load_more_clicked(Rid btn, void *u) {
    (void)btn; (void)u;
    g_app.visible_limit += 30;
    if (g_app.visible_limit > 120) g_app.visible_limit = 120;
    trigger_sync(true);
}

static void render_tweet_cards_into(Rid container, const XTimelinePage *page, size_t start_idx, size_t full_idx) {
    for (size_t i = start_idx; i < page->count && i < 128; ++i) {
        const XTweet *t = &page->tweets[i];
        g_cards[i].gen = g_app.render_gen;
        g_cards[i].idx = i;
        g_cards[i].expanded = false;

        Rid outer = Rwidget_create(R_WIDGET_VBOX);
        Rpanel_set_spacing(outer, 4);
        Rslot_set_halign(outer, R_HALIGN_FILL);
        Rslot_set_padding(outer, 16, 12, 16, 12);
        if (i < 10) Rwidget_set_transition(outer, R_TRANSITION_FLY_UP, 0.02f * (float)i);

        if (t->reposted_by[0]) {
            Rid rt_row = Rwidget_create(R_WIDGET_HBOX);
            Rpanel_set_spacing(rt_row, 8);
            Rslot_set_valign(rt_row, R_VALIGN_CENTER);
            Rslot_set_padding(rt_row, 32, 0, 0, 4);
            Rid rtic = Rwidget_create(R_WIDGET_IMAGE);
            Rimage_set_texture(rtic, g_app.ic_repost);
            Rwidget_add_child(rt_row, rtic);
            char rtl[96]; snprintf(rtl, sizeof(rtl), "%s reposted", t->reposted_by);
            Rid rtl_lbl = Rlabel_create(rtl);
            Rwidget_set_color(rtl_lbl, R_COLOR_TEXT, 0.45f, 0.48f, 0.51f, 1.0f);
            Rwidget_add_child(rt_row, rtl_lbl);
            Rwidget_add_child(outer, rt_row);
        }

        Rid row = Rwidget_create(R_WIDGET_HBOX);
        Rpanel_set_spacing(row, 12);
        Rslot_set_halign(row, R_HALIGN_FILL);
        Rwidget_add_child(outer, row);

        /* Circular 40x40 avatar (tap to open profile) */
        Rid avatar_btn = Rbutton_create("");
        Rslot_set_valign(avatar_btn, R_VALIGN_TOP);
        Rid avatar = Rwidget_create(R_WIDGET_IMAGE);
        Rwidget_add_child(avatar_btn, avatar);
        Rbutton_set_clicked_callback(avatar_btn, on_profile_clicked, &g_cards[i]);
        Rwidget_add_child(row, avatar_btn);
        if (t->author_avatar_url[0]) {
            queue_avatar_or_cached(avatar, t->author_avatar_url, 40, false);
        }

        Rid col = Rwidget_create(R_WIDGET_VBOX);
        Rpanel_set_spacing(col, 8);
        Rslot_set_fill(col, 1.0f);
        Rslot_set_halign(col, R_HALIGN_FILL);
        Rwidget_add_child(row, col);

        /* X-style hierarchy: Bold Display Name + Verified Badge + Muted @handle · 49m (column-clamped so it never clips) */
        Rid hdr_row = Rwidget_create(R_WIDGET_HBOX);
        Rpanel_set_spacing(hdr_row, 4);
        Rslot_set_valign(hdr_row, R_VALIGN_CENTER);
        Rslot_set_halign(hdr_row, R_HALIGN_FILL);

        char dname_short[96], handle_short[48];
        truncate_utf8_cols(t->author_name[0] ? t->author_name : t->author_handle, dname_short, sizeof(dname_short), 18);
        truncate_utf8_cols(t->author_handle, handle_short, sizeof(handle_short), 14);
        Rid name_btn = Rbutton_create("");
        Rid name_lbl = make_bold_label(dname_short);
        Rwidget_add_child(name_btn, name_lbl);
        Rbutton_set_clicked_callback(name_btn, on_profile_clicked, &g_cards[i]);
        Rwidget_add_child(hdr_row, name_btn);

        if (t->author_verified && g_app.ic_verified != R_INVALID_ID) {
            Rid vbadge = Rwidget_create(R_WIDGET_IMAGE);
            Rimage_set_texture(vbadge, g_app.ic_verified);
            Rwidget_add_child(hdr_row, vbadge);
        }

        char rel[32], meta[128];
        format_short_time(t->created_at, rel, sizeof(rel));
        snprintf(meta, sizeof(meta), "@%s · %s", handle_short, rel);
        Rid meta_lbl = Rlabel_create(meta);
        Rwidget_set_color(meta_lbl, R_COLOR_TEXT, 0.45f, 0.48f, 0.51f, 1.0f);
        Rwidget_add_child(hdr_row, meta_lbl);

        Rid hsp = Rlabel_create(""); Rslot_set_fill(hsp, 1.0f); Rwidget_add_child(hdr_row, hsp);
        if (g_app.ic_grok != R_INVALID_ID) {
            Rid gbtn = Rbutton_create("");
            Rid gic = Rwidget_create(R_WIDGET_IMAGE);
            Rimage_set_texture(gic, g_app.ic_grok);
            Rwidget_set_color(gic, R_COLOR_TEXT, 0.45f, 0.48f, 0.51f, 1.0f);
            Rwidget_add_child(gbtn, gic);
            Rbutton_set_clicked_callback(gbtn, on_ask_grok_clicked, &g_cards[i]);
            Rwidget_add_child(hdr_row, gbtn);
        }

        Rwidget_add_child(col, hdr_row);

        char clean[4608], preview[512];
        normalize_tweet_text(t->text, clean, sizeof(clean));
        bool trunc = (i != full_idx) && make_preview(clean, preview, sizeof(preview), 5, 220);

        /* The whole card is tappable: opens the full Post Detail + Replies thread */
        Rid body_col = Rwidget_create(R_WIDGET_VBOX);
        Rpanel_set_spacing(body_col, 4);
        Rslot_set_halign(body_col, R_HALIGN_FILL);
        g_cards[i].body_label = Rlabel_create(trunc ? preview : clean);
        Rlabel_set_wrap(g_cards[i].body_label, 1);
        Rslot_set_halign(g_cards[i].body_label, R_HALIGN_FILL);
        Rwidget_set_color(g_cards[i].body_label, R_COLOR_TEXT, 0.91f, 0.91f, 0.92f, 1.0f);
        Rwidget_add_child(body_col, g_cards[i].body_label);
        if (trunc) {
            Rid sm = Rlabel_create("Show more");
            Rwidget_set_color(sm, R_COLOR_TEXT, 0.114f, 0.608f, 0.941f, 1.0f);
            Rwidget_add_child(body_col, sm);
        }
        Rwidget_add_child(col, body_col);

        if (i == full_idx) {
            char ft[64], vw[24], meta2[128];
            format_full_time(t->created_at, ft, sizeof(ft));
            format_views_exact(t->view_count, vw, sizeof(vw));
            if (vw[0]) snprintf(meta2, sizeof(meta2), "%s · %s Views", ft, vw);
            else       snprintf(meta2, sizeof(meta2), "%s", ft);
            Rid ml2 = Rlabel_create(meta2);
            Rwidget_set_color(ml2, R_COLOR_TEXT, 0.48f, 0.51f, 0.54f, 1.0f);
            Rslot_set_padding(ml2, 0, 4, 0, 4);
            Rwidget_add_child(col, ml2);
        }

        /* Integrated Blurred Media Preview + Centered "Load image" Overlay + Size Badge */
        if (t->media_type != X_MEDIA_NONE && t->media_url[0]) {
            Rid slot = Rwidget_create(R_WIDGET_VBOX);
            Rslot_set_fill(slot, 1.0f);
            Rslot_set_halign(slot, R_HALIGN_FILL);
            g_cards[i].media_slot = slot;
            Rwidget_add_child(col, slot);

            if (g_app.data_saver) {
                Rid ov = Rwidget_create(R_WIDGET_OVERLAY);
                Rslot_set_halign(ov, R_HALIGN_FILL);
                Rwidget_set_attribute(ov, "Height", "190");
                Rid blur_img = Rwidget_create(R_WIDGET_IMAGE);
                Rslot_set_halign(blur_img, R_HALIGN_FILL);
                Rwidget_set_attribute(blur_img, "Width", "340");
                Rwidget_set_attribute(blur_img, "Height", "190");
                Rimage_set_stretch(blur_img, R_STRETCH_FILL);
                Rslot_set_fill(blur_img, 1.0f);
                Rwidget_add_child(ov, blur_img);

                Rid load_pill = Rwidget_create(R_WIDGET_BORDER);
                Rborder_set_corner_radius(load_pill, 16, 16, 16, 16);
                Rwidget_set_color(load_pill, R_COLOR_PANEL, 0.0f, 0.0f, 0.0f, 0.72f);
                Rwidget_set_color(load_pill, R_COLOR_BORDER, 1.0f, 1.0f, 1.0f, 0.16f);
                Rslot_set_halign(load_pill, R_HALIGN_CENTER);
                Rslot_set_valign(load_pill, R_VALIGN_CENTER);
                Rid load_btn = make_icon_button(
                    t->media_type == X_MEDIA_VIDEO ? g_app.ic_video : g_app.ic_image,
                    t->media_type == X_MEDIA_VIDEO ? "Load video" : "Load image",
                    on_load_media_clicked, &g_cards[i]
                );
                Rslot_set_padding(load_btn, 12, 8, 12, 8);
                Rwidget_add_child(load_pill, load_btn);
                Rwidget_add_child(ov, load_pill);

                Rid sz_pill = Rwidget_create(R_WIDGET_BORDER);
                Rborder_set_corner_radius(sz_pill, 6, 6, 6, 6);
                Rwidget_set_color(sz_pill, R_COLOR_PANEL, 0.0f, 0.0f, 0.0f, 0.72f);
                Rwidget_set_color(sz_pill, R_COLOR_BORDER, 0.0f, 0.0f, 0.0f, 0.0f);
                Rslot_set_halign(sz_pill, R_HALIGN_LEFT);
                Rslot_set_valign(sz_pill, R_VALIGN_BOTTOM);
                Rslot_set_padding(sz_pill, 8, 0, 0, 8);
                Rid sz_lbl = Rlabel_create("...");
                Rslot_set_padding(sz_lbl, 8, 4, 8, 4);
                Rwidget_add_child(sz_pill, sz_lbl);
                Rwidget_add_child(ov, sz_pill);

                Rwidget_add_child(slot, ov);

                queue_blur_or_cached(blur_img, sz_lbl, t->media_url, (t->media_type == X_MEDIA_VIDEO));
            } else {
                MediaJob *fj = (MediaJob *)calloc(1, sizeof(MediaJob));
                if (fj) {
                    fj->kind = MJOB_FULL_MEDIA;
                    fj->gen = g_app.render_gen;
                    fj->target = slot;
                    fj->idx = i;
                    fj->openable = true;
                    fj->is_video = (t->media_type == X_MEDIA_VIDEO);
                    snprintf(fj->url, sizeof(fj->url), "%s", t->media_url);
                    media_pool_push(fj);
                }
            }
        }

        if (t->quoted_text[0]) {
            Rid qbox = Rwidget_create(R_WIDGET_BORDER);
            Rslot_set_halign(qbox, R_HALIGN_FILL);
            Rwidget_set_color(qbox, R_COLOR_PANEL, 0.05f, 0.055f, 0.065f, 1.0f);
            Rwidget_set_color(qbox, R_COLOR_BORDER, 0.184f, 0.200f, 0.212f, 1.0f);
            Rid qcol = Rwidget_create(R_WIDGET_VBOX);
            Rpanel_set_spacing(qcol, 4);
            Rslot_set_halign(qcol, R_HALIGN_FILL);
            Rslot_set_padding(qcol, 12, 12, 12, 12);
            Rwidget_add_child(qbox, qcol);

            Rid qhdr = Rwidget_create(R_WIDGET_HBOX);
            Rpanel_set_spacing(qhdr, 4);
            Rslot_set_valign(qhdr, R_VALIGN_CENTER);
            Rslot_set_halign(qhdr, R_HALIGN_FILL);
            if (t->quoted_avatar_url[0]) {
                Rid qav = Rwidget_create(R_WIDGET_IMAGE);
                Rwidget_add_child(qhdr, qav);
                queue_avatar_or_cached(qav, t->quoted_avatar_url, 18, false);
            }
            char qn_short[80], qh_short[40];
            truncate_utf8_cols(t->quoted_author_name[0] ? t->quoted_author_name : t->quoted_author_handle, qn_short, sizeof(qn_short), 14);
            truncate_utf8_cols(t->quoted_author_handle, qh_short, sizeof(qh_short), 12);
            Rid qn = make_bold_label(qn_short);
            Rwidget_add_child(qhdr, qn);
            if (t->quoted_verified && g_app.ic_verified != R_INVALID_ID) {
                Rid qvb = Rwidget_create(R_WIDGET_IMAGE);
                Rimage_set_texture(qvb, g_app.ic_verified);
                Rwidget_add_child(qhdr, qvb);
            }
            if (qh_short[0]) {
                char qrel[32] = {0}, qat[112];
                if (t->quoted_created_at[0]) format_short_time(t->quoted_created_at, qrel, sizeof(qrel));
                if (qrel[0]) snprintf(qat, sizeof(qat), "@%s · %s", qh_short, qrel);
                else         snprintf(qat, sizeof(qat), "@%s", qh_short);
                Rid qh = Rlabel_create(qat);
                Rwidget_set_color(qh, R_COLOR_TEXT, 0.45f, 0.48f, 0.51f, 1.0f);
                Rwidget_add_child(qhdr, qh);
            }
            Rwidget_add_child(qcol, qhdr);

            char qw[1280], qprev[320];
            normalize_tweet_text(t->quoted_text, qw, sizeof(qw));
            bool qtrunc = (i != full_idx) && make_preview(qw, qprev, sizeof(qprev), 3, 150);
            Rid ql = Rlabel_create(qtrunc ? qprev : qw);
            Rlabel_set_wrap(ql, 1);
            Rslot_set_halign(ql, R_HALIGN_FILL);
            Rwidget_set_color(ql, R_COLOR_TEXT, 0.86f, 0.88f, 0.90f, 1.0f);
            Rwidget_add_child(qcol, ql);

            Rid qbtn = Rbutton_create("");
            Rslot_set_halign(qbtn, R_HALIGN_FILL);
            Rwidget_add_child(qbtn, qbox);
            Rbutton_set_clicked_callback(qbtn, on_open_quote_clicked, &g_cards[i]);
            Rwidget_add_child(col, qbtn);
        }

        char cr[16], crt[16], cl[16], cv[16];
        format_count(t->reply_count, cr, sizeof(cr));
        format_count(t->retweet_count, crt, sizeof(crt));
        format_count(t->like_count, cl, sizeof(cl));
        format_count(t->view_count, cv, sizeof(cv));

        Rid acts = Rwidget_create(R_WIDGET_HBOX);
        Rpanel_set_spacing(acts, 0);
        Rslot_set_padding(acts, 0, 4, 0, 0);
        Rslot_set_valign(acts, R_VALIGN_CENTER);
        Rslot_set_halign(acts, R_HALIGN_FILL);
        add_action_slot(acts, make_icon_button_ex(g_app.ic_reply, cr, on_reply_clicked, &g_cards[i], NULL, NULL));
        add_action_slot(acts, make_icon_button_ex(t->retweeted ? g_app.ic_repost_on : g_app.ic_repost, crt, on_repost_clicked, &g_cards[i], &g_cards[i].repost_img, &g_cards[i].repost_lbl));
        add_action_slot(acts, make_icon_button_ex(t->favorited ? g_app.ic_heart_on : g_app.ic_heart, cl, on_like_clicked, &g_cards[i], &g_cards[i].like_img, &g_cards[i].like_lbl));
        if (cv[0]) {
            Rid vrow = Rwidget_create(R_WIDGET_HBOX); Rpanel_set_spacing(vrow, 4); Rslot_set_valign(vrow, R_VALIGN_CENTER);
            Rid vi = Rwidget_create(R_WIDGET_IMAGE); Rimage_set_texture(vi, g_app.ic_views);
            Rid vl = Rlabel_create(cv); Rwidget_set_color(vl, R_COLOR_TEXT, 0.48f, 0.51f, 0.54f, 1.0f);
            Rwidget_add_child(vrow, vi); Rwidget_add_child(vrow, vl);
            add_action_slot(acts, vrow);
        }
        Rid tail = Rwidget_create(R_WIDGET_HBOX);
        Rpanel_set_spacing(tail, 8);
        Rslot_set_valign(tail, R_VALIGN_CENTER);
        Rwidget_add_child(tail, make_icon_button_ex(t->bookmarked ? g_app.ic_bookmark_on : g_app.ic_bookmark, "", on_bookmark_clicked, &g_cards[i], &g_cards[i].bmark_img, NULL));
        Rwidget_add_child(tail, make_icon_button_ex(g_app.ic_share, "", on_share_clicked, &g_cards[i], NULL, NULL));
        if (g_app.viewer.id[0] && strcmp(t->author_id, g_app.viewer.id) == 0) {
            Rid del_b = Rbutton_create("Delete");
            Rwidget_set_color(del_b, R_COLOR_TEXT, 0.95f, 0.35f, 0.35f, 1.0f);
            Rbutton_set_clicked_callback(del_b, on_delete_tweet_clicked, &g_cards[i]);
            Rwidget_add_child(tail, del_b);
        }
        Rwidget_add_child(acts, tail);
        Rwidget_add_child(col, acts);

        Rid card_btn = Rbutton_create("");
        Rslot_set_halign(card_btn, R_HALIGN_FILL);
        Rwidget_add_child(card_btn, outer);
        Rbutton_set_clicked_callback(card_btn, on_open_tweet_detail, &g_cards[i]);
        Rwidget_add_child(container, card_btn);
        Rid sep = Rwidget_create(R_WIDGET_BORDER);
        Rslot_set_padding(sep, 0, 0, 0, 1);
        Rwidget_add_child(container, sep);

        if (i == full_idx) {
            Rid sort_row = Rwidget_create(R_WIDGET_HBOX);
            Rpanel_set_spacing(sort_row, 8);
            Rslot_set_padding(sort_row, 16, 8, 16, 8);
            const char *sort_labels[3] = { "Relevant ⌄", "Most liked ⌄", "Most recent ⌄" };
            Rid rel_btn = Rbutton_create(sort_labels[g_reply_sort % 3]);
            Rwidget_set_color(rel_btn, R_COLOR_TEXT, 0.48f, 0.51f, 0.54f, 1.0f);
            Rbutton_set_clicked_callback(rel_btn, on_cycle_reply_sort, NULL);
            Rwidget_add_child(sort_row, rel_btn);
            Rid sp2 = Rlabel_create(""); Rslot_set_fill(sp2, 1.0f); Rwidget_add_child(sort_row, sp2);
            Rid vq2 = Rbutton_create("View quotes ›");
            Rwidget_set_color(vq2, R_COLOR_TEXT, 0.114f, 0.608f, 0.941f, 1.0f);
            Rbutton_set_clicked_callback(vq2, on_view_quotes_clicked, NULL);
            Rwidget_add_child(sort_row, vq2);
            Rwidget_add_child(container, sort_row);
        }
    }
}

static void render_tweet_cards(const XTimelinePage *page, bool show_load_more, size_t full_idx) {
    if (page->count == 0) {
        Rid hint = Rlabel_create("No posts found.");
        Rslot_set_padding(hint, 16, 16, 16, 16);
        Rwidget_add_child(g_app.feed_list, hint);
        return;
    }
    if (show_load_more) {
        g_app.feed_cards_box = Rwidget_create(R_WIDGET_VBOX);
        Rpanel_set_spacing(g_app.feed_cards_box, 0);
        Rslot_set_halign(g_app.feed_cards_box, R_HALIGN_FILL);
        Rwidget_add_child(g_app.feed_list, g_app.feed_cards_box);
        render_tweet_cards_into(g_app.feed_cards_box, page, 0, full_idx);

        g_app.feed_footer_box = Rwidget_create(R_WIDGET_VBOX);
        Rpanel_set_spacing(g_app.feed_footer_box, 0);
        Rslot_set_halign(g_app.feed_footer_box, R_HALIGN_FILL);
        Rid more = Rbutton_create("Load older posts");
        Rslot_set_padding(more, 16, 12, 16, 12);
        Rbutton_set_clicked_callback(more, on_load_more_clicked, NULL);
        Rwidget_add_child(g_app.feed_footer_box, more);
        Rwidget_add_child(g_app.feed_list, g_app.feed_footer_box);
    } else {
        g_app.feed_cards_box = R_INVALID_ID;
        g_app.feed_footer_box = R_INVALID_ID;
        render_tweet_cards_into(g_app.feed_list, page, 0, full_idx);
    }
}

static void render_page_into_feed_list(const XTimelinePage *page, bool show_load_more) {
    Rwidget_clear_children(g_app.feed_list);
    render_tweet_cards(page, show_load_more, SIZE_MAX);
}

static void render_feed(const char *filter_text) {
    ensure_feed_stage();
    bump_render_gen();
    x_timeline_page_free(&g_thread_orig);
    x_timeline_page_free(&g_app.current_page);
    if (!g_app.store) return;
    x_store_load_timeline(g_app.store, g_app.active_feed, filter_text,
                          g_app.visible_limit, &g_app.current_page);
    render_page_into_feed_list(&g_app.current_page, (!filter_text || !filter_text[0]));
}

/* --- Live Search (SQLite + X SearchTimeline) --- */
static char g_search_product[16] = "Top";
static char g_last_search_query[256] = {0};

typedef struct SearchJob {
    uint32_t      nav_gen;
    char          query[256];
    char          product[16];
    XTimelinePage page;
    int           http_status;
    bool          ok;
} SearchJob;

static void on_search_done_ui(void *user) {
    SearchJob *sj = (SearchJob *)user;
    update_loading(false);
    if (sj->nav_gen != g_app.nav_gen) { x_timeline_page_free(&sj->page); free(sj); return; }
    if (sj->ok && sj->page.count > 0) {
        bump_render_gen();
        x_timeline_page_free(&g_app.current_page);
        g_app.current_page = sj->page;
        sj->page.tweets = NULL;
        render_page_into_feed_list(&g_app.current_page, false);
        char msg[96]; snprintf(msg, sizeof(msg), "Live results: %zu", g_app.current_page.count);
        update_status(msg);
    } else {
        char msg[96]; snprintf(msg, sizeof(msg), "Showing local matches (HTTP %d)", sj->http_status);
        update_status(msg);
    }
    x_timeline_page_free(&sj->page);
    free(sj);
}

static void search_worker(void *user) {
    SearchJob *sj = (SearchJob *)user;
    if (!g_app.tx_state.initialized)
        x_tx_id_bootstrap(g_app.http, g_app.paths.tx_cache_path, &g_app.tx_state);
    if (!g_app.gql.search_timeline_id[0]) {
        if (x_graphql_discover_ids(g_app.http, &g_app.gql))
            x_graphql_save_config(g_app.paths.graphql_cache_path, &g_app.gql);
    }
    sj->ok = x_graphql_search_tweets(g_app.http, &g_app.gql, &g_app.session,
                                     &g_app.tx_state, sj->query,
                                     sj->product[0] ? sj->product : "Top",
                                     &sj->page, &sj->http_status);
    Rtask_post(on_search_done_ui, sj);
}


static void on_thread_back(Rid btn, void *u);
/* --- Ask Grok on any post --- */
static void on_ask_grok_clicked(Rid btn, void *user) {
    (void)btn;
    CardCtx *c = (CardCtx *)user;
    if (!c || c->gen != g_app.render_gen || c->idx >= g_app.current_page.count) return;
    const XTweet *t = &g_app.current_page.tweets[c->idx];
    char url[512];
    snprintf(url, sizeof(url),
             "https://x.com/i/grok?text=Explain%%20this%%20post%%3A%%20https%%3A%%2F%%2Fx.com%%2F%s%%2Fstatus%%2F%s",
             t->author_handle[0] ? t->author_handle : "i", t->id);
    update_nav_emphasis(2);
    Rwidget_clear_children(g_app.search_host);
    set_top_bar_visible(true);
    set_feed_tabs_visible(false);
    show_webview_stage(url, "Ask Grok");
}

/* --- Reply sorting (0=Relevant, 1=Most liked, 2=Most recent) --- */

static int cmp_reply_likes(const void *a, const void *b) {
    const XTweet *ta = (const XTweet *)a, *tb = (const XTweet *)b;
    if (tb->like_count != ta->like_count) return (tb->like_count > ta->like_count) ? 1 : -1;
    return 0;
}

static int cmp_reply_recent(const void *a, const void *b) {
    const XTweet *ta = (const XTweet *)a, *tb = (const XTweet *)b;
    size_t la = strlen(ta->id), lb = strlen(tb->id);
    if (la != lb) return (lb > la) ? 1 : -1;
    return strcmp(tb->id, ta->id);
}

static void render_sorted_thread(void) {
    if (g_thread_orig.count == 0) return;
    ensure_feed_stage();
    bump_render_gen();
    Rwidget_clear_children(g_app.feed_list);
    Rid hdr = Rwidget_create(R_WIDGET_HBOX);
    Rpanel_set_spacing(hdr, 8);
    Rslot_set_halign(hdr, R_HALIGN_FILL);
    Rslot_set_padding(hdr, 16, 12, 16, 12);
    Rwidget_add_child(hdr, make_icon_button(g_app.ic_back, "Post", on_thread_back, NULL));
    Rwidget_add_child(g_app.feed_list, hdr);
    Rid hsep = Rwidget_create(R_WIDGET_BORDER);
    Rslot_set_halign(hsep, R_HALIGN_FILL);
    Rslot_set_padding(hsep, 0, 0, 0, 1);
    Rwidget_add_child(g_app.feed_list, hsep);

    XTimelinePage sorted = {0};
    sorted.count = g_thread_orig.count;
    sorted.tweets = (XTweet *)calloc(sorted.count, sizeof(XTweet));
    if (sorted.tweets) {
        memcpy(sorted.tweets, g_thread_orig.tweets, sorted.count * sizeof(XTweet));
        if (sorted.count > 2) {
            if (g_reply_sort == 1) qsort(sorted.tweets + 1, sorted.count - 1, sizeof(XTweet), cmp_reply_likes);
            else if (g_reply_sort == 2) qsort(sorted.tweets + 1, sorted.count - 1, sizeof(XTweet), cmp_reply_recent);
        }
        x_timeline_page_free(&g_app.current_page);
        g_app.current_page = sorted;
        render_tweet_cards(&g_app.current_page, false, 0);
    }
}

static void on_cycle_reply_sort(Rid btn, void *u) {
    (void)btn; (void)u;
    g_reply_sort = (g_reply_sort + 1) % 3;
    render_sorted_thread();
}

/* --- Post Detail + Live Replies Thread + View Quotes --- */
typedef struct ThreadJob {
    uint32_t      nav_gen;
    char          tweet_id[32];
    XTweet        focal;
    XTimelinePage replies;
    int           http_status;
    bool          ok;
} ThreadJob;

static void on_view_quotes_clicked(Rid btn, void *u) {
    (void)btn; (void)u;
    if (!g_app.detail_tweet.id[0]) return;
    char q[96]; snprintf(q, sizeof(q), "quoted_tweet_id:%s", g_app.detail_tweet.id);
    update_status("Loading quotes...");
    SearchJob *sj = (SearchJob *)calloc(1, sizeof(SearchJob));
    if (sj) { sj->nav_gen = g_app.nav_gen; snprintf(sj->query, sizeof(sj->query), "%s", q); Rtask_run_async(search_worker, sj); }
}

static void on_thread_back(Rid btn, void *u) {
    (void)btn; (void)u;
    set_top_bar_visible(true);
    render_feed(NULL);
}

static void on_thread_done_ui(void *user) {
    ThreadJob *tj = (ThreadJob *)user;
    if (tj->nav_gen != g_app.nav_gen) { update_loading(false); x_timeline_page_free(&tj->replies); free(tj); return; }
    ensure_feed_stage();
    bump_render_gen();
    Rwidget_clear_children(g_app.feed_list);

    /* Top bar: <- Post */
    Rid hdr = Rwidget_create(R_WIDGET_HBOX);
    Rpanel_set_spacing(hdr, 8);
    Rslot_set_halign(hdr, R_HALIGN_FILL);
    Rslot_set_padding(hdr, 16, 12, 16, 12);
    Rwidget_add_child(hdr, make_icon_button(g_app.ic_back, "Post", on_thread_back, NULL));
    Rwidget_add_child(g_app.feed_list, hdr);
    Rid hsep = Rwidget_create(R_WIDGET_BORDER);
    Rslot_set_halign(hsep, R_HALIGN_FILL);
    Rslot_set_padding(hsep, 0, 0, 0, 1);
    Rwidget_add_child(g_app.feed_list, hsep);

    /* Focal post (untruncated) + replies, with the same card layout as the feed */
    XTimelinePage combined = {0};
    combined.count = 1 + tj->replies.count;
    combined.tweets = (XTweet *)calloc(combined.count, sizeof(XTweet));
    if (combined.tweets) {
        combined.tweets[0] = tj->focal.id[0] ? tj->focal : g_app.detail_tweet;
        for (size_t i = 0; i < tj->replies.count; ++i) combined.tweets[1 + i] = tj->replies.tweets[i];
        x_timeline_page_free(&g_thread_orig);
        g_thread_orig = combined;
        g_reply_sort = 0;
        render_sorted_thread();
    }
    update_status("");
    update_loading(false);
    x_timeline_page_free(&tj->replies);
    free(tj);
}

static void thread_worker(void *user) {
    ThreadJob *tj = (ThreadJob *)user;
    if (!g_app.tx_state.initialized) x_tx_id_bootstrap(g_app.http, g_app.paths.tx_cache_path, &g_app.tx_state);
    if (!g_app.gql.tweet_detail_id[0]) {
        if (x_graphql_discover_ids(g_app.http, &g_app.gql))
            x_graphql_save_config(g_app.paths.graphql_cache_path, &g_app.gql);
    }
    tj->ok = x_graphql_fetch_thread(g_app.http, &g_app.gql, &g_app.session, &g_app.tx_state,
                                    tj->tweet_id, &tj->focal, &tj->replies, &tj->http_status);
    Rtask_post(on_thread_done_ui, tj);
}

static void render_detail_header(void) {
    Rid hdr = Rwidget_create(R_WIDGET_HBOX);
    Rpanel_set_spacing(hdr, 8);
    Rslot_set_halign(hdr, R_HALIGN_FILL);
    Rslot_set_padding(hdr, 16, 12, 16, 12);
    Rwidget_add_child(hdr, make_icon_button(g_app.ic_back, "Post", on_thread_back, NULL));
    Rwidget_add_child(g_app.feed_list, hdr);
    Rid hsep = Rwidget_create(R_WIDGET_BORDER);
    Rslot_set_halign(hsep, R_HALIGN_FILL);
    Rslot_set_padding(hsep, 0, 0, 0, 1);
    Rwidget_add_child(g_app.feed_list, hsep);
}

static void on_open_tweet_detail(Rid btn, void *user) {
    (void)btn;
    CardCtx *c = (CardCtx *)user;
    if (!c || c->gen != g_app.render_gen || c->idx >= g_app.current_page.count) return;
    g_app.detail_tweet = g_app.current_page.tweets[c->idx];
    set_top_bar_visible(false);
    ensure_feed_stage();
    bump_render_gen();
    Rwidget_clear_children(g_app.feed_list);
    render_detail_header();
    XTimelinePage instant = {0};
    instant.count = 1;
    instant.tweets = (XTweet *)calloc(1, sizeof(XTweet));
    if (instant.tweets) {
        instant.tweets[0] = g_app.detail_tweet;
        x_timeline_page_free(&g_app.current_page);
        g_app.current_page = instant;
        render_tweet_cards(&g_app.current_page, false, 0);
    }
    Rid loading_lbl = Rlabel_create("Loading replies...");
    Rwidget_set_color(loading_lbl, R_COLOR_TEXT, 0.48f, 0.51f, 0.54f, 1.0f);
    Rslot_set_padding(loading_lbl, 16, 12, 16, 12);
    Rwidget_add_child(g_app.feed_list, loading_lbl);
    update_loading(true);
    update_status("");
    ThreadJob *tj = (ThreadJob *)calloc(1, sizeof(ThreadJob));
    if (tj) { tj->nav_gen = g_app.nav_gen; snprintf(tj->tweet_id, sizeof(tj->tweet_id), "%s", g_app.detail_tweet.id); Rtask_run_async(thread_worker, tj); }
}

static void on_open_quote_clicked(Rid btn, void *user) {
    (void)btn;
    CardCtx *c = (CardCtx *)user;
    if (!c || c->gen != g_app.render_gen || c->idx >= g_app.current_page.count) return;
    const XTweet *t = &g_app.current_page.tweets[c->idx];
    if (!t->quoted_tweet_id[0]) return;

    memset(&g_app.detail_tweet, 0, sizeof(g_app.detail_tweet));
    snprintf(g_app.detail_tweet.id, sizeof(g_app.detail_tweet.id), "%s", t->quoted_tweet_id);
    snprintf(g_app.detail_tweet.author_handle, sizeof(g_app.detail_tweet.author_handle), "%s", t->quoted_author_handle);
    snprintf(g_app.detail_tweet.author_name, sizeof(g_app.detail_tweet.author_name), "%s", t->quoted_author_name);
    snprintf(g_app.detail_tweet.author_avatar_url, sizeof(g_app.detail_tweet.author_avatar_url), "%s", t->quoted_avatar_url);
    snprintf(g_app.detail_tweet.text, sizeof(g_app.detail_tweet.text), "%s", t->quoted_text);
    snprintf(g_app.detail_tweet.created_at, sizeof(g_app.detail_tweet.created_at), "%s", t->quoted_created_at);
    g_app.detail_tweet.author_verified = t->quoted_verified;

    set_top_bar_visible(false);
    ensure_feed_stage();
    bump_render_gen();
    Rwidget_clear_children(g_app.feed_list);
    render_detail_header();
    XTimelinePage instant = {0};
    instant.count = 1;
    instant.tweets = (XTweet *)calloc(1, sizeof(XTweet));
    if (instant.tweets) {
        instant.tweets[0] = g_app.detail_tweet;
        x_timeline_page_free(&g_app.current_page);
        g_app.current_page = instant;
        render_tweet_cards(&g_app.current_page, false, 0);
    }
    Rid loading_lbl = Rlabel_create("Loading replies...");
    Rwidget_set_color(loading_lbl, R_COLOR_TEXT, 0.48f, 0.51f, 0.54f, 1.0f);
    Rslot_set_padding(loading_lbl, 16, 12, 16, 12);
    Rwidget_add_child(g_app.feed_list, loading_lbl);
    update_loading(true);
    update_status("");
    ThreadJob *tj = (ThreadJob *)calloc(1, sizeof(ThreadJob));
    if (tj) {
        tj->nav_gen = g_app.nav_gen;
        snprintf(tj->tweet_id, sizeof(tj->tweet_id), "%s", g_app.detail_tweet.id);
        Rtask_run_async(thread_worker, tj);
    }
}

/* --- User Profile (header + Posts/Replies/Media/Likes) --- */
typedef struct ProfileJob {
    uint32_t      nav_gen;
    char          handle[64];
    char          fallback_id[32];
    char          fallback_name[128];
    char          fallback_avatar[256];
    int           tab;
    bool          needs_op;
    XUserProfile  profile;
    XTimelinePage tweets;
    int           profile_status;
    int           tweets_status;
    bool          profile_ok;
    bool          tweets_ok;
} ProfileJob;

static char g_profile_handle[64];
static char g_profile_id[32];
static char g_profile_name[128];
static char g_profile_avatar[256];
static bool g_profile_following;
static bool g_profile_muted = false;
static bool g_profile_blocked = false;
static bool g_profile_is_self;
static Rid  g_follow_lbl = R_INVALID_ID;

static void open_profile_tab(int tab);
static void on_profile_follow(Rid btn, void *u);

static void on_profile_tab(Rid btn, void *u) {
    (void)btn;
    open_profile_tab((int)(intptr_t)u);
}

static void on_profile_back(Rid btn, void *u) {
    (void)btn; (void)u;
    set_top_bar_visible(true);
    render_feed(NULL);
}

static void on_profile_done_ui(void *user) {
    ProfileJob *pj = (ProfileJob *)user;
    if (pj->nav_gen != g_app.nav_gen) { update_loading(false); x_timeline_page_free(&pj->tweets); free(pj); return; }
    ensure_feed_stage();
    bump_render_gen();
    update_loading(false);
    Rwidget_clear_children(g_app.feed_list);

    if (!pj->profile_ok) {
        char msg[192];
        if (!g_app.session.valid)
            snprintf(msg, sizeof(msg), "Import a session first (top-left Import).");
        else if (!g_app.gql.user_by_screen_name_id[0])
            snprintf(msg, sizeof(msg), "Profile query id missing (HTTP %d). Copy a UserByScreenName request from x.com as cURL and Import.", pj->profile_status);
        else
            snprintf(msg, sizeof(msg), "Profile unavailable (HTTP %d)", pj->profile_status);
        Rid err = Rlabel_create(msg); Rslot_set_padding(err, 16, 16, 16, 16);
        Rwidget_add_child(g_app.feed_list, err);
        x_timeline_page_free(&pj->tweets);
        free(pj);
        return;
    }

    /* Remember who this profile is, for tab switches */
    if (pj->profile.handle[0]) snprintf(g_profile_handle, sizeof(g_profile_handle), "%s", pj->profile.handle);
    if (pj->profile.id[0])     snprintf(g_profile_id, sizeof(g_profile_id), "%s", pj->profile.id);
    if (pj->profile.name[0])   snprintf(g_profile_name, sizeof(g_profile_name), "%s", pj->profile.name);
    if (pj->profile.avatar_url[0]) snprintf(g_profile_avatar, sizeof(g_profile_avatar), "%s", pj->profile.avatar_url);

    /* Top bar */
    Rid top = Rwidget_create(R_WIDGET_HBOX);
    Rpanel_set_spacing(top, 8); Rslot_set_padding(top, 16, 8, 16, 8); Rslot_set_valign(top, R_VALIGN_CENTER);
    Rwidget_add_child(top, make_icon_button(g_app.ic_back, "Back", on_profile_back, NULL));
    Rid sp = Rlabel_create(""); Rslot_set_fill(sp, 1.0f); Rwidget_add_child(top, sp);
    char at[96]; snprintf(at, sizeof(at), "@%s", pj->profile.handle);
    Rid ttl = Rlabel_create(at); Rwidget_set_color(ttl, R_COLOR_TEXT, 0.48f, 0.51f, 0.54f, 1.0f);
    Rwidget_add_child(top, ttl);
    Rwidget_add_child(g_app.feed_list, top);

    /* Profile header */
    Rid hero = Rwidget_create(R_WIDGET_VBOX);
    Rpanel_set_spacing(hero, 8);
    Rslot_set_padding(hero, 16, 8, 16, 16);

    Rid av = Rwidget_create(R_WIDGET_IMAGE);
    Rwidget_add_child(hero, av);
    if (pj->profile.avatar_url[0]) {
        MediaJob *aj = (MediaJob *)calloc(1, sizeof(MediaJob));
        if (aj) {
            aj->kind = MJOB_AVATAR; aj->avatar_px = 72; aj->gen = g_app.render_gen; aj->target = av;
            snprintf(aj->url, sizeof(aj->url), "%s", pj->profile.avatar_url);
            media_pool_push(aj);
        }
    }

    Rid nmr = Rwidget_create(R_WIDGET_HBOX);
    Rpanel_set_spacing(nmr, 4); Rslot_set_valign(nmr, R_VALIGN_CENTER);
    Rwidget_add_child(nmr, make_bold_label(pj->profile.name[0] ? pj->profile.name : pj->profile.handle));
    if (pj->profile.verified && g_app.ic_verified != R_INVALID_ID) {
        Rid vb = Rwidget_create(R_WIDGET_IMAGE); Rimage_set_texture(vb, g_app.ic_verified);
        Rwidget_add_child(nmr, vb);
    }
    Rwidget_add_child(hero, nmr);

    char hd[96]; snprintf(hd, sizeof(hd), "@%s", pj->profile.handle);
    Rid hl = Rlabel_create(hd); Rwidget_set_color(hl, R_COLOR_TEXT, 0.48f, 0.51f, 0.54f, 1.0f);
    Rwidget_add_child(hero, hl);

    if (pj->profile.bio[0]) {
        char bw[1024]; normalize_tweet_text(pj->profile.bio, bw, sizeof(bw));
        Rid bl = Rlabel_create(bw);
        Rlabel_set_wrap(bl, 1);
        Rwidget_add_child(hero, bl);
    }

    char meta[320] = {0};
    if (pj->profile.location[0]) snprintf(meta, sizeof(meta), "%s", pj->profile.location);
    if (pj->profile.joined[0]) {
        size_t ml = strlen(meta);
        snprintf(meta + ml, sizeof(meta) - ml, "%sJoined %s", ml ? "  ·  " : "", pj->profile.joined);
    }
    if (meta[0]) {
        Rid ml = Rlabel_create(meta); Rwidget_set_color(ml, R_COLOR_TEXT, 0.48f, 0.51f, 0.54f, 1.0f);
        Rwidget_add_child(hero, ml);
    }

    char f1[16], f2[16];
    format_count(pj->profile.following, f1, sizeof(f1));
    format_count(pj->profile.followers, f2, sizeof(f2));
    if (!f1[0]) snprintf(f1, sizeof(f1), "0");
    if (!f2[0]) snprintf(f2, sizeof(f2), "0");
    char counts[128]; snprintf(counts, sizeof(counts), "%s Following    %s Followers", f1, f2);

    Rid counts_row = Rwidget_create(R_WIDGET_HBOX);
    Rpanel_set_spacing(counts_row, 8);
    Rslot_set_valign(counts_row, R_VALIGN_CENTER);
    Rid cl = Rlabel_create(counts);
    Rwidget_set_color(cl, R_COLOR_TEXT, 0.48f, 0.51f, 0.54f, 1.0f);
    Rslot_set_fill(cl, 1.0f);
    Rwidget_add_child(counts_row, cl);

    if (g_profile_id[0]) {
        bool self = g_profile_is_self;
        bool solid = (!self && !g_profile_following);
        Rid pill = Rwidget_create(R_WIDGET_BORDER);
        Rborder_set_corner_radius(pill, 16, 16, 16, 16);
        Rwidget_set_color(pill, R_COLOR_PANEL,
                          solid ? 0.94f : 0.0f, solid ? 0.95f : 0.0f,
                          solid ? 0.96f : 0.0f, solid ? 1.0f : 0.0f);
        Rwidget_set_color(pill, R_COLOR_BORDER, 1.0f, 1.0f, 1.0f, solid ? 0.0f : 0.35f);
        const char *lbl = self ? "Edit profile" : (g_profile_following ? "Following" : "Follow");
        Rid fbtn = Rbutton_create(lbl);
        g_follow_lbl = fbtn;
        Rwidget_set_color(fbtn, R_COLOR_TEXT,
                          solid ? 0.06f : 0.94f,
                          solid ? 0.07f : 0.95f,
                          solid ? 0.08f : 0.96f, 1.0f);
        Rslot_set_padding(fbtn, 12, 4, 12, 4);
        Rbutton_set_clicked_callback(fbtn, self ? on_open_edit_profile : on_profile_follow, NULL);
        Rwidget_add_child(pill, fbtn);
        Rwidget_add_child(counts_row, pill);
        if (!self) {
            Rid mbtn = Rbutton_create(g_profile_muted ? "Unmute" : "Mute");
            Rwidget_set_color(mbtn, R_COLOR_TEXT, 0.55f, 0.58f, 0.62f, 1.0f);
            Rbutton_set_clicked_callback(mbtn, on_profile_mute, NULL);
            Rwidget_add_child(counts_row, mbtn);
            Rid bbtn = Rbutton_create(g_profile_blocked ? "Unblock" : "Block");
            Rwidget_set_color(bbtn, R_COLOR_TEXT, 0.95f, 0.35f, 0.35f, 1.0f);
            Rbutton_set_clicked_callback(bbtn, on_profile_block, NULL);
            Rwidget_add_child(counts_row, bbtn);
        }
    }
    Rwidget_add_child(hero, counts_row);

    Rwidget_add_child(g_app.feed_list, hero);

    /* Posts / Replies / Media / Likes */
    Rid tab_row = Rwidget_create(R_WIDGET_HBOX);
    Rslot_set_padding(tab_row, 8, 4, 8, 0);
    const char *tab_names[4] = { "Posts", "Replies", "Media", "Likes" };
    for (int ti = 0; ti < 4; ++ti) {
        Rid tb = Rbutton_create(tab_names[ti]);
        Rslot_set_fill(tb, 1.0f);
        Rwidget_set_color(tb, R_COLOR_TEXT,
                          ti == pj->tab ? 0.114f : 0.48f,
                          ti == pj->tab ? 0.608f : 0.51f,
                          ti == pj->tab ? 0.941f : 0.54f, 1.0f);
        Rbutton_set_clicked_callback(tb, on_profile_tab, (void *)(intptr_t)ti);
        Rwidget_add_child(tab_row, tb);
    }
    Rwidget_add_child(g_app.feed_list, tab_row);
    Rid sep = Rwidget_create(R_WIDGET_BORDER); Rslot_set_padding(sep, 0, 0, 0, 1);
    Rwidget_add_child(g_app.feed_list, sep);

    /* User tweets */
    x_timeline_page_free(&g_app.current_page);
    g_app.current_page = pj->tweets;
    pj->tweets.tweets = NULL;
    if (g_app.current_page.count > 0) {
        render_tweet_cards(&g_app.current_page, false, SIZE_MAX);
    } else {
        char msg[192];
        if (pj->needs_op) {
            if (pj->tab == 3)
                snprintf(msg, sizeof(msg), "Likes needs the Likes query id - import a Likes cURL in Settings.");
            else
                snprintf(msg, sizeof(msg), "This tab needs the SearchTimeline query id - import a SearchTimeline cURL in Settings.");
        } else {
            snprintf(msg, sizeof(msg), "No posts available (HTTP %d)", pj->tweets_status);
        }
        Rid nl = Rlabel_create(msg); Rslot_set_padding(nl, 16, 16, 16, 16);
        Rwidget_add_child(g_app.feed_list, nl);
    }
    update_status("");
    x_timeline_page_free(&pj->tweets);
    free(pj);
}

static void profile_worker(void *user) {
    ProfileJob *pj = (ProfileJob *)user;
    if (!g_app.tx_state.initialized) x_tx_id_bootstrap(g_app.http, g_app.paths.tx_cache_path, &g_app.tx_state);
    if (!g_app.gql.user_by_screen_name_id[0] || !g_app.gql.user_tweets_id[0] || !g_app.gql.search_timeline_id[0]) {
        if (x_graphql_discover_ids(g_app.http, &g_app.gql))
            x_graphql_save_config(g_app.paths.graphql_cache_path, &g_app.gql);
    }

    if (g_app.gql.user_by_screen_name_id[0]) {
        pj->profile_ok = x_graphql_fetch_profile(g_app.http, &g_app.gql, &g_app.session,
                                                 &g_app.tx_state, pj->handle, &pj->profile, &pj->profile_status);
    }

    /* Fallback: the tapped post already carries the author's id, name and avatar */
    if (!pj->profile_ok && pj->fallback_id[0]) {
        snprintf(pj->profile.id, sizeof(pj->profile.id), "%s", pj->fallback_id);
        snprintf(pj->profile.handle, sizeof(pj->profile.handle), "%s", pj->handle);
        snprintf(pj->profile.name, sizeof(pj->profile.name), "%s", pj->fallback_name);
        snprintf(pj->profile.avatar_url, sizeof(pj->profile.avatar_url), "%s", pj->fallback_avatar);
        pj->profile_ok = true;
    }

    if (pj->profile_ok && pj->profile.id[0]) {
        char q[160];
        switch (pj->tab) {
            case 0:
                if (g_app.gql.user_tweets_id[0]) {
                    pj->tweets_ok = x_graphql_fetch_user_tweets(g_app.http, &g_app.gql, &g_app.session,
                                                                &g_app.tx_state, pj->profile.id, &pj->tweets, &pj->tweets_status);
                }
                if (!pj->tweets_ok && g_app.gql.search_timeline_id[0]) {
                    snprintf(q, sizeof(q), "from:%s", pj->handle);
                    pj->tweets_ok = x_graphql_search_tweets(g_app.http, &g_app.gql, &g_app.session,
                                                            &g_app.tx_state, q, "Latest", &pj->tweets, &pj->tweets_status);
                }
                break;
            case 1:
                if (g_app.gql.search_timeline_id[0]) {
                    snprintf(q, sizeof(q), "from:%s filter:replies", pj->handle);
                    pj->tweets_ok = x_graphql_search_tweets(g_app.http, &g_app.gql, &g_app.session,
                                                            &g_app.tx_state, q, "Latest", &pj->tweets, &pj->tweets_status);
                } else {
                    pj->needs_op = true;
                }
                break;
            case 2:
                if (g_app.gql.search_timeline_id[0]) {
                    snprintf(q, sizeof(q), "from:%s filter:media", pj->handle);
                    pj->tweets_ok = x_graphql_search_tweets(g_app.http, &g_app.gql, &g_app.session,
                                                            &g_app.tx_state, q, "Media", &pj->tweets, &pj->tweets_status);
                } else {
                    pj->needs_op = true;
                }
                break;
            default:
                pj->needs_op = true;
                break;
        }
    }
    Rtask_post(on_profile_done_ui, pj);
}

static void open_profile_view_from_tweet(const XTweet *t) {
    if (!t || !t->author_handle[0]) return;
    g_profile_is_self = false;
    snprintf(g_profile_handle, sizeof(g_profile_handle), "%s", t->author_handle);
    snprintf(g_profile_id, sizeof(g_profile_id), "%s", t->author_id);
    snprintf(g_profile_name, sizeof(g_profile_name), "%s", t->author_name);
    snprintf(g_profile_avatar, sizeof(g_profile_avatar), "%s", t->author_avatar_url);
    g_profile_following = false;
    g_profile_muted = false;
    g_profile_blocked = false;
    open_profile_tab(0);
}

static void open_profile_tab(int tab) {
    if (!g_profile_handle[0]) return;
    set_top_bar_visible(false);
    update_loading(true);
    update_status("");
    bump_render_gen();
    ProfileJob *pj = (ProfileJob *)calloc(1, sizeof(ProfileJob));
    if (!pj) return;
    pj->nav_gen = g_app.nav_gen;
    snprintf(pj->handle, sizeof(pj->handle), "%s", g_profile_handle);
    snprintf(pj->fallback_id, sizeof(pj->fallback_id), "%s", g_profile_id);
    snprintf(pj->fallback_name, sizeof(pj->fallback_name), "%s", g_profile_name);
    snprintf(pj->fallback_avatar, sizeof(pj->fallback_avatar), "%s", g_profile_avatar);
    pj->tab = tab;
    Rtask_run_async(profile_worker, pj);
}

/* --- Follow / Unfollow --- */
typedef struct FollowJob {
    char user_id[32];
    bool do_follow;
    bool ok;
    int  http_status;
} FollowJob;

static void on_follow_done_ui(void *user) {
    FollowJob *fj = (FollowJob *)user;
    if (!fj->ok) {
        g_profile_following = !fj->do_follow;
        if (g_follow_lbl != R_INVALID_ID)
            Rbutton_set_text(g_follow_lbl, g_profile_following ? "Following" : "Follow");
        char msg[96];
        snprintf(msg, sizeof(msg), "Follow failed (HTTP %d)", fj->http_status);
        update_status(msg);
    } else {
        update_status(fj->do_follow ? "Following" : "Unfollowed");
    }
    free(fj);
}

static void follow_worker(void *user) {
    FollowJob *fj = (FollowJob *)user;
    if (!g_app.tx_state.initialized)
        x_tx_id_bootstrap(g_app.http, g_app.paths.tx_cache_path, &g_app.tx_state);
    fj->ok = x_graphql_toggle_follow(g_app.http, &g_app.gql, &g_app.session, &g_app.tx_state,
                                    fj->user_id, fj->do_follow, &fj->http_status);
    Rtask_post(on_follow_done_ui, fj);
}


/* --- Profile Mute & Block actions --- */
typedef struct SafetyJob {
    char user_id[32];
    bool is_block;
    bool target;
    int  http_status;
    bool ok;
} SafetyJob;


static void on_safety_done_ui(void *user) {
    SafetyJob *sj = (SafetyJob *)user;
    if (sj->ok) {
        if (sj->is_block) {
            g_profile_blocked = sj->target;
            update_status(sj->target ? "User blocked" : "User unblocked");
        } else {
            g_profile_muted = sj->target;
            update_status(sj->target ? "User muted" : "User unmuted");
        }
    } else {
        char msg[96];
        snprintf(msg, sizeof(msg), "%s failed (HTTP %d)", sj->is_block ? "Block" : "Mute", sj->http_status);
        update_status(msg);
    }
    free(sj);
}

static void safety_worker(void *user) {
    SafetyJob *sj = (SafetyJob *)user;
    if (sj->is_block)
        sj->ok = x_graphql_block_user(g_app.http, &g_app.gql, &g_app.session, sj->user_id, sj->target, &sj->http_status);
    else
        sj->ok = x_graphql_mute_user(g_app.http, &g_app.gql, &g_app.session, sj->user_id, sj->target, &sj->http_status);
    Rtask_post(on_safety_done_ui, sj);
}

static void on_profile_mute(Rid btn, void *u) {
    (void)u;
    if (!g_profile_id[0]) return;
    bool next = !g_profile_muted;
    Rbutton_set_text(btn, next ? "Unmute" : "Mute");
    SafetyJob *sj = (SafetyJob *)calloc(1, sizeof(SafetyJob));
    if (sj) { snprintf(sj->user_id, sizeof(sj->user_id), "%s", g_profile_id); sj->is_block = false; sj->target = next; Rtask_run_async(safety_worker, sj); }
}

static void on_profile_block(Rid btn, void *u) {
    (void)u;
    if (!g_profile_id[0]) return;
    bool next = !g_profile_blocked;
    Rbutton_set_text(btn, next ? "Unblock" : "Block");
    SafetyJob *sj = (SafetyJob *)calloc(1, sizeof(SafetyJob));
    if (sj) { snprintf(sj->user_id, sizeof(sj->user_id), "%s", g_profile_id); sj->is_block = true; sj->target = next; Rtask_run_async(safety_worker, sj); }
}

/* --- Native Bookmarks Screen (instant local SQLite + live GraphQL sync) --- */
typedef struct BookmarksJob {
    uint32_t      nav_gen;
    XTimelinePage page;
    int           http_status;
    bool          ok;
} BookmarksJob;

static void on_bookmarks_back(Rid btn, void *u) {
    (void)btn; (void)u;
    set_feed_tabs_visible(true);
    set_top_bar_visible(true);
    render_feed(NULL);
}

static void render_bookmarks_screen(const XTimelinePage *page) {
    ensure_feed_stage();
    set_feed_tabs_visible(false);
    set_top_bar_visible(false);
    bump_render_gen();
    Rwidget_clear_children(g_app.feed_list);

    Rid hdr = Rwidget_create(R_WIDGET_HBOX);
    Rpanel_set_spacing(hdr, 8);
    Rslot_set_padding(hdr, 16, 12, 16, 8);
    Rwidget_add_child(hdr, make_icon_button(g_app.ic_back, "Bookmarks", on_bookmarks_back, NULL));
    Rwidget_add_child(g_app.feed_list, hdr);

    Rid sep = Rwidget_create(R_WIDGET_BORDER);
    Rslot_set_padding(sep, 0, 0, 0, 1);
    Rwidget_add_child(g_app.feed_list, sep);

    if (page && page->count > 0) {
        render_tweet_cards(page, false, (size_t)-1);
    } else {
        Rid empty = Rlabel_create("No bookmarked posts yet.");
        Rslot_set_padding(empty, 16, 16, 16, 16);
        Rwidget_add_child(g_app.feed_list, empty);
    }
}

static void on_bookmarks_done_ui(void *user) {
    BookmarksJob *bj = (BookmarksJob *)user;
    update_loading(false);
    if (bj->nav_gen != g_app.nav_gen) { x_timeline_page_free(&bj->page); free(bj); return; }
    if (bj->ok && bj->page.count > 0) {
        x_timeline_page_free(&g_app.current_page);
        g_app.current_page = bj->page;
        bj->page.tweets = NULL;
        render_bookmarks_screen(&g_app.current_page);
        update_status("");
    }
    x_timeline_page_free(&bj->page);
    free(bj);
}

static void bookmarks_worker(void *user) {
    uint32_t gen = (uint32_t)(uintptr_t)user;
    BookmarksJob *bj = (BookmarksJob *)calloc(1, sizeof(BookmarksJob));
    if (!bj) return;
    bj->nav_gen = gen;
    if (!g_app.tx_state.initialized)
        x_tx_id_bootstrap(g_app.http, g_app.paths.tx_cache_path, &g_app.tx_state);
    if (!g_app.gql.bookmarks_id[0]) {
        if (x_graphql_discover_ids(g_app.http, &g_app.gql))
            x_graphql_save_config(g_app.paths.graphql_cache_path, &g_app.gql);
    }
    bj->ok = x_graphql_fetch_bookmarks(g_app.http, &g_app.gql, &g_app.session,
                                       &g_app.tx_state, &bj->page, &bj->http_status);
    if (bj->ok && bj->page.count > 0) {
        x_store_save_timeline_page(g_app.store, X_FEED_FOR_YOU, &bj->page);
    }
    Rtask_post(on_bookmarks_done_ui, bj);
}

static void on_open_bookmarks(Rid btn, void *u) {
    (void)btn; (void)u;
    g_app.settings_open = false;
    rebuild_overlay();
    x_timeline_page_free(&g_app.current_page);
    x_store_load_bookmarks(g_app.store, 60, &g_app.current_page);
    render_bookmarks_screen(&g_app.current_page);
    if (g_app.session.valid) {
        update_loading(true);
        Rtask_run_async(bookmarks_worker, (void *)(uintptr_t)g_app.nav_gen);
    }
}

static void on_profile_follow(Rid btn, void *u) {
    (void)btn; (void)u;
    if (!g_profile_id[0]) return;
    if (!g_app.gql.create_friendship_id[0] || !g_app.gql.destroy_friendship_id[0]) {
        update_status("Follow needs query ids: import a CreateFriendship cURL in Settings");
        return;
    }
    g_profile_following = !g_profile_following;
    if (g_follow_lbl != R_INVALID_ID)
        Rbutton_set_text(g_follow_lbl, g_profile_following ? "Following" : "Follow");
    FollowJob *fj = (FollowJob *)calloc(1, sizeof(FollowJob));
    if (!fj) return;
    snprintf(fj->user_id, sizeof(fj->user_id), "%s", g_profile_id);
    fj->do_follow = g_profile_following;
    Rtask_run_async(follow_worker, fj);
}

static void on_profile_clicked(Rid btn, void *user) {
    (void)btn;
    CardCtx *c = (CardCtx *)user;
    if (!c || c->gen != g_app.render_gen || c->idx >= g_app.current_page.count) return;
    open_profile_view_from_tweet(&g_app.current_page.tweets[c->idx]);
}

static XAccountSuggestion g_suggested_accts[5];
static size_t       g_suggested_count = 0;

static void on_suggested_account_clicked(Rid btn, void *user) {
    (void)btn;
    size_t idx = (size_t)(uintptr_t)user;
    if (idx >= g_suggested_count) return;
    const XAccountSuggestion *u = &g_suggested_accts[idx];
    XTweet t;
    memset(&t, 0, sizeof(t));
    snprintf(t.author_id, sizeof(t.author_id), "%s", u->id);
    snprintf(t.author_handle, sizeof(t.author_handle), "%s", u->handle);
    snprintf(t.author_name, sizeof(t.author_name), "%s", u->name);
    snprintf(t.author_avatar_url, sizeof(t.author_avatar_url), "%s", u->avatar_url);
    open_profile_view_from_tweet(&t);
}

static void render_search_with_accounts(const char *q, const XTimelinePage *page) {
    ensure_feed_stage();
    bump_render_gen();
    Rwidget_clear_children(g_app.feed_list);
    g_suggested_count = g_app.store ? x_store_search_accounts(g_app.store, q, g_suggested_accts, 5) : 0;
    if (g_suggested_count > 0) {
        Rid ph = make_bold_label("People");
        Rslot_set_padding(ph, 16, 12, 16, 4);
        Rwidget_add_child(g_app.feed_list, ph);
        for (size_t i = 0; i < g_suggested_count; ++i) {
            const XAccountSuggestion *u = &g_suggested_accts[i];
            Rid row = Rwidget_create(R_WIDGET_HBOX);
            Rpanel_set_spacing(row, 12);
            Rslot_set_halign(row, R_HALIGN_FILL);
            Rslot_set_valign(row, R_VALIGN_CENTER);
            Rslot_set_padding(row, 16, 8, 16, 8);
            Rid av = Rwidget_create(R_WIDGET_IMAGE);
            Rwidget_add_child(row, av);
            if (u->avatar_url[0]) queue_avatar_or_cached(av, u->avatar_url, 36, false);
            Rid col = Rwidget_create(R_WIDGET_VBOX);
            Rpanel_set_spacing(col, 2);
            Rslot_set_fill(col, 1.0f);
            Rid nr = Rwidget_create(R_WIDGET_HBOX);
            Rpanel_set_spacing(nr, 4);
            Rslot_set_valign(nr, R_VALIGN_CENTER);
            char dn[64]; truncate_utf8_cols(u->name[0] ? u->name : u->handle, dn, sizeof(dn), 20);
            Rwidget_add_child(nr, make_bold_label(dn));
            if (u->verified && g_app.ic_verified != R_INVALID_ID) {
                Rid vb = Rwidget_create(R_WIDGET_IMAGE);
                Rimage_set_texture(vb, g_app.ic_verified);
                Rwidget_add_child(nr, vb);
            }
            Rwidget_add_child(col, nr);
            char at[80]; snprintf(at, sizeof(at), "@%s", u->handle);
            Rid hl = Rlabel_create(at);
            Rwidget_set_color(hl, R_COLOR_TEXT, 0.45f, 0.48f, 0.51f, 1.0f);
            Rwidget_add_child(col, hl);
            Rwidget_add_child(row, col);

            Rid abtn = Rbutton_create("");
            Rslot_set_halign(abtn, R_HALIGN_FILL);
            Rwidget_add_child(abtn, row);
            Rbutton_set_clicked_callback(abtn, on_suggested_account_clicked, (void *)(uintptr_t)i);
            Rwidget_add_child(g_app.feed_list, abtn);
        }
        Rid sep = Rwidget_create(R_WIDGET_BORDER);
        Rslot_set_halign(sep, R_HALIGN_FILL);
        Rslot_set_padding(sep, 0, 0, 0, 1);
        Rwidget_add_child(g_app.feed_list, sep);
    }
    if (page) render_tweet_cards(page, false, SIZE_MAX);
}

static void on_search_submit(Rid btn, void *u) {
    (void)btn; (void)u;
    if (g_app.search_input == R_INVALID_ID) return;
    const char *q = Rtext_input_get_text(g_app.search_input);
    if (!q || !q[0]) { render_feed(NULL); return; }

    /* Show instant matching accounts + local cache posts first, then live X search */
    x_timeline_page_free(&g_app.current_page);
    if (g_app.store) x_store_load_timeline(g_app.store, g_app.active_feed, q, g_app.visible_limit, &g_app.current_page);
    render_search_with_accounts(q, &g_app.current_page);
    if (g_app.session.valid) {
        update_loading(true);
        update_status("");
        snprintf(g_last_search_query, sizeof(g_last_search_query), "%s", q);
        SearchJob *sj = (SearchJob *)calloc(1, sizeof(SearchJob));
        if (sj) {
            sj->nav_gen = g_app.nav_gen;
            snprintf(sj->query, sizeof(sj->query), "%s", q);
            snprintf(sj->product, sizeof(sj->product), "%s", g_search_product);
            Rtask_run_async(search_worker, sj);
        }
    }
}

static void on_explore_tab(Rid btn, void *u) {
    (void)btn;
    const char *topic = (const char *)u;
    if (!topic) return;
    update_loading(true);
    update_status("");
    snprintf(g_last_search_query, sizeof(g_last_search_query), "%s", topic);
    SearchJob *sj = (SearchJob *)calloc(1, sizeof(SearchJob));
    if (sj) {
        snprintf(sj->query, sizeof(sj->query), "%s", topic);
        snprintf(sj->product, sizeof(sj->product), "%s", g_search_product);
        Rtask_run_async(search_worker, sj);
    }
}

static Rid make_raven_icon(const char *name, int size) {
    char xml[128];
    snprintf(xml, sizeof(xml), "<Image Source=\"raven:%s\" Width=\"%d\" Height=\"%d\"/>", name, size, size);
    return Rwidget_create_from_xml(xml, strlen(xml));
}

static void on_search_committed(Rid input, const char *text, void *u) {
    (void)input; (void)text; (void)u;
    on_search_submit(input, NULL);
}

static void set_feed_tabs_visible(bool on) {
    if (g_app.subtab_row != R_INVALID_ID) Rwidget_set_visibility(g_app.subtab_row, on ? R_VISIBLE : R_COLLAPSED);
}


static void on_search_product_tab(Rid btn, void *u) {
    (void)btn;
    const char *prod = (const char *)u;
    if (!prod) return;
    snprintf(g_search_product, sizeof(g_search_product), "%s", prod);
    if (g_last_search_query[0] && g_app.session.valid) {
        update_loading(true);
        SearchJob *sj = (SearchJob *)calloc(1, sizeof(SearchJob));
        if (sj) {
            sj->nav_gen = g_app.nav_gen;
            snprintf(sj->query, sizeof(sj->query), "%s", g_last_search_query);
            snprintf(sj->product, sizeof(sj->product), "%s", g_search_product);
            Rtask_run_async(search_worker, sj);
        }
    }
}

static void open_search_explore_view(void) {
    ensure_feed_stage();
    set_feed_tabs_visible(false);
    set_top_bar_visible(true);
    Rwidget_clear_children(g_app.search_host);

    Rid wrap = Rwidget_create(R_WIDGET_VBOX);
    Rpanel_set_spacing(wrap, 8);
    Rslot_set_padding(wrap, 16, 8, 16, 8);

    /* Search pill: icon inside the field, no separate button (Enter submits) */
    Rid pill = Rwidget_create(R_WIDGET_BORDER);
    Rborder_set_corner_radius(pill, 20, 20, 20, 20);
    Rwidget_set_color(pill, R_COLOR_PANEL, 1.0f, 1.0f, 1.0f, 0.06f);
    Rwidget_set_color(pill, R_COLOR_BORDER, 1.0f, 1.0f, 1.0f, 0.10f);

    Rid srow = Rwidget_create(R_WIDGET_HBOX);
    Rpanel_set_spacing(srow, 8);
    Rslot_set_padding(srow, 12, 4, 8, 4);
    Rslot_set_valign(srow, R_VALIGN_CENTER);
    Rwidget_add_child(pill, srow);

    Rid sicon = make_raven_icon("search", 16);
    Rwidget_set_color(sicon, R_COLOR_TEXT, 0.45f, 0.48f, 0.51f, 1.0f);
    Rwidget_add_child(srow, sicon);

    g_app.search_input = Rwidget_create(R_WIDGET_TEXT_INPUT);
    Rslot_set_fill(g_app.search_input, 1.0f);
    Rtext_input_set_placeholder(g_app.search_input, "Search X");
    Rtext_input_set_return_key(g_app.search_input, R_RETURN_KEY_SEARCH);
    Rtext_input_set_committed_callback(g_app.search_input, on_search_committed, NULL);
    Rwidget_set_color(g_app.search_input, R_COLOR_CONTROL, 0.0f, 0.0f, 0.0f, 0.0f);
    Rwidget_add_child(srow, g_app.search_input);
    Rwidget_add_child(wrap, pill);

    /* Symmetric, evenly spread topic tabs */
    Rid tabs = Rwidget_create(R_WIDGET_HBOX);
    Rpanel_set_spacing(tabs, 4);
    const char *labels[4] = { "Trending", "News", "Tech", "Sports" };
    const char *topics[4] = { "trending", "breaking news", "AI OR tech", "sports" };
    for (int i = 0; i < 4; ++i) {
        Rid b = Rbutton_create(labels[i]);
        Rslot_set_fill(b, 1.0f);
        Rslot_set_padding(b, 0, 8, 0, 8);
        Rwidget_set_color(b, R_COLOR_TEXT, 0.55f, 0.58f, 0.62f, 1.0f);
        Rbutton_set_clicked_callback(b, on_explore_tab, (void *)topics[i]);
        Rwidget_add_child(tabs, b);
    }
    Rwidget_add_child(wrap, tabs);

    /* Search mode tabs: Top / Latest / Media */
    Rid mrow = Rwidget_create(R_WIDGET_HBOX);
    Rpanel_set_spacing(mrow, 4);
    const char *prods[3] = { "Top", "Latest", "Media" };
    for (int pi = 0; pi < 3; ++pi) {
        Rid pb = Rbutton_create(prods[pi]);
        Rslot_set_fill(pb, 1.0f);
        bool act = (strcmp(g_search_product, prods[pi]) == 0);
        Rwidget_set_color(pb, R_COLOR_TEXT, act ? 0.114f : 0.48f, act ? 0.608f : 0.51f, act ? 0.941f : 0.54f, 1.0f);
        Rbutton_set_clicked_callback(pb, on_search_product_tab, (void *)prods[pi]);
        Rwidget_add_child(mrow, pb);
    }
    Rwidget_add_child(wrap, mrow);

    Rwidget_play_transition(wrap, R_TRANSITION_DROP, 0.0f);
    Rwidget_add_child(g_app.search_host, wrap);
}

/* --- Sync Worker --- */
typedef struct SyncReq { XFeedKind feed; bool load_older; } SyncReq;
typedef struct SyncResult { XFeedKind feed; bool load_older; int http_status; bool ok; size_t count; } SyncResult;

static void on_sync_done_ui(void *user) {
    SyncResult *sr = (SyncResult *)user;
    g_app.fetch_in_flight = false;
    update_loading(false);
    if (sr->ok) {
        bool appended = false;
        if (sr->load_older && g_app.stage_mode == STAGE_FEED &&
            g_app.active_feed == sr->feed && g_app.feed_cards_box != R_INVALID_ID && g_app.store) {
            XTimelinePage next_page = {0};
            if (x_store_load_timeline(g_app.store, g_app.active_feed, NULL, g_app.visible_limit, &next_page)) {
                size_t old_count = g_app.current_page.count;
                bool prefix_ok = (next_page.count >= old_count);
                for (size_t i = 0; prefix_ok && i < old_count; ++i) {
                    if (strcmp(next_page.tweets[i].id, g_app.current_page.tweets[i].id) != 0)
                        prefix_ok = false;
                }
                if (prefix_ok) {
                    x_timeline_page_free(&g_app.current_page);
                    g_app.current_page = next_page;
                    if (g_app.current_page.count > old_count) {
                        render_tweet_cards_into(g_app.feed_cards_box, &g_app.current_page, old_count, SIZE_MAX);
                    }
                    appended = true;
                } else {
                    x_timeline_page_free(&next_page);
                }
            }
        }
        if (!appended) render_feed(NULL);
        update_status("");
    } else if (sr->http_status == 429) {
        update_status("Rate limited (429) — wait a few minutes");
    } else {
        char msg[128]; snprintf(msg, sizeof(msg), "Sync failed (HTTP %d)", sr->http_status);
        update_status(msg);
    }
    free(sr);
}

static void sync_worker(void *user) {
    SyncReq *req = (SyncReq *)user;
    XFeedKind feed = req->feed; bool load_older = req->load_older; free(req);
    SyncResult *sr = (SyncResult *)calloc(1, sizeof(SyncResult));
    if (!sr) return;
    sr->feed = feed;
    sr->load_older = load_older;
    if (!g_app.tx_state.initialized) x_tx_id_bootstrap(g_app.http, g_app.paths.tx_cache_path, &g_app.tx_state);
    if (!g_app.gql.home_timeline_id[0] || !g_app.gql.home_latest_id[0] || !g_app.gql.favorite_tweet_id[0]) {
        if (x_graphql_discover_ids(g_app.http, &g_app.gql))
            x_graphql_save_config(g_app.paths.graphql_cache_path, &g_app.gql);
    }
    char cur[256] = {0};
    if (load_older) x_store_get_cursor(g_app.store, feed, cur, sizeof(cur), NULL);

    XTimelinePage page = {0};
    sr->ok = x_graphql_fetch_timeline(g_app.http, &g_app.gql, &g_app.session, &g_app.tx_state,
                                      feed, cur[0] ? cur : NULL, &page, &sr->http_status);
    if (!sr->ok && sr->http_status == 404 && x_graphql_discover_ids(g_app.http, &g_app.gql)) {
        x_graphql_save_config(g_app.paths.graphql_cache_path, &g_app.gql);
        sr->ok = x_graphql_fetch_timeline(g_app.http, &g_app.gql, &g_app.session, &g_app.tx_state,
                                          feed, cur[0] ? cur : NULL, &page, &sr->http_status);
    }
    if (sr->ok && page.count > 0) { x_store_save_timeline_page(g_app.store, feed, &page); sr->count = page.count; }
    x_timeline_page_free(&page);
    Rtask_post(on_sync_done_ui, sr);
}

static void trigger_sync(bool load_older) {
    if (g_app.fetch_in_flight) return;
    if (!g_app.session.valid) { update_status("Copy HomeTimeline as cURL -> Import"); return; }
    g_app.fetch_in_flight = true;
    update_loading(true);
    update_status("");
    SyncReq *req = (SyncReq *)calloc(1, sizeof(SyncReq));
    if (!req) { g_app.fetch_in_flight = false; return; }
    req->feed = g_app.active_feed; req->load_older = load_older;
    Rtask_run_async(sync_worker, req);
}

static void apply_imported_op(const char *op, const char *qid) {
    if (!op || !op[0] || !qid || !qid[0]) return;
    struct { const char *name; char *dst; size_t sz; } map[] = {
        { "HomeTimeline",       g_app.gql.home_timeline_id,        sizeof(g_app.gql.home_timeline_id) },
        { "HomeLatestTimeline", g_app.gql.home_latest_id,          sizeof(g_app.gql.home_latest_id) },
        { "TweetDetail",        g_app.gql.tweet_detail_id,         sizeof(g_app.gql.tweet_detail_id) },
        { "UserByScreenName",   g_app.gql.user_by_screen_name_id,  sizeof(g_app.gql.user_by_screen_name_id) },
        { "UserTweets",         g_app.gql.user_tweets_id,          sizeof(g_app.gql.user_tweets_id) },
        { "UserOriginalsTimeline", g_app.gql.user_tweets_id,       sizeof(g_app.gql.user_tweets_id) },
        { "CreateTweet",        g_app.gql.create_tweet_id,         sizeof(g_app.gql.create_tweet_id) },
        { "FavoriteTweet",      g_app.gql.favorite_tweet_id,       sizeof(g_app.gql.favorite_tweet_id) },
        { "UnfavoriteTweet",    g_app.gql.unfavorite_tweet_id,     sizeof(g_app.gql.unfavorite_tweet_id) },
        { "CreateRetweet",      g_app.gql.create_retweet_id,       sizeof(g_app.gql.create_retweet_id) },
        { "DeleteRetweet",      g_app.gql.delete_retweet_id,       sizeof(g_app.gql.delete_retweet_id) },
        { "CreateBookmark",     g_app.gql.create_bookmark_id,      sizeof(g_app.gql.create_bookmark_id) },
        { "DeleteBookmark",     g_app.gql.delete_bookmark_id,      sizeof(g_app.gql.delete_bookmark_id) },
        { "SearchTimeline",     g_app.gql.search_timeline_id,      sizeof(g_app.gql.search_timeline_id) },
        { "CreateFriendship",   g_app.gql.create_friendship_id,    sizeof(g_app.gql.create_friendship_id) },
        { "DestroyFriendship",  g_app.gql.destroy_friendship_id,   sizeof(g_app.gql.destroy_friendship_id) },
        { "Bookmarks",          g_app.gql.bookmarks_id,            sizeof(g_app.gql.bookmarks_id) },
        { "DeleteTweet",        g_app.gql.delete_tweet_id,         sizeof(g_app.gql.delete_tweet_id) },
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); ++i) {
        if (strcmp(op, map[i].name) == 0) {
            snprintf(map[i].dst, map[i].sz, "%s", qid);
            return;
        }
    }
}

static void on_paste_curl(Rid s, const char *a, void *u) {
    (void)s; (void)a; (void)u;
    size_t len = 0;
    char *clip = (char *)Rclipboard_get_data("text/plain", &len);
    if (!clip || len == 0) { update_status("Clipboard empty"); return; }
    XCurlImportResult imp;
    bool ok = x_curl_import_parse(clip, &imp);
    Rmemory_free(clip);
    if (!ok) { update_status("No auth_token + ct0 in clipboard"); return; }
    g_app.session = imp.session;
    x_session_save(g_app.paths.session_path, &g_app.session);
    if (imp.bearer_token[0]) { snprintf(g_app.gql.bearer_token, sizeof(g_app.gql.bearer_token), "%s", imp.bearer_token); g_app.gql.loaded = true; }
    if (imp.query_id[0] && imp.operation_name[0]) {
        apply_imported_op(imp.operation_name, imp.query_id);
        x_graphql_save_config(g_app.paths.graphql_cache_path, &g_app.gql);
        char msg[128];
        snprintf(msg, sizeof(msg), "Imported %s query id", imp.operation_name);
        update_status(msg);
        update_left_header();
        if (strcmp(imp.operation_name, "HomeTimeline") == 0 ||
            strcmp(imp.operation_name, "HomeLatestTimeline") == 0)
            trigger_sync(false);
        return;
    }
    update_left_header();
    update_status("Syncing...");
    trigger_sync(false);
}

static void on_import_btn_clicked(Rid btn, void *u) { (void)btn; on_paste_curl(R_INVALID_ID, NULL, u); }
static void update_left_header(void) {
    if (g_app.left_action_host == R_INVALID_ID) return;
    Rwidget_clear_children(g_app.left_action_host);
    if (!g_app.session.valid) {
        Rwidget_add_child(g_app.left_action_host, make_icon_button(g_app.ic_import, "Import", on_import_btn_clicked, NULL));
        return;
    }
    Rid btn = Rbutton_create("");
    Rslot_set_padding(btn, 4, 4, 4, 4);
    if (g_app.viewer_ok && g_app.viewer.avatar_url[0]) {
        Rid av = Rwidget_create(R_WIDGET_IMAGE);
        Rwidget_add_child(btn, av);
        queue_avatar_or_cached(av, g_app.viewer.avatar_url, 32, true);
    } else {
        Rid uic = make_raven_icon("user", 18);
        Rwidget_set_color(uic, R_COLOR_TEXT, 0.90f, 0.92f, 0.94f, 1.0f);
        Rwidget_add_child(btn, uic);
    }
    Rbutton_set_clicked_callback(btn, on_viewer_avatar_clicked, NULL);
    Rwidget_add_child(g_app.left_action_host, btn);
}

/* --- Viewer identity & edit profile --- */
typedef struct EditJob {
    char name[128];
    char bio[512];
    bool ok;
    int  http_status;
} EditJob;

static void viewer_worker(void *user);
static bool g_open_self_profile_when_ready = false;

static void on_viewer_avatar_clicked(Rid btn, void *u) {
    (void)btn; (void)u;
    g_app.settings_open = false;
    rebuild_overlay();
    if (!g_app.session.valid) { update_status("Import a session first"); return; }
    if (!g_app.viewer_ok) {
        g_open_self_profile_when_ready = true;
        update_loading(true);
        update_status("Loading your profile...");
        Rtask_run_async(viewer_worker, NULL);
        return;
    }
    XTweet t;
    memset(&t, 0, sizeof(t));
    snprintf(t.author_id, sizeof(t.author_id), "%s", g_app.viewer.id);
    snprintf(t.author_handle, sizeof(t.author_handle), "%s", g_app.viewer.handle);
    snprintf(t.author_name, sizeof(t.author_name), "%s", g_app.viewer.name);
    snprintf(t.author_avatar_url, sizeof(t.author_avatar_url), "%s", g_app.viewer.avatar_url);
    open_profile_view_from_tweet(&t);
    g_profile_is_self = true;
}

static void on_viewer_done_ui(void *user) {
    XViewer *v = (XViewer *)user;
    if (v) {
        g_app.viewer = *v;
        g_app.viewer_ok = v->handle[0] != '\0';
        free(v);
    }
    update_left_header();
    if (g_open_self_profile_when_ready) {
        g_open_self_profile_when_ready = false;
        update_loading(false);
        if (g_app.viewer_ok) {
            update_status("");
            on_viewer_avatar_clicked(R_INVALID_ID, NULL);
        } else {
            update_status("Could not fetch your profile — try re-importing session");
        }
    }
}

static void viewer_worker(void *user) {
    (void)user;
    XViewer *v = (XViewer *)calloc(1, sizeof(XViewer));
    if (!v) return;
    int st = 0;
    x_graphql_fetch_viewer(g_app.http, &g_app.gql, &g_app.session, v, &st);
    Rtask_post(on_viewer_done_ui, v);
}

static void on_edit_profile_done_ui(void *user) {
    EditJob *ej = (EditJob *)user;
    if (ej->ok) {
        snprintf(g_app.viewer.name, sizeof(g_app.viewer.name), "%s", ej->name);
        snprintf(g_app.viewer.bio, sizeof(g_app.viewer.bio), "%s", ej->bio);
        g_app.edit_profile_open = false;
        update_status("Profile updated");
        rebuild_overlay();
        update_left_header();
    } else {
        char msg[96];
        snprintf(msg, sizeof(msg), "Profile update failed (HTTP %d)", ej->http_status);
        update_status(msg);
    }
    free(ej);
}

static void edit_profile_worker(void *user) {
    EditJob *ej = (EditJob *)user;
    ej->ok = x_graphql_update_profile(g_app.http, &g_app.gql, &g_app.session,
                                      ej->name, ej->bio, &ej->http_status);
    Rtask_post(on_edit_profile_done_ui, ej);
}

static void on_save_profile(Rid btn, void *u) {
    (void)btn; (void)u;
    EditJob *ej = (EditJob *)calloc(1, sizeof(EditJob));
    if (!ej) return;
    const char *name = g_app.edit_name_input != R_INVALID_ID ? Rtext_input_get_text(g_app.edit_name_input) : "";
    const char *bio  = g_app.edit_bio_input != R_INVALID_ID ? Rtext_input_get_text(g_app.edit_bio_input) : "";
    snprintf(ej->name, sizeof(ej->name), "%s", name ? name : "");
    snprintf(ej->bio, sizeof(ej->bio), "%s", bio ? bio : "");
    update_status("Saving profile...");
    Rtask_run_async(edit_profile_worker, ej);
}

static void on_cancel_edit_profile(Rid btn, void *u) {
    (void)btn; (void)u;
    g_app.edit_profile_open = false;
    rebuild_overlay();
}

static void on_open_edit_profile(Rid btn, void *u) {
    (void)btn; (void)u;
    g_app.edit_profile_open = true;
    rebuild_overlay();
}


static void update_tab_emphasis(void) {
    bool fy = (g_app.active_feed == X_FEED_FOR_YOU);
    if (g_app.subtab_1 != R_INVALID_ID && g_app.subtab_2 != R_INVALID_ID) {
        Rwidget_set_color(g_app.subtab_1, R_COLOR_TEXT, fy ? 0.96f : 0.45f, fy ? 0.97f : 0.48f, fy ? 0.98f : 0.51f, 1.0f);
        Rwidget_set_color(g_app.subtab_2, R_COLOR_TEXT, !fy ? 0.96f : 0.45f, !fy ? 0.97f : 0.48f, !fy ? 0.98f : 0.51f, 1.0f);
    }
    if (g_app.subtab_1_bar != R_INVALID_ID) Rwidget_set_visibility(g_app.subtab_1_bar, fy ? R_VISIBLE : R_COLLAPSED);
    if (g_app.subtab_2_bar != R_INVALID_ID) Rwidget_set_visibility(g_app.subtab_2_bar, !fy ? R_VISIBLE : R_COLLAPSED);
}

static void update_nav_emphasis(int active) {
    g_app.active_nav = active;
    for (int i = 0; i < 5; ++i) {
        if (g_app.nav_btns[i] != R_INVALID_ID) {
            bool on = (i == active);
            Rwidget_set_color(g_app.nav_btns[i], R_COLOR_TEXT,
                              on ? 0.96f : 0.45f,
                              on ? 0.97f : 0.48f,
                              on ? 0.98f : 0.51f, 1.0f);
        }
    }
}

/* Native Notifications (uses existing auth_token + ct0 — NO WebView2 login!) */
typedef struct NotifJob {
    uint32_t   nav_gen;
    XNotifList list;
    int        http_status;
    int        tab;
    bool       ok;
} NotifJob;

static int g_notif_tab = 0;
static void notifs_worker(void *user);

static void on_notif_tab(Rid btn, void *u) {
    (void)btn;
    int tab = (int)(intptr_t)u;
    if (tab == g_notif_tab) return;
    g_notif_tab = tab;
    update_loading(true);
    update_status("");
    bump_render_gen(); Rtask_run_async(notifs_worker, (void *)(uintptr_t)g_app.nav_gen);
}

static char g_notif_ids[64][32];

static void on_notif_clicked(Rid btn, void *user) {
    (void)btn;
    char *tid = (char *)user;
    if (!tid || !tid[0]) return;
    memset(&g_app.detail_tweet, 0, sizeof(g_app.detail_tweet));
    snprintf(g_app.detail_tweet.id, sizeof(g_app.detail_tweet.id), "%s", tid);
    set_top_bar_visible(false);
    update_loading(true);
    update_status("");
    bump_render_gen();
    ThreadJob *tj = (ThreadJob *)calloc(1, sizeof(ThreadJob));
    if (tj) {
        tj->nav_gen = g_app.nav_gen;
        snprintf(tj->tweet_id, sizeof(tj->tweet_id), "%s", tid);
        Rtask_run_async(thread_worker, tj);
    }
}

static void on_notifs_done_ui(void *user) {
    NotifJob *nj = (NotifJob *)user;
    update_loading(false);
    if (nj->nav_gen != g_app.nav_gen) { free(nj->list.items); free(nj); return; }
    ensure_feed_stage();
    bump_render_gen();
    Rwidget_clear_children(g_app.feed_list);

    /* All / Mentions */
    Rid tab_row = Rwidget_create(R_WIDGET_HBOX);
    Rslot_set_padding(tab_row, 8, 0, 8, 4);
    const char *tab_names[2] = { "All", "Mentions" };
    for (int ti = 0; ti < 2; ++ti) {
        Rid tb = Rbutton_create(tab_names[ti]);
        Rslot_set_fill(tb, 1.0f);
        Rwidget_set_color(tb, R_COLOR_TEXT,
                          ti == nj->tab ? 0.114f : 0.48f,
                          ti == nj->tab ? 0.608f : 0.51f,
                          ti == nj->tab ? 0.941f : 0.54f, 1.0f);
        Rbutton_set_clicked_callback(tb, on_notif_tab, (void *)(intptr_t)ti);
        Rwidget_add_child(tab_row, tb);
    }
    Rwidget_add_child(g_app.feed_list, tab_row);
    Rid tab_sep = Rwidget_create(R_WIDGET_BORDER);
    Rslot_set_padding(tab_sep, 0, 0, 0, 1);
    Rwidget_add_child(g_app.feed_list, tab_sep);

    if (nj->ok && nj->list.count > 0) {
        update_status("");
        for (size_t i = 0; i < nj->list.count; ++i) {
            Rid row = Rwidget_create(R_WIDGET_HBOX);
            Rpanel_set_spacing(row, 12);
            Rslot_set_padding(row, 16, 12, 16, 12);

            Rid nic = Rwidget_create(R_WIDGET_IMAGE);
            Rslot_set_valign(nic, R_VALIGN_TOP);
            if (nj->list.items[i].avatar_url[0]) {
                queue_avatar_or_cached(nic, nj->list.items[i].avatar_url, 40, false);
            } else if (strstr(nj->list.items[i].icon_kind, "heart") != NULL) {
                Rimage_set_texture(nic, g_app.ic_heart_on);
            } else if (strstr(nj->list.items[i].icon_kind, "retweet") != NULL) {
                Rimage_set_texture(nic, g_app.ic_repost_on);
            } else {
                Rimage_set_texture(nic, g_app.ic_reply);
            }
            Rwidget_add_child(row, nic);

            Rid ncol = Rwidget_create(R_WIDGET_VBOX);
            Rpanel_set_spacing(ncol, 4); Rslot_set_fill(ncol, 1.0f);
            char w[320]; normalize_tweet_text(nj->list.items[i].message, w, sizeof(w));
            Rid ml = Rlabel_create(w);
            Rlabel_set_wrap(ml, 1);
            Rwidget_set_color(ml, R_COLOR_TEXT, 0.94f, 0.95f, 0.96f, 1.0f);
            Rwidget_add_child(ncol, ml);

            if (nj->list.items[i].subtext[0]) {
                char sw[320]; normalize_tweet_text(nj->list.items[i].subtext, sw, sizeof(sw));
                Rid sl = Rlabel_create(sw);
                Rlabel_set_wrap(sl, 1);
                Rwidget_set_color(sl, R_COLOR_TEXT, 0.48f, 0.51f, 0.54f, 1.0f);
                Rwidget_add_child(ncol, sl);
            }
            Rwidget_add_child(row, ncol);

            Rid row_btn = Rbutton_create("");
            Rwidget_add_child(row_btn, row);
            if (i < 64) {
                snprintf(g_notif_ids[i], sizeof(g_notif_ids[i]), "%s", nj->list.items[i].tweet_id);
                if (g_notif_ids[i][0]) Rbutton_set_clicked_callback(row_btn, on_notif_clicked, g_notif_ids[i]);
            }
            Rwidget_add_child(g_app.feed_list, row_btn);

            Rid sep = Rwidget_create(R_WIDGET_BORDER);
            Rslot_set_padding(sep, 0, 0, 0, 1);
            Rwidget_add_child(g_app.feed_list, sep);
        }
    } else if (nj->ok) {
        Rid empty = Rlabel_create("No notifications");
        Rslot_set_padding(empty, 16, 16, 16, 16);
        Rwidget_add_child(g_app.feed_list, empty);
    } else {
        char msg[96]; snprintf(msg, sizeof(msg), "Notifications unavailable (HTTP %d)", nj->http_status);
        Rwidget_add_child(g_app.feed_list, Rlabel_create(msg));
    }
    free(nj->list.items);
    free(nj);
}

static void notifs_worker(void *user) {
    uint32_t gen = (uint32_t)(uintptr_t)user;
    NotifJob *nj = (NotifJob *)calloc(1, sizeof(NotifJob));
    if (!nj) return;
    nj->nav_gen = gen;
    nj->tab = g_notif_tab;
    nj->ok = x_graphql_fetch_notifications(g_app.http, &g_app.gql, &g_app.session,
                                           nj->tab == 1, &nj->list, &nj->http_status);
    Rtask_post(on_notifs_done_ui, nj);
}

static void on_refresh(Rid s, const char *a, void *u)       { (void)s;(void)a;(void)u; trigger_sync(false); }
static void on_subtab_first(Rid s, const char *a, void *u)  { (void)s;(void)a;(void)u; bool same = (g_app.stage_mode == STAGE_FEED && g_app.active_feed == X_FEED_FOR_YOU && g_app.active_nav == 0); Rwidget_clear_children(g_app.search_host); set_feed_tabs_visible(true); set_top_bar_visible(true); g_app.active_feed = X_FEED_FOR_YOU; update_tab_emphasis(); if (same) trigger_sync(false); else render_feed(NULL); }
static void on_subtab_second(Rid s, const char *a, void *u) { (void)s;(void)a;(void)u; bool same = (g_app.stage_mode == STAGE_FEED && g_app.active_feed == X_FEED_FOLLOWING && g_app.active_nav == 0); Rwidget_clear_children(g_app.search_host); set_feed_tabs_visible(true); set_top_bar_visible(true); g_app.active_feed = X_FEED_FOLLOWING; update_tab_emphasis(); if (same) trigger_sync(false); else render_feed(NULL); }
static void on_nav_home(Rid s, const char *a, void *u)      { (void)s;(void)a;(void)u; bool same = (g_app.stage_mode == STAGE_FEED && g_app.active_nav == 0); update_nav_emphasis(0); Rwidget_clear_children(g_app.search_host); set_feed_tabs_visible(true); set_top_bar_visible(true); g_app.active_feed = X_FEED_FOR_YOU; update_tab_emphasis(); if (same) trigger_sync(false); else render_feed(NULL); }
static void on_nav_search(Rid s, const char *a, void *u)    { (void)s;(void)a;(void)u; update_nav_emphasis(1); open_search_explore_view(); }
static void on_nav_grok(Rid s, const char *a, void *u)      { (void)s;(void)a;(void)u; update_nav_emphasis(2); Rwidget_clear_children(g_app.search_host); show_webview_stage("https://x.com/i/grok", "Grok"); }
static void on_nav_notifs(Rid s, const char *a, void *u)    { (void)s;(void)a;(void)u; update_nav_emphasis(3); Rwidget_clear_children(g_app.search_host); set_feed_tabs_visible(false); set_top_bar_visible(true); update_loading(true); update_status(""); bump_render_gen(); Rtask_run_async(notifs_worker, (void *)(uintptr_t)g_app.nav_gen); }
static void on_shortcut_compose(Rid s, const char *a, void *u) { (void)s;(void)a;(void)u; on_fab_open(R_INVALID_ID, NULL); }
static void on_shortcut_back(Rid s, const char *a, void *u)    { (void)s;(void)a;(void)u; if (g_app.viewer_open || g_app.compose_open || g_app.settings_open || g_app.repost_sheet_open) on_escape(s, a, u); else on_nav_home(s, a, u); }
static void on_nav_chat(Rid s, const char *a, void *u)      { (void)s;(void)a;(void)u; update_nav_emphasis(4); Rwidget_clear_children(g_app.search_host); show_webview_stage("https://x.com/messages", "Messages"); }

#ifdef _WIN32
static HWND    g_win_hwnd = NULL;
static WNDPROC g_orig_wndproc = NULL;
static ULONGLONG g_last_swipe_ms = 0;

static void on_win_gesture_ui(void *user) {
    int cmd = (int)(intptr_t)user;
    if (cmd == 1) {
        on_shortcut_back(R_INVALID_ID, NULL, NULL);
    } else if (cmd == 2) {
        trigger_sync(false);
    } else if (cmd == 3) {
        if (g_app.viewer_open || g_app.compose_open || g_app.settings_open || g_app.repost_sheet_open || g_app.edit_profile_open || g_app.active_nav != 0)
            on_shortcut_back(R_INVALID_ID, NULL, NULL);
        else if (g_app.active_feed != X_FEED_FOR_YOU)
            on_subtab_first(R_INVALID_ID, NULL, NULL);
    } else if (cmd == 4) {
        if (!g_app.viewer_open && g_app.active_nav == 0 && g_app.active_feed != X_FEED_FOLLOWING)
            on_subtab_second(R_INVALID_ID, NULL, NULL);
    }
}

static LRESULT CALLBACK ravenx_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) {
        POINT pt = { (int)(short)LOWORD(lp), (int)(short)HIWORD(lp) };
        ScreenToClient(hwnd, &pt);
        RECT rc; GetClientRect(hwnd, &rc);
        if (pt.y >= 0 && pt.y <= 42 && pt.x >= 56 && pt.x <= (rc.right - 104)) return HTCAPTION;
    } else if (msg == WM_APPCOMMAND) {
        UINT cmd = GET_APPCOMMAND_LPARAM(lp);
        if (cmd == APPCOMMAND_BROWSER_BACKWARD) { Rtask_post(on_win_gesture_ui, (void *)(intptr_t)1); return TRUE; }
        if (cmd == APPCOMMAND_BROWSER_REFRESH)  { Rtask_post(on_win_gesture_ui, (void *)(intptr_t)2); return TRUE; }
    } else if (msg == WM_XBUTTONDOWN) {
        if (GET_XBUTTON_WPARAM(wp) == XBUTTON1) { Rtask_post(on_win_gesture_ui, (void *)(intptr_t)1); return TRUE; }
    } else if (msg == WM_MOUSEHWHEEL) {
        short delta = GET_WHEEL_DELTA_WPARAM(wp);
        ULONGLONG now = GetTickCount64();
        if (now - g_last_swipe_ms > 350) {
            if (delta <= -120) { g_last_swipe_ms = now; Rtask_post(on_win_gesture_ui, (void *)(intptr_t)3); return 0; }
            if (delta >= 120)  { g_last_swipe_ms = now; Rtask_post(on_win_gesture_ui, (void *)(intptr_t)4); return 0; }
        }
    }
    return CallWindowProcW(g_orig_wndproc, hwnd, msg, wp, lp);
}

static void install_win32_chrome_and_gestures(void) {
    g_win_hwnd = FindWindowW(NULL, L"X");
    if (!g_win_hwnd) g_win_hwnd = GetActiveWindow();
    if (!g_win_hwnd) return;
    LONG_PTR style = GetWindowLongPtrW(g_win_hwnd, GWL_STYLE);
    style &= ~(WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZEBOX);
    style |= (WS_POPUP | WS_BORDER | WS_MINIMIZEBOX | WS_SYSMENU);
    SetWindowLongPtrW(g_win_hwnd, GWL_STYLE, style);
    SetWindowPos(g_win_hwnd, NULL, 0, 0, 440, 880, SWP_NOMOVE | SWP_NOZORDER | SWP_FRAMECHANGED);
    g_orig_wndproc = (WNDPROC)SetWindowLongPtrW(g_win_hwnd, GWLP_WNDPROC, (LONG_PTR)ravenx_wndproc);
}

static void on_win_minimize(Rid s, const char *a, void *u) { (void)s;(void)a;(void)u; if (g_win_hwnd) ShowWindow(g_win_hwnd, SW_MINIMIZE); }
static void on_win_close(Rid s, const char *a, void *u)    { (void)s;(void)a;(void)u; if (g_win_hwnd) PostMessageW(g_win_hwnd, WM_CLOSE, 0, 0); }
#else
static void install_win32_chrome_and_gestures(void) {}
static void on_win_minimize(Rid s, const char *a, void *u) { (void)s;(void)a;(void)u; }
static void on_win_close(Rid s, const char *a, void *u)    { (void)s;(void)a;(void)u; }
#endif

static void cache_evict_worker(void *user) {
    (void)user;
    if (g_app.store) x_store_media_evict_lru(g_app.store, 256LL * 1024LL * 1024LL);
}

int main(int argc, char **argv) {
    x_paths_init(&g_app.paths);
    x_graphql_load_config(g_app.paths.graphql_cache_path, g_app.paths.graphql_default_path, &g_app.gql);
    x_session_load(g_app.paths.session_path, &g_app.session);
    g_app.store = x_store_open(g_app.paths.db_path);
    g_app.http  = x_http_create();

    /* Headless maintenance mode: refresh all GraphQL query ids from x.com and exit. */
    if (argc > 1 && strcmp(argv[1], "--discover") == 0) {
        bool ok = x_graphql_discover_ids(g_app.http, &g_app.gql);
        if (ok) x_graphql_save_config(g_app.paths.graphql_cache_path, &g_app.gql);
        x_http_destroy(g_app.http);
        x_store_close(g_app.store);
        return ok ? 0 : 1;
    }

    /* Headless session/query-id import from a saved "Copy as cURL" text file. */
    if (argc > 2 && strcmp(argv[1], "--import-curl-file") == 0) {
        FILE *fp = fopen(argv[2], "rb");
        if (!fp) { x_http_destroy(g_app.http); x_store_close(g_app.store); return 1; }
        fseek(fp, 0, SEEK_END); long sz = ftell(fp); fseek(fp, 0, SEEK_SET);
        char *text = (char *)malloc((size_t)sz + 1);
        int rc = 1;
        if (text && fread(text, 1, (size_t)sz, fp) == (size_t)sz) {
            text[sz] = '\0';
            XCurlImportResult imp;
            if (x_curl_import_parse(text, &imp)) {
                x_session_save(g_app.paths.session_path, &imp.session);
                if (imp.bearer_token[0]) {
                    snprintf(g_app.gql.bearer_token, sizeof(g_app.gql.bearer_token), "%s", imp.bearer_token);
                    g_app.gql.loaded = true;
                }
                apply_imported_op(imp.operation_name, imp.query_id);
                x_graphql_save_config(g_app.paths.graphql_cache_path, &g_app.gql);
                rc = 0;
            }
        }
        free(text);
        fclose(fp);
        x_http_destroy(g_app.http);
        x_store_close(g_app.store);
        return rc;
    }

    g_app.data_saver = true;
    g_app.visible_limit = 40;
    g_app.active_feed = X_FEED_FOR_YOU;
    g_app.stage_mode = STAGE_FEED;
    g_app.search_input = R_INVALID_ID;
    g_app.compose_editor = R_INVALID_ID;
    g_app.compose_attach_lbl = R_INVALID_ID;
    g_app.edit_name_input = R_INVALID_ID;
    g_app.edit_bio_input = R_INVALID_ID;
    g_app.feed_cards_box = R_INVALID_ID;
    g_app.feed_footer_box = R_INVALID_ID;
    g_app.active_video_slot = R_INVALID_ID;

    Rapp_set_id("com.ravenx.client");
    Rerror_set_callback(on_raven_error);
    Rinit(R_BACKEND_DEFAULT);
    Rlook_set(R_LOOK_WINDOWS_DARK);

    if (Rtheme_load("ui/x_theme.xml")) Rtheme_use("XClean");
    Rtheme_set_accent(0.114f, 0.608f, 0.941f);
    load_icons();

    g_app.window         = Rwindow_create_from_xml_file(g_app.paths.ui_main_path);
    g_app.main_stage     = Rwidget_find(g_app.window, "main_stage");
    g_app.feed_scroll    = Rwidget_find(g_app.window, "feed_scroll");
    g_app.feed_list      = Rwidget_find(g_app.window, "feed_list");
    g_app.search_host    = Rwidget_find(g_app.window, "search_host");
    g_app.compose_host   = Rwidget_find(g_app.window, "compose_host");
    g_app.viewer_host    = Rwidget_find(g_app.window, "viewer_host");
    g_app.top_bar        = Rwidget_find(g_app.window, "top_bar");
    g_app.status_label   = R_INVALID_ID;
    g_app.toast_host     = Rwidget_find(g_app.window, "toast_host");
    g_app.loading_strip  = Rwidget_find(g_app.window, "loading_strip");
    g_app.cache_stats    = Rwidget_find(g_app.window, "cache_stats");
    g_app.left_action_host = Rwidget_find(g_app.window, "left_action_host");
    g_app.subtab_row     = Rwidget_find(g_app.window, "subtab_row");
    g_app.subtab_1       = Rwidget_find(g_app.window, "subtab_1");
    g_app.subtab_2       = Rwidget_find(g_app.window, "subtab_2");
    g_app.subtab_1_bar   = Rwidget_find(g_app.window, "subtab_1_bar");
    g_app.subtab_2_bar   = Rwidget_find(g_app.window, "subtab_2_bar");
    g_app.nav_btns[0]    = Rwidget_find(g_app.window, "nav_home_ic");
    g_app.nav_btns[1]    = Rwidget_find(g_app.window, "nav_search_ic");
    g_app.nav_btns[2]    = Rwidget_find(g_app.window, "nav_grok_ic");
    g_app.nav_btns[3]    = Rwidget_find(g_app.window, "nav_notifs_ic");
    g_app.nav_btns[4]    = Rwidget_find(g_app.window, "nav_chat_ic");

    Raction_bind("session.paste_curl",      on_paste_curl, NULL);
    Raction_bind("feed.refresh",            on_refresh, NULL);
    Raction_bind("subtab.first",            on_subtab_first, NULL);
    Raction_bind("subtab.second",           on_subtab_second, NULL);
    Raction_bind("nav.home",                on_nav_home, NULL);
    Raction_bind("nav.search",              on_nav_search, NULL);
    Raction_bind("nav.grok",                on_nav_grok, NULL);
    Raction_bind("nav.notifs",              on_nav_notifs, NULL);
    Raction_bind("nav.chat",                on_nav_chat, NULL);
    Raction_bind("settings.open",           on_open_settings, NULL);
    Raction_bind("ui.escape",               on_escape, NULL);
    Raction_bind("compose.new",             on_shortcut_compose, NULL);
    Raction_bind("ui.back",                 on_shortcut_back, NULL);
    Raction_bind("win.minimize",            on_win_minimize, NULL);
    Raction_bind("win.close",               on_win_close, NULL);
    install_win32_chrome_and_gestures();

    update_left_header();
    update_tab_emphasis();
    update_nav_emphasis(0);
    media_pool_start();
    if (g_app.store) Rtask_run_async(cache_evict_worker, NULL);
    render_feed(NULL);
    rebuild_overlay();
    if (g_app.session.valid) Rtask_run_async(viewer_worker, NULL);

    int64_t last_sync = 0;
    x_store_get_cursor(g_app.store, g_app.active_feed, NULL, 0, &last_sync);
    if (g_app.session.valid && ((int64_t)time(NULL) - last_sync) > 300) {
        trigger_sync(false);
    } else {
        update_status(g_app.session.valid ? "" : "Copy HomeTimeline as cURL -> Import");
    }

    while (Rwait_frame(-1.0)) {}

    media_pool_stop();
    x_timeline_page_free(&g_app.current_page);
    x_http_destroy(g_app.http);
    x_store_close(g_app.store);
    Rshutdown();
    return 0;
}
