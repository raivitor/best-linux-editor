#include <glib/gstdio.h>

// Exercise the editor's internal callbacks without exposing a test API.
#define main editor_main
#include "editor.c"
#undef main

static void check_draft_title(void)
{
    const struct {
        const char *text;
        const char *title;
    } cases[] = {
        { "", "Sem título 1" },
        { "\nSegunda linha", "Sem título 1" },
        { "Primeira linha\r\nSegunda linha", "Primeira linha" },
        { "Primeira linha\u2028Segunda linha", "Primeira linha" },
        { "\u2028Segunda linha", "Sem título 1" },
        { "123456789012345678901234567890\nSegunda linha", "123456789012345678901234567890" },
        { "1234567890123456789012345678901", "12345678901234567890123456789…" },
        { "123456789012345678901234567a\u0301👩‍💻xy", "123456789012345678901234567a\u0301👩‍💻…" },
    };

    g_autoptr(GtkTextBuffer) buffer = gtk_text_buffer_new(NULL);
    Tab draft = { .buffer = buffer, .untitled = 1 };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        gtk_text_buffer_set_text(buffer, cases[i].text, -1);
        g_autofree char *title = draft_title(&draft);
        g_assert_cmpstr(title, ==, cases[i].title);
        g_assert_cmpstr(tab_text(&draft), ==, cases[i].text);
        g_clear_pointer(&draft.text, g_ref_string_release);
    }
}

static void dispatch_events(void)
{
    // Let the display deliver input and GTK lay out any tabs that changed.
    gint64 deadline = g_get_monotonic_time() + 100 * G_TIME_SPAN_MILLISECOND;
    do {
        while (g_main_context_iteration(NULL, FALSE))
            ;
        g_usleep(1000);
    } while (g_get_monotonic_time() < deadline);
}

static void check_saved_title(void)
{
    gtk_init();
    g_autoptr(GtkWidget) notebook = g_object_ref_sink(gtk_notebook_new());
    Editor editor = { .notebook = GTK_NOTEBOOK(notebook) };
    gtk_notebook_set_scrollable(editor.notebook, TRUE);
    GtkWindow *window = GTK_WINDOW(gtk_window_new());
    gtk_window_set_default_size(window, 580, 560);
    gtk_window_set_child(window, notebook);
    SessionTab initial = { .text = g_ref_string_new("") };
    Tab *tab = append_tab(&editor, &initial, FALSE);
    g_ref_string_release(initial.text);
    gtk_window_present(window);

    g_autofree char *first_line = g_strnfill(30, 'W');
    gtk_text_buffer_set_text(tab->buffer, first_line, -1);
    dispatch_events();
    g_assert_true(gtk_widget_get_mapped(GTK_WIDGET(tab->label)));
    g_assert_cmpstr(gtk_label_get_text(tab->label), ==, first_line);
    g_assert_false(pango_layout_is_ellipsized(gtk_label_get_layout(tab->label)));

    g_autofree char *long_line = g_strconcat(first_line, "x", NULL);
    g_autofree char *truncated = g_strdup_printf("%.29s…", first_line);
    gtk_text_buffer_set_text(tab->buffer, long_line, -1);
    dispatch_events();
    g_assert_cmpstr(gtk_label_get_text(tab->label), ==, truncated);
    g_assert_false(pango_layout_is_ellipsized(gtk_label_get_layout(tab->label)));

    gtk_text_buffer_set_text(tab->buffer, "Título do rascunho\nOutra linha", -1);
    g_assert_cmpstr(gtk_label_get_text(tab->label), ==, "Título do rascunho");
    g_assert_true(gtk_widget_get_visible(tab->dirty_indicator));

    g_autoptr(GError) error = NULL;
    g_autofree char *directory = g_dir_make_tmp("best-editor-title-XXXXXX", &error);
    g_assert_no_error(error);
    const char *name = "arquivo com nome completo acima de trinta caracteres.txt";
    g_autoptr(GFile) file = g_file_new_build_filename(directory, name, NULL);
    save_file(tab, file);
    dispatch_events();
    g_assert_cmpstr(gtk_label_get_text(tab->label), ==, name);
    g_assert_false(pango_layout_is_ellipsized(gtk_label_get_layout(tab->label)));
    g_assert_false(gtk_widget_get_visible(tab->dirty_indicator));

    g_autofree char *very_long_name = g_strnfill(180, 'W');
    g_autoptr(GFile) very_long_file = g_file_new_build_filename(directory, very_long_name, NULL);
    save_file(tab, very_long_file);
    dispatch_events();
    g_assert_cmpstr(gtk_label_get_text(tab->label), ==, very_long_name);
    g_assert_true(pango_layout_is_ellipsized(gtk_label_get_layout(tab->label)));
    g_assert_cmpint(gtk_widget_get_width(GTK_WIDGET(window)), ==, 580);

    const char *new_name = "nome\ncom quebra.txt";
    g_autoptr(GFile) renamed = g_file_new_build_filename(directory, new_name, NULL);
    save_file(tab, renamed);
    dispatch_events();
    g_assert_cmpstr(gtk_label_get_text(tab->label), ==, new_name);
    g_assert_false(pango_layout_is_ellipsized(gtk_label_get_layout(tab->label)));
    g_assert_cmpint(pango_layout_get_line_count(gtk_label_get_layout(tab->label)), ==, 1);
    g_autofree char *path = g_file_get_parse_name(renamed);
    g_assert_cmpstr(gtk_widget_get_tooltip_text(GTK_WIDGET(tab->label)), ==, path);

    gtk_text_buffer_set_text(tab->buffer, "Edição depois de salvar", -1);
    g_assert_cmpstr(gtk_label_get_text(tab->label), ==, new_name);
    g_assert_true(gtk_widget_get_visible(tab->dirty_indicator));

    SessionSnapshot *snapshot = capture(&editor);
    Tab *restored = append_tab(&editor, g_ptr_array_index(snapshot->tabs, 0), FALSE);
    g_assert_cmpstr(gtk_label_get_text(restored->label), ==, new_name);
    g_assert_true(gtk_widget_get_visible(restored->dirty_indicator));
    session_snapshot_free(snapshot);

    g_assert_true(g_file_delete(file, NULL, &error));
    g_assert_true(g_file_delete(very_long_file, NULL, &error));
    g_assert_true(g_file_delete(renamed, NULL, &error));
    g_assert_cmpint(g_rmdir(directory), ==, 0);
    gtk_window_destroy(window);
}

static void pointer_action(GtkWidget *widget, int x, int y, const char *action)
{
    GtkWidget *window = GTK_WIDGET(gtk_widget_get_root(widget));
    graphene_point_t point;
    g_assert_true(gtk_widget_compute_point(widget, window, &GRAPHENE_POINT_INIT(x, y), &point));
    g_autofree char *command = g_strdup_printf("xdotool mousemove %d %d %s",
                                               (int)point.x, (int)point.y, action);
    g_autoptr(GError) error = NULL;
    int status;
    g_assert_true(g_spawn_command_line_sync(command, NULL, NULL, &status, &error));
    g_assert_no_error(error);
    g_assert_true(g_spawn_check_wait_status(status, &error));
    g_assert_no_error(error);
    dispatch_events();
}

static void click_center(GtkWidget *widget)
{
    pointer_action(widget, gtk_widget_get_width(widget) / 2,
                   gtk_widget_get_height(widget) / 2, "click 1");
}

static void check_text_pointer(void)
{
    gtk_init();
    GtkWindow *window = GTK_WINDOW(gtk_window_new());
    Editor editor = { .notebook = GTK_NOTEBOOK(gtk_notebook_new()) };
    gtk_window_set_default_size(window, 580, 560);
    gtk_window_set_child(window, GTK_WIDGET(editor.notebook));
    add_blank(&editor);
    Tab *tab = active_tab(&editor);
    GtkWidget *view = GTK_WIDGET(tab->view);
    gtk_window_present(window);
    dispatch_events();

    g_assert_true(gtk_widget_get_mapped(view));
    GdkCursor *cursor = gtk_widget_get_cursor(view);
    g_assert_nonnull(cursor);
    g_assert_nonnull(gdk_cursor_get_texture(cursor));

    pointer_action(view, 12, 16, "click 1 type teste");
    g_assert_cmpstr(tab_text(tab), ==, "teste");
    g_assert_cmpstr(gdk_cursor_get_name(gtk_widget_get_cursor(view)), ==, "none");
    pointer_action(view, 14, 16, "");
    g_assert_true(gtk_widget_get_cursor(view) == cursor);

    pointer_action(view, 12, 16, "mousedown 1");
    pointer_action(view, 100, 16, "mouseup 1");
    g_assert_true(gtk_text_buffer_get_has_selection(tab->buffer));

    add_blank(&editor);
    dispatch_events();
    GtkWidget *other_view = GTK_WIDGET(active_tab(&editor)->view);
    g_assert_false(gtk_widget_get_mapped(view));
    g_assert_nonnull(gdk_cursor_get_texture(gtk_widget_get_cursor(other_view)));
    click_center(GTK_WIDGET(tab->label));
    g_assert_true(gtk_widget_get_mapped(view));
    g_assert_true(gtk_widget_get_cursor(view) == cursor);

    gtk_window_destroy(window);
}

static void check_tab_bar(void)
{
    g_autoptr(GtkApplication) app = gtk_application_new(APP_ID, G_APPLICATION_NON_UNIQUE);
    g_autoptr(GError) error = NULL;
    g_assert_true(g_application_register(G_APPLICATION(app), NULL, &error));
    g_assert_no_error(error);

    Editor editor = { .application = app };
    build_window(&editor);
    add_blank(&editor);
    gtk_window_present(editor.window);
    dispatch_events();

    Tab *first = active_tab(&editor);
    GtkWidget *header = gtk_widget_get_first_child(GTK_WIDGET(editor.notebook));
    GtkWidget *tabs = gtk_widget_get_first_child(header);
    int x = gtk_widget_get_width(tabs) - 30;
    int y = gtk_widget_get_height(tabs) / 2;

    pointer_action(tabs, x, y, "mousedown 1");
    pointer_action(tabs, x - 65, y, "");
    pointer_action(tabs, x, y, "mouseup 1");
    g_assert_cmpint(gtk_notebook_get_n_pages(editor.notebook), ==, 1);

    pointer_action(tabs, x, y, "click 1");
    g_assert_cmpint(gtk_notebook_get_n_pages(editor.notebook), ==, 2);
    Tab *second = active_tab(&editor);
    g_assert_true(second != first);
    g_assert_true(gtk_window_get_focus(editor.window) == GTK_WIDGET(second->view));
    click_center(GTK_WIDGET(second->view));
    g_assert_cmpint(gtk_notebook_get_n_pages(editor.notebook), ==, 2);
    click_center(GTK_WIDGET(first->label));
    g_assert_true(active_tab(&editor) == first);

    GtkWidget *first_label = GTK_WIDGET(first->label);
    GtkWidget *second_label = GTK_WIDGET(second->label);
    int second_mid_y = gtk_widget_get_height(second_label) / 2;
    graphene_point_t drop;
    g_assert_true(gtk_widget_compute_point(first_label, tabs,
        &GRAPHENE_POINT_INIT(4, gtk_widget_get_height(first_label) / 2), &drop));
    pointer_action(second_label, 8, second_mid_y, "mousedown 1");
    pointer_action(second_label, -17, second_mid_y, "");
    pointer_action(tabs, drop.x, drop.y, "");
    pointer_action(tabs, drop.x, drop.y, "mouseup 1");
    g_assert_true(tab_at(&editor, 0) == second);
    g_assert_cmpint(gtk_notebook_get_n_pages(editor.notebook), ==, 2);

    GtkWidget *second_header = gtk_notebook_get_tab_label(editor.notebook, second->page);
    click_center(gtk_widget_get_last_child(second_header));
    g_assert_cmpint(gtk_notebook_get_n_pages(editor.notebook), ==, 1);

    for (int i = 0; i < 20; i++) {
        add_blank(&editor);
        gtk_text_buffer_set_text(active_tab(&editor)->buffer, "Um título para ocupar espaço", -1);
    }
    dispatch_events();

    GtkWidget *first_arrow = gtk_widget_get_first_child(tabs);
    GtkWidget *last_arrow = gtk_widget_get_last_child(tabs);
    g_assert_cmpstr(gtk_widget_get_css_name(first_arrow), ==, "arrow");
    g_assert_cmpstr(gtk_widget_get_css_name(last_arrow), ==, "arrow");
    g_assert_true(gtk_widget_get_mapped(first_arrow));
    g_assert_true(gtk_widget_get_mapped(last_arrow));
    click_center(last_arrow);
    click_center(first_arrow);
    g_assert_cmpint(gtk_notebook_get_n_pages(editor.notebook), ==, 21);

    gtk_window_destroy(editor.window);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/editor/draft-title", check_draft_title);
    g_test_add_func("/editor/ui/saved-title", check_saved_title);
    g_test_add_func("/editor/ui/text-pointer", check_text_pointer);
    g_test_add_func("/editor/ui/tab-bar", check_tab_bar);
    return g_test_run();
}
