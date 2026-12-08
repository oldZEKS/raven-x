#include "store.h"
#include <sqlite3.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
struct XStore { sqlite3 *db; CRITICAL_SECTION lock; };
static void store_lock(XStore *s)   { EnterCriticalSection(&s->lock); }
static void store_unlock(XStore *s) { LeaveCriticalSection(&s->lock); }
static void store_lock_init(XStore *s) { InitializeCriticalSection(&s->lock); }
static void store_lock_free(XStore *s) { DeleteCriticalSection(&s->lock); }
#else
#include <pthread.h>
struct XStore { sqlite3 *db; pthread_mutex_t lock; };
static void store_lock(XStore *s)   { pthread_mutex_lock(&s->lock); }
static void store_unlock(XStore *s) { pthread_mutex_unlock(&s->lock); }
static void store_lock_init(XStore *s) { pthread_mutex_init(&s->lock, NULL); }
static void store_lock_free(XStore *s) { pthread_mutex_destroy(&s->lock); }
#endif

static const char *SCHEMA_SQL =
    "PRAGMA journal_mode=WAL;"
    "PRAGMA synchronous=NORMAL;"
    "PRAGMA cache_size=-16000;"
    "PRAGMA temp_store=MEMORY;"
    "PRAGMA mmap_size=67108864;"
    "CREATE TABLE IF NOT EXISTS tweets ("
    "  id TEXT PRIMARY KEY,"
    "  author_id TEXT NOT NULL,"
    "  author_handle TEXT NOT NULL,"
    "  author_name TEXT NOT NULL,"
    "  author_avatar_url TEXT NOT NULL,"
    "  reposted_by TEXT NOT NULL DEFAULT '',"
    "  text TEXT NOT NULL,"
    "  created_at TEXT NOT NULL,"
    "  quoted_tweet_id TEXT NOT NULL DEFAULT '',"
    "  quoted_author_name TEXT NOT NULL DEFAULT '',"
    "  quoted_author_handle TEXT NOT NULL DEFAULT '',"
    "  quoted_text TEXT NOT NULL DEFAULT '',"
    "  quoted_avatar_url TEXT NOT NULL DEFAULT '',"
    "  quoted_created_at TEXT NOT NULL DEFAULT '',"
    "  quoted_verified INTEGER NOT NULL DEFAULT 0,"
    "  media_url TEXT NOT NULL DEFAULT '',"
    "  media_type INTEGER NOT NULL DEFAULT 0,"
    "  reply_count INTEGER NOT NULL DEFAULT 0,"
    "  retweet_count INTEGER NOT NULL DEFAULT 0,"
    "  like_count INTEGER NOT NULL DEFAULT 0,"
    "  bookmark_count INTEGER NOT NULL DEFAULT 0,"
    "  view_count INTEGER NOT NULL DEFAULT 0,"
    "  author_verified INTEGER NOT NULL DEFAULT 0,"
    "  favorited INTEGER NOT NULL DEFAULT 0,"
    "  retweeted INTEGER NOT NULL DEFAULT 0,"
    "  bookmarked INTEGER NOT NULL DEFAULT 0,"
    "  fetched_at INTEGER NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS timeline_entries ("
    "  feed_kind INTEGER NOT NULL,"
    "  tweet_id TEXT NOT NULL,"
    "  sort_index INTEGER NOT NULL,"
    "  PRIMARY KEY (feed_kind, tweet_id)"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_timeline_sort ON timeline_entries (feed_kind, sort_index DESC);"
    "CREATE TABLE IF NOT EXISTS cursors ("
    "  feed_kind INTEGER PRIMARY KEY,"
    "  cursor_top TEXT NOT NULL DEFAULT '',"
    "  cursor_bottom TEXT NOT NULL DEFAULT '',"
    "  updated_at INTEGER NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS media_cache ("
    "  url TEXT PRIMARY KEY,"
    "  local_path TEXT NOT NULL,"
    "  byte_size INTEGER NOT NULL,"
    "  last_access INTEGER NOT NULL"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_tweets_bookmarked ON tweets (bookmarked, fetched_at DESC) WHERE bookmarked = 1;"
    "CREATE INDEX IF NOT EXISTS idx_media_cache_lru ON media_cache (last_access ASC);";

/* Safe migrations for existing cache.db files created by earlier builds */
static const char *MIGRATIONS[] = {
    "ALTER TABLE tweets ADD COLUMN reposted_by TEXT NOT NULL DEFAULT '';",
    "ALTER TABLE tweets ADD COLUMN quoted_author_name TEXT NOT NULL DEFAULT '';",
    "ALTER TABLE tweets ADD COLUMN quoted_author_handle TEXT NOT NULL DEFAULT '';",
    "ALTER TABLE tweets ADD COLUMN quoted_text TEXT NOT NULL DEFAULT '';",
    "ALTER TABLE tweets ADD COLUMN view_count INTEGER NOT NULL DEFAULT 0;",
    "ALTER TABLE tweets ADD COLUMN author_verified INTEGER NOT NULL DEFAULT 0;",
    "ALTER TABLE tweets ADD COLUMN quoted_avatar_url TEXT NOT NULL DEFAULT '';",
    "ALTER TABLE tweets ADD COLUMN quoted_created_at TEXT NOT NULL DEFAULT '';",
    "ALTER TABLE tweets ADD COLUMN quoted_verified INTEGER NOT NULL DEFAULT 0;"
};

XStore *x_store_open(const char *db_path) {
    if (!db_path) return NULL;
    XStore *store = (XStore *)calloc(1, sizeof(XStore));
    if (!store) return NULL;
    store_lock_init(store);
    if (sqlite3_open(db_path, &store->db) != SQLITE_OK) {
        sqlite3_close(store->db);
        free(store);
        return NULL;
    }
    sqlite3_busy_timeout(store->db, 3000);
    char *err = NULL;
    if (sqlite3_exec(store->db, SCHEMA_SQL, NULL, NULL, &err) != SQLITE_OK) {
        sqlite3_free(err);
        sqlite3_close(store->db);
        free(store);
        return NULL;
    }
    for (size_t i = 0; i < sizeof(MIGRATIONS) / sizeof(MIGRATIONS[0]); ++i) {
        sqlite3_exec(store->db, MIGRATIONS[i], NULL, NULL, NULL);
    }
    /* One-time purge of any rows corrupted during an earlier mismatched-struct build */
    sqlite3_exec(store->db,
        "DELETE FROM tweets WHERE text LIKE '%\"__typename\"%' OR reposted_by LIKE '%{%' OR author_handle LIKE '%\"%';"
        "DELETE FROM timeline_entries WHERE tweet_id NOT IN (SELECT id FROM tweets);",
        NULL, NULL, NULL);
    return store;
}

void x_store_close(XStore *store) {
    if (!store) return;
    store_lock(store);
    if (store->db) sqlite3_close(store->db);
    store->db = NULL;
    store_unlock(store);
    store_lock_free(store);
    free(store);
}

bool x_store_save_timeline_page(XStore *store, XFeedKind feed, const XTimelinePage *page) {
    if (!store || !store->db || !page) return false;
    store_lock(store);
    const int64_t now = (int64_t)time(NULL);
    sqlite3_exec(store->db, "BEGIN IMMEDIATE;", NULL, NULL, NULL);

    const char *sql_tweet =
        "INSERT INTO tweets ("
        "  id, author_id, author_handle, author_name, author_avatar_url, reposted_by,"
        "  text, created_at, quoted_tweet_id, quoted_author_name, quoted_author_handle, quoted_text,"
        "  media_url, media_type, reply_count, retweet_count, like_count, bookmark_count,"
        "  favorited, retweeted, bookmarked, fetched_at, view_count, author_verified, quoted_avatar_url, quoted_created_at, quoted_verified"
        ") VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17,?18,?19,?20,?21,?22,?23,?24,?25,?26,?27) "
        "ON CONFLICT(id) DO UPDATE SET "
        "  author_handle=CASE WHEN excluded.author_handle != '' THEN excluded.author_handle ELSE tweets.author_handle END,"
        "  author_name=CASE WHEN excluded.author_name != '' THEN excluded.author_name ELSE tweets.author_name END,"
        "  author_avatar_url=CASE WHEN excluded.author_avatar_url != '' THEN excluded.author_avatar_url ELSE tweets.author_avatar_url END,"
        "  reposted_by=excluded.reposted_by,"
        "  text=excluded.text,"
        "  quoted_author_name=excluded.quoted_author_name,"
        "  quoted_author_handle=excluded.quoted_author_handle,"
        "  quoted_text=excluded.quoted_text, quoted_avatar_url=excluded.quoted_avatar_url, quoted_created_at=excluded.quoted_created_at, quoted_verified=excluded.quoted_verified,"
        "  reply_count=excluded.reply_count, retweet_count=excluded.retweet_count,"
        "  like_count=excluded.like_count, bookmark_count=excluded.bookmark_count, view_count=excluded.view_count, author_verified=excluded.author_verified,"
        "  fetched_at=excluded.fetched_at;";

    const char *sql_entry =
        "INSERT INTO timeline_entries (feed_kind, tweet_id, sort_index) VALUES (?1, ?2, ?3) "
        "ON CONFLICT(feed_kind, tweet_id) DO UPDATE SET sort_index=excluded.sort_index;";

    sqlite3_stmt *st_tweet = NULL, *st_entry = NULL;
    if (sqlite3_prepare_v2(store->db, sql_tweet, -1, &st_tweet, NULL) != SQLITE_OK ||
        sqlite3_prepare_v2(store->db, sql_entry, -1, &st_entry, NULL) != SQLITE_OK) {
        if (st_tweet) sqlite3_finalize(st_tweet);
        if (st_entry) sqlite3_finalize(st_entry);
        sqlite3_exec(store->db, "ROLLBACK;", NULL, NULL, NULL);
        store_unlock(store);
        return false;
    }

    for (size_t i = 0; i < page->count; ++i) {
        const XTweet *t = &page->tweets[i];
        sqlite3_reset(st_tweet);
        sqlite3_bind_text(st_tweet, 1, t->id, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st_tweet, 2, t->author_id, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st_tweet, 3, t->author_handle, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st_tweet, 4, t->author_name, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st_tweet, 5, t->author_avatar_url, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st_tweet, 6, t->reposted_by, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st_tweet, 7, t->text, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st_tweet, 8, t->created_at, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st_tweet, 9, t->quoted_tweet_id, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st_tweet, 10, t->quoted_author_name, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st_tweet, 11, t->quoted_author_handle, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st_tweet, 12, t->quoted_text, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st_tweet, 13, t->media_url, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st_tweet, 14, (int)t->media_type);
        sqlite3_bind_int(st_tweet, 15, t->reply_count);
        sqlite3_bind_int(st_tweet, 16, t->retweet_count);
        sqlite3_bind_int(st_tweet, 17, t->like_count);
        sqlite3_bind_int(st_tweet, 18, t->bookmark_count);
        sqlite3_bind_int(st_tweet, 19, t->favorited ? 1 : 0);
        sqlite3_bind_int(st_tweet, 20, t->retweeted ? 1 : 0);
        sqlite3_bind_int(st_tweet, 21, t->bookmarked ? 1 : 0);
        sqlite3_bind_int64(st_tweet, 22, now);
        sqlite3_bind_int(st_tweet, 23, t->view_count);
        sqlite3_bind_int(st_tweet, 24, t->author_verified ? 1 : 0);
        sqlite3_bind_text(st_tweet, 25, t->quoted_avatar_url, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st_tweet, 26, t->quoted_created_at, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st_tweet, 27, t->quoted_verified ? 1 : 0);
        sqlite3_step(st_tweet);

        sqlite3_reset(st_entry);
        sqlite3_bind_int(st_entry, 1, (int)feed);
        sqlite3_bind_text(st_entry, 2, t->id, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st_entry, 3, t->sort_index ? t->sort_index : (now * 1000 - (int64_t)i));
        sqlite3_step(st_entry);
    }

    sqlite3_finalize(st_tweet);
    sqlite3_finalize(st_entry);
    if (page->cursor_top[0] || page->cursor_bottom[0]) {
        const char *sql_cur =
            "INSERT INTO cursors (feed_kind, cursor_top, cursor_bottom, updated_at) "
            "VALUES (?1, ?2, ?3, ?4) "
            "ON CONFLICT(feed_kind) DO UPDATE SET "
            "  cursor_top=CASE WHEN excluded.cursor_top != '' THEN excluded.cursor_top ELSE cursors.cursor_top END,"
            "  cursor_bottom=CASE WHEN excluded.cursor_bottom != '' THEN excluded.cursor_bottom ELSE cursors.cursor_bottom END,"
            "  updated_at=excluded.updated_at;";
        sqlite3_stmt *st_cur = NULL;
        if (sqlite3_prepare_v2(store->db, sql_cur, -1, &st_cur, NULL) == SQLITE_OK) {
            sqlite3_bind_int(st_cur, 1, (int)feed);
            sqlite3_bind_text(st_cur, 2, page->cursor_top, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st_cur, 3, page->cursor_bottom, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st_cur, 4, now);
            sqlite3_step(st_cur);
            sqlite3_finalize(st_cur);
        }
    }

    bool ok = (sqlite3_exec(store->db, "COMMIT;", NULL, NULL, NULL) == SQLITE_OK);
    store_unlock(store);
    return ok;
}

static void copy_col(sqlite3_stmt *st, int col, char *dst, size_t sz) {
    const unsigned char *s = sqlite3_column_text(st, col);
    if (s) snprintf(dst, sz, "%s", (const char *)s);
    else if (sz) dst[0] = '\0';
}

bool x_store_load_timeline(XStore *store, XFeedKind feed, const char *filter_query,
                           int limit, XTimelinePage *out_page) {
    if (!store || !store->db || !out_page) return false;
    memset(out_page, 0, sizeof(*out_page));
    if (limit <= 0) limit = 50;

    bool has_filter = (filter_query && filter_query[0] != '\0');
    const char *sql = has_filter
        ? "SELECT t.id, t.author_id, t.author_handle, t.author_name, t.author_avatar_url, t.reposted_by,"
          "       t.text, t.created_at, t.quoted_tweet_id, t.quoted_author_name, t.quoted_author_handle, t.quoted_text,"
          "       t.media_url, t.media_type, t.reply_count, t.retweet_count, t.like_count, t.bookmark_count,"
          "       t.favorited, t.retweeted, t.bookmarked, e.sort_index, t.view_count, t.author_verified, t.quoted_avatar_url, t.quoted_created_at, t.quoted_verified "
          "FROM timeline_entries e JOIN tweets t ON t.id = e.tweet_id "
          "WHERE e.feed_kind = ?1 AND (t.text LIKE ?2 OR t.author_handle LIKE ?2 OR t.author_name LIKE ?2) "
          "ORDER BY e.sort_index DESC LIMIT ?3;"
        : "SELECT t.id, t.author_id, t.author_handle, t.author_name, t.author_avatar_url, t.reposted_by,"
          "       t.text, t.created_at, t.quoted_tweet_id, t.quoted_author_name, t.quoted_author_handle, t.quoted_text,"
          "       t.media_url, t.media_type, t.reply_count, t.retweet_count, t.like_count, t.bookmark_count,"
          "       t.favorited, t.retweeted, t.bookmarked, e.sort_index, t.view_count, t.author_verified, t.quoted_avatar_url, t.quoted_created_at, t.quoted_verified "
          "FROM timeline_entries e JOIN tweets t ON t.id = e.tweet_id "
          "WHERE e.feed_kind = ?1 ORDER BY e.sort_index DESC LIMIT ?2;";

    sqlite3_stmt *st = NULL;
    store_lock(store);
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, NULL) != SQLITE_OK) { store_unlock(store); return false; }

    char pat[256];
    sqlite3_bind_int(st, 1, (int)feed);
    if (has_filter) {
        snprintf(pat, sizeof(pat), "%%%s%%", filter_query);
        sqlite3_bind_text(st, 2, pat, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 3, limit);
    } else {
        sqlite3_bind_int(st, 2, limit);
    }

    out_page->tweets = (XTweet *)calloc((size_t)limit, sizeof(XTweet));
    if (!out_page->tweets) { sqlite3_finalize(st); store_unlock(store); return false; }
    out_page->capacity = (size_t)limit;

    while (sqlite3_step(st) == SQLITE_ROW && out_page->count < out_page->capacity) {
        XTweet *t = &out_page->tweets[out_page->count++];
        copy_col(st, 0, t->id, sizeof(t->id));
        copy_col(st, 1, t->author_id, sizeof(t->author_id));
        copy_col(st, 2, t->author_handle, sizeof(t->author_handle));
        copy_col(st, 3, t->author_name, sizeof(t->author_name));
        copy_col(st, 4, t->author_avatar_url, sizeof(t->author_avatar_url));
        copy_col(st, 5, t->reposted_by, sizeof(t->reposted_by));
        copy_col(st, 6, t->text, sizeof(t->text));
        copy_col(st, 7, t->created_at, sizeof(t->created_at));
        copy_col(st, 8, t->quoted_tweet_id, sizeof(t->quoted_tweet_id));
        copy_col(st, 9, t->quoted_author_name, sizeof(t->quoted_author_name));
        copy_col(st, 10, t->quoted_author_handle, sizeof(t->quoted_author_handle));
        copy_col(st, 11, t->quoted_text, sizeof(t->quoted_text));
        copy_col(st, 12, t->media_url, sizeof(t->media_url));
        t->media_type     = (XMediaType)sqlite3_column_int(st, 13);
        t->reply_count    = sqlite3_column_int(st, 14);
        t->retweet_count  = sqlite3_column_int(st, 15);
        t->like_count     = sqlite3_column_int(st, 16);
        t->bookmark_count = sqlite3_column_int(st, 17);
        t->favorited      = sqlite3_column_int(st, 18) != 0;
        t->retweeted      = sqlite3_column_int(st, 19) != 0;
        t->bookmarked     = sqlite3_column_int(st, 20) != 0;
        t->sort_index      = sqlite3_column_int64(st, 21);
        t->view_count      = sqlite3_column_int(st, 22);
        t->author_verified = sqlite3_column_int(st, 23) != 0;
        copy_col(st, 24, t->quoted_avatar_url, sizeof(t->quoted_avatar_url));
        copy_col(st, 25, t->quoted_created_at, sizeof(t->quoted_created_at));
        t->quoted_verified = sqlite3_column_int(st, 26) != 0;
    }
    sqlite3_finalize(st);
    store_unlock(store);
    return true;
}

int64_t x_store_tweet_count(XStore *store) {
    if (!store || !store->db) return 0;
    sqlite3_stmt *st = NULL;
    int64_t count = 0;
    if (sqlite3_prepare_v2(store->db, "SELECT COUNT(*) FROM tweets;", -1, &st, NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) count = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    return count;
}

bool x_store_media_touch(XStore *store, const char *url, const char *local_path, int64_t byte_size) {
    if (!store || !store->db || !url || !local_path) return false;
    store_lock(store);
    const char *sql =
        "INSERT INTO media_cache (url, local_path, byte_size, last_access) VALUES (?1,?2,?3,?4) "
        "ON CONFLICT(url) DO UPDATE SET local_path=excluded.local_path, byte_size=excluded.byte_size, last_access=excluded.last_access;";
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, NULL) != SQLITE_OK) { store_unlock(store); return false; }
    sqlite3_bind_text(st, 1, url, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, local_path, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, byte_size);
    sqlite3_bind_int64(st, 4, (int64_t)time(NULL));
    bool ok = (sqlite3_step(st) == SQLITE_DONE);
    sqlite3_finalize(st);
    store_unlock(store);
    return ok;
}

bool x_store_media_lookup_ex(XStore *store, const char *url,
                             char *out_path, size_t out_path_sz, int64_t *out_byte_size) {
    if (!store || !store->db || !url || !out_path) return false;
    if (out_byte_size) *out_byte_size = -1;
    store_lock(store);
    const char *sql = "SELECT local_path, byte_size FROM media_cache WHERE url = ?1;";
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, NULL) != SQLITE_OK) { store_unlock(store); return false; }
    sqlite3_bind_text(st, 1, url, -1, SQLITE_TRANSIENT);
    bool found = false;
    if (sqlite3_step(st) == SQLITE_ROW) {
        copy_col(st, 0, out_path, out_path_sz);
        if (out_byte_size) *out_byte_size = sqlite3_column_int64(st, 1);
        found = (out_path[0] != '\0');
    }
    sqlite3_finalize(st);
    store_unlock(store);
    return found;
}

bool x_store_media_lookup(XStore *store, const char *url, char *out_path, size_t out_path_sz) {
    return x_store_media_lookup_ex(store, url, out_path, out_path_sz, NULL);
}

size_t x_store_media_evict_lru(XStore *store, int64_t max_bytes) {
    if (!store || !store->db || max_bytes <= 0) return 0;
    store_lock(store);
    int64_t total = 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(store->db, "SELECT COALESCE(SUM(byte_size), 0) FROM media_cache;", -1, &st, NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) total = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    if (total <= max_bytes) { store_unlock(store); return 0; }

    int64_t target = (max_bytes * 85) / 100;
    size_t evicted = 0;
    const char *q = "SELECT url, local_path, byte_size FROM media_cache ORDER BY last_access ASC LIMIT 256;";
    if (sqlite3_prepare_v2(store->db, q, -1, &st, NULL) == SQLITE_OK) {
        char urls[256][540];
        char paths[256][512];
        int64_t sizes[256];
        size_t n = 0;
        while (sqlite3_step(st) == SQLITE_ROW && n < 256 && total > target) {
            copy_col(st, 0, urls[n], sizeof(urls[n]));
            copy_col(st, 1, paths[n], sizeof(paths[n]));
            sizes[n] = sqlite3_column_int64(st, 2);
            if (sizes[n] > 0) total -= sizes[n];
            n++;
        }
        sqlite3_finalize(st);
        if (n > 0) {
            sqlite3_exec(store->db, "BEGIN IMMEDIATE;", NULL, NULL, NULL);
            sqlite3_stmt *del = NULL;
            if (sqlite3_prepare_v2(store->db, "DELETE FROM media_cache WHERE url = ?1;", -1, &del, NULL) == SQLITE_OK) {
                for (size_t i = 0; i < n; ++i) {
                    sqlite3_reset(del);
                    sqlite3_bind_text(del, 1, urls[i], -1, SQLITE_TRANSIENT);
                    if (sqlite3_step(del) == SQLITE_DONE) evicted++;
                    if (paths[i][0]) remove(paths[i]);
                }
                sqlite3_finalize(del);
            }
            sqlite3_exec(store->db, "COMMIT;", NULL, NULL, NULL);
        }
    }
    store_unlock(store);
    return evicted;
}

bool x_store_get_cursor(XStore *store, XFeedKind feed,
                        char *out_bottom, size_t bottom_sz, int64_t *out_updated_at) {
    if (!store || !store->db) return false;
    if (out_bottom && bottom_sz) out_bottom[0] = '\0';
    if (out_updated_at) *out_updated_at = 0;

    store_lock(store);
    const char *sql = "SELECT cursor_bottom, updated_at FROM cursors WHERE feed_kind = ?1;";
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, NULL) != SQLITE_OK) { store_unlock(store); return false; }
    sqlite3_bind_int(st, 1, (int)feed);
    bool found = false;
    if (sqlite3_step(st) == SQLITE_ROW) {
        if (out_bottom && bottom_sz) copy_col(st, 0, out_bottom, bottom_sz);
        if (out_updated_at) *out_updated_at = sqlite3_column_int64(st, 1);
        found = true;
    }
    sqlite3_finalize(st);
    store_unlock(store);
    return found;
}

bool x_store_update_interaction(XStore *store, const char *tweet_id,
                                bool favorited, int32_t like_count,
                                bool retweeted, int32_t retweet_count,
                                bool bookmarked) {
    if (!store || !store->db || !tweet_id || !tweet_id[0]) return false;
    store_lock(store);
    const char *sql =
        "UPDATE tweets SET favorited=?1, like_count=?2, retweeted=?3, retweet_count=?4, bookmarked=?5 "
        "WHERE id=?6;";
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, NULL) != SQLITE_OK) { store_unlock(store); return false; }
    sqlite3_bind_int(st, 1, favorited ? 1 : 0);
    sqlite3_bind_int(st, 2, like_count);
    sqlite3_bind_int(st, 3, retweeted ? 1 : 0);
    sqlite3_bind_int(st, 4, retweet_count);
    sqlite3_bind_int(st, 5, bookmarked ? 1 : 0);
    sqlite3_bind_text(st, 6, tweet_id, -1, SQLITE_TRANSIENT);
    bool ok = (sqlite3_step(st) == SQLITE_DONE);
    sqlite3_finalize(st);
    store_unlock(store);
    return ok;
}


bool x_store_load_bookmarks(XStore *store, int limit, XTimelinePage *out_page) {
    if (!store || !store->db || !out_page) return false;
    memset(out_page, 0, sizeof(*out_page));
    if (limit <= 0) limit = 50;

    const char *sql =
        "SELECT id, author_id, author_handle, author_name, author_avatar_url, reposted_by,"
        "       text, created_at, quoted_tweet_id, quoted_author_name, quoted_author_handle, quoted_text,"
        "       media_url, media_type, reply_count, retweet_count, like_count, bookmark_count,"
        "       favorited, retweeted, bookmarked, fetched_at, view_count, author_verified,"
        "       quoted_avatar_url, quoted_created_at, quoted_verified "
        "FROM tweets WHERE bookmarked = 1 ORDER BY fetched_at DESC LIMIT ?1;";

    sqlite3_stmt *st = NULL;
    store_lock(store);
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, NULL) != SQLITE_OK) {
        store_unlock(store);
        return false;
    }
    sqlite3_bind_int(st, 1, limit);

    out_page->tweets = (XTweet *)calloc((size_t)limit, sizeof(XTweet));
    if (!out_page->tweets) { sqlite3_finalize(st); store_unlock(store); return false; }
    out_page->capacity = (size_t)limit;

    while (sqlite3_step(st) == SQLITE_ROW && out_page->count < out_page->capacity) {
        XTweet *t = &out_page->tweets[out_page->count++];
        copy_col(st, 0, t->id, sizeof(t->id));
        copy_col(st, 1, t->author_id, sizeof(t->author_id));
        copy_col(st, 2, t->author_handle, sizeof(t->author_handle));
        copy_col(st, 3, t->author_name, sizeof(t->author_name));
        copy_col(st, 4, t->author_avatar_url, sizeof(t->author_avatar_url));
        copy_col(st, 5, t->reposted_by, sizeof(t->reposted_by));
        copy_col(st, 6, t->text, sizeof(t->text));
        copy_col(st, 7, t->created_at, sizeof(t->created_at));
        copy_col(st, 8, t->quoted_tweet_id, sizeof(t->quoted_tweet_id));
        copy_col(st, 9, t->quoted_author_name, sizeof(t->quoted_author_name));
        copy_col(st, 10, t->quoted_author_handle, sizeof(t->quoted_author_handle));
        copy_col(st, 11, t->quoted_text, sizeof(t->quoted_text));
        copy_col(st, 12, t->media_url, sizeof(t->media_url));
        t->media_type      = (XMediaType)sqlite3_column_int(st, 13);
        t->reply_count     = sqlite3_column_int(st, 14);
        t->retweet_count   = sqlite3_column_int(st, 15);
        t->like_count      = sqlite3_column_int(st, 16);
        t->bookmark_count  = sqlite3_column_int(st, 17);
        t->favorited       = sqlite3_column_int(st, 18) != 0;
        t->retweeted       = sqlite3_column_int(st, 19) != 0;
        t->bookmarked      = sqlite3_column_int(st, 20) != 0;
        t->sort_index      = sqlite3_column_int64(st, 21);
        t->view_count      = sqlite3_column_int(st, 22);
        t->author_verified = sqlite3_column_int(st, 23) != 0;
        copy_col(st, 24, t->quoted_avatar_url, sizeof(t->quoted_avatar_url));
        copy_col(st, 25, t->quoted_created_at, sizeof(t->quoted_created_at));
        t->quoted_verified = sqlite3_column_int(st, 26) != 0;
    }
    sqlite3_finalize(st);
    store_unlock(store);
    return true;
}

bool x_store_delete_tweet(XStore *store, const char *tweet_id) {
    if (!store || !store->db || !tweet_id || !tweet_id[0]) return false;
    store_lock(store);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(store->db, "DELETE FROM timeline_entries WHERE tweet_id = ?1;", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, tweet_id, -1, SQLITE_TRANSIENT);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    bool ok = false;
    if (sqlite3_prepare_v2(store->db, "DELETE FROM tweets WHERE id = ?1;", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, tweet_id, -1, SQLITE_TRANSIENT);
        ok = (sqlite3_step(st) == SQLITE_DONE);
        sqlite3_finalize(st);
    }
    store_unlock(store);
    return ok;
}

size_t x_store_search_accounts(XStore *store, const char *query, XAccountSuggestion *out_users, size_t max_users) {
    if (!store || !store->db || !query || !query[0] || !out_users || max_users == 0) return 0;
    store_lock(store);
    const char *q = (query[0] == '@') ? query + 1 : query;
    char pat[192];
    snprintf(pat, sizeof(pat), "%%%s%%", q);
    const char *sql =
        "SELECT author_id, author_handle, author_name, author_avatar_url, MAX(author_verified) "
        "FROM tweets "
        "WHERE author_handle != '' AND (author_handle LIKE ?1 COLLATE NOCASE OR author_name LIKE ?1 COLLATE NOCASE) "
        "GROUP BY LOWER(author_handle) "
        "ORDER BY CASE WHEN LOWER(author_handle) = LOWER(?2) THEN 0 "
        "              WHEN LOWER(author_handle) LIKE LOWER(?3) THEN 1 ELSE 2 END, MAX(fetched_at) DESC "
        "LIMIT ?4;";
    char pref[192];
    snprintf(pref, sizeof(pref), "%s%%", q);
    sqlite3_stmt *st = NULL;
    size_t count = 0;
    if (sqlite3_prepare_v2(store->db, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, pat, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, q, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, pref, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 4, (int)max_users);
        while (sqlite3_step(st) == SQLITE_ROW && count < max_users) {
            XAccountSuggestion *u = &out_users[count++];
            memset(u, 0, sizeof(*u));
            copy_col(st, 0, u->id, sizeof(u->id));
            copy_col(st, 1, u->handle, sizeof(u->handle));
            copy_col(st, 2, u->name, sizeof(u->name));
            copy_col(st, 3, u->avatar_url, sizeof(u->avatar_url));
            u->verified = sqlite3_column_int(st, 4) != 0;
        }
        sqlite3_finalize(st);
    }
    store_unlock(store);
    return count;
}

bool x_store_media_stats(XStore *store, int64_t *out_bytes, int64_t *out_count) {
    if (out_bytes) *out_bytes = 0;
    if (out_count) *out_count = 0;
    if (!store || !store->db) return false;
    store_lock(store);
    sqlite3_stmt *st = NULL;
    bool ok = false;
    if (sqlite3_prepare_v2(store->db, "SELECT COALESCE(SUM(byte_size),0), COUNT(*) FROM media_cache;", -1, &st, NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) {
            if (out_bytes) *out_bytes = sqlite3_column_int64(st, 0);
            if (out_count) *out_count = sqlite3_column_int64(st, 1);
            ok = true;
        }
        sqlite3_finalize(st);
    }
    store_unlock(store);
    return ok;
}

size_t x_store_media_clear(XStore *store) {
    if (!store || !store->db) return 0;
    store_lock(store);
    size_t removed = 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(store->db, "SELECT local_path FROM media_cache;", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const unsigned char *p = sqlite3_column_text(st, 0);
            if (p && p[0]) { remove((const char *)p); removed++; }
        }
        sqlite3_finalize(st);
    }
    sqlite3_exec(store->db, "DELETE FROM media_cache;", NULL, NULL, NULL);
    store_unlock(store);
    return removed;
}
