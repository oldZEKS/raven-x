#ifndef RAVENX_MEDIA_CACHE_H
#define RAVENX_MEDIA_CACHE_H

#include "http_winhttp.h"
#include "store.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* avatar_px = 0 -> full media (rounded photo or mp4); 40 -> main circular avatar; 18 -> mini quote avatar */
bool x_media_cache_resolve(XStore *store, XHttpClient *http, const char *media_dir,
                           const char *url, int avatar_px,
                           char *out_local_path, size_t out_sz);

bool x_media_cache_blurred_preview(XStore *store, XHttpClient *http, const char *media_dir,
                                   const char *url, bool is_video,
                                   char *out_preview_path, size_t out_sz,
                                   int64_t *out_full_bytes);

#endif /* RAVENX_MEDIA_CACHE_H */
