/* Set as desktop background, like Windows.
 * KDE Plasma: the plasmashell scripting D-Bus API, one screen or all of them.
 * Xfce: xfconf, one screen or all of them.
 * GNOME, Cinnamon, MATE, Budgie, Pantheon, Unity: their GSettings key (the whole desktop).
 * Anything else: the XDG desktop portal (org.freedesktop.portal.Wallpaper).
 * The picture is used where it is, like KDE and GNOME do, so only local files qualify. */
#include "xplora.h"
#include <string.h>

typedef enum { WB_KDE, WB_XFCE, WB_GSET, WB_PORTAL } Backend;

static gboolean desk_is(const char *name) {
  const char *d = g_getenv("XDG_CURRENT_DESKTOP");
  if (!d) return FALSE;
  char **v = g_strsplit(d, ":", -1);
  gboolean r = FALSE;
  for (char **p = v; *p && !r; p++) r = !g_ascii_strcasecmp(*p, name);
  g_strfreev(v);
  return r;
}

static GSettingsSchema *schema(const char *id) {
  GSettingsSchemaSource *src = g_settings_schema_source_get_default();
  return src ? g_settings_schema_source_lookup(src, id, TRUE) : NULL;
}

/* GSettings schema for desktops that keep the background there, or NULL */
static const char *gset_id(void) {
  const char *id = NULL;
  if (desk_is("X-Cinnamon") || desk_is("Cinnamon")) id = "org.cinnamon.desktop.background";
  else if (desk_is("MATE")) id = "org.mate.background";
  else if (desk_is("GNOME") || desk_is("Unity") || desk_is("Budgie") || desk_is("Pantheon") || desk_is("ubuntu"))
    id = "org.gnome.desktop.background";
  GSettingsSchema *s = id ? schema(id) : NULL;
  if (!s) return NULL;
  g_settings_schema_unref(s);
  return id;
}

static Backend backend(void) {
  if (desk_is("KDE")) return WB_KDE;
  if (desk_is("XFCE")) return WB_XFCE;
  if (gset_id()) return WB_GSET;
  return WB_PORTAL;
}

static int mon_cmp(gconstpointer a, gconstpointer b) {
  GdkRectangle p, q;
  gdk_monitor_get_geometry(*(GdkMonitor **)a, &p);
  gdk_monitor_get_geometry(*(GdkMonitor **)b, &q);
  return p.x != q.x ? p.x - q.x : p.y - q.y;
}

/* monitors from left to right (then top to bottom); the array holds references */
static GPtrArray *monitors(GdkDisplay *d) {
  GPtrArray *a = g_ptr_array_new_with_free_func(g_object_unref);
  GListModel *m = gdk_display_get_monitors(d);
  for (guint i = 0; i < g_list_model_get_n_items(m); i++) g_ptr_array_add(a, g_list_model_get_item(m, i));
  g_ptr_array_sort(a, mon_cmp);
  return a;
}

static char *mon_name(GdkMonitor *m) {
  const char *s = gdk_monitor_get_description(m);
  if (!s || !*s) s = gdk_monitor_get_model(m);
  if (!s || !*s) s = gdk_monitor_get_connector(m);
  return g_strdup(s && *s ? s : "");
}

gboolean xp_wall_can_set(GFile *f) {
  char *p = f ? g_file_get_path(f) : NULL;
  gboolean r = p != NULL;
  g_free(p);
  return r;
}

void xp_wall_menu(GMenu *m, GtkWidget *w) {
  Backend b = backend();
  GdkDisplay *d = gtk_widget_get_display(w);
  GPtrArray *mons = monitors(d);
  if (mons->len < 2 || (b != WB_KDE && b != WB_XFCE)) {
    GMenuItem *it = g_menu_item_new("Set as desktop background", NULL);
    g_menu_item_set_action_and_target_value(it, "win.wallpaper", g_variant_new_int32(-1));
    g_menu_append_item(m, it);
    g_object_unref(it);
    g_ptr_array_unref(mons);
    return;
  }
  GtkNative *nat = gtk_widget_get_native(w);
  GdkSurface *surf = nat ? gtk_native_get_surface(nat) : NULL;
  GdkMonitor *here = surf ? gdk_display_get_monitor_at_surface(d, surf) : NULL;
  GMenu *sub = g_menu_new(), *s1 = g_menu_new(), *s2 = g_menu_new();
  for (guint pass = 0; pass < 2; pass++)       /* the screen Xplora is on first */
    for (guint i = 0; i < mons->len; i++) {
      GdkMonitor *mo = mons->pdata[i];
      if ((mo == here) != (pass == 0)) continue;
      char *nm = mon_name(mo);
      char *lab = mo == here ? (*nm ? g_strdup_printf("This screen (%s)", nm) : g_strdup("This screen"))
                             : (*nm ? g_strdup_printf("Screen %u (%s)", i + 1, nm) : g_strdup_printf("Screen %u", i + 1));
      GMenuItem *it = g_menu_item_new(lab, NULL);
      g_menu_item_set_action_and_target_value(it, "win.wallpaper", g_variant_new_int32(i));
      g_menu_append_item(s1, it);
      g_object_unref(it);
      g_free(lab); g_free(nm);
    }
  GMenuItem *all = g_menu_item_new("All screens", NULL);
  g_menu_item_set_action_and_target_value(all, "win.wallpaper", g_variant_new_int32(-1));
  g_menu_append_item(s2, all);
  g_object_unref(all);
  g_menu_append_section(sub, NULL, G_MENU_MODEL(s1));
  g_menu_append_section(sub, NULL, G_MENU_MODEL(s2));
  g_menu_append_submenu(m, "Set as desktop background", G_MENU_MODEL(sub));
  g_object_unref(sub); g_object_unref(s1); g_object_unref(s2);
  g_ptr_array_unref(mons);
}

/* ------------------------------------------------------------------ setting */
typedef struct { XpWindow *w; GtkWidget *win; char *uri; gulong gone; } Job;

static void win_gone(GtkWidget *wd, Job *j) { j->w = NULL; }   /* closed while plasmashell or the portal worked */

static void job_free(Job *j) {
  g_signal_handler_disconnect(j->win, j->gone);
  g_object_unref(j->win);
  g_free(j->uri);
  g_free(j);
}

static void done(Job *j, gboolean ok) {
  if (!j->w) return;
  if (ok) xp_toast(j->w, "Desktop background changed");
  else xp_toast(j->w, "Could not change the desktop background on this desktop");
}

static void portal_done(GObject *o, GAsyncResult *r, gpointer data) {
  Job *j = data;
  GError *e = NULL;
  GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(o), r, &e);
  if (v) g_variant_unref(v);
  else { g_message("wallpaper portal: %s", e->message); g_error_free(e); }
  done(j, v != NULL);
  job_free(j);
}

static void via_portal(Job *j) {
  GDBusConnection *c = g_application_get_dbus_connection(g_application_get_default());
  if (!c) { done(j, FALSE); job_free(j); return; }
  GVariantBuilder o;
  g_variant_builder_init(&o, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add(&o, "{sv}", "show-preview", g_variant_new_boolean(FALSE));
  g_variant_builder_add(&o, "{sv}", "set-on", g_variant_new_string("background"));
  g_dbus_connection_call(c, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
                         "org.freedesktop.portal.Wallpaper", "SetWallpaperURI",
                         g_variant_new("(ssa{sv})", "", j->uri, &o), G_VARIANT_TYPE("(o)"),
                         G_DBUS_CALL_FLAGS_NONE, 10000, NULL, portal_done, j);
}

static void kde_done(GObject *o, GAsyncResult *r, gpointer data) {
  Job *j = data;
  GError *e = NULL;
  GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(o), r, &e);
  const char *out = NULL;
  if (v) g_variant_get(v, "(&s)", &out);
  int n = out ? atoi(out) : 0;
  if (e) { g_message("wallpaper plasmashell: %s", e->message); g_error_free(e); }
  if (v) g_variant_unref(v);
  if (n > 0) { done(j, TRUE); job_free(j); }
  else via_portal(j);    /* plasmashell not running, or no desktop matched */
}

/* Plasma numbers its screens its own way, so the screen is found by its position
 * (the same layout coordinates GDK uses) and, failing that, by its rank from the
 * left when both see the same number of screens. */
static void via_kde(Job *j, int idx, GPtrArray *mons) {
  GdkRectangle g = {0};
  if (idx >= 0) gdk_monitor_get_geometry(mons->pdata[idx], &g);
  /* a file URI has no " or \ (they are %-escaped), so it is safe in a JS string */
  char *js = g_strdup_printf(
    "var want=%d, X=%d, Y=%d, N=%u, U=\"%s\";"
    "var all=desktops(), ds=[], pick=[];"
    "for (var i=0;i<all.length;i++) if (all[i].screen>=0) ds.push(all[i]);"
    "ds.sort(function(a,b){var p=screenGeometry(a.screen),q=screenGeometry(b.screen);return p.x!=q.x?p.x-q.x:p.y-q.y;});"
    "if (want<0) pick=ds; else {"
    "  for (var i=0;i<ds.length;i++){var r=screenGeometry(ds[i].screen); if (r.x==X&&r.y==Y) pick.push(ds[i]);}"
    "  if (!pick.length) { var sc=[]; for (var i=0;i<ds.length;i++) if (sc.indexOf(ds[i].screen)<0) sc.push(ds[i].screen);"
    "    if (sc.length==N) for (var i=0;i<ds.length;i++) if (ds[i].screen==sc[want]) pick.push(ds[i]); } }"
    "for (var i=0;i<pick.length;i++){var d=pick[i]; d.wallpaperPlugin='org.kde.image';"
    "  d.currentConfigGroup=['Wallpaper','org.kde.image','General']; d.writeConfig('Image',U);}"
    "print(pick.length);",
    idx, g.x, g.y, mons->len, j->uri);
  GDBusConnection *c = g_application_get_dbus_connection(g_application_get_default());
  if (!c) { g_free(js); via_portal(j); return; }
  g_dbus_connection_call(c, "org.kde.plasmashell", "/PlasmaShell", "org.kde.PlasmaShell", "evaluateScript",
                         g_variant_new("(s)", js), G_VARIANT_TYPE("(s)"), G_DBUS_CALL_FLAGS_NO_AUTO_START, 10000, NULL,
                         kde_done, j);
  g_free(js);
}

static gboolean xfconf(const char *const *args, char **out) {
  GPtrArray *a = g_ptr_array_new();
  g_ptr_array_add(a, "xfconf-query");
  g_ptr_array_add(a, "-c");
  g_ptr_array_add(a, "xfce4-desktop");
  for (const char *const *p = args; *p; p++) g_ptr_array_add(a, (gpointer)*p);
  g_ptr_array_add(a, NULL);
  int st = 1;
  gboolean ok = g_spawn_sync(NULL, (char **)a->pdata, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL,
                             out, NULL, &st, NULL) && g_spawn_check_wait_status(st, NULL);
  g_ptr_array_free(a, TRUE);
  return ok;
}

/* xfdesktop keeps one image per monitor connector and workspace:
 * /backdrop/screen0/monitor<connector>/workspace<n>/last-image */
static gboolean via_xfce(const char *path, int idx, GPtrArray *mons) {
  char *list = NULL;
  const char *ls[] = {"-l", NULL};
  if (!xfconf(ls, &list)) return FALSE;
  int n = 0;
  char **props = g_strsplit(list, "\n", -1);
  for (guint i = 0; i < mons->len; i++) {
    if (idx >= 0 && (int)i != idx) continue;
    const char *con = gdk_monitor_get_connector(mons->pdata[i]);
    char *pre = g_strdup_printf("/backdrop/screen0/monitor%s/", con ? con : "");
    gboolean any = FALSE;
    for (char **p = props; *p; p++) {
      if ((!con || g_str_has_prefix(*p, pre)) && g_str_has_prefix(*p, "/backdrop/") && g_str_has_suffix(*p, "/last-image")) {
        const char *set[] = {"-p", *p, "-s", path, NULL};
        if (xfconf(set, NULL)) { n++; any = TRUE; }
      }
    }
    if (!any && con) {      /* xfdesktop has not written this monitor yet */
      char *p = g_strconcat(pre, "workspace0/last-image", NULL);
      const char *mk[] = {"-n", "-t", "string", "-p", p, "-s", path, NULL};
      if (xfconf(mk, NULL)) n++;
      g_free(p);
    }
    g_free(pre);
  }
  g_strfreev(props);
  g_free(list);
  return n > 0;
}

static gboolean via_gset(const char *uri, const char *path) {
  const char *id = gset_id();
  if (!id) return FALSE;
  GSettingsSchema *sc = schema(id);
  GSettings *s = g_settings_new(id);
  gboolean ok = TRUE;
  if (g_settings_schema_has_key(sc, "picture-uri")) {
    ok = g_settings_set_string(s, "picture-uri", uri);
    if (g_settings_schema_has_key(sc, "picture-uri-dark")) ok = g_settings_set_string(s, "picture-uri-dark", uri) && ok;
  } else if (g_settings_schema_has_key(sc, "picture-filename")) ok = g_settings_set_string(s, "picture-filename", path);
  else ok = FALSE;
  /* a background that is set to "none" would hide the picture */
  if (ok && g_settings_schema_has_key(sc, "picture-options")) {
    char *o = g_settings_get_string(s, "picture-options");
    if (!g_strcmp0(o, "none")) g_settings_set_string(s, "picture-options", "zoom");
    g_free(o);
  }
  g_settings_sync();
  g_object_unref(s);
  g_settings_schema_unref(sc);
  return ok;
}

void xp_wall_set(XpWindow *w, GFile *f, int idx) {
  char *path = g_file_get_path(f);
  if (!path) { xp_toast(w, "Only pictures on this computer can be the desktop background"); return; }
  Job *j = g_new0(Job, 1);
  j->w = w;
  j->win = g_object_ref(GTK_WIDGET(w->win));
  j->uri = g_file_get_uri(f);
  j->gone = g_signal_connect(j->win, "destroy", G_CALLBACK(win_gone), j);
  GPtrArray *mons = monitors(gtk_widget_get_display(GTK_WIDGET(w->win)));
  if (idx >= (int)mons->len) idx = -1;
  switch (backend()) {
  case WB_KDE: via_kde(j, idx, mons); j = NULL; break;
  case WB_XFCE: if (via_xfce(path, idx, mons)) done(j, TRUE); else { via_portal(j); j = NULL; } break;
  case WB_GSET: done(j, via_gset(j->uri, path)); break;
  case WB_PORTAL: via_portal(j); j = NULL; break;
  }
  if (j) job_free(j);
  g_ptr_array_unref(mons);
  g_free(path);
}
