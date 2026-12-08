#ifndef RAVENX_SESSION_DPAPI_H
#define RAVENX_SESSION_DPAPI_H

#include "x_models.h"
#include <stdbool.h>
#include <stddef.h>

bool x_session_save(const char *path, const XSession *session);
bool x_session_load(const char *path, XSession *out_session);
bool x_session_format_cookie(const XSession *session, char *buf, size_t buf_size);

#endif /* RAVENX_SESSION_DPAPI_H */
