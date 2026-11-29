#pragma once

#include <glib.h>
#include <sqlite3.h>

typedef struct {
    GRefString *text;
    char *path;
    char *etag;
    gboolean modified;
    int cursor;
    double scroll;
} SessionTab;

typedef struct {
    GPtrArray *tabs;
    int active;
    guint64 serial;
} SessionSnapshot;

typedef struct {
    sqlite3 *db;
    GMutex lock;
    guint64 committed;
} SessionStore;

SessionSnapshot *session_snapshot_new(void);
void session_snapshot_free(SessionSnapshot *snapshot);
SessionSnapshot *session_load(SessionStore *store, const char *path, GError **error);
gboolean session_write(SessionStore *store, const SessionSnapshot *snapshot, GError **error);
void session_store_clear(SessionStore *store);
