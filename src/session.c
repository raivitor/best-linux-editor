#include "session.h"

#include <errno.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <math.h>

#define SCHEMA_VERSION 1

static void tab_free(gpointer data)
{
    SessionTab *tab = data;
    g_ref_string_release(tab->text);
    g_free(tab->path);
    g_free(tab->etag);
    g_free(tab);
}

SessionSnapshot *session_snapshot_new(void)
{
    SessionSnapshot *snapshot = g_new0(SessionSnapshot, 1);
    snapshot->tabs = g_ptr_array_new_with_free_func(tab_free);
    return snapshot;
}

void session_snapshot_free(SessionSnapshot *snapshot)
{
    g_ptr_array_unref(snapshot->tabs);
    g_free(snapshot);
}

static void db_error(sqlite3 *db, int result, GError **error)
{
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "%s (%s)",
                db ? sqlite3_errmsg(db) : sqlite3_errstr(result),
                sqlite3_errstr(result));
}

static gboolean exec_sql(sqlite3 *db, const char *sql, GError **error)
{
    int result = sqlite3_exec(db, sql, NULL, NULL, NULL);
    if (result == SQLITE_OK)
        return TRUE;
    db_error(db, result, error);
    return FALSE;
}

static gboolean prepare(sqlite3 *db, sqlite3_stmt **stmt,
                        const char *sql, GError **error)
{
    int result = sqlite3_prepare_v2(db, sql, -1, stmt, NULL);
    if (result == SQLITE_OK)
        return TRUE;
    db_error(db, result, error);
    return FALSE;
}

static gboolean init_schema(sqlite3 *db, GError **error)
{
    sqlite3_stmt *stmt = NULL;
    if (!prepare(db, &stmt, "PRAGMA user_version", error))
        return FALSE;
    int result = sqlite3_step(stmt);
    if (result != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        db_error(db, result, error);
        return FALSE;
    }
    int version = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);

    if (version == SCHEMA_VERSION)
        return TRUE;
    if (version != 0) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                    "Formato de sessão incompatível (versão %d).", version);
        return FALSE;
    }
    return exec_sql(db,
        "BEGIN;"
        "CREATE TABLE tabs ("
        " position INTEGER PRIMARY KEY, body TEXT NOT NULL, path TEXT, etag TEXT,"
        " modified INTEGER NOT NULL, cursor INTEGER NOT NULL, scroll REAL NOT NULL"
        ");"
        "CREATE TABLE session (id INTEGER PRIMARY KEY CHECK (id = 1), active INTEGER NOT NULL);"
        "INSERT INTO session VALUES (1, 0);"
        "PRAGMA user_version=" G_STRINGIFY(SCHEMA_VERSION) ";"
        "COMMIT;", error);
}

static gboolean load_tabs(sqlite3 *db, SessionSnapshot *snapshot, GError **error)
{
    sqlite3_stmt *stmt = NULL;
    if (!prepare(db, &stmt,
                 "SELECT body, path, etag, modified, cursor, scroll FROM tabs ORDER BY position",
                 error))
        return FALSE;
    int result;
    while ((result = sqlite3_step(stmt)) == SQLITE_ROW) {
        const char *text = (const char *)sqlite3_column_text(stmt, 0);
        int length = sqlite3_column_bytes(stmt, 0);
        if (!text || !g_utf8_validate(text, length, NULL)) {
            sqlite3_finalize(stmt);
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                                "A sessão contém texto inválido.");
            return FALSE;
        }
        SessionTab *tab = g_new0(SessionTab, 1);
        tab->text = g_ref_string_new_len(text, length);
        tab->path = g_strdup((const char *)sqlite3_column_text(stmt, 1));
        tab->etag = g_strdup((const char *)sqlite3_column_text(stmt, 2));
        tab->modified = sqlite3_column_int(stmt, 3) != 0;
        tab->cursor = MAX(0, sqlite3_column_int(stmt, 4));
        double scroll = sqlite3_column_double(stmt, 5);
        tab->scroll = isfinite(scroll) ? MAX(0, scroll) : 0;
        g_ptr_array_add(snapshot->tabs, tab);
    }
    sqlite3_finalize(stmt);
    if (result == SQLITE_DONE)
        return TRUE;
    db_error(db, result, error);
    return FALSE;
}

SessionSnapshot *session_load(SessionStore *store, const char *path, GError **error)
{
    g_autofree char *directory = g_path_get_dirname(path);
    if (g_mkdir_with_parents(directory, 0700) == -1) {
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno), "%s", g_strerror(errno));
        return NULL;
    }

    sqlite3 *db = NULL;
    int result = sqlite3_open_v2(path, &db,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, NULL);
    if (result != SQLITE_OK) {
        db_error(db, result, error);
        sqlite3_close(db);
        return NULL;
    }
    sqlite3_busy_timeout(db, 400);

    if (!init_schema(db, error) ||
        !exec_sql(db, "PRAGMA synchronous=EXTRA", error)) {
        sqlite3_close(db);
        return NULL;
    }

    sqlite3_stmt *stmt = NULL;
    if (!prepare(db, &stmt, "SELECT active FROM session WHERE id = 1", error)) {
        sqlite3_close(db);
        return NULL;
    }
    result = sqlite3_step(stmt);
    if (result != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        db_error(db, result, error);
        sqlite3_close(db);
        return NULL;
    }
    int active = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);

    SessionSnapshot *snapshot = session_snapshot_new();
    snapshot->active = active;
    if (!load_tabs(db, snapshot, error)) {
        session_snapshot_free(snapshot);
        sqlite3_close(db);
        return NULL;
    }
    store->db = db;
    return snapshot;
}

static gboolean write_tabs(sqlite3 *db, const SessionSnapshot *snapshot, GError **error)
{
    sqlite3_stmt *stmt = NULL;
    if (!prepare(db, &stmt,
            "INSERT INTO tabs VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7)"
            " ON CONFLICT(position) DO UPDATE SET body=excluded.body, path=excluded.path,"
            " etag=excluded.etag, modified=excluded.modified, cursor=excluded.cursor,"
            " scroll=excluded.scroll"
            " WHERE (tabs.body, tabs.path, tabs.etag, tabs.modified, tabs.cursor, tabs.scroll)"
            " IS NOT (excluded.body, excluded.path, excluded.etag, excluded.modified,"
            " excluded.cursor, excluded.scroll)", error))
        return FALSE;
    int result = SQLITE_OK;
    for (guint i = 0; i < snapshot->tabs->len; i++) {
        const SessionTab *tab = g_ptr_array_index(snapshot->tabs, i);
        const int binds[] = {
            sqlite3_bind_int64(stmt, 1, i),
            sqlite3_bind_text64(stmt, 2, tab->text, g_ref_string_length(tab->text),
                                SQLITE_STATIC, SQLITE_UTF8),
            sqlite3_bind_text(stmt, 3, tab->path, -1, SQLITE_STATIC),
            sqlite3_bind_text(stmt, 4, tab->etag, -1, SQLITE_STATIC),
            sqlite3_bind_int(stmt, 5, tab->modified),
            sqlite3_bind_int(stmt, 6, tab->cursor),
            sqlite3_bind_double(stmt, 7, tab->scroll),
        };
        for (guint b = 0; b < G_N_ELEMENTS(binds) && result == SQLITE_OK; b++)
            result = binds[b];
        if (result != SQLITE_OK)
            break;
        result = sqlite3_step(stmt);
        if (result != SQLITE_DONE)
            break;
        result = sqlite3_reset(stmt);
    }
    sqlite3_finalize(stmt);
    if (result == SQLITE_OK)
        return TRUE;
    db_error(db, result, error);
    return FALSE;
}

gboolean session_write(SessionStore *store, const SessionSnapshot *snapshot, GError **error)
{
    g_autoptr(GMutexLocker) lock = g_mutex_locker_new(&store->lock);
    if (snapshot->serial <= store->committed)
        return TRUE;
    if (!store->db) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                            "A sessão original não pôde ser aberta. Reabra o editor para tentar novamente.");
        return FALSE;
    }

    sqlite3 *db = store->db;
    if (!exec_sql(db, "BEGIN IMMEDIATE", error))
        return FALSE;
    g_autofree char *metadata = g_strdup_printf(
        "DELETE FROM tabs WHERE position >= %u;"
        "UPDATE session SET active = %d WHERE id = 1 AND active != %d;",
        snapshot->tabs->len, snapshot->active, snapshot->active);
    if (!write_tabs(db, snapshot, error) || !exec_sql(db, metadata, error) ||
        !exec_sql(db, "COMMIT", error)) {
        sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
        return FALSE;
    }

    store->committed = snapshot->serial;
    return TRUE;
}

void session_store_clear(SessionStore *store)
{
    sqlite3_close(store->db);
    g_mutex_clear(&store->lock);
}
