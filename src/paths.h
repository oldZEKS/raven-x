#ifndef RAVENX_PATHS_H
#define RAVENX_PATHS_H

#include <stdbool.h>

typedef struct XAppPaths {
    char root_dir[512];
    char db_path[512];
    char media_dir[512];
    char session_path[512];
    char graphql_cache_path[512];
    char graphql_default_path[512];
    char tx_cache_path[512];
    char ui_main_path[512];
} XAppPaths;

bool x_paths_init(XAppPaths *out);

#endif /* RAVENX_PATHS_H */
