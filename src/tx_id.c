#include "tx_id.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>

bool x_sha256(const uint8_t *data, size_t len, uint8_t out_hash[32]) {
    BCRYPT_ALG_HANDLE hAlg = NULL;
    BCRYPT_HASH_HANDLE hHash = NULL;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, NULL, 0) == 0) {
        if (BCryptCreateHash(hAlg, &hHash, NULL, 0, NULL, 0, 0) == 0) {
            if (BCryptHashData(hHash, (PUCHAR)data, (ULONG)len, 0) == 0 &&
                BCryptFinishHash(hHash, out_hash, 32, 0) == 0) {
                ok = true;
            }
            BCryptDestroyHash(hHash);
        }
        BCryptCloseAlgorithmProvider(hAlg, 0);
    }
    return ok;
}
#else
bool x_sha256(const uint8_t *data, size_t len, uint8_t out_hash[32]) {
    (void)data; (void)len;
    memset(out_hash, 0, 32);
    return false;
}
#endif

static const char B64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static size_t base64_encode(const uint8_t *in, size_t in_len, char *out, size_t out_sz) {
    size_t o = 0;
    for (size_t i = 0; i < in_len && o + 4 < out_sz; i += 3) {
        uint32_t v = ((uint32_t)in[i]) << 16;
        if (i + 1 < in_len) v |= ((uint32_t)in[i + 1]) << 8;
        if (i + 2 < in_len) v |= ((uint32_t)in[i + 2]);
        out[o++] = B64[(v >> 18) & 0x3F];
        out[o++] = B64[(v >> 12) & 0x3F];
        out[o++] = (i + 1 < in_len) ? B64[(v >> 6) & 0x3F] : '=';
        out[o++] = (i + 2 < in_len) ? B64[v & 0x3F] : '=';
    }
    out[o] = '\0';
    return o;
}

static int b64_val(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static size_t base64_decode(const char *in, uint8_t *out, size_t out_cap) {
    size_t o = 0;
    int val = 0, valb = -8;
    for (; *in && *in != '='; ++in) {
        int d = b64_val((unsigned char)*in);
        if (d < 0) continue;
        val = (val << 6) + d;
        valb += 6;
        if (valb >= 0) {
            if (o < out_cap) out[o++] = (uint8_t)((val >> valb) & 0xFF);
            valb -= 8;
        }
    }
    return o;
}

static bool extract_meta_verification(const char *html, char *out_b64, size_t out_sz) {
    const char *p = strstr(html, "twitter-site-verification");
    if (!p) return false;
    const char *c = strstr(p, "content=\"");
    if (!c) return false;
    c += 9;
    size_t o = 0;
    while (*c && *c != '"' && o + 1 < out_sz) out_b64[o++] = *c++;
    out_b64[o] = '\0';
    return o > 16;
}

static bool extract_ondemand_url(const char *html, char *out_url, size_t out_sz) {
    const char *p = strstr(html, "ondemand.s");
    if (!p) return false;
    const char *colon = strchr(p, ':');
    if (!colon) return false;
    const char *q1 = strchr(colon, '"');
    if (!q1) return false;
    q1++;
    char hash[64] = {0};
    size_t i = 0;
    while (*q1 && *q1 != '"' && i + 1 < sizeof(hash)) hash[i++] = *q1++;
    if (i < 4) return false;
    snprintf(out_url, out_sz,
             "https://abs.twimg.com/responsive-web/client-web/ondemand.s.%sa.js", hash);
    return true;
}

bool x_tx_id_bootstrap(XHttpClient *http, const char *cache_path, XTxIdState *state) {
    if (!state) return false;
    int64_t now = (int64_t)time(NULL);

    /* 1. Try disk cache (6-hour TTL) */
    if (cache_path) {
        FILE *fp = fopen(cache_path, "rb");
        if (fp) {
            XTxIdState cached;
            if (fread(&cached, sizeof(cached), 1, fp) == 1 &&
                cached.initialized && (now - cached.fetched_at) < 21600) {
                *state = cached;
                fclose(fp);
                return true;
            }
            fclose(fp);
        }
    }

    if (!http) return false;

    /* 2. Fetch x.com HTML for twitter-site-verification meta & ondemand.s hash */
    XHttpResponse home = {0};
    if (!x_http_get(http, "https://x.com/", "Accept: text/html\r\n", &home)) return false;

    char verif_b64[128] = {0};
    char ondemand_url[256] = {0};
    bool ok_meta = (home.body && extract_meta_verification(home.body, verif_b64, sizeof(verif_b64)));
    bool ok_od   = (home.body && extract_ondemand_url(home.body, ondemand_url, sizeof(ondemand_url)));

    if (!ok_meta) {
        x_http_response_free(&home);
        return false;
    }

    memset(state, 0, sizeof(*state));
    state->key_len = base64_decode(verif_b64, state->key_bytes, sizeof(state->key_bytes));

    /* 3. Fetch ondemand.s script to derive row-index animation seed */
    if (ok_od) {
        XHttpResponse od = {0};
        if (x_http_get(http, ondemand_url, NULL, &od) && od.body) {
            /* Extract first 16-hex-char fingerprint from ondemand.s for anim_key seed */
            uint8_t h[32];
            if (x_sha256((const uint8_t *)od.body, od.body_len, h)) {
                for (int i = 0; i < 16; ++i) {
                    snprintf(state->anim_key + i * 2, 3, "%02x", h[i]);
                }
            }
        }
        x_http_response_free(&od);
    }

    x_http_response_free(&home);

    state->fetched_at = now;
    state->initialized = (state->key_len > 0);

    if (state->initialized && cache_path) {
        FILE *fp = fopen(cache_path, "wb");
        if (fp) {
            fwrite(state, sizeof(*state), 1, fp);
            fclose(fp);
        }
    }
    return state->initialized;
}

bool x_tx_id_generate(const XTxIdState *state, const char *method,
                      const char *path, char *out_b64, size_t out_sz) {
    if (!state || !state->initialized || !method || !path || !out_b64 || out_sz < 64) {
        return false;
    }

    uint32_t ts = (uint32_t)((int64_t)time(NULL) - 1682924400LL);
    char payload[1024];
    int n = snprintf(payload, sizeof(payload), "%s!%s!%u%s%s",
                     method, path, ts, "obfiowerehiring", state->anim_key);
    if (n <= 0 || (size_t)n >= sizeof(payload)) return false;

    uint8_t digest[32];
    if (!x_sha256((const uint8_t *)payload, (size_t)n, digest)) return false;

    uint8_t buf[128];
    size_t pos = 0;
    uint8_t mask = (uint8_t)(ts & 0xFF);
    buf[pos++] = mask;
    for (size_t i = 0; i < state->key_len && pos < sizeof(buf) - 24; ++i) {
        buf[pos++] = state->key_bytes[i] ^ mask;
    }
    buf[pos++] = ((uint8_t)(ts & 0xFF)) ^ mask;
    buf[pos++] = ((uint8_t)((ts >> 8) & 0xFF)) ^ mask;
    buf[pos++] = ((uint8_t)((ts >> 16) & 0xFF)) ^ mask;
    buf[pos++] = ((uint8_t)((ts >> 24) & 0xFF)) ^ mask;
    for (size_t i = 0; i < 16; ++i) buf[pos++] = digest[i] ^ mask;
    buf[pos++] = 3 ^ mask;

    return base64_encode(buf, pos, out_b64, out_sz) > 0;
}
