/* File chooser backend for xdg-desktop-portal using the Xplora window. */
#include "xplora.h"
#include <string.h>
#ifdef GDK_WINDOWING_WAYLAND
#include <gdk/wayland/gdkwayland.h>
#endif
#ifdef XP_PORTAL_X11
#include <gdk/x11/gdkx.h>
#endif

#define PORTAL "org.freedesktop.portal.Desktop"
#define BACKEND "org.freedesktop.impl.portal.desktop.xplora"
#define CHOOSER "org.freedesktop.impl.portal.FileChooser"
#define REQUEST "org.freedesktop.impl.portal.Request"
#define CHOOSER_ARGS "<arg type='o'/><arg type='s'/><arg type='s'/><arg type='s'/>" \
                     "<arg type='a{sv}'/><arg type='u' direction='out'/>" \
                     "<arg type='a{sv}' direction='out'/>"

static const char portal_xml[] =
  "<node><interface name='" CHOOSER "'>"
  "<method name='OpenFile'>" CHOOSER_ARGS "</method>"
  "<method name='SaveFile'>" CHOOSER_ARGS "</method>"
  "<method name='SaveFiles'>" CHOOSER_ARGS "</method>"
  "</interface><interface name='" REQUEST "'><method name='Close'/>"
  "</interface></node>";

typedef struct {
  GDBusMethodInvocation *call;
  GVariant *options;
  GtkWindow *window;
  XpWindow *explorer;
  GtkWidget *name, *error;
  GPtrArray *files, *filters;
  GHashTable *choices;
  GVariant *filter;
  GCancellable *cancel;
  guint object_id, watch, accept_idle;
  gboolean save, save_many, directory, multiple, confirming;
} PortalRequest;

static GMainLoop *loop;
static GtkApplication *app;
static const char *choice_value(GtkWidget *widget);
static GDBusNodeInfo *interfaces;
static guint active_requests, idle_id;

static gboolean stop_idle(gpointer data) {
  if (app && gtk_application_get_windows(app)) return G_SOURCE_CONTINUE;
  idle_id = 0;
  g_main_loop_quit(loop);
  return G_SOURCE_REMOVE;
}

static void reset_idle(void) {
  g_clear_handle_id(&idle_id, g_source_remove);
  if (!active_requests) idle_id = g_timeout_add_seconds(30, stop_idle, NULL);
}

static gboolean bool_option(GVariant *options, const char *key, gboolean fallback) {
  g_variant_lookup(options, key, "b", &fallback);
  return fallback;
}

/* Read a portal bytestring without assuming it has a terminator. */
static char *path_bytes(GVariant *bytes) {
  if (!bytes) return NULL;
  gsize size;
  const char *data = g_variant_get_fixed_array(bytes, &size, 1);
  if (size < 2 || memchr(data, 0, size) != data + size - 1) return NULL;
  return g_strndup(data, size - 1);
}

static GFile *path_option(GVariant *options, const char *key) {
  g_autoptr(GVariant) bytes = g_variant_lookup_value(options, key, G_VARIANT_TYPE_BYTESTRING);
  g_autofree char *path = path_bytes(bytes);
  return path && g_path_is_absolute(path) ? g_file_new_for_path(path) : NULL;
}

static char *local_uri(GFile *file) {
  g_autofree char *path = g_file_get_path(file);
  return path ? g_filename_to_uri(path, NULL, NULL) : NULL;
}

static gboolean add_uris(PortalRequest *r, GVariantBuilder *uris) {
  if (r->save_many) {
    GFile *folder = r->files->len ? g_ptr_array_index(r->files, 0) : NULL;
    g_autoptr(GVariant) names = g_variant_lookup_value(r->options, "files", G_VARIANT_TYPE("aay"));
    if (!folder || !names || !g_variant_n_children(names)) return FALSE;
    g_autoptr(GHashTable) used = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    for (gsize i = 0; i < g_variant_n_children(names); i++) {
      g_autoptr(GVariant) bytes = g_variant_get_child_value(names, i);
      g_autofree char *name = path_bytes(bytes);
      if (!name || strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, "..")) return FALSE;
      g_autofree char *candidate = xp_unique_name(folder, name);
      g_autoptr(GFile) target = g_file_get_child(folder, candidate);
      for (guint n = 2; g_hash_table_contains(used, candidate) ||
                        g_file_query_file_type(target, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) != G_FILE_TYPE_UNKNOWN; n++) {
        if (n == 100000) return FALSE;
        const char *dot = strrchr(name, '.');
        int stem = dot && dot != name ? (int)(dot - name) : (int)strlen(name);
        g_autofree char *suffixed = g_strdup_printf("%.*s (%u)%s", stem, name, n, name + stem);
        g_free(candidate);
        candidate = xp_unique_name(folder, suffixed);
        g_clear_object(&target);
        target = g_file_get_child(folder, candidate);
      }
      g_autofree char *uri = local_uri(target);
      if (!uri) return FALSE;
      g_hash_table_add(used, g_steal_pointer(&candidate));
      g_variant_builder_add(uris, "s", uri);
    }
    return TRUE;
  }

  gboolean has_uri = FALSE;
  for (guint i = 0; i < r->files->len; i++) {
    GFile *file = g_ptr_array_index(r->files, i);
    g_autofree char *uri = local_uri(file);
    if (uri) {
      g_variant_builder_add(uris, "s", uri);
      has_uri = TRUE;
    }
  }
  return has_uri;
}

static void finish_request(PortalRequest *r, guint code) {
  GVariantBuilder results;
  g_variant_builder_init(&results, G_VARIANT_TYPE_VARDICT);
  if (!code) {
    GVariantBuilder uris;
    g_variant_builder_init(&uris, G_VARIANT_TYPE_STRING_ARRAY);
    if (add_uris(r, &uris)) {
      g_variant_builder_add(&results, "{sv}", "uris", g_variant_builder_end(&uris));
      if (r->filter)
        g_variant_builder_add(&results, "{sv}", "current_filter", r->filter);

      g_autoptr(GVariant) choices = g_variant_lookup_value(r->options, "choices", G_VARIANT_TYPE("a(ssa(ss)s)"));
      if (choices) {
        GVariantBuilder chosen;
        g_variant_builder_init(&chosen, G_VARIANT_TYPE("a(ss)"));
        for (gsize i = 0; i < g_variant_n_children(choices); i++) {
          g_autoptr(GVariant) choice = g_variant_get_child_value(choices, i);
          const char *id;
          g_variant_get_child(choice, 0, "&s", &id);
          GtkWidget *widget = g_hash_table_lookup(r->choices, id);
          const char *value = widget ? choice_value(widget) : NULL;
          if (value) g_variant_builder_add(&chosen, "(ss)", id, value);
        }
        g_variant_builder_add(&results, "{sv}", "choices", g_variant_builder_end(&chosen));
      }
    } else {
      g_variant_builder_clear(&uris);
      code = 2;
    }
  }

  g_bus_unwatch_name(r->watch);
  g_dbus_connection_unregister_object(g_dbus_method_invocation_get_connection(r->call), r->object_id);
  g_dbus_method_invocation_return_value(r->call, g_variant_new("(ua{sv})", code, &results));
  g_object_set_data(G_OBJECT(r->window), "xp-portal-request", NULL);
  g_clear_handle_id(&r->accept_idle, g_source_remove);
  g_cancellable_cancel(r->cancel);
  g_clear_object(&r->explorer->picker_filter);
  gtk_window_destroy(r->window);
  g_object_unref(r->window);
  g_object_unref(r->call);
  g_variant_unref(r->options);
  g_clear_pointer(&r->filter, g_variant_unref);
  g_ptr_array_unref(r->filters);
  g_ptr_array_unref(r->files);
  g_hash_table_unref(r->choices);
  g_object_unref(r->cancel);
  g_free(r);
  active_requests--;
  reset_idle();
}

static void portal_gone(GDBusConnection *connection, const char *name, gpointer data) {
  finish_request(data, 2);
}

static void close_request(GDBusConnection *connection, const char *sender, const char *path,
                          const char *interface, const char *method, GVariant *params,
                          GDBusMethodInvocation *call, gpointer data) {
  PortalRequest *r = data;
  if (g_strcmp0(sender, g_dbus_method_invocation_get_sender(r->call))) {
    g_dbus_method_invocation_return_error_literal(call, G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED,
                                                 "Only the portal may close this request");
    return;
  }
  g_dbus_method_invocation_return_value(call, NULL);
  finish_request(r, 2);
}

static const GDBusInterfaceVTable request_vtable = { .method_call = close_request };

static const char *choice_value(GtkWidget *widget) {
  if (GTK_IS_CHECK_BUTTON(widget))
    return gtk_check_button_get_active(GTK_CHECK_BUTTON(widget)) ? "true" : "false";
  GVariant *items = g_object_get_data(G_OBJECT(widget), "xp-portal-choice-items");
  guint selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(widget));
  const char *value = NULL;
  if (selected < g_variant_n_children(items))
    g_variant_get_child(items, selected, "(&s&s)", &value, NULL);
  return value;
}

static void add_choices(PortalRequest *r, GtkBox *box) {
  g_autoptr(GVariant) choices = g_variant_lookup_value(r->options, "choices", G_VARIANT_TYPE("a(ssa(ss)s)"));
  for (gsize i = 0; choices && i < g_variant_n_children(choices); i++) {
    const char *id, *label, *value;
    g_autoptr(GVariant) items = NULL;
    g_variant_get_child(choices, i, "(&s&s@a(ss)&s)", &id, &label, &items, &value);
    if (g_hash_table_contains(r->choices, id)) continue;
    GtkWidget *widget;
    if (!g_variant_n_children(items)) {
      widget = gtk_check_button_new_with_label(label);
      gtk_check_button_set_active(GTK_CHECK_BUTTON(widget), !strcmp(value, "true"));
    } else {
      GtkStringList *labels = gtk_string_list_new(NULL);
      guint selected = 0;
      for (gsize j = 0; j < g_variant_n_children(items); j++) {
        const char *item_id, *item_label;
        g_variant_get_child(items, j, "(&s&s)", &item_id, &item_label);
        gtk_string_list_append(labels, item_label);
        if (!strcmp(item_id, value)) selected = j;
      }
      widget = gtk_drop_down_new(G_LIST_MODEL(labels), NULL);
      g_object_set_data_full(G_OBJECT(widget), "xp-portal-choice-items",
                            g_steal_pointer(&items), (GDestroyNotify)g_variant_unref);
      gtk_drop_down_set_selected(GTK_DROP_DOWN(widget), selected);
      GtkWidget *caption = gtk_label_new(label);
      gtk_accessible_update_relation(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_RELATION_LABELLED_BY, caption, NULL, -1);
      gtk_box_append(box, caption);
    }
    gtk_box_append(box, widget);
    g_hash_table_insert(r->choices, g_strdup(id), widget);
  }
}

static void filter_changed(GtkDropDown *widget, GParamSpec *prop, PortalRequest *r) {
  guint pos = gtk_drop_down_get_selected(widget);
  g_clear_pointer(&r->filter, g_variant_unref);
  g_clear_object(&r->explorer->picker_filter);
  if (pos < r->filters->len) {
    r->filter = g_variant_ref(g_ptr_array_index(r->filters, pos));
    r->explorer->picker_filter = gtk_file_filter_new_from_gvariant(r->filter);
  }
  for (guint i = 0; i < r->explorer->tabs->len; i++)
    xp_tab_refilter(g_ptr_array_index(r->explorer->tabs, i));
  if (r->explorer->pane2) xp_tab_refilter(r->explorer->pane2);
}

static void add_filters(PortalRequest *r, GtkBox *box) {
  g_autoptr(GVariant) filters = g_variant_lookup_value(r->options, "filters", G_VARIANT_TYPE("a(sa(us))"));
  g_autoptr(GVariant) current = g_variant_lookup_value(r->options, "current_filter", G_VARIANT_TYPE("(sa(us))"));
  if (!filters && !current) return;
  GtkStringList *labels = gtk_string_list_new(NULL);
  guint selected = 0;
  gboolean found_current = FALSE;
  for (gsize i = 0; filters && i < g_variant_n_children(filters); i++) {
    GVariant *item = g_variant_get_child_value(filters, i);
    const char *name;
    g_variant_get_child(item, 0, "&s", &name);
    gtk_string_list_append(labels, name);
    g_ptr_array_add(r->filters, item);
    if (current && g_variant_equal(current, item)) {
      selected = i;
      found_current = TRUE;
    }
  }
  if (current && !found_current) {
    const char *name;
    g_variant_get_child(current, 0, "&s", &name);
    selected = r->filters->len;
    gtk_string_list_append(labels, name);
    g_ptr_array_add(r->filters, g_variant_ref(current));
  }
  if (!r->filters->len) {
    g_object_unref(labels);
    return;
  }
  GtkDropDown *widget = GTK_DROP_DOWN(gtk_drop_down_new(G_LIST_MODEL(labels), NULL));
  gtk_drop_down_set_selected(widget, selected);
  gtk_box_append(box, GTK_WIDGET(widget));
  filter_changed(widget, NULL, r);
  g_signal_connect(widget, "notify::selected", G_CALLBACK(filter_changed), r);
}

static gboolean valid_folder(GFile *file) {
  if (!file || !g_file_is_native(file)) return FALSE;
  g_autoptr(GFile) archive = xp_archive_view_source(file, NULL);
  return !archive && g_file_query_file_type(file, G_FILE_QUERY_INFO_NONE, NULL) == G_FILE_TYPE_DIRECTORY;
}

static void show_error(PortalRequest *r, const char *message) {
  gtk_label_set_text(GTK_LABEL(r->error), message);
  gtk_widget_set_visible(r->error, TRUE);
}

static void overwrite_done(GObject *obj, GAsyncResult *result, gpointer data) {
  g_autoptr(GtkWindow) window = data;
  PortalRequest *r = g_object_get_data(G_OBJECT(window), "xp-portal-request");
  int answer = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(obj), result, NULL);
  if (!r) return;
  r->confirming = FALSE;
  if (answer == 1) finish_request(r, 0);
}

static void accept_clicked(GtkWidget *widget, PortalRequest *r) {
  if (r->confirming || r->accept_idle) return;
  g_ptr_array_set_size(r->files, 0);
  XpTab *tab = r->explorer->cur;
  g_autoptr(GFile) folder = tab ? xp_tab_dir(tab) : NULL;
  if (r->save) {
    const char *name = gtk_editable_get_text(GTK_EDITABLE(r->name));
    if (!valid_folder(folder) || !*name || strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, "..")) {
      show_error(r, "Choose a folder and enter a valid file name.");
      return;
    }
    g_autoptr(GFile) target = g_file_get_child_for_display_name(folder, name, NULL);
    if (!target) { show_error(r, "Enter a valid file name."); return; }
    g_autoptr(GError) error = NULL;
    g_autoptr(GFileInfo) existing = g_file_query_info(target, G_FILE_ATTRIBUTE_STANDARD_TYPE,
                                                      G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, &error);
    if ((!existing && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) ||
        (existing && g_file_info_get_file_type(existing) != G_FILE_TYPE_REGULAR)) {
      show_error(r, "Choose a different file name.");
      return;
    }
    g_ptr_array_add(r->files, g_steal_pointer(&target));
    if (existing) {
      g_autoptr(GtkAlertDialog) dialog = gtk_alert_dialog_new("Replace the existing file “%s”?", name);
      const char *buttons[] = {"Cancel", "Replace", NULL};
      gtk_alert_dialog_set_buttons(dialog, buttons);
      gtk_alert_dialog_set_cancel_button(dialog, 0);
      gtk_alert_dialog_set_default_button(dialog, 0);
      r->confirming = TRUE;
      gtk_alert_dialog_choose(dialog, r->window, r->cancel, overwrite_done, g_object_ref(r->window));
      return;
    }
  } else if (r->save_many) {
    if (valid_folder(folder)) g_ptr_array_add(r->files, g_object_ref(folder));
  } else if (tab && !tab->is_trash) {
    GList *selected = xp_tab_selected_infos(tab);
    for (GList *item = selected; item; item = item->next) {
      GFileInfo *info = item->data;
      GFile *file = xp_info_file(info);
      if (!file || !g_file_is_native(file)) continue;
      g_autoptr(GFile) archive = xp_archive_view_source(file, NULL);
      GFileType type = g_file_query_file_type(file, G_FILE_QUERY_INFO_NONE, NULL);
      if (archive || type != (r->directory ? G_FILE_TYPE_DIRECTORY : G_FILE_TYPE_REGULAR)) continue;
      g_ptr_array_add(r->files, g_object_ref(file));
    }
    if (!selected && r->directory && valid_folder(folder))
      g_ptr_array_add(r->files, g_object_ref(folder));
    g_list_free_full(selected, g_object_unref);
  }
  if (!r->files->len) {
    show_error(r, r->directory || r->save_many ? "Choose a local folder." : "Select a local file.");
    return;
  }
  if (!r->save && !r->save_many && !r->multiple && r->files->len > 1) {
    show_error(r, r->directory ? "Select one folder." : "Select one file.");
    return;
  }
  finish_request(r, 0);
}

static gboolean activate_selection(gpointer data) {
  PortalRequest *r = data;
  r->accept_idle = 0;
  finish_request(r, 0);
  return G_SOURCE_REMOVE;
}

gboolean xp_portal_file_activated(XpWindow *w, GFile *file) {
  PortalRequest *r = g_object_get_data(G_OBJECT(w->win), "xp-portal-request");
  if (!r) return FALSE;
  if (r->confirming || !w->cur || w->cur->is_trash) return TRUE;
  g_autoptr(GFile) folder = g_file_get_parent(file);
  if (!valid_folder(folder) ||
      g_file_query_file_type(file, G_FILE_QUERY_INFO_NONE, NULL) != G_FILE_TYPE_REGULAR) {
    show_error(r, "Choose a local file.");
    return TRUE;
  }
  if (r->save) {
    g_autofree char *uri = g_file_get_uri(folder);
    if (g_strcmp0(w->cur->loc, uri)) xp_tab_go(w->cur, uri, TRUE);
    g_autofree char *basename = g_file_get_basename(file);
    g_autofree char *name = g_filename_display_name(basename);
    gtk_editable_set_text(GTK_EDITABLE(r->name), name);
    gtk_widget_grab_focus(r->name);
  } else if (!r->directory && !r->save_many) {
    if (r->accept_idle) {   /* Enter on several files comes here once for each */
      if (r->multiple) g_ptr_array_add(r->files, g_object_ref(file));
      return TRUE;
    }
    g_ptr_array_set_size(r->files, 0);
    g_ptr_array_add(r->files, g_object_ref(file));
    /* Let the explorer's activation handler finish before destroying its window. */
    r->accept_idle = g_idle_add(activate_selection, r);
  }
  return TRUE;
}

static void cancel_clicked(GtkWidget *button, PortalRequest *r) { finish_request(r, 1); }

static gboolean close_window(GtkWindow *window, PortalRequest *r) {
  finish_request(r, 1);
  return TRUE;
}

static gboolean chooser_escape(GtkEventControllerKey *key, guint value, guint code,
                               GdkModifierType mods, PortalRequest *r) {
  if (value != GDK_KEY_Escape) return FALSE;
  finish_request(r, 1);
  return TRUE;
}

static void create_controls(PortalRequest *r, const char *label, const char *name) {
  GtkWidget *root = gtk_window_get_child(r->window);
  GtkWidget *footer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_add_css_class(footer, "xp-infobar");
  r->error = gtk_label_new(NULL);
  gtk_label_set_xalign(GTK_LABEL(r->error), 0);
  gtk_widget_add_css_class(r->error, "error");
  gtk_widget_set_visible(r->error, FALSE);
  gtk_box_append(GTK_BOX(footer), r->error);
  GtkBox *row = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8));
  gtk_box_append(GTK_BOX(footer), GTK_WIDGET(row));
  if (r->save) {
    r->name = gtk_entry_new();
    GtkWidget *caption = gtk_label_new_with_mnemonic("File _name:");
    gtk_label_set_mnemonic_widget(GTK_LABEL(caption), r->name);
    gtk_widget_set_hexpand(r->name, TRUE);
    gtk_editable_set_text(GTK_EDITABLE(r->name), name ? name : "");
    gtk_entry_set_activates_default(GTK_ENTRY(r->name), TRUE);
    gtk_box_append(row, caption);
    gtk_box_append(row, r->name);
  } else {
    GtkWidget *space = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(space, TRUE);
    gtk_box_append(row, space);
  }
  add_filters(r, row);
  GtkWidget *accept = gtk_button_new_with_mnemonic(label);
  gtk_widget_add_css_class(accept, "suggested-action");
  GtkWidget *cancel = gtk_button_new_with_mnemonic("_Cancel");
  gtk_box_append(row, accept);
  gtk_box_append(row, cancel);
  g_signal_connect(accept, "clicked", G_CALLBACK(accept_clicked), r);
  g_signal_connect(cancel, "clicked", G_CALLBACK(cancel_clicked), r);
  gtk_window_set_default_widget(r->window, accept);

  GtkBox *choices = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8));
  add_choices(r, choices);
  if (g_hash_table_size(r->choices)) gtk_box_append(GTK_BOX(footer), GTK_WIDGET(choices));
  else g_object_unref(g_object_ref_sink(choices));
  gtk_box_append(GTK_BOX(root), footer);
  if (r->name) {
    gtk_window_set_focus(r->window, r->name);
    gtk_editable_select_region(GTK_EDITABLE(r->name), 0, -1);
  }
}

static void set_parent(GtkWindow *window, const char *parent) {
  GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(window));
#ifdef GDK_WINDOWING_WAYLAND
  if (GDK_IS_WAYLAND_TOPLEVEL(surface) && g_str_has_prefix(parent, "wayland:"))
    gdk_wayland_toplevel_set_transient_for_exported(GDK_TOPLEVEL(surface), parent + 8);
#endif
#ifdef XP_PORTAL_X11
  if (GDK_IS_X11_SURFACE(surface) && g_str_has_prefix(parent, "x11:")) {
    char *end;
    guint64 xid = g_ascii_strtoull(parent + 4, &end, 16);
    if (end != parent + 4 && !*end && xid && xid <= G_MAXUINT32) {
      GdkDisplay *display = gdk_surface_get_display(surface);
      gdk_x11_display_error_trap_push(display);
      XSetTransientForHint(gdk_x11_display_get_xdisplay(display), gdk_x11_surface_get_xid(surface), xid);
      gdk_x11_display_error_trap_pop_ignored(display);
    }
  }
#endif
}

static gboolean init_chooser(void) {
  if (!app) {
    /* GTK reads the Settings portal while opening the Wayland display. */
    if (!gtk_init_check()) return FALSE;
    app = gtk_application_new(XP_APP_ID ".Portal", G_APPLICATION_NON_UNIQUE);
    g_signal_connect(app, "startup", G_CALLBACK(xp_app_startup), GINT_TO_POINTER(1));
    g_autoptr(GError) error = NULL;
    if (!g_application_register(G_APPLICATION(app), NULL, &error)) {
      g_warning("Could not start the Xplora chooser: %s", error->message);
      g_clear_object(&app);
      return FALSE;
    }
  }
  return TRUE;
}

static void chooser_call(GDBusConnection *connection, const char *sender, const char *path,
                         const char *interface, const char *method, GVariant *params,
                         GDBusMethodInvocation *call, gpointer data) {
  g_autoptr(GVariant) owner = g_dbus_connection_call_sync(connection, "org.freedesktop.DBus",
    "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetNameOwner", g_variant_new("(s)", PORTAL),
    G_VARIANT_TYPE("(s)"), G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
  const char *portal = NULL;
  if (owner) g_variant_get(owner, "(&s)", &portal);
  if (g_strcmp0(sender, portal)) {
    g_dbus_method_invocation_return_error_literal(call, G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED,
                                                 "Only the desktop portal may open a chooser");
    return;
  }

  if (!init_chooser()) {
    g_dbus_method_invocation_return_value(call, g_variant_new("(ua{sv})", 2u, NULL));
    return;
  }

  const char *handle, *app_id, *parent, *title, *label = NULL;
  g_autoptr(GVariant) options = NULL;
  g_variant_get(params, "(&o&s&s&s@a{sv})", &handle, &app_id, &parent, &title, &options);
  g_autoptr(GError) error = NULL;
  PortalRequest *r = g_new0(PortalRequest, 1);
  r->object_id = g_dbus_connection_register_object(connection, handle, interfaces->interfaces[1],
                                                   &request_vtable, r, NULL, &error);
  if (!r->object_id) {
    g_dbus_method_invocation_return_gerror(call, error);
    g_free(r);
    return;
  }

  gboolean open = !strcmp(method, "OpenFile");
  r->save = !strcmp(method, "SaveFile");
  r->save_many = !open && !r->save;
  r->directory = open && bool_option(options, "directory", FALSE);
  r->multiple = open && bool_option(options, "multiple", FALSE);
  r->call = g_object_ref(call);
  r->options = g_variant_ref(options);
  r->files = g_ptr_array_new_with_free_func(g_object_unref);
  r->filters = g_ptr_array_new_with_free_func((GDestroyNotify)g_variant_unref);
  r->choices = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  r->cancel = g_cancellable_new();

  const char *name = NULL;
  g_autoptr(GFile) folder = path_option(options, "current_folder");
  g_autoptr(GFile) file = r->save ? path_option(options, "current_file") : NULL;
  if (!folder && file) folder = g_file_get_parent(file);
  if (!valid_folder(folder)) {
    g_clear_object(&folder);
    folder = g_file_new_for_path(g_get_home_dir());
  }
  g_autofree char *uri = g_file_get_uri(folder);
  g_autofree char *basename = file ? g_file_get_basename(file) : NULL;
  g_autofree char *display_name = basename ? g_filename_display_name(basename) : NULL;
  g_variant_lookup(options, "current_name", "&s", &name);
  g_variant_lookup(options, "accept_label", "&s", &label);
  if (!label || !*label) label = open ? (r->directory ? "_Select Folder" : "_Open") : "_Save";
  xp_settings_load();
  xp_theme_apply();
  r->explorer = xp_window_build(app, (const char *const[]){uri, NULL});
  r->window = g_object_ref(GTK_WINDOW(r->explorer->win));
  g_object_set_data(G_OBJECT(r->window), "xp-portal-request", r);
  const char *caption = *title ? title : (open ? (r->directory ? "Select Folder" : "Open File") : "Save As");
  g_autofree char *window_title = g_strdup_printf("%s — Xplora", caption);
  gtk_window_set_title(r->window, window_title);
  gtk_window_set_modal(r->window, bool_option(options, "modal", TRUE));
  create_controls(r, label, name ? name : display_name);
  g_signal_connect(r->window, "close-request", G_CALLBACK(close_window), r);
  GtkEventController *key = gtk_event_controller_key_new();
  g_signal_connect(key, "key-pressed", G_CALLBACK(chooser_escape), r);
  gtk_widget_add_controller(GTK_WIDGET(r->window), key);
  active_requests++;
  reset_idle();
  r->watch = g_bus_watch_name_on_connection(connection, sender, G_BUS_NAME_WATCHER_FLAGS_NONE,
                                           NULL, portal_gone, r, NULL);
  gtk_widget_realize(GTK_WIDGET(r->window));
  set_parent(r->window, parent);
  gtk_window_present(r->window);
}

static const GDBusInterfaceVTable chooser_vtable = { .method_call = chooser_call };

static void register_backend(GDBusConnection *connection, const char *name, gpointer data) {
  g_autoptr(GError) error = NULL;
  if (!g_dbus_connection_register_object(connection, "/org/freedesktop/portal/desktop",
                                         interfaces->interfaces[0], &chooser_vtable, NULL, NULL, &error)) {
    g_warning("Could not register the Xplora portal: %s", error->message);
    g_main_loop_quit(loop);
  }
}

static void backend_lost(GDBusConnection *connection, const char *name, gpointer data) {
  g_main_loop_quit(loop);
}

int xp_portal_run(void) {
  g_set_prgname("xplora");
  g_set_application_name("Xplora");
  interfaces = g_dbus_node_info_new_for_xml(portal_xml, NULL);
  loop = g_main_loop_new(NULL, FALSE);
  guint owner = g_bus_own_name(G_BUS_TYPE_SESSION, BACKEND, G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE,
                              register_backend, NULL, backend_lost, NULL, NULL);
  reset_idle();
  g_main_loop_run(loop);
  g_bus_unown_name(owner);
  g_clear_object(&app);
  g_dbus_node_info_unref(interfaces);
  g_main_loop_unref(loop);
  return 0;
}
