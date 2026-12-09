/* "Open with > Choose another app", like Windows 11: a list of apps for the
 * file type, a search, "Just once" and "Always". Always makes it the default
 * app for that type (the same mimeapps.list every desktop reads). */
#include "xplora.h"
#include <gio/gdesktopappinfo.h>
#include <string.h>

typedef struct {
  XpWindow *w;
  GList *files;
  char *ctype;
  GtkWidget *dlg, *list, *search, *always;
  GPtrArray *apps;        /* GAppInfo*, same order as the rows */
} Ow;

static void ow_free(Ow *o) {
  g_list_free_full(o->files, g_object_unref);
  g_free(o->ctype);
  g_ptr_array_unref(o->apps);
  g_free(o);
}

static GAppInfo *selected_app(Ow *o) {
  GtkListBoxRow *r = gtk_list_box_get_selected_row(GTK_LIST_BOX(o->list));
  if (!r) return NULL;
  return g_object_get_data(G_OBJECT(r), "xp-app");
}

static void launch(Ow *o, GAppInfo *app, gboolean always) {
  GError *e = NULL;
  gboolean ok = TRUE;
  if (always) {
    if (!g_app_info_set_as_default_for_type(app, o->ctype, &e)) { xp_toast(o->w, "%s", e->message); g_clear_error(&e); ok = FALSE; }
  } else g_app_info_set_as_last_used_for_type(app, o->ctype, NULL);
  GAppLaunchContext *ctx = xp_launch_context(GTK_WIDGET(o->w->win));
  if (!g_app_info_launch(app, o->files, ctx, &e)) { xp_toast(o->w, "%s", e->message); g_error_free(e); ok = FALSE; }
  else if (xp_set->track_recent)
    for (GList *l = o->files; l; l = l->next) {
      char *u = g_file_get_uri(l->data);
      gtk_recent_manager_add_item(gtk_recent_manager_get_default(), u);
      g_free(u);
    }
  if (always && ok) {
    char *d = g_content_type_get_description(o->ctype);
    xp_toast(o->w, "%s now opens %s files.", g_app_info_get_display_name(app), d);
    g_free(d);
  }
  g_object_unref(ctx);
}

static void ow_once(GtkWidget *b, Ow *o) {
  GAppInfo *a = selected_app(o);
  if (!a) return;
  g_object_ref(a);
  launch(o, a, gtk_check_button_get_active(GTK_CHECK_BUTTON(o->always)));
  g_object_unref(a);
  gtk_window_destroy(GTK_WINDOW(o->dlg));
}

static void ow_always(GtkWidget *b, Ow *o) {
  GAppInfo *a = selected_app(o);
  if (!a) return;
  g_object_ref(a);
  launch(o, a, TRUE);
  g_object_unref(a);
  gtk_window_destroy(GTK_WINDOW(o->dlg));
}

static void ow_row_activated(GtkListBox *lb, GtkListBoxRow *r, Ow *o) { ow_once(NULL, o); }

static gboolean ow_filter(GtkListBoxRow *r, gpointer d) {
  Ow *o = d;
  const char *q = gtk_editable_get_text(GTK_EDITABLE(o->search));
  if (!q || !*q) return TRUE;
  const char *name = g_object_get_data(G_OBJECT(r), "xp-name");
  if (!name) return FALSE;   /* headers hide while searching */
  char *a = g_utf8_casefold(name, -1), *b = g_utf8_casefold(q, -1);
  gboolean hit = strstr(a, b) != NULL;
  g_free(a); g_free(b);
  return hit;
}

static void ow_search(GtkSearchEntry *e, Ow *o) {
  gtk_list_box_invalidate_filter(GTK_LIST_BOX(o->list));
  /* keep a visible row selected so Enter works */
  for (int i = 0;; i++) {
    GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(o->list), i);
    if (!r) break;
    if (g_object_get_data(G_OBJECT(r), "xp-app") && gtk_widget_get_child_visible(GTK_WIDGET(r)) && ow_filter(r, o)) {
      gtk_list_box_select_row(GTK_LIST_BOX(o->list), r);
      break;
    }
  }
}

static void add_header(Ow *o, const char *text) {
  GtkWidget *l = gtk_label_new(text);
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_widget_add_css_class(l, "dim-label");
  gtk_widget_set_margin_top(l, 8);
  gtk_widget_set_margin_start(l, 6);
  GtkWidget *r = gtk_list_box_row_new();
  gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(r), l);
  gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(r), FALSE);
  gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(r), FALSE);
  gtk_list_box_append(GTK_LIST_BOX(o->list), r);
}

static GtkWidget *add_app(Ow *o, GAppInfo *a, const char *note) {
  GtkWidget *b = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  gtk_widget_set_margin_top(b, 4); gtk_widget_set_margin_bottom(b, 4);
  gtk_widget_set_margin_start(b, 6); gtk_widget_set_margin_end(b, 6);
  GIcon *ic = g_app_info_get_icon(a);
  GtkWidget *img = ic ? gtk_image_new_from_gicon(ic) : gtk_image_new_from_icon_name("application-x-executable");
  gtk_image_set_pixel_size(GTK_IMAGE(img), 32);
  GtkWidget *l = gtk_label_new(g_app_info_get_display_name(a));
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_widget_set_hexpand(l, TRUE);
  gtk_box_append(GTK_BOX(b), img);
  gtk_box_append(GTK_BOX(b), l);
  if (note) {
    GtkWidget *n = gtk_label_new(note);
    gtk_widget_add_css_class(n, "dim-label");
    gtk_box_append(GTK_BOX(b), n);
  }
  GtkWidget *r = gtk_list_box_row_new();
  gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(r), b);
  g_object_set_data_full(G_OBJECT(r), "xp-app", g_object_ref(a), g_object_unref);
  g_object_set_data_full(G_OBJECT(r), "xp-name", g_strdup(g_app_info_get_display_name(a)), g_free);
  gtk_widget_set_tooltip_text(r, g_app_info_get_description(a));
  gtk_list_box_append(GTK_LIST_BOX(o->list), r);
  g_ptr_array_add(o->apps, g_object_ref(a));
  return r;
}

static gboolean seen(Ow *o, GAppInfo *a) {
  for (guint i = 0; i < o->apps->len; i++) if (g_app_info_equal(o->apps->pdata[i], a)) return TRUE;
  return FALSE;
}

static gint by_name(gconstpointer x, gconstpointer y) {
  return g_utf8_collate(g_app_info_get_display_name((GAppInfo *)x), g_app_info_get_display_name((GAppInfo *)y));
}

/* "Look for another app on this PC": any program, wrapped in a desktop entry by GIO */
static void pick_done(GObject *src, GAsyncResult *r, gpointer d) {
  GtkWidget *dlg = d;
  GFile *f = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(src), r, NULL);
  char *p = f ? g_file_get_path(f) : NULL;
  Ow *o = gtk_window_get_child(GTK_WINDOW(dlg)) ? g_object_get_data(G_OBJECT(dlg), "xp-ow") : NULL;   /* closed meanwhile? */
  if (!p || !o) { g_free(p); g_clear_object(&f); g_object_unref(dlg); return; }
  char *q = g_shell_quote(p), *cmd = g_strdup_printf("%s %%F", q), *bn = g_file_get_basename(f);
  GError *e = NULL;
  GAppInfo *a = g_app_info_create_from_commandline(cmd, bn, G_APP_INFO_CREATE_NONE, &e);
  if (a) {
    gboolean always = gtk_check_button_get_active(GTK_CHECK_BUTTON(o->always));
    launch(o, a, always);
    g_object_unref(a);
    gtk_window_destroy(GTK_WINDOW(o->dlg));
  } else { xp_toast(o->w, "%s", e->message); g_error_free(e); }
  g_free(p); g_free(q); g_free(cmd); g_free(bn);
  g_object_unref(f);
  g_object_unref(dlg);
}

static void ow_browse(GtkWidget *b, Ow *o) {
  GtkFileDialog *fd = gtk_file_dialog_new();
  gtk_file_dialog_set_title(fd, "Choose a program");
  GFile *bin = g_file_new_for_path("/usr/bin");
  gtk_file_dialog_set_initial_folder(fd, bin);
  gtk_file_dialog_open(fd, GTK_WINDOW(o->dlg), NULL, pick_done, g_object_ref(o->dlg));
  g_object_unref(bin); g_object_unref(fd);
}

void xp_openwith_dialog(XpWindow *w, GList *files) {
  if (!files) return;
  GFileInfo *i = g_file_query_info(files->data, "standard::content-type,standard::display-name", 0, NULL, NULL);
  const char *ct = i ? g_file_info_get_content_type(i) : NULL;
  Ow *o = g_new0(Ow, 1);
  o->w = w;
  o->ctype = g_strdup(ct ? ct : "application/octet-stream");
  for (GList *l = files; l; l = l->next) o->files = g_list_append(o->files, g_object_ref(l->data));
  o->apps = g_ptr_array_new_with_free_func(g_object_unref);
  char *name = i ? g_strdup(g_file_info_get_display_name(i)) : g_file_get_basename(files->data);
  if (i) g_object_unref(i);
  const char *dot = strrchr(name, '.');
  char *what = dot && dot != name ? g_strdup_printf("%s file", dot) : g_content_type_get_description(o->ctype);

  o->dlg = xp_dialog_new(w, "Open with", 460);
  g_object_set_data_full(G_OBJECT(o->dlg), "xp-ow", o, (GDestroyNotify)ow_free);
  gtk_window_set_default_size(GTK_WINDOW(o->dlg), 460, 560);
  GtkWidget *body = xp_dialog_body(o->dlg);
  char *t = g_strdup_printf("Select an app to open this %s", what);
  xp_dialog_label(body, t, "xp-big");
  g_free(t);
  GtkWidget *nl = xp_dialog_label(body, name, "dim-label");
  gtk_label_set_ellipsize(GTK_LABEL(nl), PANGO_ELLIPSIZE_MIDDLE);
  o->search = gtk_search_entry_new();
  g_object_set(o->search, "placeholder-text", "Search apps", NULL);
  gtk_box_append(GTK_BOX(body), o->search);
  o->list = gtk_list_box_new();
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(o->list), GTK_SELECTION_BROWSE);
  gtk_list_box_set_filter_func(GTK_LIST_BOX(o->list), ow_filter, o, NULL);
  GtkWidget *sw = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), o->list);
  gtk_widget_set_vexpand(sw, TRUE);
  gtk_widget_set_size_request(sw, -1, 300);
  gtk_box_append(GTK_BOX(body), sw);

  GAppInfo *def = g_app_info_get_default_for_type(o->ctype, FALSE);
  GtkWidget *first = NULL;
  if (def) {
    add_header(o, "Current default");
    first = add_app(o, def, NULL);
  }
  GList *rec = g_app_info_get_recommended_for_type(o->ctype);
  gboolean hdr = FALSE;
  for (GList *l = rec; l; l = l->next) {
    if (seen(o, l->data)) continue;
    if (!hdr) { add_header(o, "Suggested apps"); hdr = TRUE; }
    GtkWidget *r = add_app(o, l->data, NULL);
    if (!first) first = r;
  }
  g_list_free_full(rec, g_object_unref);
  GList *all = g_list_sort(g_app_info_get_all(), by_name);
  hdr = FALSE;
  for (GList *l = all; l; l = l->next) {
    GAppInfo *a = l->data;
    if (!g_app_info_should_show(a) || seen(o, a)) continue;
    if (!g_app_info_supports_files(a) && !g_app_info_supports_uris(a)) continue;
    if (!hdr) { add_header(o, "More apps on this PC"); hdr = TRUE; }
    GtkWidget *r = add_app(o, a, NULL);
    if (!first) first = r;
  }
  g_list_free_full(all, g_object_unref);
  if (def) g_object_unref(def);
  if (first) gtk_list_box_select_row(GTK_LIST_BOX(o->list), GTK_LIST_BOX_ROW(first));

  GtkWidget *browse = gtk_button_new_with_label("Look for another app on this PC");
  gtk_widget_add_css_class(browse, "flat");
  gtk_widget_set_halign(browse, GTK_ALIGN_START);
  g_signal_connect(browse, "clicked", G_CALLBACK(ow_browse), o);
  gtk_box_append(GTK_BOX(body), browse);
  char *al = dot && dot != name ? g_strdup_printf("Always use this app to open %s files", dot)
                                : g_strdup("Always use this app for this type of file");
  o->always = gtk_check_button_new_with_label(al);
  g_free(al);
  gtk_box_append(GTK_BOX(body), o->always);
  xp_dialog_button(o->dlg, "Always", FALSE, G_CALLBACK(ow_always), o);
  xp_dialog_button(o->dlg, "Just once", TRUE, G_CALLBACK(ow_once), o);
  g_signal_connect(o->list, "row-activated", G_CALLBACK(ow_row_activated), o);
  g_signal_connect(o->search, "search-changed", G_CALLBACK(ow_search), o);
  gtk_window_present(GTK_WINDOW(o->dlg));
  gtk_widget_grab_focus(o->search);
  g_free(name); g_free(what);
}

/* Properties and the right click menu ask this: is there any app at all? */
gboolean xp_openwith_has_default(GFile *f) {
  GFileInfo *i = g_file_query_info(f, "standard::content-type", 0, NULL, NULL);
  const char *ct = i ? g_file_info_get_content_type(i) : NULL;
  GAppInfo *a = ct ? g_app_info_get_default_for_type(ct, FALSE) : NULL;
  gboolean r = a != NULL;
  if (a) g_object_unref(a);
  if (i) g_object_unref(i);
  return r;
}
