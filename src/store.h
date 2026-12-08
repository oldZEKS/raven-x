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
bool    x_store_get_cursor(XStore *store, XFeedKind feed,
                           char *out_bottom, size_t bottom_sz, int64_t *out_updated_at);
int64_t x_store_tweet_count(XStore *store);
bool    x_store_update_interaction(XStore *store, const char *tweet_id,
                                   bool favorited, int32_t like_count,
                                   bool retweeted, int32_t retweet_count,
                                   bool bookmarked);
bool    x_store_media_touch(XStore *store, const char *url, const char *local_path, int64_t byte_size);
bool    x_store_media_lookup(XStore *store, const char *url, char *out_path, size_t out_path_sz);

#endif /* RAVENX_STORE_H */
