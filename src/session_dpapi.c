#include "session_dpapi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <wincrypt.h>
#endif

bool x_session_save(const char *path, const XSession *session) {
    if (!path || !session || !session->auth_token[0] || !session->ct0[0]) return false;

    char plain[512];
    int n = snprintf(plain, sizeof(plain), "%s\n%s\n", session->auth_token, session->ct0);
    if (n <= 0 || (size_t)n >= sizeof(plain)) return false;

#ifdef _WIN32
    DATA_BLOB in_blob = { (DWORD)n, (BYTE *)plain };
    DATA_BLOB out_blob = { 0, NULL };
    if (!CryptProtectData(&in_blob, L"RavenX Session", NULL, NULL, NULL,
                          CRYPTPROTECT_UI_FORBIDDEN, &out_blob)) {
        SecureZeroMemory(plain, sizeof(plain));
        return false;
    }
    SecureZeroMemory(plain, sizeof(plain));

    FILE *fp = fopen(path, "wb");
    if (!fp) { LocalFree(out_blob.pbData); return false; }
    bool ok = (fwrite(out_blob.pbData, 1, out_blob.cbData, fp) == out_blob.cbData);
    fclose(fp);
    LocalFree(out_blob.pbData);
    return ok;
#else
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    bool ok = (fwrite(plain, 1, (size_t)n, fp) == (size_t)n);
    fclose(fp);
    return ok;
#endif
}

bool x_session_load(const char *path, XSession *out_session) {
    if (!path || !out_session) return false;
    memset(out_session, 0, sizeof(*out_session));

    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    fseek(fp, 0, SEEK_END);
    long fsize = ftell(fp);
    if (fsize <= 0 || fsize > 65536) { fclose(fp); return false; }
    fseek(fp, 0, SEEK_SET);
    unsigned char *raw = (unsigned char *)malloc((size_t)fsize + 1);
    if (!raw) { fclose(fp); return false; }
    size_t rd = fread(raw, 1, (size_t)fsize, fp);
    fclose(fp);
    raw[rd] = '\0';

    char *text = NULL;
    size_t text_len = 0;

#ifdef _WIN32
    DATA_BLOB in_blob = { (DWORD)rd, (BYTE *)raw };
    DATA_BLOB out_blob = { 0, NULL };
    if (!CryptUnprotectData(&in_blob, NULL, NULL, NULL, NULL,
                            CRYPTPROTECT_UI_FORBIDDEN, &out_blob)) {
        free(raw);
        return false;
    }
    free(raw);
    text = (char *)malloc(out_blob.cbData + 1);
    if (!text) { LocalFree(out_blob.pbData); return false; }
    memcpy(text, out_blob.pbData, out_blob.cbData);
    text[out_blob.cbData] = '\0';
    text_len = out_blob.cbData;
    SecureZeroMemory(out_blob.pbData, out_blob.cbData);
    LocalFree(out_blob.pbData);
#else
    text = (char *)raw;
    text_len = rd;
#endif

    char *nl = strchr(text, '\n');
    if (nl) {
        *nl = '\0';
        char *ct0_start = nl + 1;
        char *nl2 = strchr(ct0_start, '\n');
        if (nl2) *nl2 = '\0';
        snprintf(out_session->auth_token, sizeof(out_session->auth_token), "%s", text);
        snprintf(out_session->ct0, sizeof(out_session->ct0), "%s", ct0_start);
        out_session->valid = (out_session->auth_token[0] != '\0' && out_session->ct0[0] != '\0');
    }

    memset(text, 0, text_len);
    free(text);
    return out_session->valid;
}

bool x_session_format_cookie(const XSession *session, char *buf, size_t buf_size) {
    if (!session || !session->valid || !buf || buf_size == 0) return false;
    int n = snprintf(buf, buf_size, "auth_token=%s; ct0=%s", session->auth_token, session->ct0);
    return (n > 0 && (size_t)n < buf_size);
}
