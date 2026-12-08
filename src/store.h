#ifndef RAVENX_STORE_H
#define RAVENX_STORE_H

#include "x_models.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct XStore XStore;

XStore *x_store_open(const char *db_path);
void    x_store_close(XStore *store);

bool    x_store_save_timeline_page(XStore *store, XFeedKind feed, const XTimelinePage *page);
bool    x_store_load_timeline(XStore *store, XFeedKind feed, const char *filter_query,
                              int limit, XTimelinePage *out_page);
bool    x_store_load_bookmarks(XStore *store, int limit, XTimelinePage *out_page);
bool    x_store_delete_tweet(XStore *store, const char *tweet_id);
bool    x_store_get_cursor(XStore *store, XFeedKind feed,
                           char *out_bottom, size_t bottom_sz, int64_t *out_updated_at);
int64_t x_store_tweet_count(XStore *store);
bool    x_store_update_interaction(XStore *store, const char *tweet_id,
                                   bool favorited, int32_t like_count,
                                   bool retweeted, int32_t retweet_count,
                                   bool bookmarked);
bool    x_store_media_touch(XStore *store, const char *url, const char *local_path, int64_t byte_size);
bool    x_store_media_lookup(XStore *store, const char *url, char *out_path, size_t out_path_sz);
bool    x_store_media_lookup_ex(XStore *store, const char *url, char *out_path, size_t out_path_sz, int64_t *out_byte_size);
size_t  x_store_media_evict_lru(XStore *store, int64_t max_bytes);
bool    x_store_media_stats(XStore *store, int64_t *out_bytes, int64_t *out_count);
size_t  x_store_media_clear(XStore *store);
typedef struct XAccountSuggestion {
    char id[32];
    char handle[64];
    char name[128];
    char avatar_url[256];
    bool verified;
} XAccountSuggestion;

size_t  x_store_search_accounts(XStore *store, const char *query, XAccountSuggestion *out_users, size_t max_users);

#endif /* RAVENX_STORE_H */
