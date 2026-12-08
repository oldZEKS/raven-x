#ifndef RAVENX_HTTP_WINHTTP_H
#define RAVENX_HTTP_WINHTTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct XHttpClient XHttpClient;

typedef struct XHttpResponse {
    int status_code;
    char *body;
    size_t body_len;
} XHttpResponse;

typedef struct XMultipartPart {
    const char *name;      /* form field name */
    const char *value;     /* text value, when data is NULL */
    const char *filename;  /* file part name, when data is set */
    const char *data;      /* binary payload */
    size_t      len;
} XMultipartPart;

XHttpClient *x_http_create(void);
void         x_http_destroy(XHttpClient *client);
bool         x_http_get(XHttpClient *client, const char *url,
                        const char *extra_headers, XHttpResponse *out_res);
bool         x_http_post_json(XHttpClient *client, const char *url,
                              const char *extra_headers, const char *json_body,
                              XHttpResponse *out_res);
bool         x_http_post_multipart(XHttpClient *client, const char *url,
                                   const char *extra_headers,
                                   const XMultipartPart *parts, size_t part_count,
                                   XHttpResponse *out_res);
int64_t      x_http_head_size(XHttpClient *client, const char *url);
bool         x_http_download_file(XHttpClient *client, const char *url, const char *dest_path);
void         x_http_response_free(XHttpResponse *res);

#endif /* RAVENX_HTTP_WINHTTP_H */
