/* Network places, like Nautilus: Windows shares (smb), SSH (sftp), FTP, FTPS,
 * WebDAV, NFS and AFP through GVFS. GIO does the file work; Xplora mounts a
 * location the first time a tab opens it (GtkMountOperation asks for the
 * user name and password and can keep it in the keyring), keeps the servers
 * the user connected to in [network] servers, lists them with the connected
 * ones in the sidebar and on This PC, and disconnects them. Nothing here runs
 * unless a network location is used, and no call blocks on the network. */
#include "xplora.h"
#include <string.h>

static const struct { const char *scheme, *name, *example; } protos[] = {
  {"smb",   "Windows share (SMB)",  "smb://server/share  or  \\\\server\\share"},
  {"sftp",  "SSH (SFTP)",           "sftp://user@server/folder"},
  {"ftp",   "FTP",                  "ftp://user@server/folder"},
  {"ftps",  "FTP with TLS (FTPS)",  "ftps://user@server/folder"},
  {"ftpis", "FTP with implicit TLS (port 990)", "ftpis://user@server/folder"},
  {"davs",  "WebDAV with TLS (HTTPS)", "davs://user@server/folder"},
  {"dav",   "WebDAV (HTTP)",        "dav://user@server/folder"},
  {"nfs",   "NFS",                  "nfs://server/export"},
  {"afp",   "Apple share (AFP)",    "afp://server/share"},
};

static const char *net_schemes[] = {"smb", "sftp", "ssh", "ftp", "ftps", "ftpis", "dav", "davs", "dav+sd", "davs+sd",
  "nfs", "afp", "network", "dns-sd", "http", "https", "google-drive", "onedrive", "wsdd", NULL};

static gboolean scheme_is_net(const char *s) {
  return s && g_strv_contains(net_schemes, s);
}

gboolean xp_net_is_remote(const char *loc) {
  if (!loc || xp_loc_is_special(loc)) return FALSE;
  char *s = g_uri_parse_scheme(loc);
  gboolean r = scheme_is_net(s);
  g_free(s);
  return r;
}

static gboolean scheme_supported(const char *scheme) {
  const char *const *s = g_vfs_get_supported_uri_schemes(g_vfs_get_default());
  if (!strcmp(scheme, "ssh")) scheme = "sftp";
  return s && g_strv_contains(s, scheme);
}

gboolean xp_net_browse_ok(void) { return scheme_supported("network"); }

/* "Public on nas", "nas", or the last folder name; no I/O */
char *xp_net_title(const char *loc) {
  GUri *u = g_uri_parse(loc, G_URI_FLAGS_NONE, NULL);
  if (!u) return g_strdup(loc);
  const char *sc = g_uri_get_scheme(u), *host = g_uri_get_host(u);
  char *path = g_strdup(g_uri_get_path(u));
  while (*path && path[strlen(path) - 1] == '/') path[strlen(path) - 1] = 0;
  char *r;
  if (!strcmp(sc, "network")) r = g_strdup("Network");
  else if (!*path) r = g_strdup(host && *host ? host : sc);
  else {
    char *bn = g_path_get_basename(path);
    if (!strcmp(sc, "smb") && !strchr(path + 1, '/') && host) r = g_strdup_printf("%s on %s", bn, host);
    else r = g_strdup(bn);
    g_free(bn);
  }
  g_free(path);
  g_uri_unref(u);
  return r;
}

static const char *proto_name(const char *scheme) {
  for (guint i = 0; i < G_N_ELEMENTS(protos); i++) if (!strcmp(protos[i].scheme, scheme)) return protos[i].name;
  return scheme;
}

char *xp_net_error_text(const GError *e, const char *loc) {
  char *title = xp_net_title(loc), *sc = g_uri_parse_scheme(loc), *r;
  if (sc && !scheme_supported(sc))
    r = g_strdup_printf("Xplora can't open %s:// addresses yet: the GVFS part for %s is not installed. "
                        "Install it (Arch: gvfs-smb, gvfs-nfs, gvfs-dnssd; Debian and Ubuntu: gvfs-backends; "
                        "Fedora: gvfs-smb, gvfs-nfs; openSUSE: gvfs-backends) and open Xplora again.", sc, proto_name(sc));
  else if (g_error_matches(e, G_IO_ERROR, G_IO_ERROR_FAILED_HANDLED))
    r = g_strdup_printf("Connecting to %s was cancelled. Press F5 to try again.", title);
  else if (g_error_matches(e, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED))
    r = g_strdup_printf("%s did not accept the user name or password, or you have no access here. Press F5 to try again.", title);
  else if (g_error_matches(e, G_IO_ERROR, G_IO_ERROR_HOST_NOT_FOUND))
    r = g_strdup_printf("The server %s was not found. Check the address. Press F5 to try again.", title);
  else if (g_error_matches(e, G_IO_ERROR, G_IO_ERROR_TIMED_OUT) || g_error_matches(e, G_IO_ERROR, G_IO_ERROR_HOST_UNREACHABLE) ||
           g_error_matches(e, G_IO_ERROR, G_IO_ERROR_NETWORK_UNREACHABLE) || g_error_matches(e, G_IO_ERROR, G_IO_ERROR_CONNECTION_REFUSED))
    r = g_strdup_printf("%s is not answering (%s). Press F5 to try again.", title, e->message);
  else r = g_strdup_printf("Could not open %s: %s. Press F5 to try again.", title, e ? e->message : "unknown error");
  g_free(title); g_free(sc);
  return r;
}

/* ---------------------------------------------------- mount when a tab opens it */
typedef struct { XpTab *t; char *loc; GCancellable *cancel; } TabMount;

void xp_net_cancel_tab(XpTab *t) {
  if (t->net_cancel) {
    g_cancellable_cancel(t->net_cancel);
    g_clear_object(&t->net_cancel);
  }
  if (t->net_op) {
    g_signal_emit_by_name(t->net_op, "aborted");
    g_clear_object(&t->net_op);
  }
  t->net_busy = FALSE;
}

static void tab_mounted(GObject *o, GAsyncResult *res, gpointer d) {
  TabMount *m = d;
  GError *e = NULL;
  gboolean ok = g_file_mount_enclosing_volume_finish(G_FILE(o), res, &e) ||
                g_error_matches(e, G_IO_ERROR, G_IO_ERROR_ALREADY_MOUNTED);
  gboolean cancelled = g_cancellable_is_cancelled(m->cancel);   /* by us: the tab moved on */
  if (!cancelled && xp_tab_alive(m->t)) {
    XpTab *t = m->t;
    if (t->net_cancel == m->cancel) {
      g_clear_object(&t->net_cancel);
      g_clear_object(&t->net_op);
      t->net_busy = FALSE;
    }
    if (t->loc && !strcmp(t->loc, m->loc)) {
      g_clear_pointer(&t->net_msg, g_free);
      if (ok) {
        xp_tab_reload(t);
        g_free(t->net_tried);
        t->net_tried = g_strdup(t->loc);
      } else {
        t->net_msg = xp_net_error_text(e, m->loc);
        xp_tab_update_empty(t);
      }
    }
  }
  if (e) g_error_free(e);
  g_object_unref(m->cancel);
  g_free(m->loc); g_free(m);
}

gboolean xp_net_mount_tab(XpTab *t) {
  if (!t->loc || t->net_busy || (t->net_tried && !strcmp(t->net_tried, t->loc))) return FALSE;
  g_free(t->net_tried);
  t->net_tried = g_strdup(t->loc);
  g_clear_pointer(&t->net_msg, g_free);
  xp_net_cancel_tab(t);
  t->net_cancel = g_cancellable_new();
  t->net_busy = TRUE;
  TabMount *m = g_new0(TabMount, 1);
  m->t = t; m->loc = g_strdup(t->loc); m->cancel = g_object_ref(t->net_cancel);
  GFile *f = g_file_new_for_uri(t->loc);
  GMountOperation *op = gtk_mount_operation_new(GTK_WINDOW(t->win->win));
  t->net_op = g_object_ref(op);
  g_file_mount_enclosing_volume(f, G_MOUNT_MOUNT_NONE, op, m->cancel, tab_mounted, m);
  g_object_unref(op); g_object_unref(f);
  return TRUE;
}

/* ---------------------------------------------------------- saved places */
gboolean xp_net_saved(const char *loc) {
  return loc && xp_set->servers && g_strv_contains((const char *const *)xp_set->servers, loc);
}

void xp_net_save(const char *loc, gboolean on) {
  if (!loc || on == xp_net_saved(loc)) return;
  GPtrArray *a = g_ptr_array_new();
  if (on) g_ptr_array_add(a, g_strdup(loc));
  for (int i = 0; xp_set->servers && xp_set->servers[i]; i++)
    if (strcmp(xp_set->servers[i], loc)) g_ptr_array_add(a, g_strdup(xp_set->servers[i]));
  g_ptr_array_add(a, NULL);
  g_strfreev(xp_set->servers);
  xp_set->servers = (char **)g_ptr_array_free(a, FALSE);
  xp_settings_save();
  xp_window_all_drives_changed();
}

static void place_free(XpNetPlace *p) {
  g_free(p->name); g_free(p->loc); g_free(p->tip);
  if (p->mount) g_object_unref(p->mount);
  g_free(p);
}

static gboolean mount_is_net(GMount *m) {
  GFile *r = g_mount_get_root(m);
  char *s = g_file_get_uri_scheme(r);
  gboolean n = scheme_is_net(s) && strcmp(s, "network") && strcmp(s, "dns-sd");
  g_free(s); g_object_unref(r);
  return n;
}

/* the connected mount a location lives on, from the list (no I/O) */
static GMount *mount_for(GList *mounts, GFile *f) {
  for (GList *l = mounts; l; l = l->next) {
    GFile *r = g_mount_get_root(l->data);
    gboolean in = g_file_equal(r, f) || g_file_has_prefix(f, r);
    g_object_unref(r);
    if (in) return l->data;
  }
  return NULL;
}

GPtrArray *xp_net_places(void) {
  GPtrArray *a = g_ptr_array_new_with_free_func((GDestroyNotify)place_free);
  GVolumeMonitor *vm = g_volume_monitor_get();
  GList *all = g_volume_monitor_get_mounts(vm), *net = NULL;
  g_object_unref(vm);
  for (GList *l = all; l; l = l->next)
    if (!g_mount_is_shadowed(l->data) && mount_is_net(l->data)) net = g_list_append(net, g_object_ref(l->data));
  g_list_free_full(all, g_object_unref);
  GList *used = NULL;
  for (int i = 0; xp_set->servers && xp_set->servers[i]; i++) {
    XpNetPlace *p = g_new0(XpNetPlace, 1);
    p->loc = g_strdup(xp_set->servers[i]);
    p->name = xp_net_title(p->loc);
    p->saved = TRUE;
    GFile *f = g_file_new_for_uri(p->loc);
    GMount *m = mount_for(net, f);
    g_object_unref(f);
    if (m) { p->mount = g_object_ref(m); used = g_list_prepend(used, m); }
    GFile *pf = g_file_new_for_uri(p->loc);
    p->tip = g_file_get_parse_name(pf);
    g_object_unref(pf);
    g_ptr_array_add(a, p);
  }
  for (GList *l = net; l; l = l->next) {
    if (g_list_find(used, l->data)) continue;
    XpNetPlace *p = g_new0(XpNetPlace, 1);
    GFile *r = g_mount_get_root(l->data);
    p->loc = g_file_get_uri(r);
    p->tip = g_file_get_parse_name(r);
    p->name = g_mount_get_name(l->data);
    p->mount = g_object_ref(l->data);
    g_object_unref(r);
    g_ptr_array_add(a, p);
  }
  g_list_free(used);
  g_list_free_full(net, g_object_unref);
  return a;
}

/* ------------------------------------------------------------ disconnect */
static void tabs_leave(GFile *root) {
  GPtrArray *tabs = xp_all_tabs();
  for (guint i = 0; i < tabs->len; i++) {
    XpTab *t = tabs->pdata[i];
    if (!t->loc || xp_loc_is_special(t->loc)) continue;
    GFile *f = g_file_new_for_uri(t->loc);
    if (g_file_equal(f, root) || g_file_has_prefix(f, root)) {
      g_free(t->net_tried); t->net_tried = g_strdup(t->loc);   /* no reconnect while it goes away */
      xp_tab_go(t, LOC_THISPC, TRUE);
    }
    g_object_unref(f);
  }
  g_ptr_array_free(tabs, TRUE);
}

void xp_net_mount_gone(GMount *m) {
  GFile *r = g_mount_get_root(m);
  if (!g_file_is_native(r)) tabs_leave(r);
  g_object_unref(r);
}

static void unmounted(GObject *o, GAsyncResult *res, gpointer d) {
  XpWindow *w = d;
  GError *e = NULL;
  if (!g_mount_unmount_with_operation_finish(G_MOUNT(o), res, &e)) {
    if (g_list_find(xp_windows(), w) && !g_error_matches(e, G_IO_ERROR, G_IO_ERROR_FAILED_HANDLED))
      xp_toast(w, "Could not disconnect: %s", e->message);
    g_error_free(e);
  }
}

void xp_net_disconnect(XpWindow *w, const char *loc) {
  GFile *f = g_file_new_for_uri(loc);
  GVolumeMonitor *vm = g_volume_monitor_get();
  GList *mounts = g_volume_monitor_get_mounts(vm);
  GMount *m = mount_for(mounts, f);
  if (m) g_object_ref(m);
  g_list_free_full(mounts, g_object_unref);
  g_object_unref(vm);
  if (!m) m = g_file_find_enclosing_mount(f, NULL, NULL);
  g_object_unref(f);
  if (!m) { xp_toast(w, "This place is not connected."); return; }
  GFile *r = g_mount_get_root(m);
  tabs_leave(r);
  g_object_unref(r);
  GMountOperation *op = gtk_mount_operation_new(GTK_WINDOW(w->win));
  g_mount_unmount_with_operation(m, G_MOUNT_UNMOUNT_NONE, op, NULL, unmounted, w);
  g_object_unref(op); g_object_unref(m);
}

void xp_net_menu_add(GMenu *m, const char *loc) {
  GMenuItem *it;
  GFile *f = g_file_new_for_uri(loc);
  GVolumeMonitor *vm = g_volume_monitor_get();
  GList *mounts = g_volume_monitor_get_mounts(vm);
  gboolean conn = mount_for(mounts, f) != NULL;
  g_list_free_full(mounts, g_object_unref);
  g_object_unref(vm); g_object_unref(f);
#define NITEM(label, act) it = g_menu_item_new(label, NULL); g_menu_item_set_action_and_target_value(it, act, g_variant_new_string(loc)); g_menu_append_item(m, it); g_object_unref(it);
  if (conn) { NITEM("Disconnect", "win.net-disconnect"); }
  if (xp_net_saved(loc)) { NITEM("Remove from Network places", "win.net-forget"); }
  else { NITEM("Keep in Network places", "win.net-keep"); }
  NITEM("Copy address", "win.net-copy");
#undef NITEM
}

/* ---------------------------------------------------- Connect to server */
typedef struct {
  XpWindow *w;
  GtkWidget *dlg, *proto, *entry, *keep, *status, *spin, *ok, *example;
  GCancellable *cancel;
  GMountOperation *op;
  char *uri;
} CD;

static void cd_free(CD *c) {
  g_cancellable_cancel(c->cancel);
  if (c->op) {
    g_signal_emit_by_name(c->op, "aborted");
    g_clear_object(&c->op);
  }
  g_object_unref(c->cancel);
  g_free(c->uri);
  g_free(c);
}

/* what was typed plus the picked protocol -> uri, or NULL */
static char *cd_uri(CD *c) {
  char *t = g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(c->entry))));
  char *r = NULL;
  if (!*t) { g_free(t); return NULL; }
  if (strstr(t, "://")) r = g_strdup(t);
  else if (g_str_has_prefix(t, "\\\\")) {           /* \\server\share like Windows */
    char *s = g_strdup(t + 2); g_strdelimit(s, "\\", '/');
    r = g_strdup_printf("smb://%s", s); g_free(s);
  } else {
    guint i = gtk_drop_down_get_selected(GTK_DROP_DOWN(c->proto));
    const char *sc = i < G_N_ELEMENTS(protos) ? protos[i].scheme : "smb";
    char *s = g_strdup(t); g_strdelimit(s, "\\", '/');
    /* user@host:/path like scp */
    char *colon = strchr(s, ':'), *slash = strchr(s, '/');
    if (colon && colon[1] == '/' && (!slash || colon < slash)) { *colon = 0; r = g_strdup_printf("%s://%s%s", sc, s, colon + 1); }
    else r = g_strdup_printf("%s://%s", sc, s);
    g_free(s);
  }
  g_free(t);
  if (!g_uri_is_valid(r, G_URI_FLAGS_PARSE_RELAXED, NULL)) { g_free(r); return NULL; }
  /* sftp://server with no folder is the server root; keep one slash so it is a folder */
  GUri *u = g_uri_parse(r, G_URI_FLAGS_PARSE_RELAXED, NULL);
  if (u && !*g_uri_get_path(u)) { char *x = g_strconcat(r, "/", NULL); g_free(r); r = x; }
  if (u) g_uri_unref(u);
  return r;
}

static void cd_status(CD *c, const char *text, gboolean busy) {
  gtk_label_set_text(GTK_LABEL(c->status), text ? text : "");
  gtk_widget_set_visible(c->status, text && *text);
  gtk_widget_set_visible(c->spin, busy);
  gtk_spinner_set_spinning(GTK_SPINNER(c->spin), busy);
  gtk_widget_set_sensitive(c->ok, !busy);
}

typedef struct { CD *c; GCancellable *cancel; } CDMount;

static void cd_mounted(GObject *o, GAsyncResult *res, gpointer d) {
  CDMount *cm = d;
  CD *c = g_cancellable_is_cancelled(cm->cancel) ? NULL : cm->c;   /* cancelled = the dialog is gone */
  g_object_unref(cm->cancel);
  g_free(cm);
  GError *e = NULL;
  gboolean ok = g_file_mount_enclosing_volume_finish(G_FILE(o), res, &e) ||
                g_error_matches(e, G_IO_ERROR, G_IO_ERROR_ALREADY_MOUNTED);
  if (!c) { g_clear_error(&e); return; }
  g_clear_object(&c->op);
  if (ok) {
    if (gtk_check_button_get_active(GTK_CHECK_BUTTON(c->keep))) xp_net_save(c->uri, TRUE);
    XpWindow *w = c->w;
    char *uri = g_strdup(c->uri);
    gtk_window_destroy(GTK_WINDOW(c->dlg));
    if (g_list_find(xp_windows(), w) && w->cur) xp_tab_go(w->cur, uri, TRUE);
    g_free(uri);
  } else {
    char *msg = xp_net_error_text(e, c->uri);
    cd_status(c, msg, FALSE);
    g_free(msg);
  }
  if (e) g_error_free(e);
}

static void cd_connect(GtkButton *b, CD *c) {
  char *u = cd_uri(c);
  if (!u) { cd_status(c, "Type the server address, like 192.168.0.10/Public or sftp://me@server.", FALSE); return; }
  char *sc = g_uri_parse_scheme(u);
  if (!scheme_is_net(sc) && strcmp(sc, "file")) {
    cd_status(c, "This is not a network address Xplora knows (smb, sftp, ftp, ftps, dav, davs, nfs, afp).", FALSE);
    g_free(sc); g_free(u); return;
  }
  if (!scheme_supported(sc)) {
    char *m = xp_net_error_text(NULL, u);
    cd_status(c, m, FALSE);
    g_free(m); g_free(sc); g_free(u); return;
  }
  g_free(sc);
  /* normalize through GIO, so the saved place equals what the tab shows */
  GFile *f = g_file_new_for_uri(u);
  g_free(c->uri);
  c->uri = g_file_get_uri(f);
  g_free(u);
  char *title = xp_net_title(c->uri), *msg = g_strdup_printf("Connecting to %s…", title);
  cd_status(c, msg, TRUE);
  g_free(title); g_free(msg);
  GMountOperation *op = gtk_mount_operation_new(GTK_WINDOW(c->dlg));
  g_clear_object(&c->op);
  c->op = g_object_ref(op);
  CDMount *cm = g_new0(CDMount, 1);
  cm->c = c; cm->cancel = g_object_ref(c->cancel);
  g_file_mount_enclosing_volume(f, G_MOUNT_MOUNT_NONE, op, c->cancel, cd_mounted, cm);
  g_object_unref(op); g_object_unref(f);
}

static void cd_proto_changed(GObject *o, GParamSpec *p, CD *c) {
  guint i = gtk_drop_down_get_selected(GTK_DROP_DOWN(c->proto));
  if (i >= G_N_ELEMENTS(protos)) return;
  char *t = g_strdup_printf("Example: %s", protos[i].example);
  gtk_label_set_text(GTK_LABEL(c->example), t);
  g_free(t);
  if (!scheme_supported(protos[i].scheme)) {
    char *m = xp_net_error_text(NULL, protos[i].example);
    cd_status(c, m, FALSE);
    g_free(m);
  } else cd_status(c, NULL, FALSE);
}

static void cd_cancel(GtkButton *b, CD *c) { gtk_window_close(GTK_WINDOW(c->dlg)); }

void xp_net_connect_dialog(XpWindow *w, const char *prefill) {
  CD *c = g_new0(CD, 1);
  c->w = w;
  c->cancel = g_cancellable_new();
  c->dlg = xp_dialog_new(w, "Connect to server", 520);
  g_object_set_data_full(G_OBJECT(c->dlg), "xp-cd", c, (GDestroyNotify)cd_free);
  GtkWidget *body = xp_dialog_body(c->dlg);
  xp_dialog_label(body, "Open a folder on another computer or server. It shows up under Network in the sidebar "
                        "and on This PC. Your password is asked when the server wants one.", NULL);
  GtkStringList *names = gtk_string_list_new(NULL);
  for (guint i = 0; i < G_N_ELEMENTS(protos); i++) gtk_string_list_append(names, protos[i].name);
  c->proto = gtk_drop_down_new(G_LIST_MODEL(names), NULL);
  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  c->entry = gtk_entry_new();
  gtk_widget_set_hexpand(c->entry, TRUE);
  gtk_entry_set_placeholder_text(GTK_ENTRY(c->entry), "server/folder, or a full address");
  gtk_entry_set_activates_default(GTK_ENTRY(c->entry), TRUE);
  gtk_box_append(GTK_BOX(row), c->proto);
  gtk_box_append(GTK_BOX(row), c->entry);
  gtk_box_append(GTK_BOX(body), row);
  c->example = xp_dialog_label(body, "", "dim-label");
  c->keep = gtk_check_button_new_with_label("Keep it in Network places");
  gtk_check_button_set_active(GTK_CHECK_BUTTON(c->keep), TRUE);
  gtk_box_append(GTK_BOX(body), c->keep);
  GtkWidget *srow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  c->spin = gtk_spinner_new();
  c->status = xp_dialog_label(NULL, "", NULL);
  gtk_widget_set_hexpand(c->status, TRUE);
  gtk_box_append(GTK_BOX(srow), c->spin);
  gtk_box_append(GTK_BOX(srow), c->status);
  gtk_box_append(GTK_BOX(body), srow);
  xp_dialog_button(c->dlg, "Cancel", FALSE, G_CALLBACK(cd_cancel), c);
  c->ok = xp_dialog_button(c->dlg, "_Connect", TRUE, G_CALLBACK(cd_connect), c);
  g_signal_connect(c->proto, "notify::selected", G_CALLBACK(cd_proto_changed), c);
  if (prefill) {
    gtk_editable_set_text(GTK_EDITABLE(c->entry), prefill);
    char *sc = g_uri_parse_scheme(prefill);
    for (guint i = 0; sc && i < G_N_ELEMENTS(protos); i++)
      if (!strcmp(protos[i].scheme, sc)) gtk_drop_down_set_selected(GTK_DROP_DOWN(c->proto), i);
    g_free(sc);
  }
  cd_proto_changed(NULL, NULL, c);
  gtk_window_present(GTK_WINDOW(c->dlg));
  gtk_widget_grab_focus(c->entry);
}

/* test dump: net=<name>@<loc>!<c|-><s|->;... */
void xp_net_dump(GString *s) {
  GPtrArray *a = xp_net_places();
  g_string_append(s, " net=");
  for (guint i = 0; i < a->len; i++) {
    XpNetPlace *p = a->pdata[i];
    char *n = g_strdup(p->name); g_strdelimit(n, " ", '_');
    g_string_append_printf(s, "%s@%s!%c%c;", n, p->loc, p->mount ? 'c' : '-', p->saved ? 's' : '-');
    g_free(n);
  }
  g_ptr_array_free(a, TRUE);
}
