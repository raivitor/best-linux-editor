#include "session.h"

#include <glib/gstdio.h>

static void add_tab(SessionSnapshot *snapshot, const char *text, const char *path)
{
    SessionTab *tab = g_new0(SessionTab, 1);
    tab->text = g_ref_string_new(text);
    tab->path = g_strdup(path);
    tab->etag = path ? g_strdup("original-etag") : NULL;
    tab->modified = TRUE;
    tab->cursor = 3;
    tab->scroll = 123.5;
    g_ptr_array_add(snapshot->tabs, tab);
}

static void check_write_and_restore(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("best-editor-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *path = g_build_filename(directory, "state.sqlite3", NULL);

    SessionStore store = { 0 };
    g_mutex_init(&store.lock);
    SessionSnapshot *loaded = session_load(&store, path, &error);
    g_assert_no_error(error);
    g_assert_cmpuint(loaded->tabs->len, ==, 0);
    session_snapshot_free(loaded);

    SessionSnapshot *old = session_snapshot_new();
    old->serial = 1;
    old->active = 2;
    add_tab(old, "rascunho antigo", NULL);
    add_tab(old, "edição antiga", "/tmp/texto.txt");
    add_tab(old, "aba fechada", NULL);
    g_assert_true(session_write(&store, old, &error));
    g_assert_no_error(error);

    SessionSnapshot *latest = session_snapshot_new();
    latest->serial = 2;
    latest->active = 1;
    add_tab(latest, "edição nova", "/tmp/texto.txt");
    add_tab(latest, "rascunho novo", NULL);

    sqlite3 *blocker = NULL;
    g_assert_cmpint(sqlite3_open(path, &blocker), ==, SQLITE_OK);
    g_assert_cmpint(sqlite3_exec(blocker, "BEGIN IMMEDIATE", NULL, NULL, NULL), ==, SQLITE_OK);
    g_assert_false(session_write(&store, latest, &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    g_assert_cmpint(sqlite3_exec(blocker, "ROLLBACK", NULL, NULL, NULL), ==, SQLITE_OK);
    g_assert_cmpint(sqlite3_close(blocker), ==, SQLITE_OK);

    g_assert_true(session_write(&store, latest, &error));
    g_assert_no_error(error);
    g_assert_true(session_write(&store, old, &error));
    g_assert_no_error(error);
    session_snapshot_free(old);
    session_snapshot_free(latest);
    session_store_clear(&store);

    SessionStore reopened = { 0 };
    g_mutex_init(&reopened.lock);
    loaded = session_load(&reopened, path, &error);
    g_assert_no_error(error);
    g_assert_cmpuint(loaded->tabs->len, ==, 2);
    g_assert_cmpint(loaded->active, ==, 1);
    const SessionTab *file = g_ptr_array_index(loaded->tabs, 0);
    g_assert_cmpstr(file->text, ==, "edição nova");
    g_assert_cmpstr(file->path, ==, "/tmp/texto.txt");
    g_assert_cmpstr(file->etag, ==, "original-etag");
    g_assert_true(file->modified);
    g_assert_cmpint(file->cursor, ==, 3);
    g_assert_cmpfloat(file->scroll, ==, 123.5);
    const SessionTab *draft = g_ptr_array_index(loaded->tabs, 1);
    g_assert_cmpstr(draft->text, ==, "rascunho novo");
    g_assert_null(draft->path);
    session_snapshot_free(loaded);
    session_store_clear(&reopened);

    g_assert_cmpint(g_remove(path), ==, 0);
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/session/write-and-restore", check_write_and_restore);
    return g_test_run();
}
