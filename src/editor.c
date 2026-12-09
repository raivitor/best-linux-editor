#include <gtk/gtk.h>
#include "session.h"

#define APP_ID "io.github.raivitor.BestLinuxEditor"
#define APP_TITLE "Best Linux Editor"
#define DRAFT_TITLE_LENGTH 30
#define SAVED_TITLE_MAX_WIDTH 480
#define FILE_INFO G_FILE_ATTRIBUTE_STANDARD_TYPE "," G_FILE_ATTRIBUTE_ETAG_VALUE "," \
                  G_FILE_ATTRIBUTE_ID_FILE "," G_FILE_ATTRIBUTE_TIME_CHANGED "," \
                  G_FILE_ATTRIBUTE_TIME_CHANGED_NSEC
#define FILE_VERSION_PREFIX "v2/"

typedef struct {
    GtkApplication *application;
    GtkWindow *window;
    GtkNotebook *notebook;
    GtkWidget *warning;
    GtkLabel *warning_label;
    GtkWidget *retry;
    SessionStore store;
    guint save_timer;
    guint untitled;
    guint logout_inhibitor;
    guint64 serial;
    guint64 reported;
    gint64 pending_since;
    gboolean pending;
    gboolean writing;
    gboolean restoring;
    gboolean exit_dialog;
} Editor;

typedef struct {
    Editor *editor;
    GtkWidget *page;
    GtkTextView *view;
    GtkTextBuffer *buffer;
    GtkLabel *label;
    GtkWidget *dirty_indicator;
    GFile *file;
    char *etag;
    GRefString *text;
    guint untitled;
    guint scroll_tick;
    guint scroll_frames;
    double scroll;
    gboolean restore_scroll;
} Tab;

static void schedule_write(Editor *editor);
static void choose_save_as(Tab *tab);

static Tab *tab_on_page(GtkWidget *page)
{
    return page ? g_object_get_data(G_OBJECT(page), "tab") : NULL;
}

static Tab *tab_at(Editor *editor, int index)
{
    return index < 0 ? NULL : tab_on_page(gtk_notebook_get_nth_page(editor->notebook, index));
}

static Tab *active_tab(Editor *editor)
{
    return tab_at(editor, gtk_notebook_get_current_page(editor->notebook));
}

static GtkAdjustment *tab_adjustment(Tab *tab)
{
    return gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(tab->page));
}

static GRefString *tab_text(Tab *tab)
{
    if (!tab->text) {
        GtkTextIter start, end;
        gtk_text_buffer_get_bounds(tab->buffer, &start, &end);
        g_autofree char *text = gtk_text_buffer_get_text(tab->buffer, &start, &end, TRUE);
        tab->text = g_ref_string_new(text);
    }
    return tab->text;
}

static SessionSnapshot *capture(Editor *editor)
{
    SessionSnapshot *snapshot = session_snapshot_new();
    snapshot->serial = ++editor->serial;
    snapshot->active = MAX(0, gtk_notebook_get_current_page(editor->notebook));
    int pages = gtk_notebook_get_n_pages(editor->notebook);
    for (int i = 0; i < pages; i++) {
        Tab *tab = tab_at(editor, i);
        SessionTab *entry = g_new0(SessionTab, 1);
        entry->text = g_ref_string_acquire(tab_text(tab));
        entry->path = tab->file ? g_file_get_path(tab->file) : NULL;
        entry->etag = g_strdup(tab->etag);
        entry->modified = gtk_text_buffer_get_modified(tab->buffer);
        g_object_get(tab->buffer, "cursor-position", &entry->cursor, NULL);
        entry->scroll = tab->scroll;
        g_ptr_array_add(snapshot->tabs, entry);
    }
    return snapshot;
}

static void show_session_status(Editor *editor, const GError *error)
{
    if (!editor->window)
        return;
    if (error) {
        g_autofree char *message = g_strdup_printf("Não foi possível gravar a sessão. %s",
                                                   error->message);
        gtk_label_set_text(editor->warning_label, message);
        gtk_widget_set_visible(editor->retry, editor->store.db != NULL);
    } else if (editor->logout_inhibitor) {
        gtk_application_uninhibit(editor->application, editor->logout_inhibitor);
        editor->logout_inhibitor = 0;
    }
    gtk_widget_set_visible(editor->warning, error != NULL);
}

static void write_worker(GTask *task, gpointer source, gpointer data, GCancellable *cancellable)
{
    Editor *editor = g_object_get_data(G_OBJECT(source), "editor");
    GError *error = NULL;
    if (session_write(&editor->store, data, &error))
        g_task_return_boolean(task, TRUE);
    else
        g_task_return_error(task, error);
}

static void write_done(GObject *source, GAsyncResult *result, gpointer data)
{
    Editor *editor = data;
    GTask *task = G_TASK(result);
    SessionSnapshot *snapshot = g_task_get_task_data(task);
    g_autoptr(GError) error = NULL;
    g_task_propagate_boolean(task, &error);
    editor->writing = FALSE;
    if (snapshot->serial > editor->reported) {
        editor->reported = snapshot->serial;
        editor->pending |= error != NULL;
        show_session_status(editor, error);
    }
    schedule_write(editor);
}

static gboolean start_write(gpointer data)
{
    Editor *editor = data;
    editor->save_timer = 0;
    if (editor->writing || !editor->pending)
        return G_SOURCE_REMOVE;
    editor->writing = TRUE;
    editor->pending = FALSE;
    editor->pending_since = 0;
    g_autoptr(GTask) task = g_task_new(editor->application, NULL, write_done, editor);
    g_task_set_task_data(task, capture(editor), (GDestroyNotify)session_snapshot_free);
    g_task_run_in_thread(task, write_worker);
    return G_SOURCE_REMOVE;
}

static void schedule_write(Editor *editor)
{
    if (!editor->window || editor->restoring || editor->save_timer ||
        editor->writing || !editor->pending_since || !editor->store.db)
        return;
    gint64 elapsed = (g_get_monotonic_time() - editor->pending_since) / 1000;
    editor->save_timer = g_timeout_add((guint)MAX(1, 1000 - elapsed), start_write, editor);
}

static void queue_write(Editor *editor)
{
    if (editor->restoring)
        return;
    editor->pending = TRUE;
    if (!editor->pending_since)
        editor->pending_since = g_get_monotonic_time();
    schedule_write(editor);
}

static gboolean flush_session(Editor *editor)
{
    g_clear_handle_id(&editor->save_timer, g_source_remove);
    if (!editor->pending && !editor->writing)
        return TRUE;

    SessionSnapshot *snapshot = capture(editor);
    g_autoptr(GError) error = NULL;
    gboolean success = session_write(&editor->store, snapshot, &error);
    editor->reported = snapshot->serial;
    editor->pending = !success;
    editor->pending_since = 0;
    session_snapshot_free(snapshot);
    show_session_status(editor, error);
    return success;
}

static gboolean tab_has_unsaved_text(Tab *tab)
{
    if (tab->file)
        return gtk_text_buffer_get_modified(tab->buffer);
    return gtk_text_buffer_get_char_count(tab->buffer) != 0;
}

static gboolean draft_line_ends_at(const GtkTextIter *iter)
{
    // U+2028 starts a display line without ending the buffer paragraph.
    return gtk_text_iter_ends_line(iter) || gtk_text_iter_get_char(iter) == 0x2028;
}

static char *draft_title(Tab *tab)
{
    GtkTextIter start;
    gtk_text_buffer_get_start_iter(tab->buffer, &start);
    if (draft_line_ends_at(&start))
        return g_strdup_printf("Sem título %u", tab->untitled);

    GtkTextIter end = start;
    for (int i = 0; i < DRAFT_TITLE_LENGTH && !draft_line_ends_at(&end); i++)
        gtk_text_iter_forward_cursor_position(&end);
    if (draft_line_ends_at(&end))
        return gtk_text_buffer_get_text(tab->buffer, &start, &end, TRUE);

    gtk_text_iter_backward_cursor_position(&end);
    g_autofree char *prefix = gtk_text_buffer_get_text(tab->buffer, &start, &end, TRUE);
    return g_strconcat(prefix, "…", NULL);
}

static void update_tab_title(Tab *tab)
{
    g_autofree char *name = tab->file ? g_file_get_basename(tab->file) : NULL;
    g_autofree char *title = name ? g_filename_display_name(name) : draft_title(tab);
    gtk_label_set_text(tab->label, title);
    if (tab->file) {
        // GtkNotebook allocates each tab at its minimum width.
        GtkWidget *label = GTK_WIDGET(tab->label);
        gtk_widget_set_size_request(label, -1, -1);
        int width;
        gtk_widget_measure(label, GTK_ORIENTATION_HORIZONTAL, -1, NULL, &width, NULL, NULL);
        gboolean ellipsize = width > SAVED_TITLE_MAX_WIDTH;
        gtk_label_set_ellipsize(tab->label, ellipsize ? PANGO_ELLIPSIZE_END : PANGO_ELLIPSIZE_NONE);
        if (ellipsize)
            gtk_widget_set_size_request(label, SAVED_TITLE_MAX_WIDTH, -1);
    }
    g_autofree char *path = tab->file ? g_file_get_parse_name(tab->file) : NULL;
    gtk_widget_set_tooltip_text(GTK_WIDGET(tab->label), path ? path : title);
    gtk_widget_set_visible(tab->dirty_indicator, tab_has_unsaved_text(tab));
}

static void text_changed(GtkTextBuffer *buffer, gpointer data)
{
    Tab *tab = data;
    g_clear_pointer(&tab->text, g_ref_string_release);
    if (!tab->file)
        update_tab_title(tab);
    queue_write(tab->editor);
}

static void modified_changed(GtkTextBuffer *buffer, gpointer data)
{
    Tab *tab = data;
    if (tab->file)
        gtk_widget_set_visible(tab->dirty_indicator, gtk_text_buffer_get_modified(buffer));
    queue_write(tab->editor);
}

static void cursor_changed(GObject *buffer, GParamSpec *property, gpointer data)
{
    Tab *tab = data;
    queue_write(tab->editor);
}

static void scroll_changed(GtkAdjustment *adjustment, gpointer data)
{
    Tab *tab = data;
    if (tab->restore_scroll || !gtk_widget_get_mapped(tab->page))
        return;
    tab->scroll = gtk_adjustment_get_value(adjustment);
    queue_write(tab->editor);
}

static gboolean restore_scroll(GtkWidget *widget, GdkFrameClock *clock, gpointer data)
{
    Tab *tab = data;
    GtkAdjustment *adjustment = tab_adjustment(tab);
    double page_size = gtk_adjustment_get_page_size(adjustment);
    double limit = gtk_adjustment_get_upper(adjustment) - page_size;

    // The text view validates lines incrementally after the page is mapped.
    tab->scroll_frames++;
    if (tab->scroll_frames < 3 ||
        ((page_size <= 0 || limit < tab->scroll) && tab->scroll_frames < 12))
        return G_SOURCE_CONTINUE;

    gtk_adjustment_set_value(adjustment, tab->scroll);
    tab->scroll = gtk_adjustment_get_value(adjustment);
    tab->restore_scroll = FALSE;
    tab->scroll_tick = 0;
    return G_SOURCE_REMOVE;
}

static void page_mapped(GtkWidget *widget, gpointer data)
{
    Tab *tab = data;
    if (tab->restore_scroll && !tab->scroll_tick) {
        tab->scroll_frames = 0;
        tab->scroll_tick = gtk_widget_add_tick_callback(widget, restore_scroll, tab, NULL);
    }
}

static void page_unmapped(GtkWidget *widget, gpointer data)
{
    Tab *tab = data;
    if (tab->scroll_tick) {
        gtk_widget_remove_tick_callback(widget, tab->scroll_tick);
        tab->scroll_tick = 0;
    }
}

static void alert(Editor *editor, const char *title, const char *detail)
{
    g_autoptr(GtkAlertDialog) dialog = gtk_alert_dialog_new("%s", title);
    gtk_alert_dialog_set_detail(dialog, detail);
    gtk_alert_dialog_set_modal(dialog, TRUE);
    gtk_alert_dialog_show(dialog, editor->window);
}

static void remove_tab(Tab *tab);

static void discard_chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(GtkWidget) page = data;
    if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, NULL) == 1)
        remove_tab(tab_on_page(page));
}

static void request_tab_close(Tab *tab)
{
    if (!tab_has_unsaved_text(tab)) {
        remove_tab(tab);
        return;
    }

    g_autoptr(GtkAlertDialog) dialog = gtk_alert_dialog_new("Descartar o texto desta aba?");
    const char *buttons[] = { "Cancelar", "Descartar", NULL };
    gtk_alert_dialog_set_buttons(dialog, buttons);
    gtk_alert_dialog_set_cancel_button(dialog, 0);
    gtk_alert_dialog_set_default_button(dialog, 0);
    gtk_alert_dialog_set_modal(dialog, TRUE);
    gtk_alert_dialog_choose(dialog, tab->editor->window, NULL, discard_chosen,
                            g_object_ref(tab->page));
}

static void tab_close_clicked(GtkButton *button, gpointer data)
{
    request_tab_close(data);
}

static void tab_free(gpointer data)
{
    Tab *tab = data;
    g_clear_object(&tab->file);
    g_free(tab->etag);
    g_clear_pointer(&tab->text, g_ref_string_release);
    g_free(tab);
}

static GdkCursor *new_text_pointer(void)
{
    // The lower half mirrors the upper half, with the last row forming the stem.
    static const char mask[][12] = {
        "###########",
        "#+++++++++#",
        "####+++####",
        "   #+++#   ",
        "    #+#    ",
    };
    enum { width = sizeof mask[0] - 1, height = 21, stride = width * 4,
           stem = G_N_ELEMENTS(mask) - 1 };
    guint8 pixels[height * stride];

    for (int y = 0; y < height; y++) {
        int distance_from_end = MIN(y, height - 1 - y);
        const char *row = mask[MIN(distance_from_end, stem)];
        for (int x = 0; x < width; x++) {
            guint8 *pixel = pixels + y * stride + x * 4;
            pixel[0] = pixel[1] = pixel[2] = row[x] == '+' ? 255 : 0;
            pixel[3] = row[x] == ' ' ? 0 : 255;
        }
    }

    g_autoptr(GBytes) bytes = g_bytes_new(pixels, sizeof pixels);
    g_autoptr(GdkTexture) texture = gdk_memory_texture_new(width, height,
        GDK_MEMORY_R8G8B8A8, bytes, stride);
    g_autoptr(GdkCursor) fallback = gdk_cursor_new_from_name("default", NULL);
    return gdk_cursor_new_from_texture(texture, width / 2, height / 2, fallback);
}

static void text_pointer_changed(GtkWidget *view, GParamSpec *property, gpointer data)
{
    GdkCursor *cursor = gtk_widget_get_cursor(view);
    // GTK restores "text" on map and mouse motion, and uses "none" while typing.
    if (cursor && g_strcmp0(gdk_cursor_get_name(cursor), "text") == 0)
        gtk_widget_set_cursor(view, GDK_CURSOR(data));
}

static Tab *append_tab(Editor *editor, const SessionTab *initial, gboolean select)
{
    Tab *tab = g_new0(Tab, 1);
    tab->editor = editor;
    tab->file = initial->path ? g_file_new_for_path(initial->path) : NULL;
    tab->etag = g_strdup(initial->etag);
    tab->text = g_ref_string_acquire(initial->text);
    tab->scroll = initial->scroll;
    tab->restore_scroll = initial->scroll > 0;
    if (!tab->file)
        tab->untitled = ++editor->untitled;

    tab->page = gtk_scrolled_window_new();
    g_object_set_data_full(G_OBJECT(tab->page), "tab", tab, tab_free);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(tab->page), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_overlay_scrolling(GTK_SCROLLED_WINDOW(tab->page), FALSE);

    tab->view = GTK_TEXT_VIEW(gtk_text_view_new());
    GtkWidget *view = GTK_WIDGET(tab->view);
    GdkCursor *pointer = new_text_pointer();
    g_object_set_data_full(G_OBJECT(view), "text-pointer", pointer, g_object_unref);
    g_signal_connect(view, "notify::cursor", G_CALLBACK(text_pointer_changed), pointer);
    tab->buffer = gtk_text_view_get_buffer(tab->view);
    gtk_text_view_set_monospace(tab->view, TRUE);
    gtk_text_view_set_wrap_mode(tab->view, GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(tab->view, 12);
    gtk_text_view_set_right_margin(tab->view, 12);
    gtk_text_view_set_top_margin(tab->view, 10);
    gtk_text_view_set_bottom_margin(tab->view, 10);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(tab->page), view);

    gtk_text_buffer_set_enable_undo(tab->buffer, FALSE);
    gtk_text_buffer_set_text(tab->buffer, initial->text, -1);
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_offset(tab->buffer, &cursor,
        MIN(initial->cursor, gtk_text_buffer_get_char_count(tab->buffer)));
    gtk_text_buffer_place_cursor(tab->buffer, &cursor);
    // Enabling undo resets the modified state.
    gtk_text_buffer_set_enable_undo(tab->buffer, TRUE);
    gtk_text_buffer_set_modified(tab->buffer, initial->modified);

    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    tab->label = GTK_LABEL(gtk_label_new(NULL));
    gtk_label_set_single_line_mode(tab->label, TRUE);
    gtk_box_append(GTK_BOX(header), GTK_WIDGET(tab->label));
    tab->dirty_indicator = gtk_label_new("•");
    gtk_accessible_update_property(GTK_ACCESSIBLE(tab->dirty_indicator),
                                   GTK_ACCESSIBLE_PROPERTY_LABEL, "Alterações não salvas", -1);
    gtk_box_append(GTK_BOX(header), tab->dirty_indicator);
    GtkWidget *close = gtk_button_new_from_icon_name("window-close-symbolic");
    gtk_widget_add_css_class(close, "flat");
    gtk_widget_set_focusable(close, FALSE);
    gtk_widget_set_tooltip_text(close, "Fechar aba");
    gtk_accessible_update_property(GTK_ACCESSIBLE(close), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   "Fechar aba", -1);
    gtk_box_append(GTK_BOX(header), close);
    g_signal_connect(close, "clicked", G_CALLBACK(tab_close_clicked), tab);
    g_signal_connect(tab->buffer, "changed", G_CALLBACK(text_changed), tab);
    g_signal_connect(tab->buffer, "modified-changed", G_CALLBACK(modified_changed), tab);
    g_signal_connect(tab->buffer, "notify::cursor-position", G_CALLBACK(cursor_changed), tab);
    g_signal_connect(tab_adjustment(tab), "value-changed", G_CALLBACK(scroll_changed), tab);
    g_signal_connect(tab->page, "map", G_CALLBACK(page_mapped), tab);
    g_signal_connect(tab->page, "unmap", G_CALLBACK(page_unmapped), tab);

    int position = gtk_notebook_append_page(editor->notebook, tab->page, header);
    gtk_notebook_set_tab_reorderable(editor->notebook, tab->page, TRUE);
    if (select) {
        gtk_notebook_set_current_page(editor->notebook, position);
        gtk_widget_grab_focus(GTK_WIDGET(tab->view));
    }
    update_tab_title(tab);
    queue_write(editor);
    return tab;
}

static void add_blank(Editor *editor)
{
    SessionTab initial = { .text = g_ref_string_new("") };
    append_tab(editor, &initial, TRUE);
    g_ref_string_release(initial.text);
}

static gboolean on_empty_tab_bar(Editor *editor, double x, double y)
{
    GtkWidget *notebook = GTK_WIDGET(editor->notebook);
    GtkWidget *target = gtk_widget_pick(notebook, x, y, GTK_PICK_INSENSITIVE);
    if (!target)
        return FALSE;

    // The notebook's header and tab list receive hits on their blank background.
    GtkWidget *header = target;
    if (gtk_accessible_get_accessible_role(GTK_ACCESSIBLE(target)) == GTK_ACCESSIBLE_ROLE_TAB_LIST)
        header = gtk_widget_get_parent(target);
    return header && gtk_widget_get_parent(header) == notebook &&
        g_str_equal(gtk_widget_get_css_name(header), "header");
}

static void tab_bar_dragged(GtkGestureDrag *gesture, double dx, double dy, gpointer data)
{
    GtkWidget *notebook = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));
    if (gtk_drag_check_threshold(notebook, 0, 0, dx, dy))
        gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_DENIED);
}

static void tab_bar_released(GtkGestureDrag *gesture, double dx, double dy, gpointer data)
{
    Editor *editor = data;
    GdkEvent *event = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(gesture));
    if (!event || (!GDK_IS_EVENT_TYPE(event, GDK_BUTTON_RELEASE) &&
                   !GDK_IS_EVENT_TYPE(event, GDK_TOUCH_END)))
        return;

    double x, y;
    if (gtk_gesture_drag_get_start_point(gesture, &x, &y) &&
        on_empty_tab_bar(editor, x, y) && on_empty_tab_bar(editor, x + dx, y + dy))
        add_blank(editor);
}

static void remove_tab(Tab *tab)
{
    Editor *editor = tab->editor;
    if (!editor->window)
        return;
    int index = gtk_notebook_page_num(editor->notebook, tab->page);
    if (index < 0)
        return;
    gtk_notebook_remove_page(editor->notebook, index);
    if (!gtk_notebook_get_n_pages(editor->notebook))
        add_blank(editor);
    queue_write(editor);
}

static void switched_page(GtkNotebook *notebook, GtkWidget *page, guint index, gpointer data)
{
    Editor *editor = data;
    if (editor->restoring)
        return;
    gtk_widget_grab_focus(GTK_WIDGET(tab_on_page(page)->view));
    queue_write(editor);
}

static void reordered_page(GtkNotebook *notebook, GtkWidget *page, guint index, gpointer data)
{
    queue_write(data);
}

static Tab *find_file(Editor *editor, GFile *file, GFileInfo *info)
{
    const char *id = info ? g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_ID_FILE) : NULL;
    Tab *same_file = NULL;
    int pages = gtk_notebook_get_n_pages(editor->notebook);
    for (int i = 0; i < pages; i++) {
        Tab *tab = tab_at(editor, i);
        if (!tab->file)
            continue;
        if (g_file_equal(tab->file, file))
            return tab;
        if (!id || same_file)
            continue;
        g_autoptr(GFileInfo) opened = g_file_query_info(tab->file, G_FILE_ATTRIBUTE_ID_FILE,
                                                        G_FILE_QUERY_INFO_NONE, NULL, NULL);
        const char *opened_id = opened
            ? g_file_info_get_attribute_string(opened, G_FILE_ATTRIBUTE_ID_FILE) : NULL;
        if (g_strcmp0(id, opened_id) == 0)
            same_file = tab;
    }
    return same_file;
}

static char *file_version(GFileInfo *info)
{
    const char *etag = g_file_info_get_etag(info);
    if (!etag)
        return NULL;
    const char *id = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_ID_FILE);
    return g_strdup_printf(FILE_VERSION_PREFIX "%s/%s/%" G_GUINT64_FORMAT "/%u",
        etag, id ? id : "",
        g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_TIME_CHANGED),
        g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_TIME_CHANGED_NSEC));
}

static gboolean file_version_matches(const char *saved, GFileInfo *info)
{
    if (!saved || !info)
        return FALSE;
    // Existing sessions saved the GIO etag alone.
    if (!g_str_has_prefix(saved, FILE_VERSION_PREFIX))
        return g_strcmp0(saved, g_file_info_get_etag(info)) == 0;
    g_autofree char *current = file_version(info);
    return g_strcmp0(saved, current) == 0;
}

static void open_file(Editor *editor, GFile *file)
{
    g_autofree char *path = g_file_get_path(file);
    if (!path) {
        alert(editor, "Não foi possível abrir o arquivo", "Escolha um arquivo local.");
        return;
    }

    g_autoptr(GError) error = NULL;
    g_autoptr(GFileInfo) info = g_file_query_info(file, FILE_INFO, G_FILE_QUERY_INFO_NONE,
                                                NULL, &error);
    Tab *existing = find_file(editor, file, info);
    if (existing) {
        gtk_notebook_set_current_page(editor->notebook,
                                     gtk_notebook_page_num(editor->notebook, existing->page));
        return;
    }
    if (!info || g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR) {
        alert(editor, "Não foi possível abrir o arquivo",
              error ? error->message : "Escolha um arquivo de texto comum.");
        return;
    }

    g_autofree char *text = NULL;
    gsize length = 0;
    if (!g_file_load_contents(file, NULL, &text, &length, NULL, &error)) {
        alert(editor, "Não foi possível abrir o arquivo", error->message);
        return;
    }
    if (length > G_MAXINT || !g_utf8_validate(text, (gssize)length, NULL)) {
        alert(editor, "Não foi possível abrir o arquivo",
              "O arquivo precisa conter texto UTF-8 válido e ter menos de 2 GB.");
        return;
    }

    Tab *previous = active_tab(editor);
    gboolean replace_blank = previous && !previous->file &&
        gtk_notebook_get_n_pages(editor->notebook) == 1 &&
        !gtk_text_buffer_get_char_count(previous->buffer);
    g_autofree char *version = file_version(info);
    SessionTab initial = { .text = g_ref_string_new_len(text, length), .path = path, .etag = version };
    append_tab(editor, &initial, TRUE);
    g_ref_string_release(initial.text);
    if (replace_blank)
        remove_tab(previous);
}

static void file_opened(GObject *source, GAsyncResult *result, gpointer data)
{
    Editor *editor = data;
    g_autoptr(GError) error = NULL;
    g_autoptr(GFile) file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, &error);
    if (!editor->window)
        return;
    if (file)
        open_file(editor, file);
    else if (!g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) &&
             !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_CANCELLED))
        alert(editor, "Não foi possível abrir o seletor", error->message);
}

static void save_as_chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(GtkWidget) page = data;
    Tab *tab = tab_on_page(page);
    if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, NULL) == 1 &&
        tab->editor->window)
        choose_save_as(tab);
}

static void offer_save_as(Tab *tab, const char *detail)
{
    g_autoptr(GtkAlertDialog) dialog = gtk_alert_dialog_new("Não foi possível salvar no arquivo original");
    const char *buttons[] = { "Cancelar", "Salvar como", NULL };
    gtk_alert_dialog_set_detail(dialog, detail);
    gtk_alert_dialog_set_buttons(dialog, buttons);
    gtk_alert_dialog_set_cancel_button(dialog, 0);
    gtk_alert_dialog_set_default_button(dialog, 1);
    gtk_alert_dialog_set_modal(dialog, TRUE);
    gtk_alert_dialog_choose(dialog, tab->editor->window, NULL, save_as_chosen,
                            g_object_ref(tab->page));
}

static void show_save_error(Tab *tab, gboolean original, const char *detail)
{
    if (original)
        offer_save_as(tab, detail);
    else
        alert(tab->editor, "Não foi possível salvar o arquivo", detail);
}

static void save_file(Tab *tab, GFile *target)
{
    Editor *editor = tab->editor;
    gboolean original = tab->file && g_file_equal(tab->file, target);
    if (!g_file_is_native(target)) {
        alert(editor, "Não foi possível salvar o arquivo", "Escolha um destino local.");
        return;
    }
    g_autoptr(GError) error = NULL;
    g_autoptr(GFileInfo) info = g_file_query_info(target, FILE_INFO, G_FILE_QUERY_INFO_NONE,
                                                NULL, &error);
    if (!original && find_file(editor, target, info)) {
        alert(editor, "O arquivo já está aberto no editor", "Escolha outro destino.");
        return;
    }
    if (original && !file_version_matches(tab->etag, info)) {
        offer_save_as(tab, error ? error->message : "O arquivo mudou fora do editor.");
        return;
    }
    if ((info && g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR) ||
        (error && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND))) {
        show_save_error(tab, original, error ? error->message : "Escolha um arquivo de texto comum.");
        return;
    }
    g_clear_error(&error);

    GRefString *text = tab_text(tab);
    g_autofree char *etag = NULL;
    if (!g_file_replace_contents(target, text, g_ref_string_length(text),
                                 info ? g_file_info_get_etag(info) : NULL, FALSE,
                                 G_FILE_CREATE_NONE, &etag, NULL, &error)) {
        show_save_error(tab, original, error->message);
        return;
    }

    g_autoptr(GFileInfo) saved = g_file_query_info(target, FILE_INFO, G_FILE_QUERY_INFO_NONE,
                                                 NULL, NULL);
    g_free(tab->etag);
    tab->etag = saved && g_strcmp0(etag, g_file_info_get_etag(saved)) == 0
        ? file_version(saved) : g_steal_pointer(&etag);
    g_set_object(&tab->file, target);
    gtk_text_buffer_set_modified(tab->buffer, FALSE);
    update_tab_title(tab);
    queue_write(editor);
}

static void file_saved_as(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(GtkWidget) page = data;
    Tab *tab = tab_on_page(page);
    g_autoptr(GError) error = NULL;
    g_autoptr(GFile) file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, &error);
    if (!tab->editor->window)
        return;
    if (file)
        save_file(tab, file);
    else if (!g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) &&
             !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_CANCELLED))
        alert(tab->editor, "Não foi possível abrir o seletor", error->message);
}

static void choose_save_as(Tab *tab)
{
    g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, "Salvar como");
    if (tab->file)
        gtk_file_dialog_set_initial_file(dialog, tab->file);
    else
        gtk_file_dialog_set_initial_name(dialog, "Sem título.txt");
    gtk_file_dialog_save(dialog, tab->editor->window, NULL, file_saved_as,
                         g_object_ref(tab->page));
}

static void command(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    Editor *editor = data;
    const char *name = g_action_get_name(G_ACTION(action));
    if (!editor->window)
        return;

    if (g_str_equal(name, "new")) {
        add_blank(editor);
    } else if (g_str_equal(name, "open")) {
        g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
        gtk_file_dialog_set_title(dialog, "Abrir arquivo");
        gtk_file_dialog_open(dialog, editor->window, NULL, file_opened, editor);
    } else if (g_str_equal(name, "quit")) {
        gtk_window_close(editor->window);
    } else if (g_str_equal(name, "next-tab") || g_str_equal(name, "previous-tab")) {
        int count = gtk_notebook_get_n_pages(editor->notebook);
        int current = gtk_notebook_get_current_page(editor->notebook);
        int step = g_str_equal(name, "next-tab") ? 1 : -1;
        if (count)
            gtk_notebook_set_current_page(editor->notebook, (current + step + count) % count);
    } else {
        Tab *tab = active_tab(editor);
        if (!tab)
            return;
        if (g_str_equal(name, "close"))
            request_tab_close(tab);
        else if (g_str_equal(name, "save") && tab->file)
            save_file(tab, tab->file);
        else
            choose_save_as(tab);
    }
}

static void exit_chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    Editor *editor = data;
    editor->exit_dialog = FALSE;
    if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, NULL) != 1 ||
        !editor->window)
        return;
    GtkWindow *window = editor->window;
    editor->window = NULL;
    gtk_window_destroy(window);
}

static gboolean close_window(GtkWindow *window, gpointer data)
{
    Editor *editor = data;
    if (flush_session(editor)) {
        editor->window = NULL;
        return FALSE;
    }

    if (!editor->exit_dialog) {
        editor->exit_dialog = TRUE;
        g_autoptr(GtkAlertDialog) dialog = gtk_alert_dialog_new("A sessão não foi gravada");
        const char *buttons[] = { "Continuar editando", "Sair mesmo assim", NULL };
        gtk_alert_dialog_set_detail(dialog, "As últimas alterações podem ser perdidas se você sair.");
        gtk_alert_dialog_set_buttons(dialog, buttons);
        gtk_alert_dialog_set_cancel_button(dialog, 0);
        gtk_alert_dialog_set_default_button(dialog, 0);
        gtk_alert_dialog_set_modal(dialog, TRUE);
        gtk_alert_dialog_choose(dialog, editor->window, NULL, exit_chosen, editor);
    }
    return TRUE;
}

static void query_end(GtkApplication *application, gpointer data)
{
    Editor *editor = data;
    if (editor->window && !flush_session(editor) && !editor->logout_inhibitor) {
        editor->logout_inhibitor = gtk_application_inhibit(application, editor->window,
            GTK_APPLICATION_INHIBIT_LOGOUT, "A sessão do editor ainda não foi gravada.");
    }
}

static void shutdown_editor(GApplication *application, gpointer data)
{
    Editor *editor = data;
    if (editor->window)
        flush_session(editor);
}

static void retry_write(GtkButton *button, gpointer data)
{
    Editor *editor = data;
    g_clear_handle_id(&editor->save_timer, g_source_remove);
    start_write(editor);
}

static GtkWidget *header_button(const char *icon, const char *label, const char *action)
{
    GtkWidget *button = gtk_button_new_from_icon_name(icon);
    gtk_actionable_set_action_name(GTK_ACTIONABLE(button), action);
    gtk_widget_set_tooltip_text(button, label);
    gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   label, -1);
    return button;
}

static void build_window(Editor *editor)
{
    editor->window = GTK_WINDOW(gtk_application_window_new(editor->application));
    gtk_window_set_title(editor->window, APP_TITLE);
    gtk_window_set_icon_name(editor->window, "accessories-text-editor");
    gtk_window_set_default_size(editor->window, 820, 560);
    g_signal_connect(editor->window, "close-request", G_CALLBACK(close_window), editor);

    GtkWidget *header = gtk_header_bar_new();
    gtk_window_set_titlebar(editor->window, header);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header),
        header_button("document-new-symbolic", "Nova aba (Ctrl+T)", "app.new"));
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header),
        header_button("document-open-symbolic", "Abrir (Ctrl+O)", "app.open"));
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header),
        header_button("document-save-symbolic", "Salvar (Ctrl+S)", "app.save"));

    g_autoptr(GMenu) menu = g_menu_new();
    g_menu_append(menu, "Salvar como…", "app.save-as");
    g_menu_append(menu, "Sair", "app.quit");
    GtkWidget *menu_button = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(menu_button), "open-menu-symbolic");
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(menu_button), G_MENU_MODEL(menu));
    gtk_accessible_update_property(GTK_ACCESSIBLE(menu_button), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   "Menu", -1);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(header), menu_button);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    editor->notebook = GTK_NOTEBOOK(gtk_notebook_new());
    gtk_notebook_set_scrollable(editor->notebook, TRUE);
    gtk_notebook_set_show_border(editor->notebook, FALSE);
    gtk_widget_set_vexpand(GTK_WIDGET(editor->notebook), TRUE);
    GtkGesture *tab_bar_gesture = gtk_gesture_drag_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(tab_bar_gesture), GDK_BUTTON_PRIMARY);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(tab_bar_gesture), GTK_PHASE_CAPTURE);
    g_signal_connect(tab_bar_gesture, "drag-update", G_CALLBACK(tab_bar_dragged), NULL);
    g_signal_connect(tab_bar_gesture, "drag-end", G_CALLBACK(tab_bar_released), editor);
    gtk_widget_add_controller(GTK_WIDGET(editor->notebook), GTK_EVENT_CONTROLLER(tab_bar_gesture));
    g_signal_connect_after(editor->notebook, "switch-page", G_CALLBACK(switched_page), editor);
    g_signal_connect(editor->notebook, "page-reordered", G_CALLBACK(reordered_page), editor);
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(editor->notebook));

    editor->warning = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_margin_top(editor->warning, 6);
    gtk_widget_set_margin_bottom(editor->warning, 6);
    gtk_widget_set_margin_start(editor->warning, 12);
    gtk_widget_set_margin_end(editor->warning, 12);
    editor->warning_label = GTK_LABEL(gtk_label_new(NULL));
    gtk_label_set_wrap(editor->warning_label, TRUE);
    gtk_label_set_xalign(editor->warning_label, 0);
    gtk_widget_set_hexpand(GTK_WIDGET(editor->warning_label), TRUE);
    gtk_box_append(GTK_BOX(editor->warning), GTK_WIDGET(editor->warning_label));
    editor->retry = gtk_button_new_with_label("Tentar novamente");
    g_signal_connect(editor->retry, "clicked", G_CALLBACK(retry_write), editor);
    gtk_box_append(GTK_BOX(editor->warning), editor->retry);
    gtk_widget_set_visible(editor->warning, FALSE);
    gtk_box_append(GTK_BOX(box), editor->warning);
    gtk_window_set_child(editor->window, box);
}

static void activate(GtkApplication *application, gpointer data)
{
    Editor *editor = data;
    if (!editor->window) {
        editor->restoring = TRUE;
        build_window(editor);
        g_autofree char *path = g_build_filename(g_get_user_state_dir(),
                                                "best-linux-editor", "session.sqlite3", NULL);
        g_autoptr(GError) error = NULL;
        SessionSnapshot *snapshot = session_load(&editor->store, path, &error);
        if (snapshot) {
            for (guint i = 0; i < snapshot->tabs->len; i++)
                append_tab(editor, g_ptr_array_index(snapshot->tabs, i), FALSE);
            if (snapshot->tabs->len)
                gtk_notebook_set_current_page(editor->notebook,
                    CLAMP(snapshot->active, 0, (int)snapshot->tabs->len - 1));
            session_snapshot_free(snapshot);
        }
        if (!active_tab(editor))
            add_blank(editor);
        editor->restoring = FALSE;
        gtk_window_set_focus(editor->window, GTK_WIDGET(active_tab(editor)->view));
        show_session_status(editor, error);
    }
    gtk_window_present(editor->window);
}

static void open_files(GApplication *application, GFile **files, int count,
                       const char *hint, gpointer data)
{
    Editor *editor = data;
    activate(editor->application, editor);
    for (int i = 0; i < count; i++)
        open_file(editor, files[i]);
}

static void editor_free(gpointer data)
{
    Editor *editor = data;
    g_clear_handle_id(&editor->save_timer, g_source_remove);
    session_store_clear(&editor->store);
    g_free(editor);
}

int main(int argc, char **argv)
{
    g_autoptr(GtkApplication) application = gtk_application_new(APP_ID, G_APPLICATION_HANDLES_OPEN);
    Editor *editor = g_new0(Editor, 1);
    editor->application = application;
    g_mutex_init(&editor->store.lock);
    g_object_set_data_full(G_OBJECT(application), "editor", editor, editor_free);
    g_object_set(application, "register-session", TRUE, NULL);
    g_set_application_name(APP_TITLE);

    const GActionEntry actions[] = {
        { .name = "new", .activate = command },
        { .name = "open", .activate = command },
        { .name = "save", .activate = command },
        { .name = "save-as", .activate = command },
        { .name = "close", .activate = command },
        { .name = "quit", .activate = command },
        { .name = "next-tab", .activate = command },
        { .name = "previous-tab", .activate = command },
    };
    g_action_map_add_action_entries(G_ACTION_MAP(application), actions, G_N_ELEMENTS(actions), editor);
    const struct {
        const char *action;
        const char *keys[3];
    } shortcuts[] = {
        { "app.new", { "<Primary>t", "<Primary>n" } },
        { "app.open", { "<Primary>o" } },
        { "app.save", { "<Primary>s" } },
        { "app.save-as", { "<Primary><Shift>s" } },
        { "app.close", { "<Primary>w" } },
        { "app.quit", { "<Primary>q" } },
        { "app.next-tab", { "<Primary>Tab", "<Primary>Page_Down" } },
        { "app.previous-tab", { "<Primary><Shift>Tab", "<Primary>Page_Up" } },
    };
    for (guint i = 0; i < G_N_ELEMENTS(shortcuts); i++)
        gtk_application_set_accels_for_action(application, shortcuts[i].action, shortcuts[i].keys);

    g_signal_connect(application, "activate", G_CALLBACK(activate), editor);
    g_signal_connect(application, "open", G_CALLBACK(open_files), editor);
    g_signal_connect(application, "query-end", G_CALLBACK(query_end), editor);
    g_signal_connect(application, "shutdown", G_CALLBACK(shutdown_editor), editor);
    return g_application_run(G_APPLICATION(application), argc, argv);
}
