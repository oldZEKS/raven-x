#ifndef RAVENX_GRAPHQL_H
#define RAVENX_GRAPHQL_H

#include "x_models.h"
#include "http_winhttp.h"
#include "tx_id.h"
#include <stdbool.h>

typedef struct XGraphQLConfig {
    char bearer_token[256];
    char home_timeline_id[64];
    char home_latest_id[64];
    char tweet_detail_id[64];
    char user_by_screen_name_id[64];
    char user_tweets_id[64];
    char create_tweet_id[64];
    char favorite_tweet_id[64];
    char unfavorite_tweet_id[64];
    char create_retweet_id[64];
    char delete_retweet_id[64];
    char create_bookmark_id[64];
    char delete_bookmark_id[64];
    char search_timeline_id[64];
    char create_friendship_id[64];
    char destroy_friendship_id[64];
    char bookmarks_id[64];
    char delete_tweet_id[64];
    char features_json[4096];
    bool loaded;
} XGraphQLConfig;

bool x_graphql_load_config(const char *cache_path, const char *fallback_path, XGraphQLConfig *out_cfg);
bool x_graphql_save_config(const char *cache_path, const XGraphQLConfig *cfg);
bool x_graphql_discover_ids(XHttpClient *http, XGraphQLConfig *cfg);

bool x_graphql_fetch_timeline(XHttpClient *http, const XGraphQLConfig *cfg,
                              const XSession *session, const XTxIdState *tx_state,
                              XFeedKind feed, const char *cursor,
                              XTimelinePage *out_page, int *out_http_status);

/* Mutations: Like, Repost, Bookmark, Post / Reply */
bool x_graphql_toggle_like(XHttpClient *http, const XGraphQLConfig *cfg,
                           const XSession *session, const XTxIdState *tx_state,
                           const char *tweet_id, bool do_like, int *out_http_status);

bool x_graphql_toggle_repost(XHttpClient *http, const XGraphQLConfig *cfg,
                             const XSession *session, const XTxIdState *tx_state,
                             const char *tweet_id, bool do_repost, int *out_http_status);

bool x_graphql_toggle_bookmark(XHttpClient *http, const XGraphQLConfig *cfg,
                               const XSession *session, const XTxIdState *tx_state,
                               const char *tweet_id, bool do_bookmark, int *out_http_status);

bool x_graphql_toggle_follow(XHttpClient *http, const XGraphQLConfig *cfg,
                             const XSession *session, const XTxIdState *tx_state,
                             const char *user_id, bool do_follow, int *out_http_status);

bool x_graphql_create_tweet(XHttpClient *http, const XGraphQLConfig *cfg,
                            const XSession *session, const XTxIdState *tx_state,
                            const char *text, const char *reply_to_id,
                            const char *quote_url, const char *media_id,
                            int *out_http_status);

bool x_graphql_search_tweets(XHttpClient *http, const XGraphQLConfig *cfg,
                             const XSession *session, const XTxIdState *tx_state,
                             const char *query, const char *product,
                             XTimelinePage *out_page, int *out_http_status);

bool x_graphql_fetch_bookmarks(XHttpClient *http, const XGraphQLConfig *cfg,
                               const XSession *session, const XTxIdState *tx_state,
                               XTimelinePage *out_page, int *out_http_status);

bool x_graphql_delete_tweet(XHttpClient *http, const XGraphQLConfig *cfg,
                            const XSession *session, const XTxIdState *tx_state,
                            const char *tweet_id, int *out_http_status);

bool x_graphql_mute_user(XHttpClient *http, const XGraphQLConfig *cfg,
                         const XSession *session, const char *user_id,
                         bool do_mute, int *out_http_status);

bool x_graphql_block_user(XHttpClient *http, const XGraphQLConfig *cfg,
                          const XSession *session, const char *user_id,
                          bool do_block, int *out_http_status);

typedef struct XUserProfile {
    char id[32];
    char handle[64];
    char name[128];
    char avatar_url[256];
    char bio[512];
    char location[128];
    char joined[16];
    int32_t followers;
    int32_t following;
    bool verified;
} XUserProfile;

typedef struct XViewer {
    char id[32];
    char handle[64];
    char name[128];
    char avatar_url[256];
    char bio[512];
} XViewer;

bool x_graphql_fetch_viewer(XHttpClient *http, const XGraphQLConfig *cfg,
                            const XSession *session, XViewer *out_viewer,
                            int *out_http_status);

bool x_graphql_update_profile(XHttpClient *http, const XGraphQLConfig *cfg,
                              const XSession *session, const char *name,
                              const char *bio, int *out_http_status);

bool x_graphql_fetch_profile(XHttpClient *http, const XGraphQLConfig *cfg,
                             const XSession *session, const XTxIdState *tx_state,
                             const char *screen_name, XUserProfile *out_profile,
                             int *out_http_status);

bool x_graphql_fetch_user_tweets(XHttpClient *http, const XGraphQLConfig *cfg,
                                 const XSession *session, const XTxIdState *tx_state,
                                 const char *user_id, XTimelinePage *out_page,
                                 int *out_http_status);

typedef struct XNotifItem {
    char message[256];
    char subtext[256];
    char icon_kind[24];
    char tweet_id[32];
    char avatar_url[256];
} XNotifItem;

bool x_graphql_fetch_thread(XHttpClient *http, const XGraphQLConfig *cfg,
                            const XSession *session, const XTxIdState *tx_state,
                            const char *tweet_id, XTweet *out_focal,
                            XTimelinePage *out_replies, int *out_http_status);

typedef struct XNotifList {
    XNotifItem *items;
    size_t count;
} XNotifList;

bool x_graphql_fetch_notifications(XHttpClient *http, const XGraphQLConfig *cfg,
                                   const XSession *session, bool mentions_only,
                                   XNotifList *out_list, int *out_http_status);

bool x_graphql_parse_timeline_json(const char *json, size_t json_len, XTimelinePage *out_page);

#endif /* RAVENX_GRAPHQL_H */
