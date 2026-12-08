#include "graphql.h"
#include "session_dpapi.h"
#include <yyjson.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *read_file(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    if (sz <= 0) { fclose(fp); return NULL; }
    fseek(fp, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(fp); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[rd] = '\0';
    if (out_len) *out_len = rd;
    return buf;
}

static void url_encode(const char *src, char *dst, size_t dst_sz) {
    static const char HEX[] = "0123456789ABCDEF";
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)src; *p && o + 4 < dst_sz; ++p) {
        if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
            (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' || *p == '.' || *p == '~') {
            dst[o++] = (char)*p;
        } else {
            dst[o++] = '%';
            dst[o++] = HEX[(*p >> 4) & 0xF];
            dst[o++] = HEX[*p & 0xF];
        }
    }
    dst[o] = '\0';
}

/* Decodes common HTML entities (&amp;, &lt;, &gt;, &quot;, &#39;) in X tweet text */
static void decode_html_entities(const char *src, char *dst, size_t dst_sz) {
    if (!src || !dst || dst_sz == 0) return;
    size_t o = 0;
    for (const char *p = src; *p && o + 1 < dst_sz; ) {
        if (*p == '&') {
            if (strncmp(p, "&amp;", 5) == 0)       { dst[o++] = '&';  p += 5; continue; }
            if (strncmp(p, "&lt;", 4) == 0)        { dst[o++] = '<';  p += 4; continue; }
            if (strncmp(p, "&gt;", 4) == 0)        { dst[o++] = '>';  p += 4; continue; }
            if (strncmp(p, "&quot;", 6) == 0)      { dst[o++] = '"';  p += 6; continue; }
            if (strncmp(p, "&#39;", 5) == 0)       { dst[o++] = '\''; p += 5; continue; }
            if (strncmp(p, "&apos;", 6) == 0)      { dst[o++] = '\''; p += 6; continue; }
        }
        dst[o++] = *p++;
    }
    dst[o] = '\0';
}


/* Replaces inline t.co URLs with display_url and strips trailing media/quote t.co links */
static void clean_tco_urls(char *text, size_t text_sz, yyjson_val *legacy) {
    if (!text || !legacy) return;
    /* 1. Replace entities.urls[].url with display_url (or strip if it's a quote link to x.com/status) */
    yyjson_val *urls = yyjson_obj_get(yyjson_obj_get(legacy, "entities"), "urls");
    if (yyjson_is_arr(urls)) {
        size_t i, max; yyjson_val *u;
        yyjson_arr_foreach(urls, i, max, u) {
            const char *short_u = yyjson_get_str(yyjson_obj_get(u, "url"));
            const char *disp_u  = yyjson_get_str(yyjson_obj_get(u, "display_url"));
            const char *exp_u   = yyjson_get_str(yyjson_obj_get(u, "expanded_url"));
            if (!short_u || !short_u[0]) continue;
            const char *rep = (exp_u && strstr(exp_u, "/status/")) ? "" : (disp_u ? disp_u : "");
            char *pos = strstr(text, short_u);
            if (pos) {
                char tmp[4096];
                size_t pre = (size_t)(pos - text);
                snprintf(tmp, sizeof(tmp), "%.*s%s%s", (int)pre, text, rep, pos + strlen(short_u));
                snprintf(text, text_sz, "%s", tmp);
            }
        }
    }
    /* 2. Strip attached media t.co permalinks */
    yyjson_val *media = yyjson_obj_get(yyjson_obj_get(legacy, "extended_entities"), "media");
    if (yyjson_is_arr(media)) {
        size_t i, max; yyjson_val *m;
        yyjson_arr_foreach(media, i, max, m) {
            const char *mu = yyjson_get_str(yyjson_obj_get(m, "url"));
            if (!mu || !mu[0]) continue;
            char *pos = strstr(text, mu);
            if (pos) {
                char tmp[4096];
                size_t pre = (size_t)(pos - text);
                snprintf(tmp, sizeof(tmp), "%.*s%s", (int)pre, text, pos + strlen(mu));
                snprintf(text, text_sz, "%s", tmp);
            }
        }
    }
    /* Trim trailing whitespace */
    size_t n = strlen(text);
    while (n > 0 && (text[n - 1] == ' ' || text[n - 1] == '\n' || text[n - 1] == '\r')) text[--n] = '\0';
}

static bool load_one(const char *path, XGraphQLConfig *cfg) {
    size_t len = 0;
    char *raw = read_file(path, &len);
    if (!raw) return false;
    yyjson_doc *doc = yyjson_read(raw, len, 0);
    free(raw);
    if (!doc) return false;

    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *b = yyjson_obj_get(root, "bearer_token");
    if (yyjson_is_str(b)) snprintf(cfg->bearer_token, sizeof(cfg->bearer_token), "%s", yyjson_get_str(b));

    yyjson_val *ops = yyjson_obj_get(root, "operations");
    if (yyjson_is_obj(ops)) {
        const char *v;
        if ((v = yyjson_get_str(yyjson_obj_get(ops, "HomeTimeline"))) != NULL)
            snprintf(cfg->home_timeline_id, sizeof(cfg->home_timeline_id), "%s", v);
        if ((v = yyjson_get_str(yyjson_obj_get(ops, "HomeLatestTimeline"))) != NULL)
            snprintf(cfg->home_latest_id, sizeof(cfg->home_latest_id), "%s", v);
        if ((v = yyjson_get_str(yyjson_obj_get(ops, "TweetDetail"))) != NULL)
            snprintf(cfg->tweet_detail_id, sizeof(cfg->tweet_detail_id), "%s", v);
        if ((v = yyjson_get_str(yyjson_obj_get(ops, "UserByScreenName"))) != NULL)
            snprintf(cfg->user_by_screen_name_id, sizeof(cfg->user_by_screen_name_id), "%s", v);
        if ((v = yyjson_get_str(yyjson_obj_get(ops, "UserTweets"))) != NULL)
            snprintf(cfg->user_tweets_id, sizeof(cfg->user_tweets_id), "%s", v);
        if ((v = yyjson_get_str(yyjson_obj_get(ops, "CreateTweet"))) != NULL)
            snprintf(cfg->create_tweet_id, sizeof(cfg->create_tweet_id), "%s", v);
        if ((v = yyjson_get_str(yyjson_obj_get(ops, "FavoriteTweet"))) != NULL)
            snprintf(cfg->favorite_tweet_id, sizeof(cfg->favorite_tweet_id), "%s", v);
        if ((v = yyjson_get_str(yyjson_obj_get(ops, "UnfavoriteTweet"))) != NULL)
            snprintf(cfg->unfavorite_tweet_id, sizeof(cfg->unfavorite_tweet_id), "%s", v);
        if ((v = yyjson_get_str(yyjson_obj_get(ops, "CreateRetweet"))) != NULL)
            snprintf(cfg->create_retweet_id, sizeof(cfg->create_retweet_id), "%s", v);
        if ((v = yyjson_get_str(yyjson_obj_get(ops, "DeleteRetweet"))) != NULL)
            snprintf(cfg->delete_retweet_id, sizeof(cfg->delete_retweet_id), "%s", v);
        if ((v = yyjson_get_str(yyjson_obj_get(ops, "CreateBookmark"))) != NULL)
            snprintf(cfg->create_bookmark_id, sizeof(cfg->create_bookmark_id), "%s", v);
        if ((v = yyjson_get_str(yyjson_obj_get(ops, "DeleteBookmark"))) != NULL)
            snprintf(cfg->delete_bookmark_id, sizeof(cfg->delete_bookmark_id), "%s", v);
        if ((v = yyjson_get_str(yyjson_obj_get(ops, "SearchTimeline"))) != NULL)
            snprintf(cfg->search_timeline_id, sizeof(cfg->search_timeline_id), "%s", v);
        if ((v = yyjson_get_str(yyjson_obj_get(ops, "CreateFriendship"))) != NULL)
            snprintf(cfg->create_friendship_id, sizeof(cfg->create_friendship_id), "%s", v);
        if ((v = yyjson_get_str(yyjson_obj_get(ops, "DestroyFriendship"))) != NULL)
            snprintf(cfg->destroy_friendship_id, sizeof(cfg->destroy_friendship_id), "%s", v);
        if ((v = yyjson_get_str(yyjson_obj_get(ops, "Bookmarks"))) != NULL)
            snprintf(cfg->bookmarks_id, sizeof(cfg->bookmarks_id), "%s", v);
        if ((v = yyjson_get_str(yyjson_obj_get(ops, "DeleteTweet"))) != NULL)
            snprintf(cfg->delete_tweet_id, sizeof(cfg->delete_tweet_id), "%s", v);
    }

    yyjson_val *feats = yyjson_obj_get(root, "default_features");
    if (yyjson_is_obj(feats)) {
        char *fstr = yyjson_val_write(feats, 0, NULL);
        if (fstr) {
            snprintf(cfg->features_json, sizeof(cfg->features_json), "%s", fstr);
            free(fstr);
        }
    }

    yyjson_doc_free(doc);
    cfg->loaded = (cfg->bearer_token[0] != '\0');
    return cfg->loaded;
}

bool x_graphql_load_config(const char *cache_path, const char *fallback_path, XGraphQLConfig *out_cfg) {
    if (!out_cfg) return false;
    memset(out_cfg, 0, sizeof(*out_cfg));
    if (cache_path && load_one(cache_path, out_cfg)) return true;
    if (fallback_path && load_one(fallback_path, out_cfg)) return true;
    return false;
}

bool x_graphql_save_config(const char *cache_path, const XGraphQLConfig *cfg) {
    if (!cache_path || !cfg) return false;
    FILE *fp = fopen(cache_path, "wb");
    if (!fp) return false;
    fprintf(fp,
        "{\n"
        "  \"bearer_token\": \"%s\",\n"
        "  \"operations\": {\n"
        "    \"HomeTimeline\": \"%s\",\n"
        "    \"HomeLatestTimeline\": \"%s\",\n"
        "    \"TweetDetail\": \"%s\",\n"
        "    \"UserByScreenName\": \"%s\",\n"
        "    \"UserTweets\": \"%s\",\n"
        "    \"CreateTweet\": \"%s\",\n"
        "    \"FavoriteTweet\": \"%s\",\n"
        "    \"UnfavoriteTweet\": \"%s\",\n"
        "    \"CreateRetweet\": \"%s\",\n"
        "    \"DeleteRetweet\": \"%s\",\n"
        "    \"CreateBookmark\": \"%s\",\n"
        "    \"DeleteBookmark\": \"%s\",\n"
        "    \"SearchTimeline\": \"%s\",\n"
        "    \"CreateFriendship\": \"%s\",\n"
        "    \"DestroyFriendship\": \"%s\",\n"
        "    \"Bookmarks\": \"%s\",\n"
        "    \"DeleteTweet\": \"%s\"\n"
        "  },\n"
        "  \"default_features\": %s\n"
        "}\n",
        cfg->bearer_token,
        cfg->home_timeline_id, cfg->home_latest_id, cfg->tweet_detail_id,
        cfg->user_by_screen_name_id, cfg->user_tweets_id,
        cfg->create_tweet_id, cfg->favorite_tweet_id, cfg->unfavorite_tweet_id,
        cfg->create_retweet_id, cfg->delete_retweet_id,
        cfg->create_bookmark_id, cfg->delete_bookmark_id, cfg->search_timeline_id,
        cfg->create_friendship_id, cfg->destroy_friendship_id,
        cfg->bookmarks_id, cfg->delete_tweet_id,
        cfg->features_json[0] ? cfg->features_json : "{}"
    );
    fclose(fp);
    return true;
}

static bool find_op_in_bundle(const char *js, const char *op_name, char *out_id, size_t out_sz) {
    /* New x-web format: params:{id:`q_...`,metadata:{},name:`UserByScreenName`,...} */
    char needle[96];
    const char *scan;
    snprintf(needle, sizeof(needle), "name:`%s`", op_name);
    const char *pos = strstr(js, needle);
    while (pos) {
        scan = (pos - js > 400) ? (pos - 400) : js;
        const char *p = strstr(scan, "params:{id:`");
        const char *best = NULL;
        while (p && p < pos) { best = p; p = strstr(p + 1, "params:{id:`"); }
        if (best) {
            const char *id = best + strlen("params:{id:`");
            size_t o = 0;
            while (*id && *id != '`' && o + 1 < out_sz) out_id[o++] = (char)*id++;
            out_id[o] = '\0';
            if (o > 3) return true;
        }
        pos = strstr(pos + 1, needle);
    }

    /* Legacy format: {queryId:"...",operationName:"UserByScreenName",...} */
    snprintf(needle, sizeof(needle), "operationName:\"%s\"", op_name);
    pos = strstr(js, needle);
    if (!pos) return false;
    scan = (pos - js > 200) ? (pos - 200) : js;
    const char *qid = strstr(scan, "queryId:\"");
    while (qid) {
        const char *next = strstr(qid + 9, "queryId:\"");
        if (!next || next >= pos) break;
        qid = next;
    }
    if (!qid || qid > pos) return false;
    qid += 9;
    size_t o = 0;
    while (qid < pos && *qid != '"' && o + 1 < out_sz) out_id[o++] = *qid++;
    out_id[o] = '\0';
    return o > 8;
}

/* --- GraphQL operation discovery on the chunked x-web bundle --- */
#define DISC_MAX_URLS  512
#define DISC_MAX_FETCH 260
#define DISC_URL_LEN   192

static int disc_add_url(char urls[][DISC_URL_LEN], int count, const char *url) {
    for (int i = 0; i < count; ++i) {
        if (strcmp(urls[i], url) == 0) return count;
    }
    if (count < DISC_MAX_URLS && strlen(url) < DISC_URL_LEN) {
        snprintf(urls[count], DISC_URL_LEN, "%s", url);
        return count + 1;
    }
    return count;
}

static bool ends_with_js(const char *start, const char *end) {
    return (end - start) >= 3 && strncmp(end - 3, ".js", 3) == 0;
}

static int disc_collect_html_js(const char *html, char urls[][DISC_URL_LEN], int count) {
    const char *p = html;
    while ((p = strstr(p, "https://abs.twimg.com/")) != NULL) {
        const char *start = p;
        const char *end = start;
        while (*end && *end != '"' && *end != '\'' && *end != ' ' && *end != '>' &&
               *end != '\n' && *end != '\r' && (end - start) < DISC_URL_LEN - 1) end++;
        if (ends_with_js(start, end)) {
            char tmp[DISC_URL_LEN];
            size_t n = (size_t)(end - start);
            memcpy(tmp, start, n); tmp[n] = '\0';
            count = disc_add_url(urls, count, tmp);
        }
        p = end;
        if (!*p) break;
        p++;
    }
    return count;
}

static int disc_collect_chunk_refs(const char *js, const char *base_url,
                                   char urls[][DISC_URL_LEN], int count) {
    char dir[DISC_URL_LEN];
    snprintf(dir, sizeof(dir), "%s", base_url);
    char *slash = strrchr(dir, '/');
    if (!slash) return count;
    slash[1] = '\0';

    const char *p = js;
    while ((p = strstr(p, "assets/")) != NULL) {
        const char *start = p;
        const char *end = start;
        while (*end && (isalnum((unsigned char)*end) || *end == '_' || *end == '-' ||
                        *end == '.' || *end == '/')) end++;
        if (ends_with_js(start, end)) {
            char tmp[DISC_URL_LEN];
            snprintf(tmp, sizeof(tmp), "%s%.*s", dir, (int)(end - start), start);
            count = disc_add_url(urls, count, tmp);
        }
        p = end;
        if (!*p) break;
    }
    return count;
}

bool x_graphql_discover_ids(XHttpClient *http, XGraphQLConfig *cfg) {
    if (!http || !cfg) return false;

    XHttpResponse home = {0};
    if (!x_http_get(http, "https://x.com/", "Accept: text/html\r\n", &home) || !home.body) {
        x_http_response_free(&home);
        return false;
    }

    char (*urls)[DISC_URL_LEN] = (char (*)[DISC_URL_LEN])malloc(DISC_MAX_URLS * DISC_URL_LEN);
    if (!urls) { x_http_response_free(&home); return false; }
    int url_count = disc_collect_html_js(home.body, urls, 0);
    x_http_response_free(&home);
    if (url_count == 0) { free(urls); return false; }

    bool any = false;
    int next = 0;
    int fetched = 0;
    while (next < url_count && fetched < DISC_MAX_FETCH) {
        char url[DISC_URL_LEN];
        snprintf(url, sizeof(url), "%s", urls[next++]);
        fetched++;

        XHttpResponse js = {0};
        if (!x_http_get(http, url, NULL, &js) || !js.body) {
            x_http_response_free(&js);
            continue;
        }

        any |= find_op_in_bundle(js.body, "HomeTimeline", cfg->home_timeline_id, sizeof(cfg->home_timeline_id));
        any |= find_op_in_bundle(js.body, "HomeLatestTimeline", cfg->home_latest_id, sizeof(cfg->home_latest_id));
        any |= find_op_in_bundle(js.body, "TweetDetail", cfg->tweet_detail_id, sizeof(cfg->tweet_detail_id));
        any |= find_op_in_bundle(js.body, "UserByScreenName", cfg->user_by_screen_name_id, sizeof(cfg->user_by_screen_name_id));
        any |= find_op_in_bundle(js.body, "UserTweets", cfg->user_tweets_id, sizeof(cfg->user_tweets_id));
        any |= find_op_in_bundle(js.body, "UserOriginalsTimeline", cfg->user_tweets_id, sizeof(cfg->user_tweets_id));
        any |= find_op_in_bundle(js.body, "CreateTweet", cfg->create_tweet_id, sizeof(cfg->create_tweet_id));
        any |= find_op_in_bundle(js.body, "FavoriteTweet", cfg->favorite_tweet_id, sizeof(cfg->favorite_tweet_id));
        any |= find_op_in_bundle(js.body, "UnfavoriteTweet", cfg->unfavorite_tweet_id, sizeof(cfg->unfavorite_tweet_id));
        any |= find_op_in_bundle(js.body, "CreateRetweet", cfg->create_retweet_id, sizeof(cfg->create_retweet_id));
        any |= find_op_in_bundle(js.body, "DeleteRetweet", cfg->delete_retweet_id, sizeof(cfg->delete_retweet_id));
        any |= find_op_in_bundle(js.body, "CreateBookmark", cfg->create_bookmark_id, sizeof(cfg->create_bookmark_id));
        any |= find_op_in_bundle(js.body, "DeleteBookmark", cfg->delete_bookmark_id, sizeof(cfg->delete_bookmark_id));
        any |= find_op_in_bundle(js.body, "SearchTimeline", cfg->search_timeline_id, sizeof(cfg->search_timeline_id));
        any |= find_op_in_bundle(js.body, "CreateFriendship", cfg->create_friendship_id, sizeof(cfg->create_friendship_id));
        any |= find_op_in_bundle(js.body, "DestroyFriendship", cfg->destroy_friendship_id, sizeof(cfg->destroy_friendship_id));
        any |= find_op_in_bundle(js.body, "Bookmarks", cfg->bookmarks_id, sizeof(cfg->bookmarks_id));
        any |= find_op_in_bundle(js.body, "DeleteTweet", cfg->delete_tweet_id, sizeof(cfg->delete_tweet_id));

        url_count = disc_collect_chunk_refs(js.body, url, urls, url_count);
        x_http_response_free(&js);

        /* Stop early once the core operations are all known */
        if (cfg->home_timeline_id[0] && cfg->tweet_detail_id[0] &&
            cfg->user_by_screen_name_id[0] && cfg->user_tweets_id[0] &&
            cfg->search_timeline_id[0] && cfg->create_tweet_id[0] &&
            cfg->favorite_tweet_id[0] && cfg->create_retweet_id[0] &&
            cfg->create_bookmark_id[0]) {
            break;
        }
    }
    free(urls);
    return any;
}

static bool append_tweet(XTimelinePage *page, const XTweet *t) {
    if (page->count >= page->capacity) {
        size_t nc = page->capacity ? page->capacity * 2 : 32;
        XTweet *nt = (XTweet *)realloc(page->tweets, nc * sizeof(XTweet));
        if (!nt) return false;
        page->tweets = nt;
        page->capacity = nc;
    }
    page->tweets[page->count++] = *t;
    return true;
}

/* Reads user fields from 2025/2026 X schema (core + avatar) with fallback to legacy */
static void extract_user_fields(yyjson_val *tweet_result,
                                char *out_id, size_t id_sz,
                                char *out_handle, size_t handle_sz,
                                char *out_name, size_t name_sz,
                                char *out_avatar, size_t avatar_sz) {
    yyjson_val *ures = yyjson_obj_get(
        yyjson_obj_get(yyjson_obj_get(tweet_result, "core"), "user_results"), "result");
    if (!yyjson_is_obj(ures)) return;

    const char *s;
    if (out_id && (s = yyjson_get_str(yyjson_obj_get(ures, "rest_id"))) != NULL)
        snprintf(out_id, id_sz, "%s", s);

    yyjson_val *ucore = yyjson_obj_get(ures, "core");
    yyjson_val *uleg  = yyjson_obj_get(ures, "legacy");
    yyjson_val *uav   = yyjson_obj_get(ures, "avatar");

    const char *sn = yyjson_get_str(yyjson_obj_get(ucore, "screen_name"));
    if (!sn) sn = yyjson_get_str(yyjson_obj_get(uleg, "screen_name"));
    if (sn && out_handle) snprintf(out_handle, handle_sz, "%s", sn);

    const char *nm = yyjson_get_str(yyjson_obj_get(ucore, "name"));
    if (!nm) nm = yyjson_get_str(yyjson_obj_get(uleg, "name"));
    if (nm && out_name) snprintf(out_name, name_sz, "%s", nm);

    const char *av = yyjson_get_str(yyjson_obj_get(uav, "image_url"));
    if (!av) av = yyjson_get_str(yyjson_obj_get(uleg, "profile_image_url_https"));
    if (av && out_avatar) snprintf(out_avatar, avatar_sz, "%s", av);
}

static const char *extract_full_text_raw(yyjson_val *tweet_result, yyjson_val *legacy) {
    /* Prefer full NoteTweet text for long-form posts (>280 chars) */
    yyjson_val *note = yyjson_obj_get(
        yyjson_obj_get(yyjson_obj_get(tweet_result, "note_tweet"), "note_tweet_results"),
        "result"
    );
    const char *ntext = yyjson_get_str(yyjson_obj_get(note, "text"));
    if (ntext && ntext[0]) return ntext;
    return yyjson_get_str(yyjson_obj_get(legacy, "full_text"));
}

static void extract_tweet(yyjson_val *result, int64_t sort_index, XTimelinePage *page) {
    if (!yyjson_is_obj(result)) return;
    yyjson_val *inner = yyjson_obj_get(result, "tweet");
    if (yyjson_is_obj(inner)) result = inner;
    yyjson_val *legacy = yyjson_obj_get(result, "legacy");
    if (!yyjson_is_obj(legacy)) return;

    XTweet t;
    memset(&t, 0, sizeof(t));
    t.sort_index = sort_index;

    /* Unwrap Retweets so we show the original author + full text + media */
    yyjson_val *rt_res = yyjson_obj_get(yyjson_obj_get(legacy, "retweeted_status_result"), "result");
    if (yyjson_is_obj(rt_res)) {
        char rt_handle[64] = {0};
        extract_user_fields(result, NULL, 0, rt_handle, sizeof(rt_handle), NULL, 0, NULL, 0);
        if (rt_handle[0]) snprintf(t.reposted_by, sizeof(t.reposted_by), "%s", rt_handle);

        yyjson_val *rt_inner = yyjson_obj_get(rt_res, "tweet");
        if (yyjson_is_obj(rt_inner)) rt_res = rt_inner;
        yyjson_val *rt_leg = yyjson_obj_get(rt_res, "legacy");
        if (yyjson_is_obj(rt_leg)) {
            result = rt_res;
            legacy = rt_leg;
        }
    }

    const char *s;
    if ((s = yyjson_get_str(yyjson_obj_get(result, "rest_id"))) != NULL)
        snprintf(t.id, sizeof(t.id), "%s", s);

    const char *raw_text = extract_full_text_raw(result, legacy);
    if (raw_text) { decode_html_entities(raw_text, t.text, sizeof(t.text)); clean_tco_urls(t.text, sizeof(t.text), legacy); }

    if ((s = yyjson_get_str(yyjson_obj_get(legacy, "created_at"))) != NULL)
        snprintf(t.created_at, sizeof(t.created_at), "%s", s);

    t.reply_count    = (int32_t)yyjson_get_int(yyjson_obj_get(legacy, "reply_count"));
    t.retweet_count  = (int32_t)yyjson_get_int(yyjson_obj_get(legacy, "retweet_count"));
    t.like_count     = (int32_t)yyjson_get_int(yyjson_obj_get(legacy, "favorite_count"));
    t.bookmark_count = (int32_t)yyjson_get_int(yyjson_obj_get(legacy, "bookmark_count"));
    const char *vc_str = yyjson_get_str(yyjson_obj_get(yyjson_obj_get(result, "views"), "count"));
    t.view_count = vc_str ? (int32_t)strtol(vc_str, NULL, 10) : 0;
    yyjson_val *ures_v = yyjson_obj_get(yyjson_obj_get(yyjson_obj_get(result, "core"), "user_results"), "result");
    t.author_verified = yyjson_get_bool(yyjson_obj_get(ures_v, "is_blue_verified"));

    extract_user_fields(result,
                        t.author_id, sizeof(t.author_id),
                        t.author_handle, sizeof(t.author_handle),
                        t.author_name, sizeof(t.author_name),
                        t.author_avatar_url, sizeof(t.author_avatar_url));

    /* Quoted tweet (if present) */
    yyjson_val *qres = yyjson_obj_get(yyjson_obj_get(result, "quoted_status_result"), "result");
    if (yyjson_is_obj(qres)) {
        yyjson_val *qinner = yyjson_obj_get(qres, "tweet");
        if (yyjson_is_obj(qinner)) qres = qinner;
        yyjson_val *qleg = yyjson_obj_get(qres, "legacy");
        if (yyjson_is_obj(qleg)) {
            if ((s = yyjson_get_str(yyjson_obj_get(qres, "rest_id"))) != NULL)
                snprintf(t.quoted_tweet_id, sizeof(t.quoted_tweet_id), "%s", s);
            extract_user_fields(qres, NULL, 0,
                                t.quoted_author_handle, sizeof(t.quoted_author_handle),
                                t.quoted_author_name, sizeof(t.quoted_author_name),
                                t.quoted_avatar_url, sizeof(t.quoted_avatar_url));
            yyjson_val *qures = yyjson_obj_get(yyjson_obj_get(yyjson_obj_get(qres, "core"), "user_results"), "result");
            t.quoted_verified = yyjson_get_bool(yyjson_obj_get(qures, "is_blue_verified"));
            if ((s = yyjson_get_str(yyjson_obj_get(qleg, "created_at"))) != NULL)
                snprintf(t.quoted_created_at, sizeof(t.quoted_created_at), "%s", s);
            const char *qtxt = extract_full_text_raw(qres, qleg);
            if (qtxt) { decode_html_entities(qtxt, t.quoted_text, sizeof(t.quoted_text)); clean_tco_urls(t.quoted_text, sizeof(t.quoted_text), qleg); }
        }
    }

    /* First attached photo or progressive MP4 video variant */
    yyjson_val *media = yyjson_obj_get(yyjson_obj_get(legacy, "extended_entities"), "media");
    if (yyjson_is_arr(media) && yyjson_arr_size(media) > 0) {
        yyjson_val *m0 = yyjson_arr_get_first(media);
        const char *mt = yyjson_get_str(yyjson_obj_get(m0, "type"));
        if (mt && strcmp(mt, "photo") == 0) {
            if ((s = yyjson_get_str(yyjson_obj_get(m0, "media_url_https"))) != NULL) {
                t.media_type = X_MEDIA_PHOTO;
                snprintf(t.media_url, sizeof(t.media_url), "%s", s);
            }
        } else if (mt && (strcmp(mt, "video") == 0 || strcmp(mt, "animated_gif") == 0)) {
            t.media_type = (strcmp(mt, "animated_gif") == 0) ? X_MEDIA_GIF : X_MEDIA_VIDEO;
            yyjson_val *vars = yyjson_obj_get(yyjson_obj_get(m0, "video_info"), "variants");
            int64_t best = -1;
            size_t idx, max;
            yyjson_val *v;
            yyjson_arr_foreach(vars, idx, max, v) {
                const char *ct = yyjson_get_str(yyjson_obj_get(v, "content_type"));
                if (ct && strcmp(ct, "video/mp4") == 0) {
                    int64_t br = yyjson_get_sint(yyjson_obj_get(v, "bitrate"));
                    const char *vu = yyjson_get_str(yyjson_obj_get(v, "url"));
                    if (vu && br >= best) {
                        best = br;
                        snprintf(t.media_url, sizeof(t.media_url), "%s", vu);
                    }
                }
            }
        }
    }

    if (t.id[0]) append_tweet(page, &t);
}

static void parse_timeline_entry(yyjson_val *entry, XTimelinePage *out_page) {
    const char *ss = yyjson_get_str(yyjson_obj_get(entry, "sortIndex"));
    int64_t sidx = ss ? strtoll(ss, NULL, 10) : 0;
    const char *eid = yyjson_get_str(yyjson_obj_get(entry, "entryId"));
    if (eid && (strstr(eid, "promoted") != NULL || strstr(eid, "who-to-follow") != NULL)) return;
    yyjson_val *content = yyjson_obj_get(entry, "content");
    yyjson_val *ic_chk = yyjson_obj_get(content, "itemContent");
    if (yyjson_obj_get(ic_chk, "promotedMetadata") != NULL) return;
    const char *et = yyjson_get_str(yyjson_obj_get(content, "entryType"));
    if (!et) return;
    if (strcmp(et, "TimelineTimelineCursor") == 0) {
        const char *ct = yyjson_get_str(yyjson_obj_get(content, "cursorType"));
        const char *cv = yyjson_get_str(yyjson_obj_get(content, "value"));
        if (ct && cv) {
            if (strcmp(ct, "Top") == 0) snprintf(out_page->cursor_top, sizeof(out_page->cursor_top), "%s", cv);
            else if (strcmp(ct, "Bottom") == 0) snprintf(out_page->cursor_bottom, sizeof(out_page->cursor_bottom), "%s", cv);
        }
    } else if (strcmp(et, "TimelineTimelineItem") == 0) {
        yyjson_val *res = yyjson_obj_get(
            yyjson_obj_get(yyjson_obj_get(content, "itemContent"), "tweet_results"), "result");
        extract_tweet(res, sidx, out_page);
    } else if (strcmp(et, "TimelineTimelineModule") == 0) {
        yyjson_val *items = yyjson_obj_get(content, "items");
        size_t k, kmax; yyjson_val *it_obj;
        yyjson_arr_foreach(items, k, kmax, it_obj) {
            yyjson_val *ic = yyjson_obj_get(yyjson_obj_get(it_obj, "item"), "itemContent");
            if (yyjson_obj_get(ic, "promotedMetadata") != NULL) continue;
            yyjson_val *tres = yyjson_obj_get(yyjson_obj_get(ic, "tweet_results"), "result");
            extract_tweet(tres, (int64_t)out_page->count, out_page);
        }
    }
}

static void parse_timeline_instructions(yyjson_val *insts, XTimelinePage *out_page) {
    if (!yyjson_is_arr(insts)) return;
    size_t i, imax;
    yyjson_val *inst;
    yyjson_arr_foreach(insts, i, imax, inst) {
        const char *it = yyjson_get_str(yyjson_obj_get(inst, "type"));
        if (!it) continue;
        if (strcmp(it, "TimelineAddEntries") == 0) {
            yyjson_val *entries = yyjson_obj_get(inst, "entries");
            size_t e, emax;
            yyjson_val *entry;
            yyjson_arr_foreach(entries, e, emax, entry) {
                parse_timeline_entry(entry, out_page);
            }
        } else if (strcmp(it, "TimelineAddEntry") == 0) {
            parse_timeline_entry(yyjson_obj_get(inst, "entry"), out_page);
        }
    }
}

bool x_graphql_parse_timeline_json(const char *json, size_t json_len, XTimelinePage *out_page) {
    if (!json || !out_page) return false;
    memset(out_page, 0, sizeof(*out_page));
    yyjson_doc *doc = yyjson_read(json, json_len, 0);
    if (!doc) return false;

    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *insts = yyjson_obj_get(
        yyjson_obj_get(yyjson_obj_get(yyjson_obj_get(root, "data"), "home"), "home_timeline_urt"),
        "instructions"
    );

    parse_timeline_instructions(insts, out_page);

    yyjson_doc_free(doc);
    return true;
}

bool x_graphql_fetch_timeline(XHttpClient *http, const XGraphQLConfig *cfg,
                              const XSession *session, const XTxIdState *tx_state,
                              XFeedKind feed, const char *cursor,
                              XTimelinePage *out_page, int *out_http_status) {
    if (!http || !cfg || !cfg->loaded || !session || !session->valid || !out_page) return false;

    const char *op  = (feed == X_FEED_FOLLOWING) ? "HomeLatestTimeline" : "HomeTimeline";
    const char *qid = (feed == X_FEED_FOLLOWING) ? cfg->home_latest_id : cfg->home_timeline_id;
    if (!qid[0]) return false;

    char vars[512];
    if (cursor && cursor[0]) {
        snprintf(vars, sizeof(vars),
                 "{\"count\":20,\"cursor\":\"%s\",\"includePromotedContent\":false,\"latestControlAvailable\":true}",
                 cursor);
    } else {
        snprintf(vars, sizeof(vars),
                 "{\"count\":20,\"includePromotedContent\":false,\"latestControlAvailable\":true}");
    }

    char enc_v[1024], enc_f[8192], path[128], url[10240];
    url_encode(vars, enc_v, sizeof(enc_v));
    url_encode(cfg->features_json, enc_f, sizeof(enc_f));
    snprintf(path, sizeof(path), "/i/api/graphql/%s/%s", qid, op);
    snprintf(url, sizeof(url), "https://x.com%s?variables=%s&features=%s", path, enc_v, enc_f);

    char cookie[512];
    x_session_format_cookie(session, cookie, sizeof(cookie));

    char tx_id[256] = {0};
    bool has_tx = (tx_state && x_tx_id_generate(tx_state, "GET", path, tx_id, sizeof(tx_id)));

    char headers[2048];
    snprintf(headers, sizeof(headers),
             "Authorization: Bearer %s\r\n"
             "Cookie: %s\r\n"
             "x-csrf-token: %s\r\n"
             "x-twitter-auth-type: OAuth2Session\r\n"
             "x-twitter-active-user: yes\r\n"
             "%s%s%s"
             "Accept: */*\r\n",
             cfg->bearer_token, cookie, session->ct0,
             has_tx ? "x-client-transaction-id: " : "",
             has_tx ? tx_id : "",
             has_tx ? "\r\n" : "");

    XHttpResponse res;
    if (!x_http_get(http, url, headers, &res)) return false;
    if (out_http_status) *out_http_status = res.status_code;

    bool ok = false;
    if (res.status_code == 200 && res.body) {
        ok = x_graphql_parse_timeline_json(res.body, res.body_len, out_page);
    }
    x_http_response_free(&res);
    return ok;
}

static void json_escape(const char *src, char *dst, size_t dst_sz) {
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)src; *p && o + 2 < dst_sz; ++p) {
        if (*p == '"' || *p == '\\') { dst[o++] = '\\'; dst[o++] = (char)*p; }
        else if (*p == '\n')         { dst[o++] = '\\'; dst[o++] = 'n'; }
        else if (*p == '\r')         { continue; }
        else if (*p == '\t')         { dst[o++] = '\\'; dst[o++] = 't'; }
        else                         { dst[o++] = (char)*p; }
    }
    dst[o] = '\0';
}

static bool graphql_post_op(XHttpClient *http, const XGraphQLConfig *cfg,
                            const XSession *session, const XTxIdState *tx_state,
                            const char *qid, const char *op_name,
                            const char *body_json, int *out_http_status) {
    if (!http || !cfg || !session || !session->valid || !qid || !qid[0]) return false;

    char path[128], url[256];
    snprintf(path, sizeof(path), "/i/api/graphql/%s/%s", qid, op_name);
    snprintf(url, sizeof(url), "https://x.com%s", path);

    char cookie[512];
    x_session_format_cookie(session, cookie, sizeof(cookie));

    char tx_id[256] = {0};
    bool has_tx = (tx_state && x_tx_id_generate(tx_state, "POST", path, tx_id, sizeof(tx_id)));

    char headers[2048];
    snprintf(headers, sizeof(headers),
             "Authorization: Bearer %s\r\n"
             "Cookie: %s\r\n"
             "x-csrf-token: %s\r\n"
             "x-twitter-auth-type: OAuth2Session\r\n"
             "x-twitter-active-user: yes\r\n"
             "Content-Type: application/json\r\n"
             "%s%s%s"
             "Accept: */*\r\n",
             cfg->bearer_token, cookie, session->ct0,
             has_tx ? "x-client-transaction-id: " : "",
             has_tx ? tx_id : "",
             has_tx ? "\r\n" : "");

    XHttpResponse res;
    if (!x_http_post_json(http, url, headers, body_json, &res)) return false;
    if (out_http_status) *out_http_status = res.status_code;
    bool ok = (res.status_code == 200);
    x_http_response_free(&res);
    return ok;
}

/* POST variant that keeps the 200 response body (SearchTimeline is POST in 2026). */
static char *graphql_post_body(XHttpClient *http, const XGraphQLConfig *cfg,
                               const XSession *session, const XTxIdState *tx_state,
                               const char *qid, const char *op_name,
                               const char *body_json, int *out_http_status) {
    if (!http || !cfg || !session || !session->valid || !qid || !qid[0]) return NULL;

    char path[128], url[256];
    snprintf(path, sizeof(path), "/i/api/graphql/%s/%s", qid, op_name);
    snprintf(url, sizeof(url), "https://x.com%s", path);

    char cookie[512];
    x_session_format_cookie(session, cookie, sizeof(cookie));

    char tx_id[256] = {0};
    bool has_tx = (tx_state && x_tx_id_generate(tx_state, "POST", path, tx_id, sizeof(tx_id)));

    char headers[2048];
    snprintf(headers, sizeof(headers),
             "Authorization: Bearer %s\r\n"
             "Cookie: %s\r\n"
             "x-csrf-token: %s\r\n"
             "x-twitter-auth-type: OAuth2Session\r\n"
             "x-twitter-active-user: yes\r\n"
             "Content-Type: application/json\r\n"
             "%s%s%s"
             "Accept: */*\r\n",
             cfg->bearer_token, cookie, session->ct0,
             has_tx ? "x-client-transaction-id: " : "", has_tx ? tx_id : "", has_tx ? "\r\n" : "");

    XHttpResponse res;
    if (!x_http_post_json(http, url, headers, body_json, &res)) return NULL;
    if (out_http_status) *out_http_status = res.status_code;
    char *body = NULL;
    if (res.status_code == 200 && res.body && res.body_len > 0) {
        body = (char *)malloc(res.body_len + 1);
        if (body) {
            memcpy(body, res.body, res.body_len);
            body[res.body_len] = '\0';
        }
    }
    x_http_response_free(&res);
    return body;
}

bool x_graphql_toggle_like(XHttpClient *http, const XGraphQLConfig *cfg,
                           const XSession *session, const XTxIdState *tx_state,
                           const char *tweet_id, bool do_like, int *out_http_status) {
    const char *qid = do_like ? cfg->favorite_tweet_id : cfg->unfavorite_tweet_id;
    const char *op  = do_like ? "FavoriteTweet" : "UnfavoriteTweet";
    char body[256];
    snprintf(body, sizeof(body), "{\"variables\":{\"tweet_id\":\"%s\"},\"queryId\":\"%s\"}", tweet_id, qid);
    return graphql_post_op(http, cfg, session, tx_state, qid, op, body, out_http_status);
}

bool x_graphql_toggle_repost(XHttpClient *http, const XGraphQLConfig *cfg,
                             const XSession *session, const XTxIdState *tx_state,
                             const char *tweet_id, bool do_repost, int *out_http_status) {
    const char *qid = do_repost ? cfg->create_retweet_id : cfg->delete_retweet_id;
    const char *op  = do_repost ? "CreateRetweet" : "DeleteRetweet";
    char body[256];
    if (do_repost) {
        snprintf(body, sizeof(body), "{\"variables\":{\"tweet_id\":\"%s\",\"dark_request\":false},\"queryId\":\"%s\"}", tweet_id, qid);
    } else {
        snprintf(body, sizeof(body), "{\"variables\":{\"source_tweet_id\":\"%s\",\"dark_request\":false},\"queryId\":\"%s\"}", tweet_id, qid);
    }
    return graphql_post_op(http, cfg, session, tx_state, qid, op, body, out_http_status);
}

bool x_graphql_toggle_bookmark(XHttpClient *http, const XGraphQLConfig *cfg,
                               const XSession *session, const XTxIdState *tx_state,
                               const char *tweet_id, bool do_bookmark, int *out_http_status) {
    const char *qid = do_bookmark ? cfg->create_bookmark_id : cfg->delete_bookmark_id;
    const char *op  = do_bookmark ? "CreateBookmark" : "DeleteBookmark";
    char body[256];
    snprintf(body, sizeof(body), "{\"variables\":{\"tweet_id\":\"%s\"},\"queryId\":\"%s\"}", tweet_id, qid);
    return graphql_post_op(http, cfg, session, tx_state, qid, op, body, out_http_status);
}

bool x_graphql_toggle_follow(XHttpClient *http, const XGraphQLConfig *cfg,
                             const XSession *session, const XTxIdState *tx_state,
                             const char *user_id, bool do_follow, int *out_http_status) {
    const char *qid = do_follow ? cfg->create_friendship_id : cfg->destroy_friendship_id;
    const char *op  = do_follow ? "CreateFriendship" : "DestroyFriendship";
    if (!qid || !qid[0] || !user_id || !user_id[0]) return false;
    char body[256];
    snprintf(body, sizeof(body), "{\"variables\":{\"user_id\":\"%s\"},\"queryId\":\"%s\"}", user_id, qid);
    return graphql_post_op(http, cfg, session, tx_state, qid, op, body, out_http_status);
}

bool x_graphql_create_tweet(XHttpClient *http, const XGraphQLConfig *cfg,
                            const XSession *session, const XTxIdState *tx_state,
                            const char *text, const char *reply_to_id,
                            const char *quote_url, const char *media_id, int *out_http_status) {
    if (!text || !text[0]) return false;
    char esc[2048];
    json_escape(text, esc, sizeof(esc));

    char extra[512] = {0};
    if (reply_to_id && reply_to_id[0]) {
        snprintf(extra, sizeof(extra),
                 "\"reply\":{\"in_reply_to_tweet_id\":\"%s\",\"exclude_reply_user_ids\":[]},",
                 reply_to_id);
    } else if (quote_url && quote_url[0]) {
        snprintf(extra, sizeof(extra), "\"attachment_url\":\"%s\",", quote_url);
    }

    char media_json[256];
    if (media_id && media_id[0])
        snprintf(media_json, sizeof(media_json),
                 "[{\"media_id\":\"%s\",\"tagged_users\":[]}]", media_id);
    else
        snprintf(media_json, sizeof(media_json), "[]");

    char body[8192];
    snprintf(body, sizeof(body),
             "{\"variables\":{\"tweet_text\":\"%s\",%s"
             "\"dark_request\":false,\"media\":{\"media_entities\":%s,\"possibly_sensitive\":false}},"
             "\"features\":%s,\"queryId\":\"%s\"}",
             esc, extra, media_json,
             cfg->features_json[0] ? cfg->features_json : "{}", cfg->create_tweet_id);
    return graphql_post_op(http, cfg, session, tx_state, cfg->create_tweet_id, "CreateTweet", body, out_http_status);
}

bool x_graphql_search_tweets(XHttpClient *http, const XGraphQLConfig *cfg,
                             const XSession *session, const XTxIdState *tx_state,
                             const char *query, const char *product,
                             XTimelinePage *out_page, int *out_http_status) {
    if (!http || !cfg || !cfg->search_timeline_id[0] || !session || !session->valid || !query || !query[0])
        return false;

    memset(out_page, 0, sizeof(*out_page));
    char esc_q[256];
    json_escape(query, esc_q, sizeof(esc_q));
    char vars[512];
    const char *prod = (product && product[0]) ? product : "Top";
    snprintf(vars, sizeof(vars),
             "{\"rawQuery\":\"%s\",\"count\":20,\"querySource\":\"typed_query\",\"product\":\"%s\"}",
             esc_q, prod);

    char body[12288];
    snprintf(body, sizeof(body),
             "{\"variables\":%s,\"features\":%s,\"queryId\":\"%s\"}",
             vars, cfg->features_json[0] ? cfg->features_json : "{}", cfg->search_timeline_id);

    /* SearchTimeline is a POST operation in 2026 */
    char *resp = graphql_post_body(http, cfg, session, tx_state,
                                   cfg->search_timeline_id, "SearchTimeline",
                                   body, out_http_status);
    if (!resp) return false;

    bool ok = false;
    yyjson_doc *doc = yyjson_read(resp, strlen(resp), 0);
    free(resp);
    if (doc) {
        yyjson_val *root = yyjson_doc_get_root(doc);
        yyjson_val *insts = yyjson_obj_get(
            yyjson_obj_get(yyjson_obj_get(yyjson_obj_get(yyjson_obj_get(root, "data"),
                "search_by_raw_query"), "search_timeline"), "timeline"), "instructions");
        parse_timeline_instructions(insts, out_page);
        yyjson_doc_free(doc);
        ok = true;
    }
    return ok;
}

bool x_graphql_fetch_notifications(XHttpClient *http, const XGraphQLConfig *cfg,
                                   const XSession *session, bool mentions_only,
                                   XNotifList *out_list, int *out_http_status) {
    if (!http || !cfg || !session || !session->valid || !out_list) return false;
    memset(out_list, 0, sizeof(*out_list));

    const char *url = mentions_only
        ? "https://x.com/i/api/2/notifications/mentions.json?include_profile_interstitial_type=1&count=25&ext=mediaStats"
        : "https://x.com/i/api/2/notifications/all.json?include_profile_interstitial_type=1&count=25&ext=mediaStats";
    char cookie[512];
    x_session_format_cookie(session, cookie, sizeof(cookie));

    char headers[2048];
    snprintf(headers, sizeof(headers),
             "Authorization: Bearer %s\r\nCookie: %s\r\nx-csrf-token: %s\r\n"
             "x-twitter-auth-type: OAuth2Session\r\nx-twitter-active-user: yes\r\n"
             "Origin: https://x.com\r\nReferer: https://x.com/home\r\nAccept: */*\r\n",
             cfg->bearer_token, cookie, session->ct0);

    XHttpResponse res;
    if (!x_http_get(http, url, headers, &res) || res.status_code != 200) {
        x_http_response_free(&res);
        const char *alt = "https://api.x.com/1.1/account/verify_credentials.json"
                          "?include_entities=false&skip_status=true&include_email=false";
        if (!x_http_get(http, alt, headers, &res)) return false;
    }
    if (out_http_status) *out_http_status = res.status_code;

    bool ok = false;
    if (res.status_code == 200 && res.body) {
        yyjson_doc *doc = yyjson_read(res.body, res.body_len, 0);
        if (doc) {
            yyjson_val *root = yyjson_doc_get_root(doc);
            yyjson_val *notifs = yyjson_obj_get(yyjson_obj_get(root, "globalObjects"), "notifications");
            if (yyjson_is_obj(notifs)) {
                size_t total = yyjson_obj_size(notifs);
                out_list->items = (XNotifItem *)calloc(total ? total : 1, sizeof(XNotifItem));
                if (out_list->items) {
                    yyjson_obj_iter it;
                    yyjson_obj_iter_init(notifs, &it);
                    yyjson_val *k;
                    while ((k = yyjson_obj_iter_next(&it)) != NULL && out_list->count < total) {
                        yyjson_val *v = yyjson_obj_iter_get_val(k);
                        const char *msg = yyjson_get_str(yyjson_obj_get(yyjson_obj_get(v, "message"), "text"));
                        if (msg && msg[0] && strchr(msg, ' ') != NULL) {
                            XNotifItem *ni = &out_list->items[out_list->count++];
                            decode_html_entities(msg, ni->message, sizeof(ni->message));
                            const char *ic = yyjson_get_str(yyjson_obj_get(yyjson_obj_get(v, "icon"), "id"));
                            if (ic) snprintf(ni->icon_kind, sizeof(ni->icon_kind), "%s", ic);

                            /* Actor avatar, for the notification row */
                            yyjson_val *from_users = yyjson_obj_get(
                                yyjson_obj_get(yyjson_obj_get(v, "template"), "aggregateUserActionsV1"), "fromUsers");
                            yyjson_val *fu0 = yyjson_arr_get_first(from_users);
                            const char *actor_id = yyjson_get_str(yyjson_obj_get(yyjson_obj_get(fu0, "user"), "id"));
                            yyjson_val *gusers = yyjson_obj_get(yyjson_obj_get(root, "globalObjects"), "users");
                            const char *av = yyjson_get_str(yyjson_obj_get(yyjson_obj_get(gusers, actor_id), "profile_image_url_https"));
                            if (av) snprintf(ni->avatar_url, sizeof(ni->avatar_url), "%s", av);
                            /* Extract target tweet preview text from globalObjects.tweets */
                            yyjson_val *tobj = yyjson_obj_get(yyjson_obj_get(
                                yyjson_obj_get(v, "template"), "aggregateUserActionsV1"), "targetObjects");
                            if (yyjson_is_arr(tobj) && yyjson_arr_size(tobj) > 0) {
                                const char *tid = yyjson_get_str(yyjson_obj_get(
                                    yyjson_obj_get(yyjson_arr_get_first(tobj), "tweet"), "id"));
                                yyjson_val *gtweets = yyjson_obj_get(yyjson_obj_get(root, "globalObjects"), "tweets");
                                if (tid && yyjson_is_obj(gtweets)) {
                                    snprintf(ni->tweet_id, sizeof(ni->tweet_id), "%s", tid);
                                    const char *ft = yyjson_get_str(yyjson_obj_get(yyjson_obj_get(gtweets, tid), "full_text"));
                                    if (ft) decode_html_entities(ft, ni->subtext, sizeof(ni->subtext));
                                }
                            }
                        }
                    }
                }
            }
            yyjson_doc_free(doc);
            ok = true;
        }
    }
    x_http_response_free(&res);
    return ok;
}

bool x_graphql_fetch_thread(XHttpClient *http, const XGraphQLConfig *cfg,
                            const XSession *session, const XTxIdState *tx_state,
                            const char *tweet_id, XTweet *out_focal,
                            XTimelinePage *out_replies, int *out_http_status) {
    if (!http || !cfg || !cfg->tweet_detail_id[0] || !session || !session->valid || !tweet_id || !out_replies)
        return false;
    if (out_focal) memset(out_focal, 0, sizeof(*out_focal));

    char vars[512];
    snprintf(vars, sizeof(vars),
             "{\"focalTweetId\":\"%s\",\"with_rux_injections\":false,"
             "\"rankingMode\":\"Relevance\",\"includePromotedContent\":false,"
             "\"withCommunity\":true,\"withQuickPromoteEligibilityTweetFields\":false,"
             "\"withBirdwatchNotes\":true,\"withVoice\":true}",
             tweet_id);

    char enc_v[1024], enc_f[8192], path[128], url[10240];
    url_encode(vars, enc_v, sizeof(enc_v));
    url_encode(cfg->features_json, enc_f, sizeof(enc_f));
    snprintf(path, sizeof(path), "/i/api/graphql/%s/TweetDetail", cfg->tweet_detail_id);
    snprintf(url, sizeof(url), "https://x.com%s?variables=%s&features=%s", path, enc_v, enc_f);

    char cookie[512];
    x_session_format_cookie(session, cookie, sizeof(cookie));
    char tx_id[256] = {0};
    bool has_tx = (tx_state && x_tx_id_generate(tx_state, "GET", path, tx_id, sizeof(tx_id)));

    char headers[2048];
    snprintf(headers, sizeof(headers),
             "Authorization: Bearer %s\r\nCookie: %s\r\nx-csrf-token: %s\r\n"
             "x-twitter-auth-type: OAuth2Session\r\nx-twitter-active-user: yes\r\n"
             "%s%s%sAccept: */*\r\n",
             cfg->bearer_token, cookie, session->ct0,
             has_tx ? "x-client-transaction-id: " : "", has_tx ? tx_id : "", has_tx ? "\r\n" : "");

    XHttpResponse res;
    if (!x_http_get(http, url, headers, &res)) return false;
    if (out_http_status) *out_http_status = res.status_code;

    bool ok = false;
    if (res.status_code == 200 && res.body) {
        yyjson_doc *doc = yyjson_read(res.body, res.body_len, 0);
        if (doc) {
            memset(out_replies, 0, sizeof(*out_replies));
            yyjson_val *root = yyjson_doc_get_root(doc);
            yyjson_val *insts = yyjson_obj_get(
                yyjson_obj_get(yyjson_obj_get(root, "data"), "threaded_conversation_with_injections_v2"),
                "instructions");
            if (yyjson_is_arr(insts)) {
                size_t i, imax; yyjson_val *inst;
                yyjson_arr_foreach(insts, i, imax, inst) {
                    const char *it = yyjson_get_str(yyjson_obj_get(inst, "type"));
                    if (!it || strcmp(it, "TimelineAddEntries") != 0) continue;
                    yyjson_val *entries = yyjson_obj_get(inst, "entries");
                    size_t e, emax; yyjson_val *entry;
                    yyjson_arr_foreach(entries, e, emax, entry) {
                        const char *eid = yyjson_get_str(yyjson_obj_get(entry, "entryId"));
                        if (eid && strstr(eid, "promoted") != NULL) continue;
                        yyjson_val *content = yyjson_obj_get(entry, "content");
                        const char *et = yyjson_get_str(yyjson_obj_get(content, "entryType"));
                        if (!et) continue;
                        if (strcmp(et, "TimelineTimelineModule") == 0) {
                            yyjson_val *items = yyjson_obj_get(content, "items");
                            size_t k, kmax; yyjson_val *it_obj;
                            yyjson_arr_foreach(items, k, kmax, it_obj) {
                                yyjson_val *ic = yyjson_obj_get(yyjson_obj_get(it_obj, "item"), "itemContent");
                                if (yyjson_obj_get(ic, "promotedMetadata") != NULL) continue;
                                yyjson_val *tres = yyjson_obj_get(yyjson_obj_get(ic, "tweet_results"), "result");
                                extract_tweet(tres, (int64_t)out_replies->count, out_replies);
                            }
                        } else if (strcmp(et, "TimelineTimelineItem") == 0) {
                            yyjson_val *ic = yyjson_obj_get(content, "itemContent");
                            if (yyjson_obj_get(ic, "promotedMetadata") != NULL) continue;
                            yyjson_val *tres = yyjson_obj_get(yyjson_obj_get(ic, "tweet_results"), "result");
                            const char *rid = yyjson_get_str(yyjson_obj_get(tres, "rest_id"));
                            if (rid && strcmp(rid, tweet_id) == 0) {
                                if (out_focal) {
                                    XTimelinePage one = {0};
                                    extract_tweet(tres, 0, &one);
                                    if (one.count > 0) *out_focal = one.tweets[0];
                                    x_timeline_page_free(&one);
                                }
                            } else {
                                extract_tweet(tres, (int64_t)out_replies->count, out_replies);
                            }
                        }
                    }
                }
            }
            yyjson_doc_free(doc);
            ok = true;
        }
    }
    x_http_response_free(&res);
    return ok;
}

/* --- Shared GraphQL GET (returns a heap copy of a 200 response body) --- */
static char *graphql_get_body(XHttpClient *http, const XGraphQLConfig *cfg,
                              const XSession *session, const XTxIdState *tx_state,
                              const char *qid, const char *op_name,
                              const char *vars, int *out_http_status) {
    if (!http || !cfg || !cfg->loaded || !session || !session->valid || !qid || !qid[0]) return NULL;

    char enc_v[2048], enc_f[8192], path[160], url[10240];
    url_encode(vars, enc_v, sizeof(enc_v));
    url_encode(cfg->features_json, enc_f, sizeof(enc_f));
    snprintf(path, sizeof(path), "/i/api/graphql/%s/%s", qid, op_name);
    snprintf(url, sizeof(url), "https://x.com%s?variables=%s&features=%s", path, enc_v, enc_f);

    char cookie[512];
    x_session_format_cookie(session, cookie, sizeof(cookie));
    char tx_id[256] = {0};
    bool has_tx = (tx_state && x_tx_id_generate(tx_state, "GET", path, tx_id, sizeof(tx_id)));

    char headers[2048];
    snprintf(headers, sizeof(headers),
             "Authorization: Bearer %s\r\nCookie: %s\r\nx-csrf-token: %s\r\n"
             "x-twitter-auth-type: OAuth2Session\r\nx-twitter-active-user: yes\r\n"
             "%s%s%sAccept: */*\r\n",
             cfg->bearer_token, cookie, session->ct0,
             has_tx ? "x-client-transaction-id: " : "", has_tx ? tx_id : "", has_tx ? "\r\n" : "");

    XHttpResponse res;
    if (!x_http_get(http, url, headers, &res)) return NULL;
    if (out_http_status) *out_http_status = res.status_code;

    char *body = NULL;
    if (res.status_code == 200 && res.body && res.body_len > 0) {
        body = (char *)malloc(res.body_len + 1);
        if (body) {
            memcpy(body, res.body, res.body_len);
            body[res.body_len] = '\0';
        }
    }
    x_http_response_free(&res);
    return body;
}

bool x_graphql_fetch_profile(XHttpClient *http, const XGraphQLConfig *cfg,
                             const XSession *session, const XTxIdState *tx_state,
                             const char *screen_name, XUserProfile *out_profile,
                             int *out_http_status) {
    if (!out_profile || !screen_name || !screen_name[0] || !cfg->user_by_screen_name_id[0]) return false;
    memset(out_profile, 0, sizeof(*out_profile));

    char esc[128];
    json_escape(screen_name, esc, sizeof(esc));
    char vars[512];
    snprintf(vars, sizeof(vars),
             "{\"screenName\":\"%s\",\"withSafetyModeUserFields\":true,\"withIdentity\":true,"
             "\"__relay_internal__pv__xclientsfeaturesappviewercansendmoneyrelayprovider\":false,"
             "\"__relay_internal__pv__xclientsfeaturesappviewerisloggedinrelayprovider\":true}", esc);

    char *body = graphql_get_body(http, cfg, session, tx_state,
                                  cfg->user_by_screen_name_id, "UserByScreenName",
                                  vars, out_http_status);
    if (!body) return false;

    bool ok = false;
    yyjson_doc *doc = yyjson_read(body, strlen(body), 0);
    free(body);
    if (doc) {
        yyjson_val *root = yyjson_doc_get_root(doc);
        yyjson_val *u = yyjson_obj_get(yyjson_obj_get(yyjson_obj_get(root, "data"), "user"), "result");
        const char *s;
        if (yyjson_is_obj(u) && !yyjson_obj_get(u, "reason")) {
            if ((s = yyjson_get_str(yyjson_obj_get(u, "rest_id"))) != NULL)
                snprintf(out_profile->id, sizeof(out_profile->id), "%s", s);

            yyjson_val *ucore = yyjson_obj_get(u, "core");
            yyjson_val *uleg  = yyjson_obj_get(u, "legacy");
            yyjson_val *uav   = yyjson_obj_get(u, "avatar");

            const char *sn = yyjson_get_str(yyjson_obj_get(ucore, "screen_name"));
            if (!sn) sn = yyjson_get_str(yyjson_obj_get(uleg, "screen_name"));
            if (sn) snprintf(out_profile->handle, sizeof(out_profile->handle), "%s", sn);

            const char *nm = yyjson_get_str(yyjson_obj_get(ucore, "name"));
            if (!nm) nm = yyjson_get_str(yyjson_obj_get(uleg, "name"));
            if (nm) snprintf(out_profile->name, sizeof(out_profile->name), "%s", nm);

            const char *av = yyjson_get_str(yyjson_obj_get(uav, "image_url"));
            if (!av) av = yyjson_get_str(yyjson_obj_get(uleg, "profile_image_url_https"));
            if (av) snprintf(out_profile->avatar_url, sizeof(out_profile->avatar_url), "%s", av);

            const char *bio = yyjson_get_str(yyjson_obj_get(uleg, "description"));
            if (bio) decode_html_entities(bio, out_profile->bio, sizeof(out_profile->bio));

            const char *loc = yyjson_get_str(yyjson_obj_get(uleg, "location"));
            if (loc) snprintf(out_profile->location, sizeof(out_profile->location), "%s", loc);

            const char *ca = yyjson_get_str(yyjson_obj_get(uleg, "created_at"));
            if (ca) {
                const char *last = strrchr(ca, ' ');
                snprintf(out_profile->joined, sizeof(out_profile->joined), "%s", last ? last + 1 : ca);
            }

            out_profile->followers = (int32_t)yyjson_get_int(yyjson_obj_get(uleg, "followers_count"));
            out_profile->following = (int32_t)yyjson_get_int(yyjson_obj_get(uleg, "friends_count"));
            out_profile->verified  = yyjson_get_bool(yyjson_obj_get(u, "is_blue_verified")) ||
                                     yyjson_get_bool(yyjson_obj_get(uleg, "verified"));
            ok = out_profile->handle[0] != '\0';
        }
        yyjson_doc_free(doc);
    }
    return ok;
}

bool x_graphql_fetch_user_tweets(XHttpClient *http, const XGraphQLConfig *cfg,
                                 const XSession *session, const XTxIdState *tx_state,
                                 const char *user_id, XTimelinePage *out_page,
                                 int *out_http_status) {    if (!out_page || !user_id || !user_id[0] || !cfg->user_tweets_id[0]) return false;
    memset(out_page, 0, sizeof(*out_page));

    char vars[512];
    snprintf(vars, sizeof(vars),
             "{\"userId\":\"%s\",\"count\":20,\"includePromotedContent\":true,"
             "\"withQuickPromoteEligibilityTweetFields\":true,\"withVoice\":true,\"withV2Timeline\":true}",
             user_id);

    char *body = graphql_get_body(http, cfg, session, tx_state,
                                  cfg->user_tweets_id, "UserOriginalsTimeline",
                                  vars, out_http_status);
    if (!body) return false;

    bool ok = false;
    yyjson_doc *doc = yyjson_read(body, strlen(body), 0);
    free(body);
    if (doc) {
        yyjson_val *root = yyjson_doc_get_root(doc);
        yyjson_val *insts = yyjson_obj_get(
            yyjson_obj_get(yyjson_obj_get(yyjson_obj_get(yyjson_obj_get(root, "data"), "user"), "result"),
                           "timeline"), "timeline");
        insts = yyjson_obj_get(insts, "instructions");
        parse_timeline_instructions(insts, out_page);
        yyjson_doc_free(doc);
        ok = true;
    }
    return ok;
}

/* --- Viewer identity & profile editing (classic REST endpoints, same cookies) --- */
bool x_graphql_fetch_viewer(XHttpClient *http, const XGraphQLConfig *cfg,
                            const XSession *session, XViewer *out_viewer,
                            int *out_http_status) {
    if (!http || !cfg || !session || !session->valid || !out_viewer) return false;
    memset(out_viewer, 0, sizeof(*out_viewer));

    const char *url = "https://x.com/i/api/1.1/account/verify_credentials.json"
                      "?include_entities=false&skip_status=true&include_email=false";
    char cookie[512];
    x_session_format_cookie(session, cookie, sizeof(cookie));

    char headers[2048];
    snprintf(headers, sizeof(headers),
             "Authorization: Bearer %s\r\nCookie: %s\r\nx-csrf-token: %s\r\n"
             "x-twitter-auth-type: OAuth2Session\r\nx-twitter-active-user: yes\r\nAccept: */*\r\n",
             cfg->bearer_token, cookie, session->ct0);

    XHttpResponse res;
    if (!x_http_get(http, url, headers, &res)) return false;
    if (out_http_status) *out_http_status = res.status_code;

    bool ok = false;
    if (res.status_code == 200 && res.body) {
        yyjson_doc *doc = yyjson_read(res.body, res.body_len, 0);
        if (doc) {
            yyjson_val *root = yyjson_doc_get_root(doc);
            const char *s;
            if ((s = yyjson_get_str(yyjson_obj_get(root, "id_str"))) != NULL)
                snprintf(out_viewer->id, sizeof(out_viewer->id), "%s", s);
            if ((s = yyjson_get_str(yyjson_obj_get(root, "screen_name"))) != NULL)
                snprintf(out_viewer->handle, sizeof(out_viewer->handle), "%s", s);
            if ((s = yyjson_get_str(yyjson_obj_get(root, "name"))) != NULL)
                snprintf(out_viewer->name, sizeof(out_viewer->name), "%s", s);
            if ((s = yyjson_get_str(yyjson_obj_get(root, "profile_image_url_https"))) != NULL)
                snprintf(out_viewer->avatar_url, sizeof(out_viewer->avatar_url), "%s", s);
            if ((s = yyjson_get_str(yyjson_obj_get(root, "description"))) != NULL)
                decode_html_entities(s, out_viewer->bio, sizeof(out_viewer->bio));
            ok = out_viewer->handle[0] != '\0';
            yyjson_doc_free(doc);
        }
    }
    x_http_response_free(&res);
    return ok;
}

bool x_graphql_update_profile(XHttpClient *http, const XGraphQLConfig *cfg,
                              const XSession *session, const char *name,
                              const char *bio, int *out_http_status) {
    if (!http || !cfg || !session || !session->valid) return false;

    char name_enc[512], bio_enc[2048];
    url_encode(name ? name : "", name_enc, sizeof(name_enc));
    url_encode(bio ? bio : "", bio_enc, sizeof(bio_enc));

    char body[3072];
    snprintf(body, sizeof(body), "name=%s&description=%s", name_enc, bio_enc);

    char cookie[512];
    x_session_format_cookie(session, cookie, sizeof(cookie));
    char headers[2048];
    snprintf(headers, sizeof(headers),
             "Authorization: Bearer %s\r\nCookie: %s\r\nx-csrf-token: %s\r\n"
             "x-twitter-auth-type: OAuth2Session\r\nx-twitter-active-user: yes\r\n"
             "Content-Type: application/x-www-form-urlencoded\r\nAccept: */*\r\n",
             cfg->bearer_token, cookie, session->ct0);

    XHttpResponse res;
    if (!x_http_post_json(http, "https://x.com/i/api/1.1/account/update_profile.json",
                          headers, body, &res)) return false;
    if (out_http_status) *out_http_status = res.status_code;
    bool ok = (res.status_code == 200);
    x_http_response_free(&res);
    return ok;
}


bool x_graphql_fetch_bookmarks(XHttpClient *http, const XGraphQLConfig *cfg,
                               const XSession *session, const XTxIdState *tx_state,
                               XTimelinePage *out_page, int *out_http_status) {
    if (!http || !cfg || !cfg->bookmarks_id[0] || !session || !session->valid || !out_page)
        return false;

    memset(out_page, 0, sizeof(*out_page));
    const char *vars = "{\"count\":20,\"includePromotedContent\":false}";
    char enc_v[512], enc_f[8192], path[128], url[10240];
    url_encode(vars, enc_v, sizeof(enc_v));
    url_encode(cfg->features_json[0] ? cfg->features_json : "{}", enc_f, sizeof(enc_f));
    snprintf(path, sizeof(path), "/i/api/graphql/%s/Bookmarks", cfg->bookmarks_id);
    snprintf(url, sizeof(url), "https://x.com%s?variables=%s&features=%s", path, enc_v, enc_f);

    char cookie[512];
    x_session_format_cookie(session, cookie, sizeof(cookie));
    char tx_id[256] = {0};
    bool has_tx = (tx_state && x_tx_id_generate(tx_state, "GET", path, tx_id, sizeof(tx_id)));

    char headers[2048];
    snprintf(headers, sizeof(headers),
             "Authorization: Bearer %s\r\nCookie: %s\r\nx-csrf-token: %s\r\n"
             "x-twitter-auth-type: OAuth2Session\r\nx-twitter-active-user: yes\r\n"
             "%s%s%sAccept: */*\r\n",
             cfg->bearer_token, cookie, session->ct0,
             has_tx ? "x-client-transaction-id: " : "", has_tx ? tx_id : "", has_tx ? "\r\n" : "");

    XHttpResponse res;
    if (!x_http_get(http, url, headers, &res)) return false;
    if (out_http_status) *out_http_status = res.status_code;

    bool ok = false;
    if (res.status_code == 200 && res.body) {
        yyjson_doc *doc = yyjson_read(res.body, res.body_len, 0);
        if (doc) {
            yyjson_val *root = yyjson_doc_get_root(doc);
            yyjson_val *insts = yyjson_obj_get(
                yyjson_obj_get(yyjson_obj_get(yyjson_obj_get(root, "data"),
                    "bookmark_timeline_v2"), "timeline"), "instructions");
            parse_timeline_instructions(insts, out_page);
            for (size_t i = 0; i < out_page->count; ++i) out_page->tweets[i].bookmarked = true;
            yyjson_doc_free(doc);
            ok = true;
        }
    }
    x_http_response_free(&res);
    return ok;
}

bool x_graphql_delete_tweet(XHttpClient *http, const XGraphQLConfig *cfg,
                            const XSession *session, const XTxIdState *tx_state,
                            const char *tweet_id, int *out_http_status) {
    if (!cfg || !cfg->delete_tweet_id[0] || !tweet_id || !tweet_id[0]) return false;
    char body[256];
    snprintf(body, sizeof(body),
             "{\"variables\":{\"tweet_id\":\"%s\",\"dark_request\":false},\"queryId\":\"%s\"}",
             tweet_id, cfg->delete_tweet_id);
    return graphql_post_op(http, cfg, session, tx_state,
                           cfg->delete_tweet_id, "DeleteTweet", body, out_http_status);
}

static bool rest_post_user_action(XHttpClient *http, const XGraphQLConfig *cfg,
                                  const XSession *session, const char *url,
                                  const char *user_id, int *out_http_status) {
    if (!http || !cfg || !session || !session->valid || !user_id || !user_id[0]) return false;
    char cookie[512], headers[2048], body[128];
    x_session_format_cookie(session, cookie, sizeof(cookie));
    snprintf(headers, sizeof(headers),
             "Authorization: Bearer %s\r\nCookie: %s\r\nx-csrf-token: %s\r\n"
             "x-twitter-auth-type: OAuth2Session\r\nx-twitter-active-user: yes\r\n"
             "Content-Type: application/x-www-form-urlencoded\r\nAccept: */*\r\n",
             cfg->bearer_token, cookie, session->ct0);
    snprintf(body, sizeof(body), "user_id=%s", user_id);
    XHttpResponse res;
    if (!x_http_post_json(http, url, headers, body, &res)) return false;
    if (out_http_status) *out_http_status = res.status_code;
    bool ok = (res.status_code == 200);
    x_http_response_free(&res);
    return ok;
}

bool x_graphql_mute_user(XHttpClient *http, const XGraphQLConfig *cfg,
                         const XSession *session, const char *user_id,
                         bool do_mute, int *out_http_status) {
    const char *url = do_mute
        ? "https://x.com/i/api/1.1/mutes/users/create.json"
        : "https://x.com/i/api/1.1/mutes/users/destroy.json";
    return rest_post_user_action(http, cfg, session, url, user_id, out_http_status);
}

bool x_graphql_block_user(XHttpClient *http, const XGraphQLConfig *cfg,
                          const XSession *session, const char *user_id,
                          bool do_block, int *out_http_status) {
    const char *url = do_block
        ? "https://x.com/i/api/1.1/blocks/create.json"
        : "https://x.com/i/api/1.1/blocks/destroy.json";
    return rest_post_user_action(http, cfg, session, url, user_id, out_http_status);
}
