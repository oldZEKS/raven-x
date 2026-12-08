#include "media_upload.h"
#include "http_winhttp.h"
#include "session_dpapi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <yyjson.h>

#ifdef _WIN32
#include <windows.h>
#endif

#define UPLOAD_URL "https://upload.twitter.com/1.1/media/upload.json"

static unsigned char *read_all(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0) { fclose(fp); return NULL; }
    unsigned char *buf = (unsigned char *)malloc((size_t)sz);
    if (!buf) { fclose(fp); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    if (rd != (size_t)sz) { free(buf); return NULL; }
    *out_len = rd;
    return buf;
}

static const char *media_type_for(const char *path, const char **category) {
    const char *ext = strrchr(path, '.');
    *category = "tweet_image";
    if (!ext) return "application/octet-stream";
    if (_stricmp(ext, ".png") == 0) return "image/png";
    if (_stricmp(ext, ".jpg") == 0 || _stricmp(ext, ".jpeg") == 0) return "image/jpeg";
    if (_stricmp(ext, ".gif") == 0) { *category = "tweet_gif"; return "image/gif"; }
    if (_stricmp(ext, ".webp") == 0) return "image/webp";
    if (_stricmp(ext, ".mp4") == 0) { *category = "tweet_video"; return "video/mp4"; }
    if (_stricmp(ext, ".mov") == 0) { *category = "tweet_video"; return "video/quicktime"; }
    return "application/octet-stream";
}

static void build_headers(const XSession *session, const XGraphQLConfig *cfg, char *out, size_t out_sz) {
    char cookie[512];
    x_session_format_cookie(session, cookie, sizeof(cookie));
    snprintf(out, out_sz,
             "Authorization: Bearer %s\r\n"
             "Cookie: %s\r\n"
             "x-csrf-token: %s\r\n"
             "x-twitter-auth-type: OAuth2Session\r\n"
             "x-twitter-active-user: yes\r\n",
             cfg->bearer_token, cookie, session->ct0);
}

static bool parse_media_id(const XHttpResponse *res, char *out, size_t out_sz) {
    if (!res->body) return false;
    yyjson_doc *doc = yyjson_read(res->body, res->body_len, 0);
    if (!doc) return false;
    yyjson_val *root = yyjson_doc_get_root(doc);
    const char *id = yyjson_get_str(yyjson_obj_get(root, "media_id_string"));
    bool ok = (id && id[0]);
    if (ok) snprintf(out, out_sz, "%s", id);
    yyjson_doc_free(doc);
    return ok;
}

static void wait_for_processing(XHttpClient *http, const char *headers, const char *media_id) {
#ifdef _WIN32
    char url[256];
    snprintf(url, sizeof(url), "%s?command=STATUS&media_id=%s", UPLOAD_URL, media_id);
    for (int i = 0; i < 30; ++i) {
        XHttpResponse res = {0};
        if (!x_http_get(http, url, headers, &res)) { x_http_response_free(&res); return; }
        bool done = true;
        if (res.body) {
            yyjson_doc *doc = yyjson_read(res.body, res.body_len, 0);
            if (doc) {
                yyjson_val *pi = yyjson_obj_get(yyjson_doc_get_root(doc), "processing_info");
                const char *state = yyjson_get_str(yyjson_obj_get(pi, "state"));
                if (state && (strcmp(state, "pending") == 0 || strcmp(state, "in_progress") == 0)) done = false;
                yyjson_doc_free(doc);
            }
        }
        x_http_response_free(&res);
        if (done) return;
        Sleep(2000);
    }
#else
    (void)http; (void)headers; (void)media_id;
#endif
}

bool x_media_upload_file(XHttpClient *http, const XSession *session, const XGraphQLConfig *cfg,
                         const char *file_path, XMediaUploadResult *out) {
    if (!http || !session || !session->valid || !cfg || !file_path || !out) return false;
    memset(out, 0, sizeof(*out));

    size_t bytes_len = 0;
    unsigned char *bytes = read_all(file_path, &bytes_len);
    if (!bytes) return false;

    char base_headers[2048];
    build_headers(session, cfg, base_headers, sizeof(base_headers));
    char form_headers[2200];
    snprintf(form_headers, sizeof(form_headers),
             "%sContent-Type: application/x-www-form-urlencoded\r\n", base_headers);

    const char *category = "tweet_image";
    const char *mtype = media_type_for(file_path, &category);

    char media_id[32] = {0};

    /* 1. INIT */
    {
        char body[512], enc[768];
        snprintf(body, sizeof(body),
                 "command=INIT&total_bytes=%zu&media_type=%s&media_category=%s",
                 bytes_len, mtype, category);
        size_t o = 0;
        for (const char *p = body; *p && o + 4 < sizeof(enc); ++p) {
            if (*p == '/') { enc[o++] = '%'; enc[o++] = '2'; enc[o++] = 'F'; }
            else enc[o++] = *p;
        }
        enc[o] = '\0';

        XHttpResponse res = {0};
        if (x_http_post_json(http, UPLOAD_URL, form_headers, enc, &res))
            parse_media_id(&res, media_id, sizeof(media_id));
        out->http_status = res.status_code;
        x_http_response_free(&res);
    }

    /* 2. APPEND */
    bool appended = false;
    if (media_id[0]) {
        XMultipartPart parts[4];
        memset(parts, 0, sizeof(parts));
        parts[0].name = "command";       parts[0].value = "APPEND";
        parts[1].name = "media_id";      parts[1].value = media_id;
        parts[2].name = "segment_index"; parts[2].value = "0";
        parts[3].name = "media";         parts[3].filename = "blob";
        parts[3].data = (const char *)bytes; parts[3].len = bytes_len;

        XHttpResponse res = {0};
        if (x_http_post_multipart(http, UPLOAD_URL, base_headers, parts, 4, &res))
            appended = (res.status_code == 204 || res.status_code == 200);
        out->http_status = res.status_code;
        x_http_response_free(&res);
    }

    /* 3. FINALIZE (+ wait for processing on video) */
    bool finalized = false;
    if (appended) {
        char body[128];
        snprintf(body, sizeof(body), "command=FINALIZE&media_id=%s", media_id);
        XHttpResponse res = {0};
        if (x_http_post_json(http, UPLOAD_URL, form_headers, body, &res)) {
            finalized = (res.status_code == 200 || res.status_code == 201);
            if (finalized && strcmp(category, "tweet_video") == 0)
                wait_for_processing(http, base_headers, media_id);
        }
        out->http_status = res.status_code;
        x_http_response_free(&res);
    }

    free(bytes);
    if (finalized) {
        snprintf(out->media_id, sizeof(out->media_id), "%s", media_id);
        out->ok = true;
    }
    return out->ok;
}
