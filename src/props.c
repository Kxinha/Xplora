/* Properties: General, Permissions, Linux details (nothing hidden), Hashes. */
#define _GNU_SOURCE
#include "xplora.h"
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <grp.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/ioctl.h>
#include <sys/xattr.h>
#include <linux/fs.h>

typedef struct {
  gint ref;
  GCancellable *cancel;
  guint64 bytes, disk, files, dirs, denied;
  gboolean done;
} Count;

typedef struct {
  XpWindow *w;
  GtkWidget *win, *name, *size_l, *disk_l, *contains_l, *ro, *hid;
  GtkWidget *perm[9], *special[3], *octal, *recursive, *group_dd, *perm_str;
  GList *files;
  GFile *f;              /* single file or NULL */
  struct stat st; gboolean have_st;
  Count *count;
  guint count_src;
  gboolean updating;
  GCancellable *hash_cancel;
  GtkWidget *hash_l[4], *hash_cmp;
  GPtrArray *groups;     /* gid as GUINT_TO_POINTER */
  int ro_init;           /* Read-only when the window opened: 0 off, 1 on, 2 mixed (several items) */
  gboolean any_dir;      /* a folder is among the items */
  gboolean gone;         /* the window closed, its widgets with it */
  GtkWidget *comp_l, *comp_btn;   /* file system compression */
  GCancellable *fsc_cancel;
  gboolean disk_exact;   /* Size on disk came from the btrfs helper, the count must not overwrite it */
  GtkWidget *free_l, *free_bar;   /* free space of the drive the items are on */
  GCancellable *free_cancel;
} Props;

/* ------------------------------------------------------------ helpers */
static GtkWidget *kv_grid(void) {
  GtkWidget *g = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(g), 6);
  gtk_grid_set_column_spacing(GTK_GRID(g), 16);
  gtk_widget_set_margin_start(g, 16); gtk_widget_set_margin_end(g, 16);
  gtk_widget_set_margin_top(g, 14); gtk_widget_set_margin_bottom(g, 14);
  return g;
}

static GtkWidget *kv(GtkWidget *g, int *r, const char *k, const char *v) {
  GtkWidget *a = gtk_label_new(k);
  gtk_widget_add_css_class(a, "xp-kv-key");
  gtk_label_set_xalign(GTK_LABEL(a), 0);
  gtk_label_set_yalign(GTK_LABEL(a), 0);
  GtkWidget *b = gtk_label_new(v ? v : "");
  gtk_label_set_xalign(GTK_LABEL(b), 0);
  gtk_label_set_selectable(GTK_LABEL(b), TRUE);
  gtk_label_set_wrap(GTK_LABEL(b), TRUE);
  gtk_label_set_wrap_mode(GTK_LABEL(b), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_max_width_chars(GTK_LABEL(b), 52);
  gtk_widget_set_hexpand(b, TRUE);
  gtk_grid_attach(GTK_GRID(g), a, 0, *r, 1, 1);
  gtk_grid_attach(GTK_GRID(g), b, 1, *r, 1, 1);
  (*r)++;
  return b;
}

static void kv_take(GtkWidget *g, int *r, const char *k, char *v) { kv(g, r, k, v); g_free(v); }

static void sep(GtkWidget *g, int *r) {
  GtkWidget *s = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
  gtk_widget_set_margin_top(s, 4); gtk_widget_set_margin_bottom(s, 4);
  gtk_grid_attach(GTK_GRID(g), s, 0, (*r)++, 2, 1);
}

static GtkWidget *scrolled(GtkWidget *child) {
  GtkWidget *s = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(s), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(s), child);
  gtk_widget_set_vexpand(s, TRUE);
  return s;
}

static char *time_ns(const struct timespec *ts) {
  if (!ts->tv_sec && !ts->tv_nsec) return g_strdup("unknown");
  GDateTime *d = g_date_time_new_from_unix_local(ts->tv_sec);
  if (!d) return g_strdup("unknown");
  char *a = g_date_time_format(d, "%A, %x %H:%M:%S");
  char *r = g_strdup_printf("%s.%09ld", a, ts->tv_nsec);
  g_free(a); g_date_time_unref(d);
  return r;
}

static char *size_line(guint64 b) {
  if (b < 1024) return g_strdup_printf("%" G_GUINT64_FORMAT " bytes", b);
  char *h = xp_format_size(b);
  char *r = g_strdup_printf("%s (%'" G_GUINT64_FORMAT " bytes)", h, b);
  g_free(h);
  return r;
}

/* ------------------------------------------------------------ folder size */
static void count_unref(Count *c) {
  if (!g_atomic_int_dec_and_test(&c->ref)) return;
  g_object_unref(c->cancel);
  g_free(c);
}

static void count_dir(Count *c, int dfd, GHashTable *seen) {
  DIR *d = fdopendir(dfd);
  if (!d) { close(dfd); return; }
  struct dirent *e;
  while ((e = readdir(d)) && !g_cancellable_is_cancelled(c->cancel)) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    struct stat st;
    if (fstatat(dfd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      __atomic_add_fetch(&c->dirs, 1, __ATOMIC_RELAXED);
      __atomic_add_fetch(&c->disk, (guint64)st.st_blocks * 512, __ATOMIC_RELAXED);
      int cfd = openat(dfd, e->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
      if (cfd >= 0) count_dir(c, cfd, seen);
      else __atomic_add_fetch(&c->denied, 1, __ATOMIC_RELAXED);
    } else {
      __atomic_add_fetch(&c->files, 1, __ATOMIC_RELAXED);
      if (st.st_nlink > 1) {
        /* hard links counted once, like du */
        guint64 *key = g_new(guint64, 1);
        *key = ((guint64)st.st_dev << 40) ^ st.st_ino;
        if (!g_hash_table_add(seen, key)) continue;
      }
      __atomic_add_fetch(&c->bytes, (guint64)st.st_size, __ATOMIC_RELAXED);
      __atomic_add_fetch(&c->disk, (guint64)st.st_blocks * 512, __ATOMIC_RELAXED);
    }
  }
  closedir(d);
}

typedef struct { Count *c; GPtrArray *paths; } CountArgs;

static gpointer count_thread(gpointer data) {
  CountArgs *a = data;
  Count *c = a->c;
  GHashTable *seen = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
  for (guint i = 0; i < a->paths->len && !g_cancellable_is_cancelled(c->cancel); i++) {
    const char *p = a->paths->pdata[i];
    struct stat st;
    if (lstat(p, &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      __atomic_add_fetch(&c->dirs, 1, __ATOMIC_RELAXED);
      int fd = open(p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
      if (fd >= 0) count_dir(c, fd, seen);
    } else {
      __atomic_add_fetch(&c->files, 1, __ATOMIC_RELAXED);
      __atomic_add_fetch(&c->bytes, (guint64)st.st_size, __ATOMIC_RELAXED);
      __atomic_add_fetch(&c->disk, (guint64)st.st_blocks * 512, __ATOMIC_RELAXED);
    }
  }
  g_hash_table_destroy(seen);
  g_atomic_int_set(&c->done, TRUE);
  g_ptr_array_unref(a->paths);
  count_unref(c);
  g_free(a);
  return NULL;
}

static gboolean count_tick(gpointer d) {
  Props *p = d;
  Count *c = p->count;
  gboolean done = g_atomic_int_get(&c->done);
  char *s = size_line(c->bytes), *k = size_line(c->disk);
  gtk_label_set_text(GTK_LABEL(p->size_l), s);
  if (!p->disk_exact) gtk_label_set_text(GTK_LABEL(p->disk_l), k);
  if (p->contains_l) {
    char *t = g_strdup_printf("%'" G_GUINT64_FORMAT " files, %'" G_GUINT64_FORMAT " folders%s%s", c->files,
                              c->dirs ? c->dirs - (p->f ? 1 : 0) : 0, c->denied ? ", some not readable" : "",
                              done ? "" : " (counting)");
    gtk_label_set_text(GTK_LABEL(p->contains_l), t);
    g_free(t);
  }
  g_free(s); g_free(k);
  if (done) p->count_src = 0;
  return done ? G_SOURCE_REMOVE : G_SOURCE_CONTINUE;
}

static void start_count(Props *p) {
  p->count = g_new0(Count, 1);
  p->count->ref = 2;
  p->count->cancel = g_cancellable_new();
  if (p->f && p->have_st && !S_ISDIR(p->st.st_mode)) {   /* one file: already known */
    p->count->ref = 1;
    p->count->files = 1;
    p->count->bytes = (guint64)p->st.st_size;
    p->count->disk = (guint64)p->st.st_blocks * 512;
    p->count->done = TRUE;
    count_tick(p);
    return;
  }
  CountArgs *a = g_new0(CountArgs, 1);
  a->c = p->count;
  a->paths = g_ptr_array_new_with_free_func(g_free);
  for (GList *l = p->files; l; l = l->next) {
    char *path = g_file_get_path(l->data);
    if (path) g_ptr_array_add(a->paths, path);
  }
  g_thread_unref(g_thread_new("xp-count", count_thread, a));
  p->count_src = g_timeout_add(150, count_tick, p);
}

/* ------------------------------------------------------------ file system compression */
typedef struct { Props *p; GCancellable *c; } FscCall;

static void fsc_done(GObject *o, GAsyncResult *r, gpointer d) {
  FscCall *fc = d;
  XpFsComp *c = xp_fscomp_measure_finish(r);
  if (!g_cancellable_is_cancelled(fc->c) && c) {
    Props *p = fc->p;
    char *t = xp_fscomp_describe(c);
    if (c->err) { char *x = g_strdup_printf("%s\n%s", t ? t : "", c->err); g_free(t); t = x; }
    gtk_label_set_text(GTK_LABEL(p->comp_l), t ? t : "");
    g_free(t);
    char *hp = xp_fscomp_helper_path();
    gtk_widget_set_visible(p->comp_btn, c->kind == XP_FSC_BTRFS && !c->exact && (c->server ? c->need_ask : hp != NULL));
    if (c->server && c->need_ask)
      gtk_widget_set_tooltip_text(p->comp_btn, "btrfs tells compressed sizes to root only. This asks the server over SSH with "
                                               "sudo -n, so it works when your user may run xplora-fscomp or compsize without a password.");
    g_free(hp);
    if (c->kind == XP_FSC_BTRFS && c->exact) {
      p->disk_exact = TRUE;
      char *k = size_line(c->disk), *v = g_strdup_printf("%s, after btrfs compression", k);
      gtk_label_set_text(GTK_LABEL(p->disk_l), v);
      g_free(k); g_free(v);
    }
  }
  xp_fscomp_free(c);
  g_object_unref(fc->c);
  g_free(fc);
}

static void start_fscomp(Props *p, gboolean ask) {
  if (p->fsc_cancel) { g_cancellable_cancel(p->fsc_cancel); g_object_unref(p->fsc_cancel); }
  p->fsc_cancel = g_cancellable_new();
  GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
  for (GList *l = p->files; l; l = l->next) {
    char *path = g_file_get_path(l->data);
    if (!path) path = g_file_get_uri(l->data);   /* sftp:// without the gvfs FUSE path */
    if (path) g_ptr_array_add(paths, path);
  }
  FscCall *fc = g_new0(FscCall, 1);
  fc->p = p; fc->c = g_object_ref(p->fsc_cancel);
  xp_fscomp_measure_async(paths, ask, p->fsc_cancel, fsc_done, fc);
  g_ptr_array_unref(paths);
}

static void fsc_ask(GtkButton *b, Props *p) {
  gtk_widget_set_visible(p->comp_btn, FALSE);
  gtk_label_set_text(GTK_LABEL(p->comp_l), "Measuring...");
  start_fscomp(p, TRUE);
}

/* ------------------------------------------------------------ free space
 * Like Nautilus for folders and Windows for drives: how much room is left where
 * the items are. Works on anything GIO or the kernel can answer for: local
 * drives, /mnt, USB sticks, tmpfs and other virtual file systems, smb, sftp,
 * WebDAV, NFS. Asked in a thread so a slow server never holds the window. */
typedef struct { guint64 free, size, used; char *type; gboolean known; } FreeInfo;

static void free_info_free(FreeInfo *fi) { g_free(fi->type); g_free(fi); }

static void free_thread(GTask *t, gpointer so, gpointer d, GCancellable *can) {
  GFile *f = d;
  FreeInfo *fi = g_new0(FreeInfo, 1);
  GFileInfo *i = g_file_query_filesystem_info(f, G_FILE_ATTRIBUTE_FILESYSTEM_FREE "," G_FILE_ATTRIBUTE_FILESYSTEM_SIZE ","
                                              G_FILE_ATTRIBUTE_FILESYSTEM_USED "," G_FILE_ATTRIBUTE_FILESYSTEM_TYPE, can, NULL);
  if (i) {
    if (g_file_info_has_attribute(i, G_FILE_ATTRIBUTE_FILESYSTEM_FREE)) {
      fi->free = g_file_info_get_attribute_uint64(i, G_FILE_ATTRIBUTE_FILESYSTEM_FREE);
      fi->known = TRUE;
    }
    if (g_file_info_has_attribute(i, G_FILE_ATTRIBUTE_FILESYSTEM_SIZE))
      fi->size = g_file_info_get_attribute_uint64(i, G_FILE_ATTRIBUTE_FILESYSTEM_SIZE);
    if (g_file_info_has_attribute(i, G_FILE_ATTRIBUTE_FILESYSTEM_USED))
      fi->used = g_file_info_get_attribute_uint64(i, G_FILE_ATTRIBUTE_FILESYSTEM_USED);
    const char *ty = g_file_info_get_attribute_string(i, G_FILE_ATTRIBUTE_FILESYSTEM_TYPE);
    if (ty && *ty) fi->type = g_strdup(ty);
    g_object_unref(i);
  }
  /* a remote folder seen through its local path (gvfs FUSE) or a backend that
   * left it out: the kernel may still know */
  char *path = fi->known ? NULL : g_file_get_path(f);
  struct statvfs sv;
  if (path && statvfs(path, &sv) == 0 && sv.f_blocks) {
    fi->free = (guint64)sv.f_bavail * sv.f_frsize;
    fi->size = (guint64)sv.f_blocks * sv.f_frsize;
    fi->used = (guint64)(sv.f_blocks - sv.f_bfree) * sv.f_frsize;
    fi->known = TRUE;
  }
  g_free(path);
  if (fi->size && !fi->used && fi->size >= fi->free) fi->used = fi->size - fi->free;
  g_task_return_pointer(t, fi, (GDestroyNotify)free_info_free);
}

/* "120 GB free of 500 GB, 76% used (ext4)" */
static char *free_text(const FreeInfo *fi) {
  if (!fi->known) return g_strdup("Not told by this place (FTP and some servers never say)");
  char *fr = xp_format_size(fi->free), *r;
  if (fi->size) {
    char *to = xp_format_size(fi->size);
    guint64 used = fi->used ? fi->used : fi->size - MIN(fi->free, fi->size);
    int pct = (int)(100.0 * used / fi->size + 0.5);
    r = g_strdup_printf("%s free of %s, %d%% used%s%s%s", fr, to, pct, fi->type ? " (" : "", fi->type ? fi->type : "", fi->type ? ")" : "");
    g_free(to);
  } else r = g_strdup_printf("%s free%s%s%s", fr, fi->type ? " (" : "", fi->type ? fi->type : "", fi->type ? ")" : "");
  g_free(fr);
  return r;
}

static void free_done(GObject *o, GAsyncResult *r, gpointer d) {
  GtkWidget *win = d;   /* our reference keeps the window alive */
  FreeInfo *fi = g_task_propagate_pointer(G_TASK(r), NULL);
  Props *p = g_object_get_data(G_OBJECT(win), "props");
  if (fi && p && !p->gone && p->free_l) {
    char *t = free_text(fi);
    gtk_label_set_text(GTK_LABEL(p->free_l), t);
    g_free(t);
    if (fi->known && fi->size) {
      guint64 used = fi->used ? fi->used : fi->size - MIN(fi->free, fi->size);
      double v = CLAMP((double)used / fi->size, 0.0, 1.0);
      gtk_level_bar_set_value(GTK_LEVEL_BAR(p->free_bar), v);
      if (v > 0.9) gtk_widget_add_css_class(p->free_bar, "full");
      gtk_widget_set_visible(p->free_bar, TRUE);
    }
  }
  if (fi) free_info_free(fi);
  g_object_unref(win);
}

/* the folder itself, or the folder the items are in */
static void start_free(Props *p) {
  GFile *f = p->files->data;
  GFile *where = g_file_query_file_type(f, G_FILE_QUERY_INFO_NONE, NULL) == G_FILE_TYPE_DIRECTORY && p->f ? g_object_ref(f) : g_file_get_parent(f);
  if (!where) where = g_object_ref(f);
  p->free_cancel = g_cancellable_new();
  GTask *t = g_task_new(NULL, p->free_cancel, free_done, g_object_ref(p->win));
  g_task_set_task_data(t, where, g_object_unref);
  g_task_run_in_thread(t, free_thread);
  g_object_unref(t);
}

/* ------------------------------------------------------------ read-only
 * Windows' Read-only attribute, done the Linux way: on means nobody may write
 * (chmod a-w, 644 becomes 444, 755 becomes 555); off gives write back to the
 * owner, and to the group and everyone else that can read it where the umask
 * would have allowed it for a new file (u+w, 444 becomes 644 with umask 022).
 * Only the owner or root may change it, and root ignores it. */
static guint32 ro_mode(guint32 mode, gboolean ro) {
  if (ro) return mode & ~0222;
  guint32 um = xp_initial_umask(), add = S_IWUSR;
  if ((mode & S_IRGRP) && !(um & S_IWGRP)) add |= S_IWGRP;
  if ((mode & S_IROTH) && !(um & S_IWOTH)) add |= S_IWOTH;
  return mode | add;
}

static void ro_set(const char *path, const struct stat *st, gboolean ro, GString *err) {
  guint32 m = ro_mode(st->st_mode & 07777, ro);
  if (m != (st->st_mode & 07777) && chmod(path, m) != 0 && err->len < 2000)
    g_string_append_printf(err, "%s: %s\n", path, g_strerror(errno));
}

/* everything inside a folder, not the folder itself; links are left alone */
static void ro_inside(const char *dir, gboolean ro, GString *err) {
  GDir *d = g_dir_open(dir, 0, NULL);
  if (!d) return;
  const char *n;
  while ((n = g_dir_read_name(d))) {
    char *c = g_build_filename(dir, n, NULL);
    struct stat st;
    if (lstat(c, &st) == 0 && !S_ISLNK(st.st_mode)) {
      ro_set(c, &st, ro, err);
      if (S_ISDIR(st.st_mode)) ro_inside(c, ro, err);
    }
    g_free(c);
  }
  g_dir_close(d);
}

/* -1 when the box was not changed (or is still mixed), else the wanted state */
static int ro_wanted(Props *p) {
  if (!p->ro || gtk_check_button_get_inconsistent(GTK_CHECK_BUTTON(p->ro))) return -1;
  int want = gtk_check_button_get_active(GTK_CHECK_BUTTON(p->ro));
  return want == p->ro_init ? -1 : want;
}

static guint32 mode_from_ui(Props *p);
static void sync_ro(Props *p) {
  if (p->perm_str) {
    char *ps = xp_perm_string((p->st.st_mode & ~07777) | mode_from_ui(p));
    gtk_label_set_text(GTK_LABEL(p->perm_str), ps);
    g_free(ps);
  }
  if (!p->ro || !p->perm[1]) return;
  gboolean u = p->updating;
  p->updating = TRUE;
  gtk_check_button_set_active(GTK_CHECK_BUTTON(p->ro), !gtk_check_button_get_active(GTK_CHECK_BUTTON(p->perm[1])));
  p->updating = u;
}

/* ------------------------------------------------------------ tests */
static Props *test_props;   /* the last Properties window still open */

/* "comp text|size on disk text" of the last Properties window, for XPDUMP */
char *xp_props_test_text(void) {
  if (!test_props) return NULL;
  return g_strdup_printf("%s|%s|%d", test_props->comp_l ? gtk_label_get_text(GTK_LABEL(test_props->comp_l)) : "-",
                         gtk_label_get_text(GTK_LABEL(test_props->disk_l)),
                         test_props->comp_btn && gtk_widget_get_visible(test_props->comp_btn));
}

/* the Free space line of the last Properties window */
char *xp_props_test_free(void) {
  if (!test_props || !test_props->free_l) return NULL;
  return g_strdup_printf("%s|%d", gtk_label_get_text(GTK_LABEL(test_props->free_l)), gtk_widget_get_visible(test_props->free_bar));
}

void xp_props_test_ask(void) { if (test_props && test_props->comp_btn) fsc_ask(NULL, test_props); }

/* ------------------------------------------------------------ apply */
static void props_free(Props *p) {
  if (test_props == p) test_props = NULL;
  if (p->fsc_cancel) { g_cancellable_cancel(p->fsc_cancel); g_object_unref(p->fsc_cancel); }
  if (p->free_cancel) { g_cancellable_cancel(p->free_cancel); g_object_unref(p->free_cancel); }
  if (p->count_src) g_source_remove(p->count_src);
  if (p->count) { g_cancellable_cancel(p->count->cancel); count_unref(p->count); }
  if (p->hash_cancel) { g_cancellable_cancel(p->hash_cancel); g_object_unref(p->hash_cancel); }
  g_list_free_full(p->files, g_object_unref);
  if (p->groups) g_ptr_array_unref(p->groups);
  g_free(p);
}

static guint32 mode_from_ui(Props *p) {
  static const guint32 bits[9] = {S_IRUSR, S_IWUSR, S_IXUSR, S_IRGRP, S_IWGRP, S_IXGRP, S_IROTH, S_IWOTH, S_IXOTH};
  static const guint32 sp[3] = {S_ISUID, S_ISGID, S_ISVTX};
  guint32 m = 0;
  for (int i = 0; i < 9; i++) if (gtk_check_button_get_active(GTK_CHECK_BUTTON(p->perm[i]))) m |= bits[i];
  for (int i = 0; i < 3; i++) if (gtk_check_button_get_active(GTK_CHECK_BUTTON(p->special[i]))) m |= sp[i];
  return m;
}

static void perm_toggled(GtkCheckButton *b, Props *p) {
  if (p->updating) return;
  p->updating = TRUE;
  char *o = g_strdup_printf("%04o", mode_from_ui(p));
  gtk_editable_set_text(GTK_EDITABLE(p->octal), o);
  g_free(o);
  sync_ro(p);
  p->updating = FALSE;
}

static void octal_changed(GtkEditable *e, Props *p) {
  if (p->updating) return;
  const char *t = gtk_editable_get_text(e);
  char *end;
  guint32 m = strtoul(t, &end, 8);
  if (*end || !*t || m > 07777) return;
  static const guint32 bits[9] = {S_IRUSR, S_IWUSR, S_IXUSR, S_IRGRP, S_IWGRP, S_IXGRP, S_IROTH, S_IWOTH, S_IXOTH};
  static const guint32 sp[3] = {S_ISUID, S_ISGID, S_ISVTX};
  p->updating = TRUE;
  for (int i = 0; i < 9; i++) gtk_check_button_set_active(GTK_CHECK_BUTTON(p->perm[i]), (m & bits[i]) != 0);
  for (int i = 0; i < 3; i++) gtk_check_button_set_active(GTK_CHECK_BUTTON(p->special[i]), (m & sp[i]) != 0);
  sync_ro(p);
  p->updating = FALSE;
}

static void chmod_rec(const char *path, guint32 mode, GString *err) {
  struct stat st;
  if (lstat(path, &st) != 0 || S_ISLNK(st.st_mode)) return;
  /* folders keep their x bits so they stay openable; files only keep x if they had it */
  guint32 m = S_ISDIR(st.st_mode) ? mode : (st.st_mode & 0111 ? mode : mode & ~0111);
  /* a folder about to lose read or open goes last, or we would lock ourselves out of it */
  gboolean last = S_ISDIR(st.st_mode) && (m & 0500) != 0500;
  gboolean bad = !last && chmod(path, m) != 0;
  int eno = errno;
  GDir *d = S_ISDIR(st.st_mode) ? g_dir_open(path, 0, NULL) : NULL;
  if (d) {
    const char *n;
    while ((n = g_dir_read_name(d))) { char *c = g_build_filename(path, n, NULL); chmod_rec(c, mode, err); g_free(c); }
    g_dir_close(d);
  }
  if (last && chmod(path, m) != 0) { bad = TRUE; eno = errno; }
  if (bad && err->len < 2000) g_string_append_printf(err, "%s: %s\n", path, g_strerror(eno));
}

/* deep: a folder's Read-only change also goes to everything inside it */
static void props_gone(GtkWidget *w, Props *p) {
  p->gone = TRUE;
  if (p->fsc_cancel) g_cancellable_cancel(p->fsc_cancel);
  if (p->count_src) { g_source_remove(p->count_src); p->count_src = 0; }
  if (p->hash_cancel) g_cancellable_cancel(p->hash_cancel);
}

static void apply_do(Props *p, int want, gboolean deep) {
  GString *err = g_string_new(NULL);
  if (!p->f && want >= 0) {
    for (GList *l = p->files; l; l = l->next) {
      char *path = g_file_get_path(l->data);
      struct stat st;
      if (path && lstat(path, &st) == 0 && !S_ISLNK(st.st_mode)) {
        ro_set(path, &st, want, err);
        if (deep && S_ISDIR(st.st_mode)) ro_inside(path, want, err);
      }
      g_free(path);
    }
    p->ro_init = want;
  }
  if (p->f && p->have_st && !S_ISLNK(p->st.st_mode)) {
    char *path = g_file_get_path(p->f);
    guint32 m = mode_from_ui(p);
    if (path && m != (p->st.st_mode & 07777)) {
      if (p->recursive && gtk_check_button_get_active(GTK_CHECK_BUTTON(p->recursive))) chmod_rec(path, m, err);
      else if (chmod(path, m) != 0) g_string_append_printf(err, "Permissions: %s\n", g_strerror(errno));
      struct stat now;
      if (lstat(path, &now) == 0) p->st.st_mode = now.st_mode;
    }
    if (path && deep && want >= 0 && S_ISDIR(p->st.st_mode)) ro_inside(path, want, err);
    if (want >= 0) p->ro_init = !(p->st.st_mode & S_IWUSR);
    if (path && p->group_dd && p->groups) {
      guint sel = gtk_drop_down_get_selected(GTK_DROP_DOWN(p->group_dd));
      if (sel < p->groups->len) {
        gid_t g = GPOINTER_TO_UINT(p->groups->pdata[sel]);
        if (g != p->st.st_gid) {
          if (lchown(path, -1, g) != 0) g_string_append_printf(err, "Group: %s\n", g_strerror(errno));
          else p->st.st_gid = g;
        }
      }
    }
    g_free(path);
    /* name last, it changes the file */
    char *old = g_file_get_basename(p->f);
    const char *nn = gtk_editable_get_text(GTK_EDITABLE(p->name));
    char *shown = g_filename_display_name(old);
    if (*nn && strcmp(nn, shown)) {
      xp_ops_rename(p->w, p->f, nn);
      GFile *par = g_file_get_parent(p->f);
      GFile *nf = par ? g_file_get_child(par, nn) : NULL;
      /* the list owns the file; keep the old one when the name was refused */
      if (nf && g_file_query_exists(nf, NULL)) { g_object_unref(p->files->data); p->files->data = p->f = nf; }
      else g_clear_object(&nf);
      g_clear_object(&par);
    }
    g_free(shown); g_free(old);
  }
  if (err->len) {
    GtkAlertDialog *ad = gtk_alert_dialog_new("Some changes could not be applied");
    gtk_alert_dialog_set_detail(ad, err->str);
    gtk_alert_dialog_show(ad, GTK_WINDOW(p->win));
    g_object_unref(ad);
  }
  g_string_free(err, TRUE);
  for (GList *l = xp_windows(); l; l = l->next) if (((XpWindow *)l->data)->cur) xp_tab_refresh_items(((XpWindow *)l->data)->cur);
}

typedef struct { GtkWidget *win; int want; gboolean close; } RoAsk;

static void ro_scope_chosen(GObject *o, GAsyncResult *r, gpointer u) {
  RoAsk *a = u;
  int c = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(o), r, NULL);
  Props *p = g_object_get_data(G_OBJECT(a->win), "props");
  if (p && !p->gone && (c == 1 || c == 2)) {
    apply_do(p, a->want, c == 2);
    if (a->close) gtk_window_destroy(GTK_WINDOW(a->win));
  }
  g_object_unref(a->win);
  g_free(a);
}

/* like Windows, a folder's Read-only change asks whether it is for the folder
 * alone or for what is inside too; on Linux the two really differ */
static void apply_start(Props *p, gboolean close) {
  int want = ro_wanted(p);
  if (want < 0 || !p->any_dir) {
    apply_do(p, want, FALSE);
    if (close) gtk_window_destroy(GTK_WINDOW(p->win));
    return;
  }
  GtkAlertDialog *ad = gtk_alert_dialog_new(want ? "Make the folder read-only?" : "Turn off Read-only for the folder?");
  gtk_alert_dialog_set_detail(ad, want
    ? "This folder only: nothing can be added, renamed or deleted in it, but the files in it can still be edited.\n\n"
      "This folder, subfolders and files: nothing in it can be edited, added, renamed or deleted until Read-only is turned off the same way."
    : "This folder only: items can be added, renamed and deleted in it again.\n\n"
      "This folder, subfolders and files: everything in it can be edited again too.");
  const char *btn[] = {"Cancel", "This folder only", "This folder, subfolders and files", NULL};
  gtk_alert_dialog_set_buttons(ad, btn);
  gtk_alert_dialog_set_cancel_button(ad, 0);
  gtk_alert_dialog_set_default_button(ad, 2);
  RoAsk *a = g_new0(RoAsk, 1);
  a->win = g_object_ref(p->win); a->want = want; a->close = close;
  gtk_alert_dialog_choose(ad, GTK_WINDOW(p->win), NULL, ro_scope_chosen, a);
  g_object_unref(ad);
}

static void apply(GtkButton *b, Props *p) { apply_start(p, FALSE); }
static void ok_clicked(GtkButton *b, Props *p) { apply_start(p, TRUE); }
static void cancel_clicked(GtkButton *b, Props *p) { gtk_window_destroy(GTK_WINDOW(p->win)); }

static void ro_toggled(GtkCheckButton *b, Props *p) {
  gtk_check_button_set_inconsistent(b, FALSE);
  if (p->updating || !p->perm[1]) return;
  /* mirror it in the Permissions tab, which is what OK applies */
  gboolean ro = gtk_check_button_get_active(b);
  guint32 m = ro_mode(mode_from_ui(p), ro);
  static const int w[3] = {1, 4, 7};
  static const guint32 bits[3] = {S_IWUSR, S_IWGRP, S_IWOTH};
  for (int k = 0; k < 3; k++) gtk_check_button_set_active(GTK_CHECK_BUTTON(p->perm[w[k]]), (m & bits[k]) != 0);
}

static void ro_tooltip(GtkWidget *ro) {
  gtk_widget_set_tooltip_text(ro, "On: nobody can edit the content (chmod a-w, 644 becomes 444).\n"
    "Off: the owner can edit again (u+w).\n"
    "Linux rules: only the owner or an administrator can change this, the file can still be "
    "renamed or deleted if its folder allows it, and administrators (root) ignore it.");
}

static void hidden_toggled(GtkCheckButton *b, Props *p) {
  /* Linux hides names that start with a dot; this just edits the name */
  const char *n = gtk_editable_get_text(GTK_EDITABLE(p->name));
  gboolean h = gtk_check_button_get_active(b);
  if (h && n[0] != '.') { char *nn = g_strconcat(".", n, NULL); gtk_editable_set_text(GTK_EDITABLE(p->name), nn); g_free(nn); }
  else if (!h && n[0] == '.') { char *nn = g_strdup(n + 1); gtk_editable_set_text(GTK_EDITABLE(p->name), nn); g_free(nn); }
}

/* ------------------------------------------------------------ open with */
static void set_default_app(GtkButton *b, Props *p) {
  GAppInfo *ai = g_object_get_data(G_OBJECT(b), "app");
  const char *ct = g_object_get_data(G_OBJECT(b), "ct");
  GError *e = NULL;
  if (!g_app_info_set_as_default_for_type(ai, ct, &e)) { xp_toast(p->w, "%s", e->message); g_error_free(e); }
  else {
    GtkWidget *mb = g_object_get_data(G_OBJECT(b), "mb");
    gtk_menu_button_set_label(GTK_MENU_BUTTON(mb), g_app_info_get_display_name(ai));
    gtk_menu_button_popdown(GTK_MENU_BUTTON(mb));
  }
}

static GtkWidget *open_with_button(Props *p, const char *ct) {
  GAppInfo *def = g_app_info_get_default_for_type(ct, FALSE);
  GtkWidget *mb = gtk_menu_button_new();
  gtk_menu_button_set_label(GTK_MENU_BUTTON(mb), def ? g_app_info_get_display_name(def) : "Choose an app");
  GtkWidget *pop = gtk_popover_new();
  GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  GList *apps = g_app_info_get_all_for_type(ct);
  if (!apps) apps = g_app_info_get_recommended_for_type("text/plain");
  for (GList *l = apps; l; l = l->next) {
    GtkWidget *b = gtk_button_new();
    GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GIcon *ic = g_app_info_get_icon(l->data);
    gtk_box_append(GTK_BOX(h), ic ? gtk_image_new_from_gicon(ic) : gtk_image_new_from_icon_name("application-x-executable"));
    gtk_box_append(GTK_BOX(h), gtk_label_new(g_app_info_get_display_name(l->data)));
    gtk_button_set_child(GTK_BUTTON(b), h);
    gtk_widget_add_css_class(b, "flat");
    g_object_set_data_full(G_OBJECT(b), "app", g_object_ref(l->data), g_object_unref);
    g_object_set_data_full(G_OBJECT(b), "ct", g_strdup(ct), g_free);
    g_object_set_data(G_OBJECT(b), "mb", mb);
    g_signal_connect(b, "clicked", G_CALLBACK(set_default_app), p);
    gtk_box_append(GTK_BOX(v), b);
  }
  g_list_free_full(apps, g_object_unref);
  gtk_popover_set_child(GTK_POPOVER(pop), scrolled(v));
  gtk_widget_set_size_request(pop, 280, 300);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(mb), pop);
  if (def) g_object_unref(def);
  return mb;
}

/* ------------------------------------------------------------ general tab */
static void open_target(GtkButton *b, Props *p) {
  const char *t = g_object_get_data(G_OBJECT(b), "target");
  GFile *f = g_file_new_for_path(t);
  GFile *par = g_file_get_parent(f);
  if (par) {
    char *u = g_file_get_uri(par), *bn = g_file_get_basename(f);
    char *e = g_uri_escape_string(bn, NULL, FALSE);
    char *loc = g_strdup_printf("%s#select=%s", u, e);
    xp_window_add_tab(p->w, loc, TRUE);
    g_free(u); g_free(bn); g_free(e); g_free(loc);
    g_object_unref(par);
  }
  g_object_unref(f);
}

static GtkWidget *general_tab(Props *p) {
  GtkWidget *g = kv_grid();
  int r = 0;
  GFileInfo *i = p->f ? g_file_query_info(p->f, "standard::*,access::*,time::*", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL) : NULL;
  GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  GtkWidget *img;
  if (i) img = gtk_image_new_from_gicon(g_file_info_get_icon(i));
  else img = gtk_image_new_from_icon_name("edit-copy-symbolic");
  gtk_image_set_pixel_size(GTK_IMAGE(img), 48);
  gtk_box_append(GTK_BOX(h), img);
  p->name = gtk_entry_new();
  gtk_widget_set_hexpand(p->name, TRUE);
  gtk_widget_set_valign(p->name, GTK_ALIGN_CENTER);
  if (p->f) { char *bn = g_file_get_basename(p->f); char *dn = g_filename_display_name(bn); gtk_editable_set_text(GTK_EDITABLE(p->name), dn); g_free(bn); g_free(dn); }
  else {
    char *s = g_strdup_printf("%u items", g_list_length(p->files));
    gtk_editable_set_text(GTK_EDITABLE(p->name), s);
    gtk_editable_set_editable(GTK_EDITABLE(p->name), FALSE);
    g_free(s);
  }
  gtk_box_append(GTK_BOX(h), p->name);
  gtk_grid_attach(GTK_GRID(g), h, 0, r++, 2, 1);
  sep(g, &r);
  if (i) {
    kv(g, &r, "Type of file", xp_type_desc(i));
    const char *ct = g_file_info_get_content_type(i);
    if (g_file_info_get_file_type(i) == G_FILE_TYPE_REGULAR && ct) {
      GtkWidget *a = gtk_label_new("Opens with");
      gtk_widget_add_css_class(a, "xp-kv-key");
      gtk_label_set_xalign(GTK_LABEL(a), 0);
      gtk_grid_attach(GTK_GRID(g), a, 0, r, 1, 1);
      GtkWidget *ow = open_with_button(p, ct);
      gtk_widget_set_halign(ow, GTK_ALIGN_START);
      gtk_grid_attach(GTK_GRID(g), ow, 1, r++, 1, 1);
    }
    sep(g, &r);
    GFile *par = g_file_get_parent(p->f);
    if (par) { kv_take(g, &r, "Location", xp_file_display_path(par)); g_object_unref(par); }
    if (xp_info_is_symlink(i)) {
      const char *t = g_file_info_get_attribute_byte_string(i, G_FILE_ATTRIBUTE_STANDARD_SYMLINK_TARGET);
      kv(g, &r, "Target", t);
      char *path = g_file_get_path(p->f);
      char *real = path ? realpath(path, NULL) : NULL;
      if (real) {
        GtkWidget *b = gtk_button_new_with_label("Open target location");
        g_object_set_data_full(G_OBJECT(b), "target", g_strdup(real), g_free);
        g_signal_connect(b, "clicked", G_CALLBACK(open_target), p);
        gtk_widget_set_halign(b, GTK_ALIGN_START);
        gtk_grid_attach(GTK_GRID(g), b, 1, r++, 1, 1);
        free(real);
      } else kv(g, &r, "", "The target does not exist (broken link).");
      g_free(path);
    }
  } else {
    GFile *par = g_file_get_parent(p->files->data);
    if (par) { kv_take(g, &r, "Location", xp_file_display_path(par)); g_object_unref(par); }
  }
  p->size_l = kv(g, &r, "Size", "Calculating...");
  p->disk_l = kv(g, &r, "Size on disk", "Calculating...");
  gboolean any_dir = FALSE;
  for (GList *l = p->files; l; l = l->next)
    if (g_file_query_file_type(l->data, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) == G_FILE_TYPE_DIRECTORY) any_dir = TRUE;
  if (any_dir || !p->f) p->contains_l = kv(g, &r, "Contains", "Calculating...");
  {
    /* free space of the drive, for folders, drives and several items (like Nautilus) */
    p->free_l = kv(g, &r, any_dir && p->f ? "Free space" : "Free space here", "Checking...");
    p->free_bar = gtk_level_bar_new_for_interval(0, 1);
    gtk_level_bar_remove_offset_value(GTK_LEVEL_BAR(p->free_bar), GTK_LEVEL_BAR_OFFSET_LOW);
    gtk_level_bar_remove_offset_value(GTK_LEVEL_BAR(p->free_bar), GTK_LEVEL_BAR_OFFSET_HIGH);
    gtk_level_bar_remove_offset_value(GTK_LEVEL_BAR(p->free_bar), GTK_LEVEL_BAR_OFFSET_FULL);
    gtk_widget_add_css_class(p->free_bar, "xp-free");
    gtk_widget_set_size_request(p->free_bar, 220, -1);
    gtk_widget_set_halign(p->free_bar, GTK_ALIGN_START);
    gtk_widget_set_visible(p->free_bar, FALSE);
    gtk_grid_attach(GTK_GRID(g), p->free_bar, 1, r++, 1, 1);
  }
  {
    /* btrfs, ZFS, F2FS, bcachefs or NTFS: how much compression saves */
    char *fp = g_file_get_path(p->files->data);
    if (!fp) fp = g_file_get_uri(p->files->data);
    gboolean remote = xp_fscomp_is_remote(fp);   /* SFTP: the server is asked over ssh */
    int kind = remote ? XP_FSC_NONE : xp_fscomp_kind(fp);
    g_free(fp);
    if (kind || remote) {
      p->comp_l = kv(g, &r, "Compression", "Measuring...");
      p->comp_btn = gtk_button_new_with_label("Show the real size on disk");
      gtk_widget_set_tooltip_text(p->comp_btn, "btrfs tells compressed sizes to the administrator only, so this asks for the "
                                               "password. Xplora's helper then only reads what you can read yourself.");
      gtk_widget_set_halign(p->comp_btn, GTK_ALIGN_START);
      gtk_widget_set_visible(p->comp_btn, FALSE);
      g_signal_connect(p->comp_btn, "clicked", G_CALLBACK(fsc_ask), p);
      gtk_grid_attach(GTK_GRID(g), p->comp_btn, 1, r++, 1, 1);
      start_fscomp(p, FALSE);
    }
  }
  sep(g, &r);
  if (p->have_st) {
    struct statx sx;
    char *path = g_file_get_path(p->f);
    if (path && statx(AT_FDCWD, path, AT_SYMLINK_NOFOLLOW, STATX_BTIME, &sx) == 0 && (sx.stx_mask & STATX_BTIME)) {
      struct timespec ts = {sx.stx_btime.tv_sec, sx.stx_btime.tv_nsec};
      kv_take(g, &r, "Created", xp_format_time(ts.tv_sec));
    } else kv(g, &r, "Created", "Not recorded by this file system");
    g_free(path);
    kv_take(g, &r, "Modified", xp_format_time(p->st.st_mtim.tv_sec));
    kv_take(g, &r, "Accessed", xp_format_time(p->st.st_atim.tv_sec));
    sep(g, &r);
    GtkWidget *a = gtk_label_new("Attributes");
    gtk_widget_add_css_class(a, "xp-kv-key");
    gtk_label_set_xalign(GTK_LABEL(a), 0);
    gtk_grid_attach(GTK_GRID(g), a, 0, r, 1, 1);
    GtkWidget *ab = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    p->ro = gtk_check_button_new_with_label("Read-only");
    p->ro_init = !(p->st.st_mode & S_IWUSR);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(p->ro), p->ro_init);
    ro_tooltip(p->ro);
    p->any_dir = S_ISDIR(p->st.st_mode);
    if (S_ISLNK(p->st.st_mode) || (p->st.st_uid != getuid() && getuid() != 0)) gtk_widget_set_sensitive(p->ro, FALSE);
    p->hid = gtk_check_button_new_with_label("Hidden");
    char *bn = g_file_get_basename(p->f);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(p->hid), bn[0] == '.');
    g_free(bn);
    gtk_widget_set_tooltip_text(p->hid, "On Linux a name starting with a dot is hidden. This adds or removes the dot.");
    gtk_box_append(GTK_BOX(ab), p->ro);
    gtk_box_append(GTK_BOX(ab), p->hid);
    gtk_grid_attach(GTK_GRID(g), ab, 1, r++, 1, 1);
  } else if (!p->f) {
    /* several items: one Read-only box, half ticked when they differ */
    int on = 0, off = 0;
    gboolean can = FALSE;
    for (GList *l = p->files; l; l = l->next) {
      char *path = g_file_get_path(l->data);
      struct stat st;
      if (path && lstat(path, &st) == 0 && !S_ISLNK(st.st_mode)) {
        if (st.st_mode & S_IWUSR) off++; else on++;
        if (S_ISDIR(st.st_mode)) p->any_dir = TRUE;
        if (st.st_uid == getuid() || getuid() == 0) can = TRUE;
      }
      g_free(path);
    }
    if (on + off) {
      GtkWidget *a = gtk_label_new("Attributes");
      gtk_widget_add_css_class(a, "xp-kv-key");
      gtk_label_set_xalign(GTK_LABEL(a), 0);
      gtk_grid_attach(GTK_GRID(g), a, 0, r, 1, 1);
      p->ro = gtk_check_button_new_with_label("Read-only");
      p->ro_init = on && off ? 2 : on ? 1 : 0;
      gtk_check_button_set_active(GTK_CHECK_BUTTON(p->ro), p->ro_init == 1);
      gtk_check_button_set_inconsistent(GTK_CHECK_BUTTON(p->ro), p->ro_init == 2);
      ro_tooltip(p->ro);
      gtk_widget_set_sensitive(p->ro, can);
      gtk_widget_set_halign(p->ro, GTK_ALIGN_START);
      gtk_grid_attach(GTK_GRID(g), p->ro, 1, r++, 1, 1);
    }
  }
  if (i) g_object_unref(i);
  return scrolled(g);
}

/* ------------------------------------------------------------ permissions tab */
static char *acl_text(const char *path, const char *attr) {
  char buf[4096];
  ssize_t n = lgetxattr(path, attr, buf, sizeof buf);
  if (n < 4) return NULL;
  GString *s = g_string_new(NULL);
  for (ssize_t o = 4; o + 8 <= n; o += 8) {
    guint16 tag = *(guint16 *)(buf + o), perm = *(guint16 *)(buf + o + 2);
    guint32 id = *(guint32 *)(buf + o + 4);
    char pr[4] = {perm & 4 ? 'r' : '-', perm & 2 ? 'w' : '-', perm & 1 ? 'x' : '-', 0};
    char *who = NULL;
    switch (tag) {
    case 0x01: who = g_strdup("owner"); break;
    case 0x02: { char *u = xp_owner_name(id, FALSE); who = g_strdup_printf("user %s", u); g_free(u); break; }
    case 0x04: who = g_strdup("group"); break;
    case 0x08: { char *u = xp_owner_name(id, TRUE); who = g_strdup_printf("group %s", u); g_free(u); break; }
    case 0x10: who = g_strdup("mask"); break;
    case 0x20: who = g_strdup("others"); break;
    default: who = g_strdup_printf("tag %u", tag);
    }
    g_string_append_printf(s, "%s%s %s", s->len ? "\n" : "", pr, who);
    g_free(who);
  }
  return g_string_free(s, FALSE);
}

static GtkWidget *perms_tab(Props *p) {
  GtkWidget *g = kv_grid();
  int r = 0;
  char *path = g_file_get_path(p->f);
  char *o = xp_owner_name(p->st.st_uid, FALSE);
  kv_take(g, &r, "Owner", g_strdup_printf("%s (uid %u)", o, p->st.st_uid));
  g_free(o);
  /* group: the user may move the file to any group they belong to */
  GtkWidget *a = gtk_label_new("Group");
  gtk_widget_add_css_class(a, "xp-kv-key");
  gtk_label_set_xalign(GTK_LABEL(a), 0);
  gtk_grid_attach(GTK_GRID(g), a, 0, r, 1, 1);
  p->groups = g_ptr_array_new();
  GtkStringList *sl = gtk_string_list_new(NULL);
  gid_t gl[256];
  int ng = getgroups(256, gl);
  gboolean has_cur = FALSE;
  guint cur_idx = 0;
  for (int k = 0; k < ng; k++) if (gl[k] == p->st.st_gid) has_cur = TRUE;
  if (ng < 0) ng = 0;
  if (!has_cur) gl[ng < 256 ? ng++ : 255] = p->st.st_gid;
  for (int k = 0; k < ng; k++) {
    char *gn = xp_owner_name(gl[k], TRUE);
    char *s = g_strdup_printf("%s (gid %u)", gn, gl[k]);
    gtk_string_list_append(sl, s);
    if (gl[k] == p->st.st_gid) cur_idx = p->groups->len;
    g_ptr_array_add(p->groups, GUINT_TO_POINTER(gl[k]));
    g_free(gn); g_free(s);
  }
  p->group_dd = gtk_drop_down_new(G_LIST_MODEL(sl), NULL);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(p->group_dd), cur_idx);
  gtk_widget_set_halign(p->group_dd, GTK_ALIGN_START);
  gboolean mine = p->st.st_uid == getuid() || getuid() == 0;
  gtk_widget_set_sensitive(p->group_dd, mine);
  gtk_grid_attach(GTK_GRID(g), p->group_dd, 1, r++, 1, 1);
  sep(g, &r);

  GtkWidget *pg = gtk_grid_new();
  gtk_grid_set_column_spacing(GTK_GRID(pg), 18);
  gtk_grid_set_row_spacing(GTK_GRID(pg), 6);
  const char *cols[] = {"Read", "Write", S_ISDIR(p->st.st_mode) ? "Open (x)" : "Run (x)"};
  const char *rows[] = {"Owner", "Group", "Everyone else"};
  for (int c = 0; c < 3; c++) {
    GtkWidget *l = gtk_label_new(cols[c]);
    gtk_widget_add_css_class(l, "xp-kv-key");
    gtk_grid_attach(GTK_GRID(pg), l, c + 1, 0, 1, 1);
  }
  static const guint32 bits[9] = {S_IRUSR, S_IWUSR, S_IXUSR, S_IRGRP, S_IWGRP, S_IXGRP, S_IROTH, S_IWOTH, S_IXOTH};
  for (int rr = 0; rr < 3; rr++) {
    GtkWidget *l = gtk_label_new(rows[rr]);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_grid_attach(GTK_GRID(pg), l, 0, rr + 1, 1, 1);
    for (int c = 0; c < 3; c++) {
      GtkWidget *cb = gtk_check_button_new();
      gtk_widget_set_halign(cb, GTK_ALIGN_CENTER);
      gtk_check_button_set_active(GTK_CHECK_BUTTON(cb), (p->st.st_mode & bits[rr * 3 + c]) != 0);
      gtk_widget_set_sensitive(cb, mine);
      g_signal_connect(cb, "toggled", G_CALLBACK(perm_toggled), p);
      gtk_grid_attach(GTK_GRID(pg), cb, c + 1, rr + 1, 1, 1);
      p->perm[rr * 3 + c] = cb;
    }
  }
  gtk_grid_attach(GTK_GRID(g), pg, 0, r++, 2, 1);
  GtkWidget *spb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  const char *spn[] = {"Set user ID", "Set group ID", "Sticky"};
  static const guint32 sp[3] = {S_ISUID, S_ISGID, S_ISVTX};
  const char *tips[] = {"Runs with the owner's rights (setuid)", "Runs with the group's rights, or new items inherit the group (setgid)",
                        "Only owners can delete their items in this folder"};
  for (int k = 0; k < 3; k++) {
    p->special[k] = gtk_check_button_new_with_label(spn[k]);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(p->special[k]), (p->st.st_mode & sp[k]) != 0);
    gtk_widget_set_tooltip_text(p->special[k], tips[k]);
    gtk_widget_set_sensitive(p->special[k], mine);
    g_signal_connect(p->special[k], "toggled", G_CALLBACK(perm_toggled), p);
    gtk_box_append(GTK_BOX(spb), p->special[k]);
  }
  gtk_grid_attach(GTK_GRID(g), spb, 0, r++, 2, 1);
  GtkWidget *ob = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_box_append(GTK_BOX(ob), gtk_label_new("Numeric (chmod)"));
  p->octal = gtk_entry_new();
  gtk_editable_set_width_chars(GTK_EDITABLE(p->octal), 6);
  gtk_widget_add_css_class(p->octal, "xp-mono");
  char *oc = g_strdup_printf("%04o", p->st.st_mode & 07777);
  gtk_editable_set_text(GTK_EDITABLE(p->octal), oc);
  g_free(oc);
  gtk_widget_set_sensitive(p->octal, mine);
  g_signal_connect(p->octal, "changed", G_CALLBACK(octal_changed), p);
  gtk_box_append(GTK_BOX(ob), p->octal);
  char *ps = xp_perm_string(p->st.st_mode);
  GtkWidget *psl = p->perm_str = gtk_label_new(ps);
  gtk_widget_add_css_class(psl, "xp-mono");
  gtk_widget_add_css_class(psl, "dim-label");
  gtk_box_append(GTK_BOX(ob), psl);
  g_free(ps);
  gtk_grid_attach(GTK_GRID(g), ob, 0, r++, 2, 1);
  if (S_ISDIR(p->st.st_mode)) {
    p->recursive = gtk_check_button_new_with_label("Apply to everything inside this folder too");
    gtk_widget_set_sensitive(p->recursive, mine);
    gtk_grid_attach(GTK_GRID(g), p->recursive, 0, r++, 2, 1);
  }
  if (!mine) kv(g, &r, "", "Only the owner or an administrator can change these permissions.");
  sep(g, &r);
  char *acl = path ? acl_text(path, "system.posix_acl_access") : NULL;
  kv_take(g, &r, "Access control list", acl ? acl : g_strdup("None, only the permissions above apply"));
  if (S_ISDIR(p->st.st_mode)) {
    char *dacl = path ? acl_text(path, "system.posix_acl_default") : NULL;
    if (dacl) kv_take(g, &r, "Default ACL for new items", dacl);
  }
  /* what this user can really do */
  GString *eff = g_string_new(NULL);
  if (path) {
    if (access(path, R_OK) == 0) g_string_append(eff, "read ");
    if (access(path, W_OK) == 0) g_string_append(eff, "write ");
    if (access(path, X_OK) == 0) g_string_append(eff, S_ISDIR(p->st.st_mode) ? "open " : "run ");
  }
  kv(g, &r, "You can", eff->len ? eff->str : "nothing");
  g_string_free(eff, TRUE);
  g_free(path);
  return scrolled(g);
}

/* ------------------------------------------------------------ details tab */
static char *flags_text(const char *path) {
  int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) return NULL;
  int fl = 0;
  int rc = ioctl(fd, FS_IOC_GETFLAGS, &fl);
  close(fd);
  if (rc != 0) return NULL;
  struct { int bit; const char *n; } t[] = {
    {FS_IMMUTABLE_FL, "immutable (i)"}, {FS_APPEND_FL, "append only (a)"}, {FS_NODUMP_FL, "no dump (d)"},
    {FS_NOATIME_FL, "no atime (A)"}, {FS_COMPR_FL, "compressed (c)"}, {FS_NOCOW_FL, "no copy on write (C)"},
    {FS_SYNC_FL, "synchronous (S)"}, {FS_DIRSYNC_FL, "dir sync (D)"}, {FS_SECRM_FL, "secure delete (s)"},
    {FS_UNRM_FL, "undeletable (u)"}, {FS_EXTENT_FL, "extents (e)"}, {FS_CASEFOLD_FL, "case insensitive (F)"},
    {FS_ENCRYPT_FL, "encrypted (E)"}, {FS_VERITY_FL, "verity (V)"}, {FS_DAX_FL, "DAX (x)"}, {FS_PROJINHERIT_FL, "project inherit (P)"}};
  GString *s = g_string_new(NULL);
  for (guint i = 0; i < G_N_ELEMENTS(t); i++) if (fl & t[i].bit) g_string_append_printf(s, "%s%s", s->len ? ", " : "", t[i].n);
  if (!s->len) g_string_append(s, "none");
  return g_string_free(s, FALSE);
}

static char *caps_text(const char *path) {
  guint8 buf[64];
  ssize_t n = lgetxattr(path, "security.capability", buf, sizeof buf);
  if (n < 12) return NULL;
  static const char *names[] = {"chown", "dac_override", "dac_read_search", "fowner", "fsetid", "kill", "setgid", "setuid",
    "setpcap", "linux_immutable", "net_bind_service", "net_broadcast", "net_admin", "net_raw", "ipc_lock", "ipc_owner",
    "sys_module", "sys_rawio", "sys_chroot", "sys_ptrace", "sys_pacct", "sys_admin", "sys_boot", "sys_nice", "sys_resource",
    "sys_time", "sys_tty_config", "mknod", "lease", "audit_write", "audit_control", "setfcap", "mac_override", "mac_admin",
    "syslog", "wake_alarm", "block_suspend", "audit_read", "perfmon", "bpf", "checkpoint_restore"};
  guint32 magic = *(guint32 *)buf;
  guint64 perm = *(guint32 *)(buf + 4);
  if (n >= 20) perm |= (guint64)(*(guint32 *)(buf + 12)) << 32;
  GString *s = g_string_new(NULL);
  for (guint i = 0; i < G_N_ELEMENTS(names); i++) if (perm & (1ULL << i)) g_string_append_printf(s, "%scap_%s", s->len ? ", " : "", names[i]);
  g_string_append_printf(s, "%s(%s)", s->len ? " " : "", magic & 1 ? "effective" : "permitted only");
  return g_string_free(s, FALSE);
}

static char *xattrs_text(const char *path) {
  char list[8192];
  ssize_t n = llistxattr(path, list, sizeof list);
  if (n <= 0) return NULL;
  GString *s = g_string_new(NULL);
  for (char *k = list; k < list + n; k += strlen(k) + 1) {
    char val[512];
    ssize_t vn = lgetxattr(path, k, val, sizeof val);
    g_string_append_printf(s, "%s%s", s->len ? "\n" : "", k);
    if (vn > 0) {
      gboolean printable = TRUE;
      for (ssize_t i = 0; i < vn; i++) if ((guchar)val[i] < 32 && !(i == vn - 1 && val[i] == 0)) printable = FALSE;
      if (!g_utf8_validate(val, val[vn - 1] ? vn : vn - 1, NULL)) printable = FALSE;
      if (printable) g_string_append_printf(s, " = %.*s", (int)(val[vn - 1] ? vn : vn - 1), val);
      else {
        g_string_append(s, " = 0x");
        for (ssize_t i = 0; i < MIN(vn, 32); i++) g_string_append_printf(s, "%02x", (guchar)val[i]);
        if (vn > 32) g_string_append(s, "...");
      }
    }
  }
  return g_string_free(s, FALSE);
}

static char *users_of(const char *path) {
  /* processes of this user that have the file open (others are not visible without root) */
  GString *s = g_string_new(NULL);
  GDir *proc = g_dir_open("/proc", 0, NULL);
  if (!proc) { g_string_free(s, TRUE); return NULL; }
  const char *pid;
  int found = 0;
  while ((pid = g_dir_read_name(proc)) && found < 30) {
    if (!g_ascii_isdigit(pid[0])) continue;
    char *fdd = g_strdup_printf("/proc/%s/fd", pid);
    GDir *fds = g_dir_open(fdd, 0, NULL);
    gboolean hit = FALSE;
    if (fds) {
      const char *fd;
      while (!hit && (fd = g_dir_read_name(fds))) {
        char *lp = g_build_filename(fdd, fd, NULL);
        char *t = g_file_read_link(lp, NULL);
        if (t && (!strcmp(t, path) || (g_str_has_prefix(t, path) && t[strlen(path)] == '/'))) hit = TRUE;
        g_free(t); g_free(lp);
      }
      g_dir_close(fds);
    }
    if (!hit) {
      char *cwdp = g_strdup_printf("/proc/%s/cwd", pid);
      char *t = g_file_read_link(cwdp, NULL);
      if (t && (!strcmp(t, path) || (g_str_has_prefix(t, path) && t[strlen(path)] == '/'))) hit = TRUE;
      g_free(t); g_free(cwdp);
    }
    if (hit) {
      char *cp = g_strdup_printf("/proc/%s/comm", pid), *comm = NULL;
      g_file_get_contents(cp, &comm, NULL, NULL);
      g_string_append_printf(s, "%s%s (pid %s)", s->len ? "\n" : "", comm ? g_strstrip(comm) : "?", pid);
      g_free(cp); g_free(comm);
      found++;
    }
    g_free(fdd);
  }
  g_dir_close(proc);
  if (!s->len) { g_string_free(s, TRUE); return NULL; }
  return g_string_free(s, FALSE);
}

static void users_clicked(GtkButton *b, GtkLabel *l) {
  const char *path = g_object_get_data(G_OBJECT(b), "path");
  char *u = users_of(path);
  gtk_label_set_text(l, u ? u : "No process of yours is using it");
  g_free(u);
}

static GtkWidget *details_tab(Props *p) {
  GtkWidget *g = kv_grid();
  int r = 0;
  char *path = g_file_get_path(p->f);
  struct stat *st = &p->st;
  kv(g, &r, "Full path", path);
  char *real = path ? realpath(path, NULL) : NULL;
  if (real && g_strcmp0(real, path)) kv(g, &r, "Real path", real);
  if (S_ISLNK(st->st_mode)) {
    /* walk the link chain */
    GString *ch = g_string_new(NULL);
    char *cur = g_strdup(path);
    for (int k = 0; k < 16; k++) {
      char *t = g_file_read_link(cur, NULL);
      if (!t) break;
      char *dn = g_path_get_dirname(cur);
      char *abs = g_path_is_absolute(t) ? g_strdup(t) : g_build_filename(dn, t, NULL);
      g_free(dn);
      g_string_append_printf(ch, "%s→ %s", ch->len ? "\n" : "", t);
      g_free(cur); cur = abs; g_free(t);
      struct stat ls;
      if (lstat(cur, &ls) != 0) { g_string_append(ch, "  (missing)"); break; }
      if (!S_ISLNK(ls.st_mode)) break;
    }
    g_free(cur);
    kv_take(g, &r, "Link chain", g_string_free(ch, FALSE));
  }
  const char *ftype = S_ISREG(st->st_mode) ? "regular file" : S_ISDIR(st->st_mode) ? "directory" : S_ISLNK(st->st_mode) ? "symbolic link" :
                      S_ISCHR(st->st_mode) ? "character device" : S_ISBLK(st->st_mode) ? "block device" :
                      S_ISFIFO(st->st_mode) ? "named pipe (FIFO)" : S_ISSOCK(st->st_mode) ? "socket" : "unknown";
  kv(g, &r, "Inode type", ftype);
  char *ps = xp_perm_string(st->st_mode);
  kv_take(g, &r, "Mode", g_strdup_printf("%s  %04o", ps, st->st_mode & 07777));
  g_free(ps);
  kv_take(g, &r, "Owner ids", g_strdup_printf("uid %u, gid %u", st->st_uid, st->st_gid));
  sep(g, &r);
  kv_take(g, &r, "Size", size_line(st->st_size));
  char *alloc = xp_format_size((guint64)st->st_blocks * 512);
  kv_take(g, &r, "Allocated", g_strdup_printf("%'" G_GUINT64_FORMAT " blocks of 512 bytes (%s)%s", (guint64)st->st_blocks,
                                                alloc,
                                                S_ISREG(st->st_mode) && (guint64)st->st_blocks * 512 < (guint64)st->st_size ? ", sparse file" : ""));
  g_free(alloc);
  kv_take(g, &r, "I/O block size", g_strdup_printf("%ld bytes", (long)st->st_blksize));
  kv_take(g, &r, "Inode", g_strdup_printf("%" G_GUINT64_FORMAT, (guint64)st->st_ino));
  kv_take(g, &r, "Hard links", g_strdup_printf("%lu", (unsigned long)st->st_nlink));
  kv_take(g, &r, "Device", g_strdup_printf("%u:%u", major(st->st_dev), minor(st->st_dev)));
  if (S_ISCHR(st->st_mode) || S_ISBLK(st->st_mode))
    kv_take(g, &r, "Device number", g_strdup_printf("%u:%u", major(st->st_rdev), minor(st->st_rdev)));
  /* which drive */
  GPtrArray *drives = xp_drives_list();
  XpDrive *best = NULL;
  for (guint i = 0; i < drives->len && real; i++) {
    XpDrive *d = drives->pdata[i];
    size_t n = strlen(d->mount);
    if ((!strcmp(d->mount, "/") || (g_str_has_prefix(real, d->mount) && (real[n] == '/' || !real[n]))) &&
        (!best || strlen(d->mount) > strlen(best->mount))) best = d;
  }
  if (best) kv_take(g, &r, "Drive", g_strdup_printf("%s, %s on %s", best->mount, best->fstype ? best->fstype : "?", best->dev ? best->dev : "?"));
  g_ptr_array_unref(drives);
  sep(g, &r);
  kv_take(g, &r, "Modified (mtime)", time_ns(&st->st_mtim));
  kv_take(g, &r, "Changed (ctime)", time_ns(&st->st_ctim));
  kv_take(g, &r, "Accessed (atime)", time_ns(&st->st_atim));
  struct statx sx;
  if (path && statx(AT_FDCWD, path, AT_SYMLINK_NOFOLLOW, STATX_BTIME, &sx) == 0 && (sx.stx_mask & STATX_BTIME)) {
    struct timespec ts = {sx.stx_btime.tv_sec, sx.stx_btime.tv_nsec};
    kv_take(g, &r, "Born (btime)", time_ns(&ts));
  }
  sep(g, &r);
  GFileInfo *i = g_file_query_info(p->f, "standard::content-type,standard::fast-content-type", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
  if (i) {
    kv(g, &r, "MIME by content", g_file_info_get_content_type(i));
    char *byname = g_content_type_guess(path, NULL, 0, NULL);
    kv_take(g, &r, "MIME by name", byname);
    g_object_unref(i);
  }
  if (path) {
    char *fl = S_ISREG(st->st_mode) || S_ISDIR(st->st_mode) ? flags_text(path) : NULL;
    kv_take(g, &r, "File flags (lsattr)", fl ? fl : g_strdup("not supported here"));
    char *cap = caps_text(path);
    if (cap) kv_take(g, &r, "Capabilities", cap);
    char *xa = xattrs_text(path);
    kv_take(g, &r, "Extended attributes", xa ? xa : g_strdup("none"));
    sep(g, &r);
    GtkWidget *ul = kv(g, &r, "In use by", "");
    GtkWidget *ub = gtk_button_new_with_label("Find processes using it");
    g_object_set_data_full(G_OBJECT(ub), "path", g_strdup(real ? real : path), g_free);
    g_signal_connect(ub, "clicked", G_CALLBACK(users_clicked), ul);
    gtk_widget_set_halign(ub, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(g), ub, 1, r++, 1, 1);
  }
  free(real);
  g_free(path);
  return scrolled(g);
}

/* ------------------------------------------------------------ hashes */
static const GChecksumType hash_types[4] = {G_CHECKSUM_MD5, G_CHECKSUM_SHA1, G_CHECKSUM_SHA256, G_CHECKSUM_SHA512};

/* the file is read once for all four */
static void hash_thread(GTask *task, gpointer so, gpointer data, GCancellable *c) {
  GFile *f = data;
  GError *e = NULL;
  GInputStream *in = G_INPUT_STREAM(g_file_read(f, c, &e));
  if (!in) { g_task_return_error(task, e); return; }
  GChecksum *cs[4];
  for (int k = 0; k < 4; k++) cs[k] = g_checksum_new(hash_types[k]);
  guchar *buf = g_malloc(1 << 18);
  gssize n;
  while ((n = g_input_stream_read(in, buf, 1 << 18, c, &e)) > 0)
    for (int k = 0; k < 4; k++) g_checksum_update(cs[k], buf, n);
  g_free(buf);
  g_object_unref(in);
  if (n < 0) g_task_return_error(task, e);
  else {
    char **v = g_new0(char *, 5);
    for (int k = 0; k < 4; k++) v[k] = g_strdup(g_checksum_get_string(cs[k]));
    g_task_return_pointer(task, v, (GDestroyNotify)g_strfreev);
  }
  for (int k = 0; k < 4; k++) g_checksum_free(cs[k]);
}

static void check_compare(Props *p) {
  char *want = g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(p->hash_cmp))));
  for (int k = 0; k < 4; k++) {
    const char *h = gtk_label_get_text(GTK_LABEL(p->hash_l[k]));
    gboolean ok = *want && !g_ascii_strcasecmp(want, h);
    if (*want && strlen(h) > 20 && g_ascii_strncasecmp(want, h, strlen(h)) == 0) ok = TRUE;
    if (ok) gtk_widget_add_css_class(p->hash_l[k], "xp-ok"); else gtk_widget_remove_css_class(p->hash_l[k], "xp-ok");
  }
  g_free(want);
}

static void hash_done(GObject *o, GAsyncResult *r, gpointer d) {
  GtkWidget *win = d;   /* our reference keeps Props alive */
  GError *e = NULL;
  char **h = g_task_propagate_pointer(G_TASK(r), &e);
  Props *p = g_object_get_data(G_OBJECT(win), "props");
  if (p && !p->gone) {
    for (int k = 0; k < 4; k++) gtk_label_set_text(GTK_LABEL(p->hash_l[k]), h ? h[k] : e ? e->message : "");
    check_compare(p);
  }
  g_strfreev(h);
  g_clear_error(&e);
  g_object_unref(win);
}

static void hash_calc(GtkButton *b, Props *p) {
  gtk_widget_set_sensitive(GTK_WIDGET(b), FALSE);
  for (int k = 0; k < 4; k++) gtk_label_set_text(GTK_LABEL(p->hash_l[k]), "Calculating...");
  GTask *t = g_task_new(NULL, p->hash_cancel, hash_done, g_object_ref(p->win));
  g_task_set_task_data(t, g_object_ref(p->f), g_object_unref);
  g_task_run_in_thread(t, hash_thread);
  g_object_unref(t);
}

static void cmp_changed(GtkEditable *e, Props *p) { check_compare(p); }

static GtkWidget *hash_tab(Props *p) {
  GtkWidget *g = kv_grid();
  int r = 0;
  const char *names[] = {"MD5", "SHA-1", "SHA-256", "SHA-512"};
  p->hash_cancel = g_cancellable_new();
  for (int k = 0; k < 4; k++) {
    p->hash_l[k] = kv(g, &r, names[k], "");
    gtk_widget_add_css_class(p->hash_l[k], "xp-mono");
  }
  GtkWidget *b = gtk_button_new_with_label("Calculate");
  gtk_widget_add_css_class(b, "xp-accent");
  gtk_widget_set_halign(b, GTK_ALIGN_START);
  g_signal_connect(b, "clicked", G_CALLBACK(hash_calc), p);
  gtk_grid_attach(GTK_GRID(g), b, 1, r++, 1, 1);
  sep(g, &r);
  GtkWidget *a = gtk_label_new("Compare with");
  gtk_widget_add_css_class(a, "xp-kv-key");
  gtk_grid_attach(GTK_GRID(g), a, 0, r, 1, 1);
  p->hash_cmp = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(p->hash_cmp), "paste a checksum, the match turns green");
  g_signal_connect(p->hash_cmp, "changed", G_CALLBACK(cmp_changed), p);
  gtk_grid_attach(GTK_GRID(g), p->hash_cmp, 1, r++, 1, 1);
  return scrolled(g);
}

static void props_remove_meta(GtkButton *b, Props *p) {
  GList *reg = NULL;
  for (GList *l = p->files; l; l = l->next) {
    char *path = g_file_get_path(l->data);
    struct stat st;
    if (path && lstat(path, &st) == 0 && S_ISREG(st.st_mode)) reg = g_list_append(reg, g_object_ref(l->data));
    g_free(path);
  }
  if (reg) xp_meta_remove_dialog(p->w, reg);
  g_list_free_full(reg, g_object_unref);
}

static GtkWidget *multi_meta_tab(Props *p, int nreg) {
  GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
  gtk_widget_set_margin_start(v, 16); gtk_widget_set_margin_end(v, 16);
  gtk_widget_set_margin_top(v, 14); gtk_widget_set_margin_bottom(v, 14);
  char *s = g_strdup_printf("%d file%s selected. Remove every metadata field from all of them at once, or create clean copies.",
                            nreg, nreg == 1 ? "" : "s");
  GtkWidget *l = gtk_label_new(s);
  g_free(s);
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_label_set_wrap(GTK_LABEL(l), TRUE);
  gtk_box_append(GTK_BOX(v), l);
  GtkWidget *b = gtk_button_new_with_label("Remove all metadata…");
  gtk_widget_add_css_class(b, "xp-accent");
  gtk_widget_set_halign(b, GTK_ALIGN_START);
  g_signal_connect(b, "clicked", G_CALLBACK(props_remove_meta), p);
  gtk_box_append(GTK_BOX(v), b);
  return v;
}

/* the Metadata page reads the file with ExifTool, so only when it is looked at */
static void page_switched(GtkNotebook *nb, GtkWidget *page, guint n, Props *p) {
  if (!g_object_get_data(G_OBJECT(page), "xp-lazy-meta")) return;
  g_object_set_data(G_OBJECT(page), "xp-lazy-meta", NULL);
  gtk_box_append(GTK_BOX(page), xp_meta_editor_new(p->w, p->f));
}

/* ------------------------------------------------------------ window */
void xp_properties_show(XpWindow *w, GList *files) {
  if (!files) return;
  Props *p = g_new0(Props, 1);
  p->w = w;
  for (GList *l = files; l; l = l->next) p->files = g_list_append(p->files, g_object_ref(l->data));
  if (!files->next) {
    p->f = p->files->data;
    char *path = g_file_get_path(p->f);
    p->have_st = path && lstat(path, &p->st) == 0;
    g_free(path);
  }
  p->win = gtk_window_new();
  gtk_widget_add_css_class(p->win, "xp-dialog");
  char *title;
  if (p->f) { char *bn = g_file_get_basename(p->f); title = g_strdup_printf("%s Properties", bn); g_free(bn); }
  else title = g_strdup_printf("%u items Properties", g_list_length(files));
  gtk_window_set_title(GTK_WINDOW(p->win), title);
  g_free(title);
  gtk_window_set_transient_for(GTK_WINDOW(p->win), GTK_WINDOW(w->win));
  gtk_window_set_destroy_with_parent(GTK_WINDOW(p->win), TRUE);
  g_signal_connect(p->win, "destroy", G_CALLBACK(props_gone), p);
  gtk_window_set_default_size(GTK_WINDOW(p->win), 520, 620);
  GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *nb = gtk_notebook_new();
  gtk_widget_set_vexpand(nb, TRUE);
  gtk_notebook_append_page(GTK_NOTEBOOK(nb), general_tab(p), gtk_label_new("General"));
  if (p->have_st) {
    gtk_notebook_append_page(GTK_NOTEBOOK(nb), perms_tab(p), gtk_label_new("Permissions"));
    gtk_notebook_append_page(GTK_NOTEBOOK(nb), details_tab(p), gtk_label_new("Details"));
    if (S_ISREG(p->st.st_mode)) {
      gtk_notebook_append_page(GTK_NOTEBOOK(nb), hash_tab(p), gtk_label_new("Hashes"));
      GtkWidget *lazy = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
      g_object_set_data(G_OBJECT(lazy), "xp-lazy-meta", GINT_TO_POINTER(1));
      gtk_notebook_append_page(GTK_NOTEBOOK(nb), lazy, gtk_label_new("Metadata"));
      g_signal_connect(nb, "switch-page", G_CALLBACK(page_switched), p);
    }
  } else if (!p->f) {
    int nreg = 0;
    for (GList *l = p->files; l; l = l->next) {
      char *path = g_file_get_path(l->data);
      struct stat st;
      if (path && lstat(path, &st) == 0 && S_ISREG(st.st_mode)) nreg++;
      g_free(path);
    }
    if (nreg) gtk_notebook_append_page(GTK_NOTEBOOK(nb), multi_meta_tab(p, nreg), gtk_label_new("Metadata"));
  }
  if (p->ro) g_signal_connect(p->ro, "toggled", G_CALLBACK(ro_toggled), p);
  if (p->hid) g_signal_connect(p->hid, "toggled", G_CALLBACK(hidden_toggled), p);
  gtk_box_append(GTK_BOX(v), nb);
  GtkWidget *bb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_halign(bb, GTK_ALIGN_END);
  gtk_widget_set_margin_start(bb, 12); gtk_widget_set_margin_end(bb, 12);
  gtk_widget_set_margin_top(bb, 10); gtk_widget_set_margin_bottom(bb, 10);
  GtkWidget *ok = gtk_button_new_with_label("OK"), *cancel = gtk_button_new_with_label("Cancel"), *ap = gtk_button_new_with_label("Apply");
  gtk_widget_add_css_class(ok, "xp-accent");
  g_signal_connect(ok, "clicked", G_CALLBACK(ok_clicked), p);
  g_signal_connect(cancel, "clicked", G_CALLBACK(cancel_clicked), p);
  g_signal_connect(ap, "clicked", G_CALLBACK(apply), p);
  gtk_box_append(GTK_BOX(bb), ok); gtk_box_append(GTK_BOX(bb), cancel); gtk_box_append(GTK_BOX(bb), ap);
  gtk_widget_set_sensitive(ap, p->f != NULL || p->ro != NULL);
  gtk_widget_set_sensitive(ok, TRUE);
  gtk_box_append(GTK_BOX(v), bb);
  gtk_window_set_child(GTK_WINDOW(p->win), v);
  GtkEventController *k = gtk_shortcut_controller_new();
  gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(k),
    gtk_shortcut_new(gtk_keyval_trigger_new(GDK_KEY_Escape, 0), gtk_named_action_new("window.close")));
  gtk_widget_add_controller(p->win, k);
  g_object_set_data_full(G_OBJECT(p->win), "props", p, (GDestroyNotify)props_free);
  test_props = p;
  start_count(p);
  start_free(p);
  const char *tp = g_getenv("XPLORA_TEST_PROPS_PAGE");   /* used by the UI tests only */
  if (tp) gtk_notebook_set_current_page(GTK_NOTEBOOK(nb), atoi(tp));
  gtk_window_present(GTK_WINDOW(p->win));
}
