/* Drives that are not mounted yet, like Dolphin: listed through UDisks2 (the
 * service every desktop distro ships for this) and mounted with one click,
 * the password asked by polkit. Two things Dolphin does not offer:
 *  - mount at every start: an /etc/fstab line written by UDisks itself
 *    (AddConfigurationItem), so it is the same on every distro, with nofail so
 *    a missing disk never stops the PC from starting;
 *  - write access for the user: uid/gid options for the Windows file systems,
 *    UDisks TakeOwnership for the Linux ones (ext4, btrfs, xfs...).
 * Nothing runs as root inside Xplora: UDisks does the work and polkit asks. */
#include "xplora.h"
#include <string.h>
#include <unistd.h>
#include <sys/utsname.h>
#include <malloc.h>

#define UD       "org.freedesktop.UDisks2"
#define UD_BLOCK UD ".Block"
#define UD_FS    UD ".Filesystem"
#define UD_PART  UD ".Partition"
#define UD_DRIVE UD ".Drive"
#define UD_LOOP  UD ".Loop"
#define UD_ERR   "org.freedesktop.UDisks2.Error."

static GDBusConnection *sysbus;
static GPtrArray *vols;            /* XpVol*, every block device with a file system */
static gboolean ud_ok, fetching, refetch;
static guint refresh_src;

static void vol_free(XpVol *v) {
  g_free(v->obj); g_free(v->dev); g_free(v->label); g_free(v->fstype); g_free(v->uuid); g_free(v->partuuid);
  g_free(v->mount); g_free(v->fstab_dir);
  if (v->fstab_item) g_variant_unref(v->fstab_item);
  g_free(v);
}

gboolean xp_udisks_ok(void) { return ud_ok; }
const GPtrArray *xp_vols(void) { return vols; }

XpVol *xp_vol_find(const char *key) {
  if (!vols || !key) return NULL;
  for (guint i = 0; i < vols->len; i++) {
    XpVol *v = vols->pdata[i];
    if (!g_strcmp0(v->obj, key) || !g_strcmp0(v->dev, key) || (v->mount && !strcmp(v->mount, key))) return v;
  }
  return NULL;
}

/* ------------------------------------------------------------------ list */
static char *bytes_prop(GVariant *d, const char *key) {
  GVariant *x = g_variant_lookup_value(d, key, G_VARIANT_TYPE_BYTESTRING);
  char *s = x ? g_strdup(g_variant_get_bytestring(x)) : NULL;
  if (x) g_variant_unref(x);
  return s;
}
static char *str_prop(GVariant *d, const char *key) {
  const char *s = NULL;
  return g_variant_lookup(d, key, "&s", &s) && s && *s ? g_strdup(s) : NULL;
}
static gboolean bool_prop(GVariant *d, const char *key) {
  gboolean b = FALSE;
  return d && g_variant_lookup(d, key, "b", &b) && b;
}

/* partitions that hold no files of the user: EFI system, Windows recovery, BIOS boot */
static gboolean plumbing_part(const char *type) {
  static const char *t[] = {"c12a7328-f81f-11d2-ba4b-00a0c93ec93b", "0xef", "de94bba4-06d1-4d40-a16a-bfd50179d6ac",
                            "0x27", "21686148-6449-6e6f-744e-656564454649", "e3c9e316-0b5c-4db8-817d-f92df00215ae", NULL};
  for (int i = 0; type && t[i]; i++) if (!g_ascii_strcasecmp(type, t[i])) return TRUE;
  return FALSE;
}

static void parse(GVariant *res) {
  GVariant *objs = g_variant_get_child_value(res, 0);
  GHashTable *drives = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_variant_unref);
  GVariantIter it; const char *path; GVariant *ifs;
  g_variant_iter_init(&it, objs);
  while (g_variant_iter_next(&it, "{&o@a{sa{sv}}}", &path, &ifs)) {
    GVariant *dr = g_variant_lookup_value(ifs, UD_DRIVE, G_VARIANT_TYPE_VARDICT);
    if (dr) g_hash_table_insert(drives, g_strdup(path), dr);
    g_variant_unref(ifs);
  }
  GPtrArray *nv = g_ptr_array_new_with_free_func((GDestroyNotify)vol_free);
  g_variant_iter_init(&it, objs);
  while (g_variant_iter_next(&it, "{&o@a{sa{sv}}}", &path, &ifs)) {
    GVariant *blk = g_variant_lookup_value(ifs, UD_BLOCK, G_VARIANT_TYPE_VARDICT);
    GVariant *fs = g_variant_lookup_value(ifs, UD_FS, G_VARIANT_TYPE_VARDICT);
    GVariant *part = g_variant_lookup_value(ifs, UD_PART, G_VARIANT_TYPE_VARDICT);
    GVariant *loop = g_variant_lookup_value(ifs, UD_LOOP, G_VARIANT_TYPE_VARDICT);
    char *usage = blk ? str_prop(blk, "IdUsage") : NULL;
    if (blk && fs && !g_strcmp0(usage, "filesystem")) {
      XpVol *v = g_new0(XpVol, 1);
      v->obj = g_strdup(path);
      v->dev = bytes_prop(blk, "Device");
      v->fstype = str_prop(blk, "IdType");
      v->uuid = str_prop(blk, "IdUUID");
      g_variant_lookup(blk, "Size", "t", &v->size);
      GVariant *mp = g_variant_lookup_value(fs, "MountPoints", G_VARIANT_TYPE("aay"));
      if (mp && g_variant_n_children(mp)) {
        GVariant *m0 = g_variant_get_child_value(mp, 0);
        v->mount = g_strdup(g_variant_get_bytestring(m0));
        g_variant_unref(m0);
      }
      if (mp) g_variant_unref(mp);
      char *ptype = part ? str_prop(part, "Type") : NULL, *pname = part ? str_prop(part, "Name") : NULL;
      v->partuuid = part ? str_prop(part, "UUID") : NULL;
      char *label = str_prop(blk, "IdLabel"), *hint = str_prop(blk, "HintName");
      if (label) v->label = label;
      else if (hint) v->label = g_strdup(hint);
      else if (pname) v->label = g_strdup(pname);
      else { char *sz = xp_format_size(v->size); v->label = g_strdup_printf("%s Volume", sz); g_free(sz); }
      if (label) label = NULL;
      g_free(hint); g_free(pname);
      const char *drv = NULL;
      if (g_variant_lookup(blk, "Drive", "&o", &drv) && drv) {
        GVariant *d = g_hash_table_lookup(drives, drv);
        char *bus = d ? str_prop(d, "ConnectionBus") : NULL;
        v->removable = bool_prop(d, "Removable") || bool_prop(d, "Ejectable") || bool_prop(d, "MediaRemovable") ||
                       !g_strcmp0(bus, "usb") || !g_strcmp0(bus, "sdio");
        g_free(bus);
      }
      GVariant *conf = g_variant_lookup_value(blk, "Configuration", G_VARIANT_TYPE("a(sa{sv})"));
      for (gsize k = 0; conf && k < g_variant_n_children(conf); k++) {
        GVariant *item = g_variant_get_child_value(conf, k);
        const char *kind = NULL; GVariant *det = NULL;
        g_variant_get(item, "(&s@a{sv})", &kind, &det);
        if (!strcmp(kind, "fstab") && !v->fstab_item) {
          v->boot = TRUE;
          v->fstab_item = g_variant_ref(item);
          v->fstab_dir = bytes_prop(det, "dir");
          char *opts = bytes_prop(det, "opts");
          /* noauto lines are in fstab but do not mount at start */
          if (opts) { char **o = g_strsplit(opts, ",", -1); if (g_strv_contains((const char *const *)o, "noauto")) v->boot = FALSE; g_strfreev(o); }
          g_free(opts);
        }
        g_variant_unref(det); g_variant_unref(item);
      }
      if (conf) g_variant_unref(conf);
      v->listable = !bool_prop(blk, "HintIgnore") && !loop && !plumbing_part(ptype) &&
                    g_strcmp0(v->fstype, "swap") && v->dev;
      g_free(ptype);
      g_ptr_array_add(nv, v);
    }
    g_free(usage);
    if (blk) g_variant_unref(blk);
    if (fs) g_variant_unref(fs);
    if (part) g_variant_unref(part);
    if (loop) g_variant_unref(loop);
    g_variant_unref(ifs);
  }
  g_hash_table_destroy(drives);
  g_variant_unref(objs);
  if (vols) g_ptr_array_free(vols, TRUE);
  vols = nv;
}

/* the reply is decoded in GDBus' own thread, whose malloc arena keeps the
 * freed pages; give them back like tab.c does after a big folder */
static guint trim_src;
static gboolean trim_cb(gpointer d) { trim_src = 0; malloc_trim(0); return G_SOURCE_REMOVE; }

static void fetch(void);
static void got_objects(GObject *o, GAsyncResult *r, gpointer d) {
  GError *e = NULL;
  GVariant *res = g_dbus_connection_call_finish(sysbus, r, &e);
  fetching = FALSE;
  if (res) { parse(res); ud_ok = TRUE; g_variant_unref(res); }
  else {
    ud_ok = FALSE;
    if (vols) { g_ptr_array_free(vols, TRUE); vols = NULL; }
    g_clear_error(&e);
  }
  xp_window_all_drives_changed();
  if (!trim_src) trim_src = g_timeout_add_full(G_PRIORITY_LOW, 1500, trim_cb, NULL, NULL);
  if (refetch) { refetch = FALSE; fetch(); }
}

static void fetch(void) {
  if (!sysbus) return;
  if (fetching) { refetch = TRUE; return; }
  fetching = TRUE;
  g_dbus_connection_call(sysbus, UD, "/org/freedesktop/UDisks2", "org.freedesktop.DBus.ObjectManager",
                         "GetManagedObjects", NULL, G_VARIANT_TYPE("(a{oa{sa{sv}}})"), G_DBUS_CALL_FLAGS_NONE,
                         15000, NULL, got_objects, NULL);
}

static gboolean refresh_idle(gpointer d) { refresh_src = 0; fetch(); return G_SOURCE_REMOVE; }
static void soon(void) {
  if (refresh_src) g_source_remove(refresh_src);
  refresh_src = g_timeout_add(200, refresh_idle, NULL);
}

/* only changes that matter for the list: mounts, labels, fstab lines, new or
 * removed disks (not the SMART and power numbers drives send all the time) */
static void on_signal(GDBusConnection *c, const char *sender, const char *path, const char *iface,
                      const char *sig, GVariant *p, gpointer d) {
  if (!strcmp(sig, "PropertiesChanged")) {
    const char *ifn = NULL;
    g_variant_get_child(p, 0, "&s", &ifn);
    if (!ifn || (strcmp(ifn, UD_FS) && strcmp(ifn, UD_BLOCK))) return;
  } else if (strcmp(sig, "InterfacesAdded") && strcmp(sig, "InterfacesRemoved")) return;
  soon();
}

static void name_appeared(GDBusConnection *c, const char *name, const char *owner, gpointer d) { fetch(); }
static void name_vanished(GDBusConnection *c, const char *name, gpointer d) {
  if (!ud_ok && !vols) return;
  ud_ok = FALSE;
  if (vols) { g_ptr_array_free(vols, TRUE); vols = NULL; }
  xp_window_all_drives_changed();
}

static void got_bus(GObject *o, GAsyncResult *r, gpointer d) {
  sysbus = g_bus_get_finish(r, NULL);
  if (!sysbus) return;
  g_dbus_connection_signal_subscribe(sysbus, UD, NULL, NULL, NULL, NULL, G_DBUS_SIGNAL_FLAGS_NONE, on_signal, NULL, NULL);
  g_bus_watch_name_on_connection(sysbus, UD, G_BUS_NAME_WATCHER_FLAGS_NONE, name_appeared, name_vanished, NULL, NULL);
  fetch();   /* this one may start udisksd, like Dolphin does */
}

void xp_udisks_init(void) {
  static gboolean done;
  if (done || g_getenv("XPLORA_NO_UDISKS")) return;
  done = TRUE;
  g_bus_get(G_BUS_TYPE_SYSTEM, NULL, got_bus, NULL);
}

/* ------------------------------------------------------------ fstab line */
static gboolean has_kernel_fs(const char *name) {
  char *pf = NULL, *pat = g_strdup_printf("\t%s\n", name);
  gboolean ok = g_file_get_contents("/proc/filesystems", &pf, NULL, NULL) && strstr(pf, pat);
  g_free(pf); g_free(pat);
  if (ok) return TRUE;
  struct utsname u;
  if (uname(&u) != 0) return FALSE;
  char *dir = g_strdup_printf("/lib/modules/%s/kernel/fs/%s", u.release, name);
  ok = g_file_test(dir, G_FILE_TEST_IS_DIR);
  g_free(dir);
  if (ok) return TRUE;
  char *bi = g_strdup_printf("/lib/modules/%s/modules.builtin", u.release), *txt = NULL;
  char *mod = g_strdup_printf("/%s.ko", name);
  ok = g_file_get_contents(bi, &txt, NULL, NULL) && strstr(txt, mod);
  g_free(bi); g_free(txt); g_free(mod);
  return ok;
}

/* Linux 6.9+ mounts the type "ntfs" read-only (legacy name of ntfs3), so the
 * line names the driver: ntfs3 in the kernel, else ntfs-3g */
static const char *ntfs_driver(void) {
  if (has_kernel_fs("ntfs3")) return "ntfs3";
  static const char *p[] = {"/usr/bin/ntfs-3g", "/bin/ntfs-3g", "/usr/sbin/mount.ntfs-3g", "/sbin/mount.ntfs-3g", NULL};
  for (int i = 0; p[i]; i++) if (g_file_test(p[i], G_FILE_TEST_IS_EXECUTABLE)) return "ntfs-3g";
  return "ntfs";
}

static gboolean has_prog(const char *name) {
  char *p = g_find_program_in_path(name);
  static const char *dirs[] = {"/usr/sbin", "/sbin", "/usr/bin", "/bin", NULL};
  for (int i = 0; !p && dirs[i]; i++) {
    char *x = g_build_filename(dirs[i], name, NULL);
    if (g_file_test(x, G_FILE_TEST_IS_EXECUTABLE)) p = x; else g_free(x);
  }
  gboolean ok = p != NULL;
  g_free(p);
  return ok;
}

/* the system cannot read this file system at all: say which package to add,
 * instead of the kernel's "type not configured" */
static char *missing_support(const XpVol *v) {
  if (!g_strcmp0(v->fstype, "ntfs") && !has_kernel_fs("ntfs3") && !has_prog("ntfs-3g") && !has_prog("mount.ntfs-3g"))
    return g_strdup("This system cannot open NTFS (Windows) drives yet. Install the ntfs-3g package with your "
                    "package manager or software center, then try again.");
  if (!g_strcmp0(v->fstype, "exfat") && !has_kernel_fs("exfat") && !has_prog("mount.exfat-fuse"))
    return g_strdup("This system cannot open exFAT drives yet. Install the exFAT support of your distro "
                    "(on Ubuntu linux-modules-extra, elsewhere exfat-fuse), then try again.");
  return NULL;
}

static gboolean windows_fs(const char *t) {
  return t && (!strcmp(t, "ntfs") || !strcmp(t, "vfat") || !strcmp(t, "exfat") || !strcmp(t, "msdos"));
}

/* file systems that keep Unix owners: write access = owning the top folder */
gboolean xp_vol_posix(const XpVol *v) {
  static const char *t[] = {"ext2", "ext3", "ext4", "btrfs", "xfs", "f2fs", "nilfs2", "jfs", "reiserfs", "bcachefs", NULL};
  for (int i = 0; v && v->fstype && t[i]; i++) if (!strcmp(v->fstype, t[i])) return TRUE;
  return FALSE;
}

static gboolean dir_taken(const char *dir) {
  for (guint i = 0; vols && i < vols->len; i++) {
    XpVol *o = vols->pdata[i];
    if ((o->fstab_dir && !strcmp(o->fstab_dir, dir)) || (o->mount && !strcmp(o->mount, dir))) return TRUE;
  }
  if (!g_file_test(dir, G_FILE_TEST_EXISTS)) return FALSE;
  GDir *d = g_dir_open(dir, 0, NULL);
  gboolean empty = d && !g_dir_read_name(d);
  if (d) g_dir_close(d);
  return !empty;
}

/* /mnt/<label> with only safe characters (no spaces: fstab would need \040) */
static char *mount_dir_for(const XpVol *v) {
  GString *s = g_string_new(NULL);
  for (const char *p = v->label; p && *p; p = g_utf8_next_char(p)) {
    gunichar c = g_utf8_get_char(p);
    if (g_unichar_isalnum(c) || c == '-' || c == '.') g_string_append_unichar(s, c);
    else if (s->len && s->str[s->len - 1] != '_') g_string_append_c(s, '_');
  }
  while (s->len && s->str[s->len - 1] == '_') g_string_truncate(s, s->len - 1);
  if (!s->len || s->str[0] == '.') { g_string_assign(s, "disk-"); for (const char *u = v->uuid ? v->uuid : "new"; *u && s->len < 13; u++) if (g_ascii_isalnum(*u)) g_string_append_c(s, *u); }
  char *base = g_strdup_printf("/mnt/%s", s->str), *dir = g_strdup(base);
  for (int n = 2; dir_taken(dir) && n < 100; n++) { g_free(dir); dir = g_strdup_printf("%s-%d", base, n); }
  g_free(base);
  g_string_free(s, TRUE);
  return dir;
}

static gboolean uuid_shared(const XpVol *v) {
  for (guint i = 0; vols && i < vols->len; i++) {
    XpVol *o = vols->pdata[i];
    if (g_strcmp0(o->obj, v->obj) && !g_strcmp0(o->uuid, v->uuid)) return TRUE;
  }
  return FALSE;
}

static GVariant *fstab_item_new(const XpVol *v, const char *dir, gboolean write) {
  const char *type = v->fstype;
  GString *o = g_string_new("nofail,x-systemd.device-timeout=10s,x-mount.mkdir,x-gvfs-show");
  if (!g_strcmp0(type, "ntfs")) type = ntfs_driver();
  if (windows_fs(v->fstype)) {
    g_string_append_printf(o, ",uid=%u,gid=%u,umask=%s", getuid(), getgid(), write ? "022" : "222");
    if (!g_strcmp0(type, "vfat")) g_string_append(o, ",shortname=mixed,utf8");
  }
  /* UUID= names the drive wherever it is plugged, unless another drive has the
   * same one (cloned disks, or Windows tools that copy the serial number): then
   * the partition's own id, which UDisks and mount both know as a path */
  char *fsname;
  if (v->uuid && !uuid_shared(v)) fsname = g_strdup_printf("UUID=%s", v->uuid);
  else if (v->partuuid) fsname = g_strdup_printf("/dev/disk/by-partuuid/%s", v->partuuid);
  else fsname = g_strdup(v->dev);
  GVariantBuilder b;
  g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add(&b, "{sv}", "fsname", g_variant_new_bytestring(fsname));
  g_variant_builder_add(&b, "{sv}", "dir", g_variant_new_bytestring(dir));
  g_variant_builder_add(&b, "{sv}", "type", g_variant_new_bytestring(type ? type : "auto"));
  g_variant_builder_add(&b, "{sv}", "opts", g_variant_new_bytestring(o->str));
  g_variant_builder_add(&b, "{sv}", "freq", g_variant_new_int32(0));
  g_variant_builder_add(&b, "{sv}", "passno", g_variant_new_int32(0));
  g_free(fsname);
  g_string_free(o, TRUE);
  return g_variant_ref_sink(g_variant_new("(sa{sv})", "fstab", &b));
}

/* ------------------------------------------------------------ the calls */
static GVariant *no_opts(void) { return g_variant_new_array(G_VARIANT_TYPE("{sv}"), NULL, 0); }

static void ud_call(const char *obj, const char *iface, const char *method, GVariant *args,
                    const char *rtype, GAsyncReadyCallback cb, gpointer data) {
  /* the password window can stay open for a while: no D-Bus timeout */
  g_dbus_connection_call(sysbus, UD, obj, iface, method, args, rtype ? G_VARIANT_TYPE(rtype) : NULL,
                         G_DBUS_CALL_FLAGS_ALLOW_INTERACTIVE_AUTHORIZATION, G_MAXINT, NULL, cb, data);
}

typedef enum { ERR_OTHER, ERR_DISMISSED, ERR_NOAGENT, ERR_DIRTY } ErrKind;

static ErrKind err_kind(GError *e) {
  char *name = g_dbus_error_get_remote_error(e);
  ErrKind k = ERR_OTHER;
  if (name && (strstr(name, "NotAuthorizedDismissed") || strstr(name, ".Cancelled"))) k = ERR_DISMISSED;
  else if (name && strstr(name, UD_ERR "NotAuthorized")) k = ERR_NOAGENT;
  g_free(name);
  g_dbus_error_strip_remote_error(e);
  if (k == ERR_OTHER) {
    char *m = g_ascii_strdown(e->message, -1);
    if (strstr(m, "dirty") || strstr(m, "hibernat") || strstr(m, "unclean") || strstr(m, "fast restart") ||
        strstr(m, "fast startup")) k = ERR_DIRTY;
    g_free(m);
  }
  return k;
}

static const char *NOAGENT_TEXT =
  "No password window could be shown. Desktops like KDE Plasma, GNOME, Xfce, Cinnamon and MATE start one by "
  "themselves; on a plain window manager start a polkit agent (for example lxpolkit or polkit-kde-agent) first.";
static const char *DIRTY_TEXT =
  "Windows did not shut down completely (Fast Startup or hibernation), so Linux keeps this drive closed to protect "
  "your files. Start Windows and shut it down with Shift held on Shut down, or turn off Fast Startup in Windows. "
  "You can still open it read-only now.";

/* ----------------------------------------------------------- the dialog */
typedef struct {
  XpWindow *w;
  XpVol *v;                  /* own copy, the list can change meanwhile */
  GtkWidget *dlg, *write, *all, *boot, *status, *ok;
  gboolean want_write, want_all, want_boot, ro, busy;
  GVariant *added;           /* fstab line this dialog added, removed again if mounting fails */
  char *path;
} MJ;

static XpVol *vol_copy(const XpVol *v) {
  XpVol *c = g_new0(XpVol, 1);
  c->obj = g_strdup(v->obj); c->dev = g_strdup(v->dev); c->label = g_strdup(v->label);
  c->fstype = g_strdup(v->fstype); c->uuid = g_strdup(v->uuid); c->mount = g_strdup(v->mount);
  c->partuuid = g_strdup(v->partuuid);
  c->fstab_dir = g_strdup(v->fstab_dir); c->size = v->size; c->removable = v->removable; c->boot = v->boot;
  c->listable = v->listable;
  if (v->fstab_item) c->fstab_item = g_variant_ref(v->fstab_item);
  return c;
}

static void mj_free(MJ *j) {
  vol_free(j->v);
  if (j->added) g_variant_unref(j->added);
  g_free(j->path);
  g_free(j);
}

static gboolean win_alive(XpWindow *w) { return w && g_list_find(xp_windows(), w); }

static char *last_status;   /* for the test dump */

static void mj_status(MJ *j, const char *text, gboolean busy) {
  g_free(last_status); last_status = g_strdup(text);
  j->busy = busy;
  if (!j->dlg) return;
  gtk_label_set_text(GTK_LABEL(j->status), text);
  gtk_widget_set_visible(j->status, text && *text);
  gtk_widget_set_sensitive(j->ok, !busy);
}

static void mj_done(MJ *j) {
  if (j->dlg) { g_object_set_data(G_OBJECT(j->dlg), "mj", NULL); gtk_window_destroy(GTK_WINDOW(j->dlg)); }
  mj_free(j);
}

static void mount_now(MJ *j);

static void ro_clicked(GtkButton *b, MJ *j) {
  j->ro = TRUE;
  gtk_widget_set_visible(GTK_WIDGET(b), FALSE);
  mount_now(j);
}

static void mj_fail(MJ *j, ErrKind k, const char *msg) {
  if (k == ERR_DISMISSED) {
    mj_status(j, "Cancelled. Nothing was changed.", FALSE);
    if (!j->dlg) mj_free(j);
    return;
  }
  const char *text = k == ERR_NOAGENT ? NOAGENT_TEXT : k == ERR_DIRTY ? DIRTY_TEXT : msg;
  if (!j->dlg) { if (win_alive(j->w)) xp_toast(j->w, "%s", text); mj_free(j); return; }
  mj_status(j, text, FALSE);
  if (k == ERR_DIRTY && !g_object_get_data(G_OBJECT(j->dlg), "ro-btn")) {
    GtkWidget *rb = xp_dialog_button(j->dlg, "Open _read-only", FALSE, G_CALLBACK(ro_clicked), j);
    g_object_set_data(G_OBJECT(j->dlg), "ro-btn", rb);
  }
}

static gboolean looks_like_system(const char *root) {
  static const char *d[] = {"etc", "usr", "bin", "boot", "proc", NULL};
  int n = 0;
  for (int i = 0; d[i]; i++) {
    char *p = g_build_filename(root, d[i], NULL);
    if (g_file_test(p, G_FILE_TEST_IS_DIR)) n++;
    g_free(p);
  }
  return n >= 3;
}

static void mj_finish(MJ *j) {
  XpWindow *w = j->w;
  if (win_alive(w)) {
    gboolean can_write = access(j->path, W_OK) == 0;
    if (j->want_write && !can_write && !j->ro)
      xp_toast(w, "%s is open, but read-only. %s", j->v->label,
               !g_strcmp0(j->v->fstype, "ntfs") ? "Windows did not shut down completely." : "The drive itself does not allow writing.");
    else if (j->want_boot && j->added)
      xp_toast(w, "%s is open and will open by itself at every start.", j->v->label);
    if (w->cur) { GFile *f = g_file_new_for_path(j->path); char *u = g_file_get_uri(f); xp_tab_go(w->cur, u, TRUE); g_free(u); g_object_unref(f); }
  }
  soon();
  mj_done(j);
}

static void owned(GObject *o, GAsyncResult *r, gpointer d) {
  MJ *j = d;
  GError *e = NULL;
  GVariant *res = g_dbus_connection_call_finish(sysbus, r, &e);
  if (res) g_variant_unref(res);
  else {
    ErrKind k = err_kind(e);
    if (win_alive(j->w) && k != ERR_DISMISSED)
      xp_toast(j->w, "%s is open, but it could not be made writable: %s", j->v->label, k == ERR_NOAGENT ? NOAGENT_TEXT : e->message);
    g_error_free(e);
  }
  mj_finish(j);
}

static void mounted(GObject *o, GAsyncResult *r, gpointer d) {
  MJ *j = d;
  GError *e = NULL;
  GVariant *res = g_dbus_connection_call_finish(sysbus, r, &e);
  if (!res) {
    ErrKind k = err_kind(e);
    if (j->added) {   /* do not leave a line in fstab for a drive that did not mount */
      ud_call(j->v->obj, UD_BLOCK, "RemoveConfigurationItem", g_variant_new("(@(sa{sv})@a{sv})", j->added, no_opts()),
              NULL, NULL, NULL);
      g_clear_pointer(&j->added, g_variant_unref);
    }
    mj_fail(j, k, e->message);
    g_error_free(e);
    return;
  }
  g_variant_get(res, "(s)", &j->path);
  g_variant_unref(res);
  mj_status(j, "Mounted.", TRUE);
  if (j->want_write && !j->ro && xp_vol_posix(j->v) && access(j->path, W_OK) != 0) {
    gboolean rec = j->want_all && !looks_like_system(j->path);
    if (j->want_all && !rec && win_alive(j->w))
      xp_toast(j->w, "%s looks like a Linux system, so only its top folder was made yours.", j->v->label);
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&b, "{sv}", "recursive", g_variant_new_boolean(rec));
    ud_call(j->v->obj, UD_FS, "TakeOwnership", g_variant_new("(a{sv})", &b), NULL, owned, j);
    return;
  }
  mj_finish(j);
}

static void mount_now(MJ *j) {
  mj_status(j, "Mounting...", TRUE);
  GVariantBuilder b;
  g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
  /* read-only when asked, or when the user unticked write and no fstab line decides */
  if (j->ro || (!j->want_write && !j->want_boot && !j->v->boot))
    g_variant_builder_add(&b, "{sv}", "options", g_variant_new_string("ro"));
  ud_call(j->v->obj, UD_FS, "Mount", g_variant_new("(a{sv})", &b), "(s)", mounted, j);
}

static void line_added(GObject *o, GAsyncResult *r, gpointer d) {
  MJ *j = d;
  GError *e = NULL;
  GVariant *res = g_dbus_connection_call_finish(sysbus, r, &e);
  if (!res) {
    g_clear_pointer(&j->added, g_variant_unref);
    ErrKind k = err_kind(e);
    char *m = g_strdup_printf("The line for every start could not be added: %s", e->message);
    mj_fail(j, k, m);
    g_free(m); g_error_free(e);
    return;
  }
  g_variant_unref(res);
  mount_now(j);
}

static void ok_clicked(GtkButton *b, MJ *j) {
  char *miss = missing_support(j->v);
  if (miss) { mj_status(j, miss, FALSE); g_free(miss); return; }
  j->want_write = gtk_check_button_get_active(GTK_CHECK_BUTTON(j->write));
  j->want_all = j->all && gtk_check_button_get_active(GTK_CHECK_BUTTON(j->all));
  j->want_boot = gtk_check_button_get_active(GTK_CHECK_BUTTON(j->boot));
  if (j->want_boot && !j->v->boot) {
    char *dir = j->v->fstab_dir ? g_strdup(j->v->fstab_dir) : mount_dir_for(j->v);
    j->added = fstab_item_new(j->v, dir, j->want_write);
    g_free(dir);
    mj_status(j, "Waiting for the password...", TRUE);
    ud_call(j->v->obj, UD_BLOCK, "AddConfigurationItem", g_variant_new("(@(sa{sv})@a{sv})", j->added, no_opts()),
            NULL, line_added, j);
  } else {
    mj_status(j, "Waiting for the password...", TRUE);
    mount_now(j);
  }
}

static void cancel_clicked(GtkButton *b, MJ *j) { gtk_window_close(GTK_WINDOW(j->dlg)); }

static void dlg_gone(GtkWidget *dlg, MJ *j) {
  /* closed while a call runs: the call finishes without a dialog */
  if (g_object_get_data(G_OBJECT(dlg), "mj")) { j->dlg = NULL; if (!j->busy) mj_free(j); }
}

static void write_toggled(GtkCheckButton *c, MJ *j) {
  if (j->all) gtk_widget_set_sensitive(j->all, gtk_check_button_get_active(c));
}

static GtkWidget *check_with_text(GtkWidget *body, const char *label, const char *text, gboolean on) {
  GtkWidget *c = gtk_check_button_new_with_label(label);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(c), on);
  gtk_box_append(GTK_BOX(body), c);
  GtkWidget *l = xp_dialog_label(body, text, "dim-label");
  gtk_widget_set_margin_start(l, 28);
  gtk_widget_set_margin_bottom(l, 4);
  return c;
}

void xp_mount_dialog(XpWindow *w, const char *key) {
  XpVol *v = xp_vol_find(key);
  if (!v) { xp_toast(w, "This drive is gone."); return; }
  if (v->mount) {   /* mounted meanwhile: just open it */
    GFile *f = g_file_new_for_path(v->mount); char *u = g_file_get_uri(f);
    if (w->cur) xp_tab_go(w->cur, u, TRUE);
    g_free(u); g_object_unref(f);
    return;
  }
  MJ *j = g_new0(MJ, 1);
  j->w = w;
  j->v = vol_copy(v);
  char *title = g_strdup_printf("Mount %s", v->label);
  j->dlg = xp_dialog_new(w, title, 470);
  g_free(title);
  g_object_set_data(G_OBJECT(j->dlg), "mj", j);
  GtkWidget *body = xp_dialog_body(j->dlg);
  char *sz = xp_format_size(v->size);
  char *head = g_strdup_printf("%s is not mounted yet.", v->label);
  xp_dialog_label(body, head, "xp-big");
  const char *ft = !g_strcmp0(v->fstype, "ntfs") ? "NTFS" : !g_strcmp0(v->fstype, "exfat") ? "exFAT" :
                   !g_strcmp0(v->fstype, "vfat") ? "FAT" : v->fstype ? v->fstype : "";
  char *info = g_strdup_printf("%s %s drive, %s", sz, ft, v->dev);
  xp_dialog_label(body, info, "dim-label");
  g_free(sz); g_free(head); g_free(info);
  gboolean posix = xp_vol_posix(v);
  j->write = check_with_text(body, "Let me write to it",
    posix ? "Makes you the owner of the drive's top folder, so you can save files there without an administrator."
          : "Mounts it with you as the owner of every file, so you can save, rename and delete.", TRUE);
  if (posix) {
    j->all = check_with_text(body, "Also the files and folders already on it",
      "Makes you the owner of everything on the drive too. Skipped when the drive holds a Linux system.", FALSE);
    g_signal_connect(j->write, "toggled", G_CALLBACK(write_toggled), j);
  }
  char *dir = v->fstab_dir ? g_strdup(v->fstab_dir) : mount_dir_for(v);
  char *bt = v->boot ? g_strdup_printf("It is already set to open at every start, in %s.", dir)
                     : g_strdup_printf("Adds it to /etc/fstab as %s. If the drive is missing one day, the PC still starts normally.", dir);
  j->boot = check_with_text(body, "Mount it at every start", bt, v->boot || !v->removable);
  if (v->boot) gtk_widget_set_sensitive(j->boot, FALSE);
  g_free(bt); g_free(dir);
  xp_dialog_label(body, "Your password is asked once by the system, like in Dolphin.", "dim-label");
  j->status = xp_dialog_label(body, "", NULL);
  gtk_widget_set_visible(j->status, FALSE);
  xp_dialog_button(j->dlg, "_Cancel", FALSE, G_CALLBACK(cancel_clicked), j);
  j->ok = xp_dialog_button(j->dlg, "_Mount", TRUE, G_CALLBACK(ok_clicked), j);
  g_signal_connect(j->dlg, "destroy", G_CALLBACK(dlg_gone), j);
  gtk_window_present(GTK_WINDOW(j->dlg));
}

/* ------------------------------------------------- menu items on a drive */
typedef struct { XpWindow *w; char *label, *dir, *obj; gboolean add; } Simple;

static void simple_free(Simple *s) { g_free(s->label); g_free(s->dir); g_free(s->obj); g_free(s); }

static void boot_done(GObject *o, GAsyncResult *r, gpointer d) {
  Simple *s = d;
  GError *e = NULL;
  GVariant *res = g_dbus_connection_call_finish(sysbus, r, &e);
  if (win_alive(s->w)) {
    if (res) {
      if (s->add) xp_toast(s->w, "%s will open by itself at every start, in %s.", s->label, s->dir);
      else xp_toast(s->w, "%s will no longer open by itself at start.", s->label);
    } else {
      ErrKind k = err_kind(e);
      if (k != ERR_DISMISSED) xp_toast(s->w, "%s", k == ERR_NOAGENT ? NOAGENT_TEXT : e->message);
    }
  }
  if (res) g_variant_unref(res);
  g_clear_error(&e);
  simple_free(s);
  soon();
}

void xp_vol_toggle_boot(XpWindow *w, const char *key) {
  XpVol *v = xp_vol_find(key);
  if (!v || !sysbus) { xp_toast(w, "This drive is gone."); return; }
  char *miss = v->fstab_item ? NULL : missing_support(v);
  if (miss) { xp_toast(w, "%s", miss); g_free(miss); return; }
  Simple *s = g_new0(Simple, 1);
  s->w = w; s->label = g_strdup(v->label); s->obj = g_strdup(v->obj);
  if (v->fstab_item) {
    s->add = FALSE;
    ud_call(v->obj, UD_BLOCK, "RemoveConfigurationItem", g_variant_new("(@(sa{sv})@a{sv})", v->fstab_item, no_opts()),
            NULL, boot_done, s);
  } else {
    s->add = TRUE;
    s->dir = mount_dir_for(v);
    /* write access like the dialog's default: mounted for the user */
    GVariant *item = fstab_item_new(v, s->dir, TRUE);
    ud_call(v->obj, UD_BLOCK, "AddConfigurationItem", g_variant_new("(@(sa{sv})@a{sv})", item, no_opts()),
            NULL, boot_done, s);
    g_variant_unref(item);
  }
}

static void unmount_done(GObject *o, GAsyncResult *r, gpointer d) {
  Simple *s = d;
  GError *e = NULL;
  GVariant *res = g_dbus_connection_call_finish(sysbus, r, &e);
  if (win_alive(s->w)) {
    if (res) xp_toast(s->w, "%s was unmounted.", s->label);
    else {
      ErrKind k = err_kind(e);
      if (k != ERR_DISMISSED) xp_toast(s->w, "%s", k == ERR_NOAGENT ? NOAGENT_TEXT : e->message);
    }
  }
  if (res) g_variant_unref(res);
  g_clear_error(&e);
  simple_free(s);
  soon();
}

gboolean xp_vol_unmount(XpWindow *w, const char *key) {
  XpVol *v = xp_vol_find(key);
  if (!v || !v->mount || !sysbus) return FALSE;
  Simple *s = g_new0(Simple, 1);
  s->w = w; s->label = g_strdup(v->label);
  /* leave a folder of this drive first, or it stays busy */
  GPtrArray *all = xp_all_tabs();
  for (guint i = 0; i < all->len; i++) {
    XpTab *t = all->pdata[i];
    if (!t->loc) continue;
    GFile *f = g_file_new_for_uri(t->loc); char *p = g_file_get_path(f);
    if (p && (!strcmp(p, v->mount) || (g_str_has_prefix(p, v->mount) && p[strlen(v->mount)] == '/'))) xp_tab_go(t, LOC_THISPC, TRUE);
    g_free(p); g_object_unref(f);
  }
  g_ptr_array_free(all, TRUE);
  ud_call(v->obj, UD_FS, "Unmount", g_variant_new("(@a{sv})", no_opts()), NULL, unmount_done, s);
  return TRUE;
}

/* a drive the user may unmount from the menu: not the system's own mounts */
gboolean xp_vol_user_mount(const XpVol *v) {
  if (!v || !v->mount) return FALSE;
  return g_str_has_prefix(v->mount, "/mnt/") || g_str_has_prefix(v->mount, "/media/") ||
         g_str_has_prefix(v->mount, "/run/media/");
}

/* the drive's own name for a mount point Xplora lists (fstab mounts in /mnt) */
const char *xp_vol_label_for_dev(const char *dev) {
  XpVol *v = xp_vol_find(dev);
  return v ? v->label : NULL;
}

/* test dump: dev,label,fstype,mount,boot;... */
void xp_vols_dump(GString *s) {
  char *st = g_strndup(last_status && *last_status ? last_status : "-", 200);
  g_strdelimit(st, " ,;", '_');
  g_string_append_printf(s, " mstat=%s udisks=%d vols=", st, ud_ok);
  g_free(st);
  for (guint i = 0; vols && i < vols->len; i++) {
    XpVol *v = vols->pdata[i];
    if (!v->listable) continue;
    char *lab = g_strdup(v->label);
    g_strdelimit(lab, " ,;", '_');
    g_string_append_printf(s, "%s,%s,%s,%s,%d;", v->dev, lab, v->fstype ? v->fstype : "-", v->mount ? v->mount : "-", v->boot);
    g_free(lab);
  }
}

/* the drive icon with an orange badge, so "not mounted" is clear at a glance
 * (GTK4 does not draw GEmblemedIcon, so it is a real overlay) */
GtkWidget *xp_unmounted_icon(gboolean removable, int size) {
  const char *names[] = {removable ? "drive-removable-media" : "drive-harddisk", "drive-harddisk", NULL};
  GIcon *ic = g_themed_icon_new_from_names((char **)names, -1);
  GtkWidget *img = gtk_image_new_from_gicon(ic);
  g_object_unref(ic);
  gtk_image_set_pixel_size(GTK_IMAGE(img), size);
  gtk_widget_add_css_class(img, "xp-unmounted-icon");
  GtkWidget *ov = gtk_overlay_new();
  gtk_overlay_set_child(GTK_OVERLAY(ov), img);
  GtkWidget *emb = gtk_image_new_from_icon_name("xp-unmounted");
  gtk_image_set_pixel_size(GTK_IMAGE(emb), MAX(9, size * 9 / 20));
  gtk_widget_set_halign(emb, GTK_ALIGN_END);
  gtk_widget_set_valign(emb, GTK_ALIGN_END);
  gtk_widget_set_can_target(emb, FALSE);
  gtk_overlay_add_overlay(GTK_OVERLAY(ov), emb);
  gtk_widget_set_valign(ov, GTK_ALIGN_CENTER);
  return ov;
}
