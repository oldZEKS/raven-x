#include "paths.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
static bool ensure_dir(const char *path) {
    if (CreateDirectoryA(path, NULL)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
}
#else
#include <sys/stat.h>
#include <errno.h>
static bool ensure_dir(const char *path) {
    if (mkdir(path, 0700) == 0) return true;
    return errno == EEXIST;
}
#endif

bool x_paths_init(XAppPaths *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));

#ifdef _WIN32
    char local_app[MAX_PATH] = {0};
    if (SUCCEEDED(SHGetFolderPathA(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, local_app))) {
        snprintf(out->root_dir, sizeof(out->root_dir), "%s\\RavenX", local_app);
    } else {
        snprintf(out->root_dir, sizeof(out->root_dir), ".\\RavenXData");
    }
    ensure_dir(out->root_dir);
    snprintf(out->media_dir, sizeof(out->media_dir), "%s\\media", out->root_dir);
    ensure_dir(out->media_dir);
    snprintf(out->db_path, sizeof(out->db_path), "%s\\cache.db", out->root_dir);
    snprintf(out->session_path, sizeof(out->session_path), "%s\\session.bin", out->root_dir);
    snprintf(out->graphql_cache_path, sizeof(out->graphql_cache_path), "%s\\graphql_ids.json", out->root_dir);
    snprintf(out->tx_cache_path, sizeof(out->tx_cache_path), "%s\\tx_cache.bin", out->root_dir);
    snprintf(out->graphql_default_path, sizeof(out->graphql_default_path), "config\\graphql_ids.json");
    snprintf(out->ui_main_path, sizeof(out->ui_main_path), "ui\\main.xml");
#else
    const char *home = getenv("HOME");
    snprintf(out->root_dir, sizeof(out->root_dir), "%s/.local/share/ravenx", home ? home : "/tmp");
    ensure_dir(out->root_dir);
    snprintf(out->media_dir, sizeof(out->media_dir), "%s/media", out->root_dir);
    ensure_dir(out->media_dir);
    snprintf(out->db_path, sizeof(out->db_path), "%s/cache.db", out->root_dir);
    snprintf(out->session_path, sizeof(out->session_path), "%s/session.bin", out->root_dir);
    snprintf(out->graphql_cache_path, sizeof(out->graphql_cache_path), "%s/graphql_ids.json", out->root_dir);
    snprintf(out->tx_cache_path, sizeof(out->tx_cache_path), "%s/tx_cache.bin", out->root_dir);
    snprintf(out->graphql_default_path, sizeof(out->graphql_default_path), "config/graphql_ids.json");
    snprintf(out->ui_main_path, sizeof(out->ui_main_path), "ui/main.xml");
#endif
    return true;
}
