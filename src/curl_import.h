#ifndef RAVENX_CURL_IMPORT_H
#define RAVENX_CURL_IMPORT_H

#include "x_models.h"
#include <stdbool.h>

typedef struct XCurlImportResult {
    XSession session;
    char     bearer_token[256];
    char     operation_name[64];
    char     query_id[64];
} XCurlImportResult;

/*
 * Parses a Chrome DevTools "Copy as cURL (bash)" or "Copy as cURL (cmd)" string.
 * Extracts auth_token, ct0, Bearer token, and any GraphQL query_id/operation_name
 * present in the URL.
 */
bool x_curl_import_parse(const char *curl_text, XCurlImportResult *out);

#endif /* RAVENX_CURL_IMPORT_H */
