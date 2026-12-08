#ifndef RAVENX_MODELS_H
#define RAVENX_MODELS_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>

typedef enum XNavTab {
    X_NAV_HOME    = 0,
    X_NAV_SEARCH  = 1,
    X_NAV_NOTIFS  = 2,
    X_NAV_PROFILE = 3
} XNavTab;

typedef enum XFeedKind {
    X_FEED_FOR_YOU   = 0,
    X_FEED_FOLLOWING = 1,
    X_FEED_NOTIFS    = 2,
    X_FEED_PROFILE   = 3
} XFeedKind;

typedef enum XMediaType {
    X_MEDIA_NONE  = 0,
    X_MEDIA_PHOTO = 1,
    X_MEDIA_VIDEO = 2,
    X_MEDIA_GIF   = 3
} XMediaType;

typedef struct XTweet {
    char id[32];
    char author_id[32];
    char author_handle[64];
    char author_name[128];
    char author_avatar_url[256];
    char reposted_by[64];
    char text[4096];
    char created_at[48];
    char quoted_tweet_id[32];
    char quoted_author_name[128];
    char quoted_author_handle[64];
    char quoted_text[1024];
    char quoted_avatar_url[256];
    char quoted_created_at[48];
    bool quoted_verified;
    char media_url[512];
    XMediaType media_type;
    int32_t reply_count;
    int32_t retweet_count;
    int32_t like_count;
    int32_t bookmark_count;
    int32_t view_count;
    bool author_verified;
    bool favorited;
    bool retweeted;
    bool bookmarked;
    int64_t sort_index;
} XTweet;

typedef struct XTimelinePage {
    XTweet *tweets;
    size_t count;
    size_t capacity;
    char cursor_top[256];
    char cursor_bottom[256];
} XTimelinePage;

typedef struct XSession {
    char auth_token[128];
    char ct0[256];
    bool valid;
} XSession;

static inline void x_timeline_page_free(XTimelinePage *page) {
    if (!page) return;
    free(page->tweets);
    page->tweets = NULL;
    page->count = 0;
    page->capacity = 0;
}

#endif /* RAVENX_MODELS_H */
