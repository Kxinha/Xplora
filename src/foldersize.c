/* Folder sizes in the Size column. Worked out in two background threads,
 * remembered for ten minutes or until the folder changes, never on network
 * drives or /proc and friends, never crossing into another file system. */
#include "xplora.h"
#include <string.h>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/vfs.h>

#define CACHE_MAX 2000

typedef struct { gint64 size; gint64 mtime, when; } Entry;   /* size < 0 means unreadable/remote */

static GHashTable *cache;     /* path -> Entry*, main thread only */
static GHashTable *pending;   /* path, main thread only */
static GThreadPool *pool;
static GHashTable *waiting;   /* GtkLabel* waiting for a size (weakly held) */
static guint resort_src;
static gint gen;              /* incremented on forget to cancel in-flight walks */

typedef struct { char *path; guint64 size; gint64 mtime; gboolean ok; gint gen; } Job;

static gboolean remote_fs(const char *path) {
  if (strstr(path, "/gvfs/")) return TRUE;
  struct statfs s;
  if (statfs(path, &s) != 0) return TRUE;
  switch ((unsigned long)s.f_type) {
  case 0x6969:       /* NFS */
  case 0xFE534D42:   /* SMB2 */
  case 0xFF534D42:   /* CIFS */
  case 0x517B:       /* SMB */
  case 0x65735546:   /* FUSE: sshfs, rclone and friends */
  case 0x9fa0:       /* proc */
  case 0x62656572:   /* sysfs */
    return TRUE;
  }
  return FALSE;
}

static guint64 walk(int dfd, dev_t dev, int depth, gint my_gen, guint *steps) {
  if (depth > 64) { close(dfd); return 0; }
  DIR *d = fdopendir(dfd);
  if (!d) { close(dfd); return 0; }
  guint64 total = 0;
  struct dirent *de;
  while ((de = readdir(d))) {
    if ((++(*steps) & 255) == 0 && g_atomic_int_get(&gen) != my_gen) break;
    if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
    struct stat st;
    if (fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
    if (S_ISREG(st.st_mode)) total += (guint64)st.st_size;
    else if (S_ISDIR(st.st_mode) && st.st_dev == dev) {
      int fd = openat(dirfd(d), de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
      if (fd >= 0) total += walk(fd, dev, depth + 1, my_gen, steps);
    }
  }
  closedir(d);
  return total;
}

static gboolean job_done(gpointer d);
static void label_gone(gpointer d, GObject *was) { if (waiting) g_hash_table_remove(waiting, was); }

static void worker(gpointer data, gpointer u) {
  Job *j = data;
  if (g_atomic_int_get(&gen) == j->gen) {
    struct stat st;
    if (stat(j->path, &st) == 0 && S_ISDIR(st.st_mode) && !remote_fs(j->path)) {
      int fd = open(j->path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
      if (fd >= 0) {
        guint steps = 0;
        guint64 sz = walk(fd, st.st_dev, 0, j->gen, &steps);
        if (g_atomic_int_get(&gen) == j->gen) {
          j->size = sz; j->mtime = st.st_mtime; j->ok = TRUE;
        }
      }
    }
  }
  g_idle_add(job_done, j);
}

static gboolean resort_now(gpointer d) {
  resort_src = 0;
  for (GList *l = xp_windows(); l; l = l->next) {
    XpWindow *w = l->data;
    for (guint i = 0; i < w->tabs->len; i++) {
      XpTab *t = w->tabs->pdata[i];
      if (t->sort_col == XP_COL_SIZE) xp_tab_resort(t);
    }
    if (w->pane2 && w->pane2->sort_col == XP_COL_SIZE) xp_tab_resort(w->pane2);
  }
  return G_SOURCE_REMOVE;
}

static gboolean job_done(gpointer d) {
  Job *j = d;
  if (pending) g_hash_table_remove(pending, j->path);
  if (g_atomic_int_get(&gen) == j->gen && cache) {
    if (g_hash_table_size(cache) >= CACHE_MAX) g_hash_table_remove_all(cache);
    Entry *e = g_new0(Entry, 1);
    e->size = j->ok ? (gint64)j->size : -1;
    e->mtime = j->mtime;
    e->when = g_get_monotonic_time();
    g_hash_table_replace(cache, g_strdup(j->path), e);
    char *s = j->ok ? xp_format_size(j->size) : NULL;
    GHashTableIter it;
    gpointer k;
    g_hash_table_iter_init(&it, waiting);
    while (g_hash_table_iter_next(&it, &k, NULL)) {
      const char *p = g_object_get_data(G_OBJECT(k), "xp-fs-path");
      if (p && !strcmp(p, j->path)) {
        if (s) gtk_label_set_text(GTK_LABEL(k), s);
        g_object_weak_unref(G_OBJECT(k), label_gone, NULL);
        g_hash_table_iter_remove(&it);
      }
    }
    g_free(s);
    if (j->ok && !resort_src) resort_src = g_timeout_add(800, resort_now, NULL);
  }
  g_free(j->path); g_free(j);
  return G_SOURCE_REMOVE;
}

static void init(void) {
  if (cache) return;
  cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  pending = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  waiting = g_hash_table_new(g_direct_hash, g_direct_equal);
  pool = g_thread_pool_new(worker, NULL, 2, FALSE, NULL);
  g_thread_pool_set_max_idle_time(5000);
}

static gboolean is_pseudo_dir(const char *p, const char *root) {
  size_t n = strlen(root);
  return !strncmp(p, root, n) && (p[n] == '\0' || p[n] == '/');
}

static gboolean skip_path(const char *p) {
  return !p || is_pseudo_dir(p, "/proc") || is_pseudo_dir(p, "/sys") ||
         is_pseudo_dir(p, "/dev") || is_pseudo_dir(p, "/run");
}

/* known size, or -1 (and asks for it when ask is set); if known_mtime >= 0, avoids stat() */
gint64 xp_foldersize_peek_fast(const char *path, gint64 known_mtime, gboolean ask) {
  if (!xp_set->folder_sizes || skip_path(path)) return -1;
  init();
  Entry *e = g_hash_table_lookup(cache, path);
  gboolean fresh = FALSE;
  if (e) {
    gboolean age_ok = g_get_monotonic_time() - e->when < 600 * G_USEC_PER_SEC;
    if (age_ok) {
      if (e->size < 0) fresh = TRUE;   /* negative cache (unreadable/remote) */
      else if (known_mtime > 0) fresh = e->mtime >= known_mtime;   /* a listing can be older than the walk */
      else { struct stat st; fresh = stat(path, &st) == 0 && st.st_mtime == e->mtime; }
    }
  }
  if (!fresh && ask && !g_hash_table_contains(pending, path)) {
    g_hash_table_add(pending, g_strdup(path));
    Job *j = g_new0(Job, 1);
    j->path = g_strdup(path);
    j->gen = g_atomic_int_get(&gen);
    g_thread_pool_push(pool, j, NULL);
  }
  return e && e->size >= 0 ? e->size : -1;
}

gint64 xp_foldersize_peek(const char *path, gboolean ask) {
  return xp_foldersize_peek_fast(path, -1, ask);
}

void xp_foldersize_unbind(GtkWidget *label) {
  if (!label) return;
  g_object_set_data(G_OBJECT(label), "xp-fs-path", NULL);
  if (waiting && g_hash_table_remove(waiting, label))
    g_object_weak_unref(G_OBJECT(label), label_gone, NULL);
}

void xp_foldersize_bind(GtkWidget *label, GFile *dir, gint64 mtime) {
  if (!xp_set->folder_sizes) {
    xp_foldersize_unbind(label);
    gtk_label_set_text(GTK_LABEL(label), "");
    return;
  }
  const char *p = dir ? g_file_peek_path(dir) : NULL;
  if (!p) {
    xp_foldersize_unbind(label);
    gtk_label_set_text(GTK_LABEL(label), "");
    return;
  }
  g_object_set_data_full(G_OBJECT(label), "xp-fs-path", g_strdup(p), g_free);
  gint64 s = xp_foldersize_peek_fast(p, mtime, TRUE);
  if (s >= 0) {
    char *t = xp_format_size((guint64)s);
    gtk_label_set_text(GTK_LABEL(label), t);
    g_free(t);
  } else gtk_label_set_text(GTK_LABEL(label), "");
  if (!pending || !g_hash_table_contains(pending, p)) {
    if (waiting && g_hash_table_remove(waiting, label))
      g_object_weak_unref(G_OBJECT(label), label_gone, NULL);
    return;
  }
  if (g_hash_table_contains(waiting, label)) return;
  g_hash_table_add(waiting, label);
  g_object_weak_ref(G_OBJECT(label), label_gone, NULL);
}

void xp_foldersize_forget(void) {
  g_atomic_int_inc(&gen);
  if (cache) g_hash_table_remove_all(cache);
  if (pending) g_hash_table_remove_all(pending);
}
