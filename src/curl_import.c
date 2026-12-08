#include "curl_import.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static bool is_token_char(int c) {
    return isalnum(c) || c == '_' || c == '-' || c == '%' || c == '.' || c == '=' || c == '+';
}

static bool extract_cookie_value(const char *text, const char *key, char *out, size_t out_sz) {
    char pat[64];
    snprintf(pat, sizeof(pat), "%s=", key);
    const char *p = strstr(text, pat);
    while (p) {
        /* Ensure we matched a key boundary (start, space, semicolon, quote) */
        if (p == text || p[-1] == ' ' || p[-1] == ';' || p[-1] == '\'' || p[-1] == '"') {
            p += strlen(pat);
            size_t o = 0;
            while (*p && *p != ';' && *p != '\'' && *p != '"' && *p != '\r' && *p != '\n' &&
                   *p != '^' && !isspace((unsigned char)*p) && o + 1 < out_sz) {
                out[o++] = *p++;
            }
            out[o] = '\0';
            if (o > 0) return true;
        }
        p = strstr(p + 1, pat);
    }
    return false;
}

static bool extract_bearer(const char *text, char *out, size_t out_sz) {
    const char *p = strstr(text, "Bearer ");
    if (!p) p = strstr(text, "bearer ");
    if (!p) return false;
    p += 7;
    size_t o = 0;
    while (*p && *p != '\'' && *p != '"' && *p != '\r' && *p != '\n' &&
           *p != '^' && !isspace((unsigned char)*p) && o + 1 < out_sz) {
        out[o++] = *p++;
    }
    out[o] = '\0';
    return o > 16;
}

static bool extract_graphql_op(const char *text, char *out_qid, size_t qid_sz,
                               char *out_op, size_t op_sz) {
    const char *p = strstr(text, "/i/api/graphql/");
    if (!p) return false;
    p += strlen("/i/api/graphql/");

    size_t qi = 0;
    while (*p && *p != '/' && is_token_char((unsigned char)*p) && qi + 1 < qid_sz) {
        out_qid[qi++] = *p++;
    }
    out_qid[qi] = '\0';
    if (*p != '/' || qi == 0) return false;
    p++;

    size_t oi = 0;
    while (*p && isalnum((unsigned char)*p) && oi + 1 < op_sz) {
        out_op[oi++] = *p++;
    }
    out_op[oi] = '\0';
    return oi > 0;
}

bool x_curl_import_parse(const char *curl_text, XCurlImportResult *out) {
    if (!curl_text || !out) return false;
    memset(out, 0, sizeof(*out));

    bool has_auth = extract_cookie_value(curl_text, "auth_token",
                                         out->session.auth_token, sizeof(out->session.auth_token));
    bool has_ct0  = extract_cookie_value(curl_text, "ct0",
                                         out->session.ct0, sizeof(out->session.ct0));

    /* Fallback: x-csrf-token header if ct0 wasn't in cookie string */
    if (!has_ct0) {
        const char *csrf = strstr(curl_text, "x-csrf-token:");
        if (!csrf) csrf = strstr(curl_text, "X-Csrf-Token:");
        if (csrf) {
            csrf += 13;
            while (*csrf == ' ') csrf++;
            size_t o = 0;
            while (*csrf && isxdigit((unsigned char)*csrf) && o + 1 < sizeof(out->session.ct0)) {
                out->session.ct0[o++] = *csrf++;
            }
            out->session.ct0[o] = '\0';
            has_ct0 = (o > 0);
        }
    }

    extract_bearer(curl_text, out->bearer_token, sizeof(out->bearer_token));
    extract_graphql_op(curl_text, out->query_id, sizeof(out->query_id),
                       out->operation_name, sizeof(out->operation_name));

    out->session.valid = (has_auth && has_ct0);
    return out->session.valid;
}
