/* File chooser backend for xdg-desktop-portal. GTK handles navigation,
 * keyboard input, validation and the Save As overwrite confirmation. */
#include "xplora.h"
#include <string.h>
#ifdef GDK_WINDOWING_WAYLAND
#include <gdk/wayland/gdkwayland.h>
#endif
#ifdef XP_PORTAL_X11
#include <gdk/x11/gdkx.h>
#endif

/* GtkFileDialog delegates to this portal and cannot implement its backend.
 * The in-process GtkFileChooserDialog is available on GTK 4.14 and later. */
G_GNUC_BEGIN_IGNORE_DEPRECATIONS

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
  GtkFileChooser *chooser;
  guint object_id, watch;
  gboolean save_many;
} PortalRequest;

static GMainLoop *loop;
static GDBusNodeInfo *interfaces;
static guint active_requests, idle_id;

static gboolean stop_idle(gpointer data) {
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
  g_autoptr(GListModel) files = gtk_file_chooser_get_files(r->chooser);
  if (r->save_many) {
    g_autoptr(GFile) folder = g_list_model_get_item(files, 0);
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
        g_autofree char *suffixed = g_strdup_printf("%s (%u)", name, n);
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
  for (guint i = 0; i < g_list_model_get_n_items(files); i++) {
    g_autoptr(GFile) file = g_list_model_get_item(files, i);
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
      GtkFileFilter *filter = gtk_file_chooser_get_filter(r->chooser);
      GVariant *serialized = filter ? g_object_get_data(G_OBJECT(filter), "xplora-portal-filter") : NULL;
      if (serialized)
        g_variant_builder_add(&results, "{sv}", "current_filter", serialized);

      g_autoptr(GVariant) choices = g_variant_lookup_value(r->options, "choices", G_VARIANT_TYPE("a(ssa(ss)s)"));
      if (choices) {
        GVariantBuilder chosen;
        g_variant_builder_init(&chosen, G_VARIANT_TYPE("a(ss)"));
        for (gsize i = 0; i < g_variant_n_children(choices); i++) {
          g_autoptr(GVariant) choice = g_variant_get_child_value(choices, i);
          const char *id;
          g_variant_get_child(choice, 0, "&s", &id);
          const char *value = gtk_file_chooser_get_choice(r->chooser, id);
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
  gtk_window_destroy(r->window);
  g_object_unref(r->window);
  g_object_unref(r->call);
  g_variant_unref(r->options);
  g_free(r);
  active_requests--;
  reset_idle();
}

static void on_response(GtkDialog *dialog, int response, gpointer data) {
  finish_request(data, response == GTK_RESPONSE_ACCEPT ? 0 : 1);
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

static GtkFileFilter *add_filter(GtkFileChooser *chooser, GVariant *serialized) {
  g_autoptr(GtkFileFilter) filter = gtk_file_filter_new_from_gvariant(serialized);
  g_object_set_data_full(G_OBJECT(filter), "xplora-portal-filter",
                         g_variant_ref(serialized), (GDestroyNotify)g_variant_unref);
  gtk_file_chooser_add_filter(chooser, filter);
  return filter;
}

static void apply_options(PortalRequest *r, gboolean save) {
  GVariant *options = r->options;
  GtkFileChooser *chooser = r->chooser;
  g_autoptr(GFile) folder = path_option(options, "current_folder");
  g_autoptr(GFile) file = save ? path_option(options, "current_file") : NULL;
  const char *name = NULL;
  if (save) g_variant_lookup(options, "current_name", "&s", &name);
  g_autofree char *basename = file ? g_file_get_basename(file) : NULL;
  if (!folder && file) folder = g_file_get_parent(file);
  if (folder) gtk_file_chooser_set_current_folder(chooser, folder, NULL);
  if (name || basename) {
    g_autofree char *display_name = name ? g_strdup(name) : g_filename_display_name(basename);
    gtk_file_chooser_set_current_name(chooser, display_name);
  }

  g_autoptr(GVariant) filters = g_variant_lookup_value(options, "filters", G_VARIANT_TYPE("a(sa(us))"));
  g_autoptr(GVariant) current = g_variant_lookup_value(options, "current_filter", G_VARIANT_TYPE("(sa(us))"));
  GtkFileFilter *selected = NULL;
  for (gsize i = 0; filters && i < g_variant_n_children(filters); i++) {
    g_autoptr(GVariant) serialized = g_variant_get_child_value(filters, i);
    GtkFileFilter *filter = add_filter(chooser, serialized);
    if (current && g_variant_equal(current, serialized)) selected = filter;
  }
  if (current && !selected) selected = add_filter(chooser, current);
  if (selected) gtk_file_chooser_set_filter(chooser, selected);

  g_autoptr(GVariant) choices = g_variant_lookup_value(options, "choices", G_VARIANT_TYPE("a(ssa(ss)s)"));
  for (gsize i = 0; choices && i < g_variant_n_children(choices); i++) {
    const char *id, *label, *initial;
    g_autoptr(GVariant) pair_list = NULL;
    g_variant_get_child(choices, i, "(&s&s@a(ss)&s)", &id, &label, &pair_list, &initial);
    if (gtk_file_chooser_get_choice(chooser, id)) continue;
    gsize count = g_variant_n_children(pair_list);
    g_autofree const char **ids = g_new0(const char *, count + 1);
    g_autofree const char **labels = g_new0(const char *, count + 1);
    for (gsize j = 0; j < count; j++)
      g_variant_get_child(pair_list, j, "(&s&s)", &ids[j], &labels[j]);
    gtk_file_chooser_add_choice(chooser, id, label, count ? ids : NULL, count ? labels : NULL);
    if (*initial) gtk_file_chooser_set_choice(chooser, id, initial);
  }

  for (char **pin = xp_set->pins; pin && *pin; pin++) {
    g_autoptr(GFile) shortcut = g_file_new_for_uri(*pin);
    gtk_file_chooser_add_shortcut_folder(chooser, shortcut, NULL);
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
  static gboolean initialized;
  if (!initialized) {
    /* On Wayland GTK reads the Settings portal while opening the display.
     * The frontend must own its bus name before we initialize GTK. */
    if (!gtk_init_check()) return FALSE;
    gtk_window_set_default_icon_name(XP_APP_ID);
    initialized = TRUE;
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
  gboolean save = !strcmp(method, "SaveFile");
  r->save_many = !open && !save;
  gboolean folder = r->save_many || (open && bool_option(options, "directory", FALSE));
  GtkFileChooserAction action = folder ? GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER :
                                save ? GTK_FILE_CHOOSER_ACTION_SAVE : GTK_FILE_CHOOSER_ACTION_OPEN;
  g_variant_lookup(options, "accept_label", "&s", &label);
  xp_settings_load();
  GtkSettings *gtk = gtk_settings_get_default();
  static gboolean read_preference, desktop_dark;
  static int desktop_scheme;
  GParamSpec *scheme = g_object_class_find_property(G_OBJECT_GET_CLASS(gtk), "gtk-interface-color-scheme");
  if (!read_preference) {
    if (scheme) g_object_get(gtk, scheme->name, &desktop_scheme, NULL);
    else g_object_get(gtk, "gtk-application-prefer-dark-theme", &desktop_dark, NULL);
    read_preference = TRUE;
  }
  if (scheme) {
    GEnumClass *values = g_type_class_ref(G_PARAM_SPEC_VALUE_TYPE(scheme));
    const GEnumValue *preferred = g_enum_get_value_by_nick(values, xp_set->theme >= 2 ? "dark" : "light");
    g_object_set(gtk, scheme->name, xp_set->theme && preferred ? preferred->value : desktop_scheme, NULL);
    g_type_class_unref(values);
  } else {
    g_object_set(gtk, "gtk-application-prefer-dark-theme",
                 xp_set->theme ? xp_set->theme >= 2 : desktop_dark, NULL);
  }
  if (!label || !*label) label = open ? (folder ? "_Select Folder" : "_Open") : "_Save";
  const char *caption = *title ? title : (open ? (folder ? "Select Folder" : "Open File") : "Save As");
  g_autofree char *window_title = g_strdup_printf("%s — Xplora", caption);
  r->window = GTK_WINDOW(g_object_ref_sink(gtk_file_chooser_dialog_new(window_title, NULL, action,
                                  "_Cancel", GTK_RESPONSE_CANCEL, label, GTK_RESPONSE_ACCEPT, NULL)));
  gtk_window_set_title(r->window, window_title);
  r->chooser = GTK_FILE_CHOOSER(r->window);
  r->call = g_object_ref(call);
  r->options = g_variant_ref(options);
  active_requests++;
  reset_idle();
  r->watch = g_bus_watch_name_on_connection(connection, sender, G_BUS_NAME_WATCHER_FLAGS_NONE,
                                           NULL, portal_gone, r, NULL);

  gtk_window_set_modal(r->window, bool_option(options, "modal", TRUE));
  gtk_window_set_default_size(r->window, 840, 560);
  gtk_dialog_set_default_response(GTK_DIALOG(r->window), GTK_RESPONSE_ACCEPT);
  if (open) gtk_file_chooser_set_select_multiple(r->chooser, bool_option(options, "multiple", FALSE));
  apply_options(r, save);
  g_signal_connect(r->window, "response", G_CALLBACK(on_response), r);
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
  g_dbus_node_info_unref(interfaces);
  g_main_loop_unref(loop);
  return 0;
}

G_GNUC_END_IGNORE_DEPRECATIONS
