#include "cache.h"

#include <sqlite3.h>
#include <stdlib.h>
#include <string.h>

#include "plat.h"
#include "util.h"

static sqlite3 *g_db;
static mutex_t  g_mu;

static const char *k_schema =
    "PRAGMA auto_vacuum=INCREMENTAL;"
    "PRAGMA journal_mode=WAL;"
    "PRAGMA synchronous=NORMAL;"
    "CREATE TABLE IF NOT EXISTS entries("
    "  key BLOB PRIMARY KEY, provider TEXT, model TEXT, status INTEGER,"
    "  headers BLOB, body BLOB, is_stream INTEGER,"
    "  in_tokens INTEGER, out_tokens INTEGER,"
    "  created_at INTEGER, last_hit INTEGER, hits INTEGER DEFAULT 0);"
    "CREATE INDEX IF NOT EXISTS idx_entries_last_hit ON entries(last_hit);"
    "CREATE INDEX IF NOT EXISTS idx_entries_created ON entries(created_at);";

int cache_open(const char *path) {
    mutex_init(&g_mu);
    plat_secure_create(path);
    if (sqlite3_open_v2(path, &g_db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, NULL) !=
        SQLITE_OK) {
        log_msg(LOG_ERROR, "cache: cannot open %s: %s", path, g_db ? sqlite3_errmsg(g_db) : "?");
        return -1;
    }
    sqlite3_busy_timeout(g_db, 5000);
    char *err = NULL;
    if (sqlite3_exec(g_db, k_schema, NULL, NULL, &err) != SQLITE_OK) {
        log_msg(LOG_ERROR, "cache: schema: %s", err ? err : "?");
        sqlite3_free(err);
        return -1;
    }
    return 0;
}

void cache_close(void) {
    if (!g_db) return;
    sqlite3_close(g_db);
    g_db = NULL;
    mutex_destroy(&g_mu);
}

static char *dup_blob(const void *p, int n) {
    char *d = malloc((size_t)n + 1);
    if (!d) return NULL;
    if (n) memcpy(d, p, (size_t)n);
    d[n] = 0;
    return d;
}

int cache_get(const uint8_t key[32], long ttl_s, cache_entry_t *e) {
    memset(e, 0, sizeof *e);
    int hit = 0;
    sqlite3_stmt *st = NULL;
    mutex_lock(&g_mu);
    if (sqlite3_prepare_v2(g_db,
                           "SELECT status, headers, body, is_stream, in_tokens, out_tokens FROM entries "
                           "WHERE key=? AND created_at>=?",
                           -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_blob(st, 1, key, 32, SQLITE_STATIC);
        sqlite3_bind_int64(st, 2, wall_s() - ttl_s);
        if (sqlite3_step(st) == SQLITE_ROW) {
            e->status = sqlite3_column_int(st, 0);
            e->hlen = (size_t)sqlite3_column_bytes(st, 1);
            e->headers = dup_blob(sqlite3_column_blob(st, 1), (int)e->hlen);
            e->blen = (size_t)sqlite3_column_bytes(st, 2);
            e->body = dup_blob(sqlite3_column_blob(st, 2), (int)e->blen);
            e->is_stream = sqlite3_column_int(st, 3);
            e->in_tokens = sqlite3_column_int64(st, 4);
            e->out_tokens = sqlite3_column_int64(st, 5);
            hit = e->headers && e->body;
        }
    }
    sqlite3_finalize(st);
    if (hit && sqlite3_prepare_v2(g_db, "UPDATE entries SET last_hit=?, hits=hits+1 WHERE key=?", -1, &st, NULL) ==
                   SQLITE_OK) {
        sqlite3_bind_int64(st, 1, wall_s());
        sqlite3_bind_blob(st, 2, key, 32, SQLITE_STATIC);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    mutex_unlock(&g_mu);
    if (!hit) cache_entry_free(e);
    return hit;
}

int cache_put(const uint8_t key[32], const char *provider, const char *model, int status, const char *hdrs,
              size_t hlen, const char *body, size_t blen, int is_stream, long long in_tok, long long out_tok) {
    sqlite3_stmt *st = NULL;
    int rc = -1;
    mutex_lock(&g_mu);
    if (sqlite3_prepare_v2(g_db,
                           "INSERT OR REPLACE INTO entries(key,provider,model,status,headers,body,is_stream,"
                           "in_tokens,out_tokens,created_at,last_hit,hits) VALUES(?,?,?,?,?,?,?,?,?,?,?,0)",
                           -1, &st, NULL) == SQLITE_OK) {
        int64_t now = wall_s();
        sqlite3_bind_blob(st, 1, key, 32, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, provider, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 3, model, -1, SQLITE_STATIC);
        sqlite3_bind_int(st, 4, status);
        sqlite3_bind_blob(st, 5, hdrs ? hdrs : "", (int)hlen, SQLITE_STATIC);
        sqlite3_bind_blob(st, 6, body ? body : "", (int)blen, SQLITE_STATIC);
        sqlite3_bind_int(st, 7, is_stream);
        sqlite3_bind_int64(st, 8, in_tok);
        sqlite3_bind_int64(st, 9, out_tok);
        sqlite3_bind_int64(st, 10, now);
        sqlite3_bind_int64(st, 11, now);
        rc = sqlite3_step(st) == SQLITE_DONE ? 0 : -1;
    }
    if (rc) log_msg(LOG_WARN, "cache: put failed: %s", sqlite3_errmsg(g_db));
    sqlite3_finalize(st);
    mutex_unlock(&g_mu);
    return rc;
}

int cache_flush(void) {
    mutex_lock(&g_mu);
    int rc = sqlite3_exec(g_db, "DELETE FROM entries; PRAGMA incremental_vacuum; PRAGMA wal_checkpoint(TRUNCATE);",
                          NULL, NULL, NULL);
    mutex_unlock(&g_mu);
    return rc == SQLITE_OK ? 0 : -1;
}

static long long q_int(const char *sql) {
    sqlite3_stmt *st = NULL;
    long long v = 0;
    if (sqlite3_prepare_v2(g_db, sql, -1, &st, NULL) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW)
        v = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    return v;
}

int cache_housekeep(const config_t *cfg) {
    int64_t now = wall_s();
    long long removed = 0;
    mutex_lock(&g_mu);
    sqlite3_stmt *st = NULL;
    /* TTL per provider; anything else falls back to the global TTL */
    for (int i = 0; i < cfg->nproviders; i++) {
        const provider_t *p = &cfg->providers[i];
        int days = p->ttl_days >= 0 ? p->ttl_days : cfg->ttl_days;
        if (sqlite3_prepare_v2(g_db, "DELETE FROM entries WHERE provider=? AND created_at<?", -1, &st, NULL) ==
            SQLITE_OK) {
            sqlite3_bind_text(st, 1, p->name, -1, SQLITE_STATIC);
            sqlite3_bind_int64(st, 2, now - (int64_t)days * 86400);
            sqlite3_step(st);
            removed += sqlite3_changes(g_db);
            sqlite3_finalize(st);
        }
    }
    /* size cap: evict least recently hit */
    long long max_bytes = (long long)cfg->max_db_mb * 1024 * 1024;
    for (int guard = 0; guard < 10000; guard++) {
        long long used = (q_int("PRAGMA page_count") - q_int("PRAGMA freelist_count")) * q_int("PRAGMA page_size");
        if (used <= max_bytes) break;
        if (sqlite3_exec(g_db,
                         "DELETE FROM entries WHERE key IN (SELECT key FROM entries ORDER BY last_hit ASC LIMIT 200)",
                         NULL, NULL, NULL) != SQLITE_OK)
            break;
        int ch = sqlite3_changes(g_db);
        removed += ch;
        if (!ch) break;
    }
    if (removed) sqlite3_exec(g_db, "PRAGMA incremental_vacuum;", NULL, NULL, NULL);
    sqlite3_exec(g_db, "PRAGMA wal_checkpoint(PASSIVE);", NULL, NULL, NULL);
    mutex_unlock(&g_mu);
    if (removed) log_msg(LOG_INFO, "cache: housekeeping evicted %lld entries", removed);
    return 0;
}

int cache_counts(long long *entries, long long *bytes) {
    mutex_lock(&g_mu);
    *entries = q_int("SELECT count(*) FROM entries");
    *bytes = q_int("SELECT coalesce(sum(length(body)),0) FROM entries");
    mutex_unlock(&g_mu);
    return 0;
}

void cache_entry_free(cache_entry_t *e) {
    free(e->headers);
    free(e->body);
    e->headers = e->body = NULL;
}
