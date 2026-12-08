#include "http_winhttp.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>

struct XHttpClient { HINTERNET hSession; };

static wchar_t *utf8_to_wide(const char *s) {
    if (!s) return NULL;
    int len = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (len <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc((size_t)len * sizeof(wchar_t));
    if (!w) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, len);
    return w;
}

XHttpClient *x_http_create(void) {
    XHttpClient *c = (XHttpClient *)calloc(1, sizeof(XHttpClient));
    if (!c) return NULL;
    c->hSession = WinHttpOpen(
        L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
        L"(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0
    );
    if (!c->hSession) { free(c); return NULL; }
    DWORD http2 = WINHTTP_PROTOCOL_FLAG_HTTP2;
    WinHttpSetOption(c->hSession, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &http2, sizeof(http2));
    DWORD decomp = WINHTTP_DECOMPRESSION_FLAG_ALL;
    WinHttpSetOption(c->hSession, WINHTTP_OPTION_DECOMPRESSION, &decomp, sizeof(decomp));
    /* Bounded timeouts (ms): resolve 5s, connect 8s, send 10s, receive 15s */
    WinHttpSetTimeouts(c->hSession, 5000, 8000, 10000, 15000);
    return c;
}

void x_http_destroy(XHttpClient *client) {
    if (!client) return;
    if (client->hSession) WinHttpCloseHandle(client->hSession);
    free(client);
}

static bool http_request(XHttpClient *client, const wchar_t *verb, const char *url,
                         const char *extra_headers, const char *body, size_t body_len,
                         XHttpResponse *out_res) {
    if (!client || !client->hSession || !url || !out_res) return false;
    memset(out_res, 0, sizeof(*out_res));

    wchar_t *wurl = utf8_to_wide(url);
    if (!wurl) return false;

    URL_COMPONENTS uc;
    memset(&uc, 0, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {0}, path[4096] = {0};
    uc.lpszHostName = host; uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path;  uc.dwUrlPathLength = 4095;

    if (!WinHttpCrackUrl(wurl, 0, 0, &uc)) { free(wurl); return false; }
    free(wurl);

    HINTERNET hConnect = WinHttpConnect(client->hSession, host, uc.nPort, 0);
    if (!hConnect) return false;

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect, verb, path, NULL, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, flags
    );
    if (!hRequest) { WinHttpCloseHandle(hConnect); return false; }

    if (extra_headers && extra_headers[0]) {
        wchar_t *whdr = utf8_to_wide(extra_headers);
        if (whdr) {
            WinHttpAddRequestHeaders(hRequest, whdr, (DWORD)-1L,
                                     WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
            free(whdr);
        }
    }

    bool ok = false;
    LPVOID send_ptr = (body && body_len > 0) ? (LPVOID)body : WINHTTP_NO_REQUEST_DATA;
    DWORD send_len  = (body && body_len > 0) ? (DWORD)body_len : 0;

    if (WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                           send_ptr, send_len, send_len, 0) &&
        WinHttpReceiveResponse(hRequest, NULL)) {
        DWORD status = 0, status_sz = sizeof(status);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_sz, WINHTTP_NO_HEADER_INDEX);
        out_res->status_code = (int)status;

        size_t cap = 16384;
        out_res->body = (char *)malloc(cap);
        out_res->body_len = 0;

        DWORD avail = 0;
        while (out_res->body && WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
            if (out_res->body_len + avail + 1 > cap) {
                while (out_res->body_len + avail + 1 > cap) cap *= 2;
                char *nb = (char *)realloc(out_res->body, cap);
                if (!nb) { free(out_res->body); out_res->body = NULL; break; }
                out_res->body = nb;
            }
            DWORD rb = 0;
            if (!WinHttpReadData(hRequest, out_res->body + out_res->body_len, avail, &rb)) break;
            out_res->body_len += rb;
        }
        if (out_res->body) { out_res->body[out_res->body_len] = '\0'; ok = true; }
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    return ok;
}

bool x_http_get(XHttpClient *client, const char *url,
                const char *extra_headers, XHttpResponse *out_res) {
    return http_request(client, L"GET", url, extra_headers, NULL, 0, out_res);
}

bool x_http_post_json(XHttpClient *client, const char *url,
                      const char *extra_headers, const char *json_body,
                      XHttpResponse *out_res) {
    size_t blen = json_body ? strlen(json_body) : 0;
    return http_request(client, L"POST", url, extra_headers, json_body, blen, out_res);
}

static size_t mp_append(char *buf, size_t cap, size_t o, const char *fmt, ...) {
    if (o >= cap) return cap ? cap - 1 : 0;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + o, cap - o, fmt, ap);
    va_end(ap);
    if (n < 0) return o;
    size_t no = o + (size_t)n;
    return no < cap ? no : cap - 1;
}

bool x_http_post_multipart(XHttpClient *client, const char *url,
                           const char *extra_headers,
                           const XMultipartPart *parts, size_t part_count,
                           XHttpResponse *out_res) {
    if (!client || !url || !parts || !out_res) return false;

    char boundary[64];
    snprintf(boundary, sizeof(boundary), "----RavenXBoundary%08x%08x",
             (unsigned)GetTickCount(), (unsigned)(uintptr_t)out_res);

    size_t cap = 1024;
    for (size_t i = 0; i < part_count; ++i) {
        cap += parts[i].len + 512;
        if (parts[i].value) cap += strlen(parts[i].value);
    }
    char *body = (char *)malloc(cap);
    if (!body) return false;

    size_t o = 0;
    for (size_t i = 0; i < part_count; ++i) {
        const XMultipartPart *pt = &parts[i];
        o = mp_append(body, cap, o, "--%s\r\n", boundary);
        if (pt->data) {
            o = mp_append(body, cap, o,
                          "Content-Disposition: form-data; name=\"%s\"; filename=\"%s\"\r\n"
                          "Content-Type: application/octet-stream\r\n\r\n",
                          pt->name, pt->filename ? pt->filename : "blob");
            if (o + pt->len < cap) {
                memcpy(body + o, pt->data, pt->len);
                o += pt->len;
            }
        } else {
            o = mp_append(body, cap, o,
                          "Content-Disposition: form-data; name=\"%s\"\r\n\r\n%s",
                          pt->name, pt->value ? pt->value : "");
        }
        o = mp_append(body, cap, o, "\r\n");
    }
    o = mp_append(body, cap, o, "--%s--\r\n", boundary);

    char headers[4096];
    snprintf(headers, sizeof(headers),
             "%sContent-Type: multipart/form-data; boundary=%s\r\n",
             extra_headers ? extra_headers : "", boundary);

    bool ok = http_request(client, L"POST", url, headers, body, o, out_res);
    free(body);
    return ok;
}


int64_t x_http_head_size(XHttpClient *client, const char *url) {
    if (!client || !client->hSession || !url) return -1;
    wchar_t *wurl = utf8_to_wide(url);
    if (!wurl) return -1;

    URL_COMPONENTS uc;
    memset(&uc, 0, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {0}, path[4096] = {0};
    uc.lpszHostName = host; uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path;  uc.dwUrlPathLength = 4095;
    if (!WinHttpCrackUrl(wurl, 0, 0, &uc)) { free(wurl); return -1; }
    free(wurl);

    HINTERNET hConnect = WinHttpConnect(client->hSession, host, uc.nPort, 0);
    if (!hConnect) return -1;
    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConnect, L"HEAD", path, NULL, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    int64_t size = -1;
    if (hReq) {
        if (WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(hReq, NULL)) {
            wchar_t cl[64] = {0};
            DWORD cl_sz = sizeof(cl);
            if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_CONTENT_LENGTH,
                                    WINHTTP_HEADER_NAME_BY_INDEX, cl, &cl_sz, WINHTTP_NO_HEADER_INDEX)) {
                size = _wtoi64(cl);
            }
        }
        WinHttpCloseHandle(hReq);
    }
    WinHttpCloseHandle(hConnect);
    return size;
}

bool x_http_download_file(XHttpClient *client, const char *url, const char *dest_path) {
    if (!dest_path || !dest_path[0]) return false;
    XHttpResponse res;
    if (!x_http_get(client, url, NULL, &res)) return false;
    bool ok = false;
    if (res.status_code == 200 && res.body && res.body_len > 0) {
        char tmp_path[560];
        snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%lu", dest_path, (unsigned long)GetCurrentThreadId());
        FILE *fp = fopen(tmp_path, "wb");
        if (fp) {
            ok = (fwrite(res.body, 1, res.body_len, fp) == res.body_len);
            if (fclose(fp) != 0) ok = false;
        }
        if (ok) {
            if (!MoveFileExA(tmp_path, dest_path, MOVEFILE_REPLACE_EXISTING)) {
                DeleteFileA(tmp_path);
                ok = false;
            }
        } else {
            DeleteFileA(tmp_path);
        }
    }
    x_http_response_free(&res);
    return ok;
}
#else
struct XHttpClient { int dummy; };
XHttpClient *x_http_create(void) { return (XHttpClient *)calloc(1, sizeof(XHttpClient)); }
void x_http_destroy(XHttpClient *c) { free(c); }
bool x_http_get(XHttpClient *c, const char *u, const char *h, XHttpResponse *r) {
    (void)c; (void)u; (void)h; if (r) memset(r, 0, sizeof(*r)); return false;
}
bool x_http_post_json(XHttpClient *c, const char *u, const char *h, const char *b, XHttpResponse *r) {
    (void)c; (void)u; (void)h; (void)b; if (r) memset(r, 0, sizeof(*r)); return false;
}
bool x_http_post_multipart(XHttpClient *c, const char *u, const char *h,
                           const XMultipartPart *p, size_t n, XHttpResponse *r) {
    (void)c; (void)u; (void)h; (void)p; (void)n; if (r) memset(r, 0, sizeof(*r)); return false;
}
int64_t x_http_head_size(XHttpClient *c, const char *u) { (void)c; (void)u; return -1; }
bool x_http_download_file(XHttpClient *c, const char *u, const char *d) {
    (void)c; (void)u; (void)d; return false;
}
#endif

void x_http_response_free(XHttpResponse *res) {
    if (!res) return;
    free(res->body);
    res->body = NULL;
    res->body_len = 0;
}
