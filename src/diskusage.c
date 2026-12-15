/* Disk usage, in the spirit of WinDirStat, QDirStat and SpaceSniffer: a fast
 * scan thread, a size sorted tree, a squarified treemap colored by file kind
 * (as cushions, or as nested boxes with names like SpaceSniffer), and an
 * overview with the drive, kinds of files and the biggest folders and files.
 *
 * On btrfs the kernel gives the uncompressed size to everyone and the real,
 * compressed one to root only, so there the scan comes from the xplora-fscomp
 * helper (pkexec, the user's own file rights) when it may run. */
#define _GNU_SOURCE
#include "xplora.h"
#include <string.h>
#include <signal.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <sys/statvfs.h>
#include <sys/wait.h>

enum { C_DIR, C_IMAGE, C_VIDEO, C_AUDIO, C_ARCHIVE, C_DOC, C_CODE, C_EXEC, C_OTHER, C_N };
static const char *cat_name[C_N] = {"Folders", "Images", "Video", "Audio", "Archives and packages", "Documents",
                                    "Text and code", "Programs and libraries", "Other"};
static const double cat_rgb[C_N][3] = {
  {0.55, 0.55, 0.60}, {0.20, 0.66, 0.33}, {0.86, 0.27, 0.24}, {0.62, 0.35, 0.80}, {0.95, 0.58, 0.15},
  {0.20, 0.52, 0.86}, {0.10, 0.70, 0.70}, {0.85, 0.75, 0.20}, {0.60, 0.62, 0.66}};

typedef struct Node {
  struct Node *parent;
  GPtrArray *kids;
  const char *name;
  guint64 size, items;
  guint8 dir, cat;
  guint8 hide : 1;    /* left out of the map by hand */
  guint8 fold : 1;    /* drawn as one closed box, its contents hidden */
  guint8 ghost : 1;   /* the drive's free space, not a file */
} Node;

struct _XpDu {
  gint ref;
  XpTab *tab;
  char *root_path;
  GCancellable *cancel;
  Node *root;
  GStringChunk *names;
  guint64 files, dirs, bytes, denied, apparent;
  guint64 cat_total[C_N], cat_count[C_N];
  gboolean done, one_fs;
  gint64 t0, t1;
  GHashTable *hl;
  /* btrfs through the helper */
  gboolean use_helper, helper_ask, helper_ok;
  char *helper_err;
  guint64 algo[4][3];   /* none, zlib, lzo, zstd: disk, uncompressed, referenced */
  int fskind;
  char *fsmethod, *fstype;
  /* remembered results (see cache) */
  gboolean force;       /* Rescan: skip the remembered result */
  gboolean cached;      /* this result came from the cache */
  gboolean partial;     /* stopped before the end: never remembered */
  gboolean dirty;       /* changed after it was saved (deleted, hidden) */
  gint64 when;          /* wall clock time of the scan */
  gint64 scan_us;       /* how long the scan took */
  guint n_hidden;       /* nodes with hide or fold */
  /* the drive under it, for the free space box */
  gboolean is_mount;
  guint64 fs_free;
  gint saving;
  gint writing;         /* the cache copy is being written again: nodes must not go away */
};

typedef struct { double x, y, w, h; Node *n; guint end; guint16 depth; double hdr; } Rect;   /* end: index after its subtree */

typedef struct {
  XpTab *t;
  XpDu *du;
  GtkWidget *page, *stack, *status, *path_l, *scan_l, *colview, *map, *legend, *one_fs, *zoom_l;
  GtkWidget *view_btn[4], *list_sw, *mapbox, *style_dd, *ov_box, *real_ck;
  int hover_i;           /* rect under the pointer, -1 for none */
  double hdr_h;          /* height of a folder's name strip in the boxes map */
  int lstyle, last_view;
  gboolean ov_dirty, ask_helper, quiet;
  guint drop_src;        /* left the page: the result goes after a while */
  GtkTreeListModel *tree;
  GtkSingleSelection *sel;
  Node *zoom, *selected, *hover;
  GArray *rects;
  int lw, lh, lscale; Node *lzoom;
  cairo_surface_t *img;  /* the drawn map, so hovering and redraws only paint one picture */
  guint timer;
  GSList *gones;         /* Gone*, deletions being waited for */
  GtkWidget *menu;
  GtkWidget *depth_box, *depth_l, *free_ck;
  Node ghost;            /* free space box of the map */
  guint save_src;        /* hidden or deleted something: remember it soon */
  GtkColumnViewColumn *cols[5];   /* Name, Share, %, Size, Items */
  gboolean cols_sized;   /* a border was dragged: every column keeps its own width */
  GtkWidget *views_row;
  gboolean split_busy; int split_max, split_want;
  double split;          /* list share of the list + map height, 0 = default; follows the divider */
} Ui;

/* ------------------------------------------------------------ GObject wrapper */
#define XP_TYPE_DU_ITEM (xp_du_item_get_type())
G_DECLARE_FINAL_TYPE(XpDuItem, xp_du_item, XP, DU_ITEM, GObject)
struct _XpDuItem { GObject parent; Node *n; XpDu *du; };
G_DEFINE_FINAL_TYPE(XpDuItem, xp_du_item, G_TYPE_OBJECT)

static void du_unref(XpDu *d);
static XpDu *du_ref(XpDu *d) { g_atomic_int_inc(&d->ref); return d; }

static void xp_du_item_finalize(GObject *o) {
  XpDuItem *i = XP_DU_ITEM(o);
  du_unref(i->du);
  G_OBJECT_CLASS(xp_du_item_parent_class)->finalize(o);
}
static void xp_du_item_class_init(XpDuItemClass *c) { G_OBJECT_CLASS(c)->finalize = xp_du_item_finalize; }
static void xp_du_item_init(XpDuItem *i) {}

static XpDuItem *item_new(XpDu *d, Node *n) {
  XpDuItem *i = g_object_new(XP_TYPE_DU_ITEM, NULL);
  i->n = n; i->du = du_ref(d);
  return i;
}

/* ------------------------------------------------------------ scan */
static guint8 categorize(const char *name, const struct stat *st) {
  if (S_ISDIR(st->st_mode)) return C_DIR;
  const char *dot = strrchr(name, '.');
  if (dot && dot[1] && strlen(dot) < 12) {
    char e[12];
    int k = 0;
    for (const char *c = dot + 1; *c && k < 11; c++) e[k++] = g_ascii_tolower(*c);
    e[k] = 0;
    static const char *img[] = {"jpg", "jpeg", "png", "gif", "webp", "bmp", "tif", "tiff", "svg", "heic", "avif", "raw", "cr2", "nef", "ico", "xcf", "psd", "kra", "jxl", NULL};
    static const char *vid[] = {"mp4", "mkv", "webm", "avi", "mov", "wmv", "flv", "m4v", "mpg", "mpeg", "ts", "3gp", NULL};
    static const char *aud[] = {"mp3", "flac", "ogg", "opus", "wav", "m4a", "aac", "wma", "mid", "aiff", NULL};
    static const char *arc[] = {"zip", "7z", "rar", "tar", "gz", "xz", "zst", "bz2", "tgz", "iso", "img", "deb", "rpm", "pkg", "appimage", "flatpak", "jar", "apk", "vpk", "pak", "qcow2", "vdi", "vmdk", "squashfs", "cab", NULL};
    static const char *doc[] = {"pdf", "doc", "docx", "odt", "xls", "xlsx", "ods", "ppt", "pptx", "odp", "epub", "rtf", "md", "txt", "csv", NULL};
    static const char *code[] = {"c", "h", "cpp", "hpp", "cc", "py", "js", "ts", "rs", "go", "java", "kt", "lua", "sh", "json", "xml", "html", "css", "yml", "yaml", "toml", "ini", "conf", "log", "cs", "rb", "php", "sql", NULL};
    static const char *ex[] = {"so", "a", "o", "exe", "dll", "bin", "elf", "ko", "pyc", "class", "wasm", NULL};
    const char **lists[] = {img, vid, aud, arc, doc, code, ex};
    guint8 cats[] = {C_IMAGE, C_VIDEO, C_AUDIO, C_ARCHIVE, C_DOC, C_CODE, C_EXEC};
    for (int l = 0; l < 7; l++) for (int i = 0; lists[l][i]; i++) if (!strcmp(e, lists[l][i])) return cats[l];
    if (strstr(name, ".so.")) return C_EXEC;
  }
  if (S_ISREG(st->st_mode) && (st->st_mode & 0111)) return C_EXEC;
  return C_OTHER;
}

static gboolean pseudo(int fd) {
  struct statfs sf;
  if (fstatfs(fd, &sf) != 0) return FALSE;
  switch ((unsigned long)sf.f_type) {
  case 0x9fa0: case 0x62656572: case 0x1cd1: case 0x63677270: case 0x27e0eb: case 0x64626720:
  case 0x74726163: case 0x73636673: case 0xcafe4a11: case 0x6165676C: case 0x62656570: case 0x65735543:
  case 0x19800202: case 0xde5e81e4: case 0x42494e4d: case 0x0187: case 0x958458f6: case 0x1373:
    return TRUE;
  }
  return FALSE;
}

static int cmp_size(gconstpointer a, gconstpointer b) {
  const Node *x = *(Node **)a, *y = *(Node **)b;
  return x->size < y->size ? 1 : x->size > y->size ? -1 : 0;
}

static void free_node(Node *n) {
  if (n->kids) { for (guint i = 0; i < n->kids->len; i++) free_node(n->kids->pdata[i]); g_ptr_array_free(n->kids, TRUE); }
  g_free(n);
}

static Node *add_child(XpDu *d, Node *n, const char *name, const struct stat *st) {
  Node *c = g_new0(Node, 1);
  c->parent = n;
  c->name = g_string_chunk_insert(d->names, name);
  c->cat = categorize(name, st);
  c->items = 1;
  if (!n->kids) n->kids = g_ptr_array_new();
  g_ptr_array_add(n->kids, c);
  return c;
}

/* totals and order, once all children are in */
static void finish_dir(Node *n) {
  if (!n->kids) return;
  for (guint i = 0; i < n->kids->len; i++) {
    Node *c = n->kids->pdata[i];
    n->size += c->size;
    n->items += c->items;
  }
  g_ptr_array_sort(n->kids, cmp_size);
}

/* a file's share: hard links count once, like du */
static guint64 file_share(XpDu *d, const struct stat *st, guint64 disk) {
  if (st->st_nlink > 1) {
    guint64 *k = g_new(guint64, 1);
    *k = ((guint64)st->st_dev << 40) ^ st->st_ino;
    if (!g_hash_table_add(d->hl, k)) return 0;
  }
  __atomic_add_fetch(&d->apparent, (guint64)st->st_size, __ATOMIC_RELAXED);
  return disk;
}

static void scan_dir(XpDu *d, Node *n, int fd, dev_t dev) {
  DIR *dir = fdopendir(fd);
  if (!dir) { close(fd); return; }
  struct dirent *e;
  while ((e = readdir(dir))) {
    if (g_cancellable_is_cancelled(d->cancel)) break;
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    struct stat st;
    if (fstatat(fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
    Node *c = add_child(d, n, e->d_name, &st);
    if (S_ISDIR(st.st_mode)) {
      c->dir = TRUE;
      c->size = (guint64)st.st_blocks * 512;
      __atomic_add_fetch(&d->dirs, 1, __ATOMIC_RELAXED);
      gboolean cross = st.st_dev != dev, skip = cross && d->one_fs;
      int cfd = -1;
      if (!skip) cfd = openat(fd, e->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
      if (cfd >= 0 && cross && pseudo(cfd)) { close(cfd); cfd = -1; skip = TRUE; }
      if (cfd >= 0) scan_dir(d, c, cfd, st.st_dev);
      else if (!skip) __atomic_add_fetch(&d->denied, 1, __ATOMIC_RELAXED);
    } else {
      c->size = file_share(d, &st, (guint64)st.st_blocks * 512);
      __atomic_add_fetch(&d->files, 1, __ATOMIC_RELAXED);
      __atomic_add_fetch(&d->bytes, c->size, __ATOMIC_RELAXED);
    }
  }
  closedir(dir);
  finish_dir(n);
}

static void cat_totals(XpDu *d, Node *n) {
  if (!n->kids) { if (!n->dir) { d->cat_total[n->cat] += n->size; d->cat_count[n->cat]++; } return; }
  for (guint i = 0; i < n->kids->len; i++) cat_totals(d, n->kids->pdata[i]);
}

/* ------------------------------------------------------------ scan through the btrfs helper
 * Same tree as scan_dir, read from the records xplora-fscomp writes (see
 * fscomp-helper.c), with each file's real share on disk. */
static gboolean rd(FILE *f, void *p, size_t n) { return fread(p, 1, n, f) == n; }

static gboolean rd_name(FILE *f, char *buf) {
  guint16 l;
  if (!rd(f, &l, 2) || l > 4096) return FALSE;
  if (l && !rd(f, buf, l)) return FALSE;
  buf[l] = 0;
  return TRUE;
}

static void drop_kids(Node *n) {
  if (!n->kids) return;
  for (guint i = 0; i < n->kids->len; i++) free_node(n->kids->pdata[i]);
  g_ptr_array_free(n->kids, TRUE);
  n->kids = NULL;
}

static gboolean scan_helper(XpDu *d) {
  GPtrArray *av = xp_fscomp_argv();
  if (!av) { d->helper_err = g_strdup("the xplora-fscomp helper is not installed"); return FALSE; }
  g_ptr_array_add(av, g_strdup("tree"));
  if (d->one_fs) g_ptr_array_add(av, g_strdup("-x"));
  g_ptr_array_add(av, g_strdup(d->root_path));
  g_ptr_array_add(av, NULL);
  GPid pid;
  int out = -1;
  GError *e = NULL;
  gboolean spawned = g_spawn_async_with_pipes(NULL, (char **)av->pdata, NULL,
                                              G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDERR_TO_DEV_NULL | G_SPAWN_CLOEXEC_PIPES,
                                              NULL, NULL, &pid, NULL, &out, NULL, &e);
  g_ptr_array_unref(av);
  if (!spawned) { d->helper_err = g_strdup(e->message); g_error_free(e); return FALSE; }
  FILE *f = fdopen(out, "rb");
  char *name = g_malloc(4097);
  GPtrArray *stack = g_ptr_array_new();
  gboolean bad = FALSE, sum = FALSE, cancelled = FALSE;
  guint64 n = 0;
  int t;
  while (f && !bad && (t = fgetc(f)) != EOF) {
    if (!(++n & 4095) && g_cancellable_is_cancelled(d->cancel)) { cancelled = TRUE; kill(pid, SIGTERM); break; }
    switch (t) {
    case 'D': {
      guint64 sz, dev;
      if (!rd_name(f, name) || !rd(f, &sz, 8) || !rd(f, &dev, 8)) { bad = TRUE; break; }
      Node *c;
      if (!stack->len) { c = d->root; c->size = sz; }
      else {
        struct stat st = {0};
        st.st_mode = S_IFDIR;
        c = add_child(d, stack->pdata[stack->len - 1], name, &st);
        c->dir = TRUE;
        c->size = sz;
        __atomic_add_fetch(&d->dirs, 1, __ATOMIC_RELAXED);
      }
      g_ptr_array_add(stack, c);
      break;
    }
    case 'F': {
      guint64 size, disk, dev, ino;
      guint32 mode, nl;
      if (!rd_name(f, name) || !rd(f, &size, 8) || !rd(f, &disk, 8) || !rd(f, &mode, 4) || !rd(f, &nl, 4) ||
          !rd(f, &dev, 8) || !rd(f, &ino, 8) || !stack->len) { bad = TRUE; break; }
      struct stat st = {0};
      st.st_mode = mode; st.st_nlink = nl; st.st_dev = dev; st.st_ino = ino; st.st_size = size;
      Node *c = add_child(d, stack->pdata[stack->len - 1], name, &st);
      c->size = file_share(d, &st, disk);
      __atomic_add_fetch(&d->files, 1, __ATOMIC_RELAXED);
      __atomic_add_fetch(&d->bytes, c->size, __ATOMIC_RELAXED);
      break;
    }
    case 'U':
      if (!stack->len) { bad = TRUE; break; }
      finish_dir(stack->pdata[stack->len - 1]);
      g_ptr_array_set_size(stack, stack->len - 1);
      break;
    case 'E': __atomic_add_fetch(&d->denied, 1, __ATOMIC_RELAXED); break;
    case 'S':
      if (!rd(f, d->algo, sizeof d->algo)) bad = TRUE; else sum = TRUE;
      break;
    default: bad = TRUE;
    }
  }
  if (f) fclose(f); else close(out);
  if (bad) kill(pid, SIGTERM);
  int status = 0;
  waitpid(pid, &status, 0);
  g_spawn_close_pid(pid);
  /* a stopped scan keeps what it has, like the normal one */
  while (stack->len) { finish_dir(stack->pdata[stack->len - 1]); g_ptr_array_set_size(stack, stack->len - 1); }
  g_ptr_array_free(stack, TRUE);
  g_free(name);
  if (cancelled) return TRUE;
  int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  if (!bad && sum && code == 0) return TRUE;
  d->helper_err = code == 126 || code == 127 ? g_strdup("not allowed, the administrator password was not given")
                                             : g_strdup_printf("the helper stopped (%d)", code);
  return FALSE;
}

/* ------------------------------------------------------------ remembered results
 * Like Baobab, a result is kept: leaving Disk usage and coming back, another
 * tab or the next start show it at once instead of reading every folder again
 * (slow on network drives). Scan again reads the drive anew. In memory it only
 * stays a minute after leaving (drop_now); the copy lives gzipped in
 * ~/.cache/xplora/du, the newest few folders only. */
#define CACHE_MAGIC "XPDUC1"
#define CACHE_KEEP 12
#define IOBUF (128 * 1024)

/* a changed result is written again in a thread; a scan reading the cache
 * right then waits for it, or it would get the old copy */
static GMutex cache_lock;
static GCond cache_cond;
static int cache_saving;

static char *cache_dir(void) { return g_build_filename(g_get_user_cache_dir(), "xplora", "du", NULL); }

static char *cache_file(const char *root) {
  char *h = g_compute_checksum_for_string(G_CHECKSUM_SHA1, root, -1), *dir = cache_dir();
  char *n = g_strconcat(h, ".bin", NULL), *p = g_build_filename(dir, n, NULL);
  g_free(h); g_free(dir); g_free(n);
  return p;
}

typedef struct { GOutputStream *o; guint8 *buf; gsize len; gboolean bad; } Wr;

static void w_flush(Wr *w) {
  if (w->len && !w->bad && !g_output_stream_write_all(w->o, w->buf, w->len, NULL, NULL, NULL)) w->bad = TRUE;
  w->len = 0;
}
static void w_put(Wr *w, const void *p, gsize n) {
  if (w->len + n > IOBUF) w_flush(w);
  memcpy(w->buf + w->len, p, n);
  w->len += n;
}
static void w_var(Wr *w, guint64 v) {
  guint8 b[10];
  int k = 0;
  while (v >= 0x80) { b[k++] = (guint8)(v | 0x80); v >>= 7; }
  b[k++] = (guint8)v;
  w_put(w, b, k);
}
static void w_str(Wr *w, const char *t) {
  guint16 l = t ? (guint16)MIN(strlen(t), 4096) : 0xffff;
  w_put(w, &l, 2);
  if (t) w_put(w, t, l);
}

static void w_node(Wr *w, Node *n) {
  guint8 f[2] = {(guint8)(n->dir | n->hide << 1 | n->fold << 2), n->cat};
  w_put(w, f, 2);
  w_str(w, n->parent ? n->name : "");
  w_var(w, n->size);
  if (!n->dir) return;
  guint k = n->kids ? n->kids->len : 0;
  w_var(w, k);
  for (guint i = 0; i < k; i++) w_node(w, n->kids->pdata[i]);
}

static void cache_prune(void) {
  char *dir = cache_dir();
  GDir *gd = g_dir_open(dir, 0, NULL);
  if (!gd) { g_free(dir); return; }
  GPtrArray *bins = g_ptr_array_new_with_free_func(g_free);
  GArray *times = g_array_new(FALSE, FALSE, sizeof(gint64));
  gint64 now = g_get_real_time() / G_USEC_PER_SEC;
  const char *e;
  while ((e = g_dir_read_name(gd))) {
    char *p = g_build_filename(dir, e, NULL);
    struct stat st;
    if (stat(p, &st) != 0) { g_free(p); continue; }
    if (!g_str_has_suffix(e, ".bin")) {
      if (now - st.st_mtime > 3600) unlink(p);   /* half written by a run that was closed */
      g_free(p);
      continue;
    }
    g_ptr_array_add(bins, p);
    gint64 t = st.st_mtime;
    g_array_append_val(times, t);
  }
  g_dir_close(gd);
  while (bins->len > CACHE_KEEP) {
    guint old = 0;
    for (guint i = 1; i < bins->len; i++) if (g_array_index(times, gint64, i) < g_array_index(times, gint64, old)) old = i;
    unlink(bins->pdata[old]);
    g_ptr_array_remove_index_fast(bins, old);
    g_array_remove_index_fast(times, old);
  }
  g_ptr_array_free(bins, TRUE);
  g_array_free(times, TRUE);
  g_free(dir);
}

static void cache_save(XpDu *d) {
  if (d->partial || g_getenv("XPLORA_NO_DU_CACHE")) return;
  char *dir = cache_dir();
  g_mkdir_with_parents(dir, 0700);
  g_free(dir);
  char *path = cache_file(d->root_path);
  GFile *f = g_file_new_for_path(path);
  g_free(path);
  GFileOutputStream *fo = g_file_replace(f, NULL, FALSE, G_FILE_CREATE_PRIVATE | G_FILE_CREATE_REPLACE_DESTINATION, NULL, NULL);
  g_object_unref(f);
  if (!fo) return;
  GZlibCompressor *z = g_zlib_compressor_new(G_ZLIB_COMPRESSOR_FORMAT_GZIP, 1);
  GOutputStream *o = g_converter_output_stream_new(G_OUTPUT_STREAM(fo), G_CONVERTER(z));
  g_object_unref(z);
  Wr w = {o, g_malloc(IOBUF), 0, FALSE};
  w_put(&w, CACHE_MAGIC, 6);
  guint8 fl[3] = {(guint8)d->one_fs, (guint8)d->use_helper, (guint8)d->helper_ok};
  w_put(&w, fl, 3);
  gint32 k = d->fskind;
  w_put(&w, &k, 4);
  guint64 nums[5] = {d->files, d->dirs, d->bytes, d->denied, d->apparent};
  w_put(&w, nums, sizeof nums);
  w_put(&w, d->algo, sizeof d->algo);
  w_put(&w, &d->when, 8);
  w_put(&w, &d->scan_us, 8);
  w_str(&w, d->root_path);
  w_str(&w, d->fsmethod);
  w_str(&w, d->fstype);
  w_node(&w, d->root);
  w_flush(&w);
  g_free(w.buf);
  GCancellable *c = NULL;
  if (w.bad) { c = g_cancellable_new(); g_cancellable_cancel(c); }   /* the old copy stays, the half one goes */
  g_output_stream_close(o, c, NULL);
  g_output_stream_close(G_OUTPUT_STREAM(fo), c, NULL);
  if (c) g_object_unref(c);
  g_object_unref(o);
  g_object_unref(fo);
  cache_prune();
}

typedef struct { GInputStream *i; guint8 *buf; gsize len, pos; gboolean bad; } Rdr;

static gboolean r_get(Rdr *r, void *p, gsize n) {
  guint8 *out = p;
  while (n) {
    if (r->pos == r->len) {
      gssize got = g_input_stream_read(r->i, r->buf, IOBUF, NULL, NULL);
      if (got <= 0) { r->bad = TRUE; return FALSE; }
      r->len = got; r->pos = 0;
    }
    gsize k = MIN(n, r->len - r->pos);
    memcpy(out, r->buf + r->pos, k);
    out += k; r->pos += k; n -= k;
  }
  return TRUE;
}
static guint64 r_var(Rdr *r) {
  guint64 v = 0;
  for (int sh = 0; sh < 64; sh += 7) {
    guint8 b;
    if (!r_get(r, &b, 1)) return 0;
    v |= (guint64)(b & 0x7f) << sh;
    if (!(b & 0x80)) return v;
  }
  r->bad = TRUE;
  return 0;
}
/* a string in buf (4097 bytes); FALSE for none */
static gboolean r_str(Rdr *r, char *buf) {
  guint16 l;
  if (!r_get(r, &l, 2)) return FALSE;
  if (l == 0xffff) return FALSE;
  if (l > 4096) { r->bad = TRUE; return FALSE; }
  if (l && !r_get(r, buf, l)) return FALSE;
  buf[l] = 0;
  return TRUE;
}

static void r_node(XpDu *d, Rdr *r, Node *n, char *buf, int depth) {
  guint8 f[2];
  if (r->bad || depth > 20000 || !r_get(r, f, 2)) { r->bad = TRUE; return; }
  if (!r_str(r, buf)) { r->bad = TRUE; return; }
  if (n->parent) n->name = g_string_chunk_insert(d->names, buf);
  n->dir = f[0] & 1; n->hide = (f[0] >> 1) & 1; n->fold = (f[0] >> 2) & 1;
  n->cat = f[1] < C_N ? f[1] : C_OTHER;
  if (n->hide || n->fold) d->n_hidden++;
  n->size = r_var(r);
  n->items = 1;
  if (!n->dir) return;
  guint64 k = r_var(r);
  if (k > (1u << 26)) { r->bad = TRUE; return; }
  if (!k) return;
  n->kids = g_ptr_array_sized_new((guint)k);
  for (guint64 i = 0; i < k && !r->bad; i++) {
    Node *c = g_new0(Node, 1);
    c->parent = n;
    g_ptr_array_add(n->kids, c);
    r_node(d, r, c, buf, depth + 1);
    n->items += c->items;
    if (!(n->items & 4095) && g_cancellable_is_cancelled(d->cancel)) r->bad = TRUE;
  }
}

static gboolean cache_load(XpDu *d) {
  if (g_getenv("XPLORA_NO_DU_CACHE")) return FALSE;
  g_mutex_lock(&cache_lock);
  while (cache_saving) g_cond_wait(&cache_cond, &cache_lock);
  g_mutex_unlock(&cache_lock);
  char *path = cache_file(d->root_path);
  GFile *f = g_file_new_for_path(path);
  g_free(path);
  GFileInputStream *fi = g_file_read(f, NULL, NULL);
  g_object_unref(f);
  if (!fi) return FALSE;
  GZlibDecompressor *z = g_zlib_decompressor_new(G_ZLIB_COMPRESSOR_FORMAT_GZIP);
  GInputStream *in = g_converter_input_stream_new(G_INPUT_STREAM(fi), G_CONVERTER(z));
  g_object_unref(z);
  Rdr r = {in, g_malloc(IOBUF), 0, 0, FALSE};
  char *buf = g_malloc(4097);
  char magic[6];
  guint8 fl[3];
  gint32 kind;
  guint64 nums[5];
  gboolean ok = r_get(&r, magic, 6) && !memcmp(magic, CACHE_MAGIC, 6) && r_get(&r, fl, 3) &&
                fl[0] == (guint8)d->one_fs && fl[1] == (guint8)d->use_helper && r_get(&r, &kind, 4) &&
                r_get(&r, nums, sizeof nums) && r_get(&r, d->algo, sizeof d->algo) && r_get(&r, &d->when, 8) &&
                r_get(&r, &d->scan_us, 8) && r_str(&r, buf) && !strcmp(buf, d->root_path);
  if (ok) {
    g_free(d->fsmethod); g_free(d->fstype);
    d->fsmethod = r_str(&r, buf) ? g_strdup(buf) : NULL;
    d->fstype = !r.bad && r_str(&r, buf) ? g_strdup(buf) : NULL;
    r_node(d, &r, d->root, buf, 0);
    ok = !r.bad;
  }
  if (ok) {
    d->helper_ok = fl[2];
    d->fskind = kind;
    d->files = nums[0]; d->dirs = nums[1]; d->bytes = nums[2]; d->denied = nums[3]; d->apparent = nums[4];
    d->cached = TRUE;
  } else {
    drop_kids(d->root);
    d->root->size = 0; d->root->items = 1;
    d->n_hidden = 0;
    memset(d->algo, 0, sizeof d->algo);
    d->when = d->scan_us = 0;
  }
  g_free(buf); g_free(r.buf);
  g_object_unref(in);
  g_object_unref(fi);
  return ok;
}

static gpointer save_thread(gpointer data) {
  XpDu *d = data;
  cache_save(d);
  g_atomic_int_set(&d->writing, FALSE);
  du_unref(d);
  g_mutex_lock(&cache_lock);
  cache_saving--;
  g_cond_broadcast(&cache_cond);
  g_mutex_unlock(&cache_lock);
  return NULL;
}

/* the result changed after it was remembered (deleted, hidden): write it again
 * once nothing touches it anymore */
static void save_later(XpDu *d) {
  if (!d || !d->dirty || !g_atomic_int_get(&d->done) || d->partial) return;
  d->dirty = FALSE;
  g_atomic_int_set(&d->writing, TRUE);
  g_mutex_lock(&cache_lock);
  cache_saving++;
  g_mutex_unlock(&cache_lock);
  g_thread_unref(g_thread_new("xp-du-save", save_thread, du_ref(d)));
}

/* free space of the drive, and whether the folder is where the drive starts */
static void fs_info(XpDu *d) {
  struct statvfs v;
  if (statvfs(d->root_path, &v) == 0) d->fs_free = (guint64)v.f_bavail * v.f_frsize;
  struct stat a, b;
  char *up = g_build_filename(d->root_path, "..", NULL);
  d->is_mount = stat(d->root_path, &a) == 0 && stat(up, &b) == 0 && (a.st_dev != b.st_dev || a.st_ino == b.st_ino);
  g_free(up);
}

static gpointer scan_thread(gpointer data) {
  XpDu *d = data;
  struct stat st;
  gboolean done = FALSE;
  fs_info(d);
  if (!d->force && cache_load(d)) {
    cat_totals(d, d->root);
    g_hash_table_destroy(d->hl);
    d->hl = NULL;
    g_atomic_int_set(&d->done, TRUE);
    du_unref(d);
    return NULL;
  }
  xp_fscomp_mount_of(d->root_path, NULL, &d->fstype, NULL);
  if (d->fskind != XP_FSC_NONE) d->fsmethod = xp_fscomp_method(d->root_path, d->fskind);
  if (d->use_helper) {
    done = d->helper_ok = scan_helper(d);
    if (!done) {
      /* start over the usual way: compressed files then show their full size */
      drop_kids(d->root);
      d->root->size = 0; d->root->items = 1;
      d->files = d->dirs = d->bytes = d->denied = d->apparent = 0;
      g_hash_table_remove_all(d->hl);
    }
  }
  int fd = done ? -1 : open(d->root_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd >= 0 && fstat(fd, &st) == 0) {
    d->root->size = (guint64)st.st_blocks * 512;
    scan_dir(d, d->root, fd, st.st_dev);
  } else if (fd >= 0) close(fd);
  cat_totals(d, d->root);
  g_hash_table_destroy(d->hl);
  d->hl = NULL;
  d->partial = g_cancellable_is_cancelled(d->cancel);
  d->when = g_get_real_time();
  d->scan_us = g_get_monotonic_time() - d->t0;
  g_atomic_int_set(&d->saving, TRUE);
  cache_save(d);
  g_atomic_int_set(&d->done, TRUE);
  du_unref(d);
  return NULL;
}

static void du_unref(XpDu *d) {
  if (!g_atomic_int_dec_and_test(&d->ref)) return;
  free_node(d->root);
  g_string_chunk_free(d->names);
  if (d->hl) g_hash_table_destroy(d->hl);
  g_object_unref(d->cancel);
  g_free(d->root_path);
  g_free(d->helper_err);
  g_free(d->fsmethod);
  g_free(d->fstype);
  g_free(d);
}

void xp_du_free(XpDu *d) {
  if (!d) return;
  save_later(d);
  g_cancellable_cancel(d->cancel);
  d->tab = NULL;
  du_unref(d);
}

static char *node_path(XpDu *d, Node *n) {
  if (!n->parent) return g_strdup(d->root_path);
  GPtrArray *parts = g_ptr_array_new();
  for (Node *x = n; x->parent; x = x->parent) g_ptr_array_insert(parts, 0, (gpointer)x->name);
  g_ptr_array_insert(parts, 0, d->root_path);
  g_ptr_array_add(parts, NULL);
  char *r = g_build_filenamev((char **)parts->pdata);
  g_ptr_array_free(parts, TRUE);
  return r;
}

/* file names are bytes: labels need valid UTF-8 */
static char *node_label(XpDu *d, Node *n) {
  char *p = node_path(d, n), *r = g_filename_display_name(p);
  g_free(p);
  return r;
}

/* ------------------------------------------------------------ list */
static GListModel *create_kids(gpointer item, gpointer data) {
  XpDuItem *i = item;
  if (!i->n->kids || !i->n->kids->len) return NULL;
  GListStore *s = g_list_store_new(XP_TYPE_DU_ITEM);
  GPtrArray *tmp = g_ptr_array_new_with_free_func(g_object_unref);
  for (guint k = 0; k < i->n->kids->len; k++) g_ptr_array_add(tmp, item_new(i->du, i->n->kids->pdata[k]));
  g_list_store_splice(s, 0, 0, tmp->pdata, tmp->len);
  g_ptr_array_free(tmp, TRUE);
  return G_LIST_MODEL(s);
}

static Node *row_node(GtkListItem *li) {
  GtkTreeListRow *r = gtk_list_item_get_item(li);
  if (!r) return NULL;
  XpDuItem *i = gtk_tree_list_row_get_item(r);
  Node *n = i ? i->n : NULL;
  if (i) g_object_unref(i);
  return n;
}

/* the tree tells which items the map leaves out or shows closed */
static void mark_cell(GtkWidget *ex, Node *n) {
  GtkWidget *l = g_object_get_data(G_OBJECT(ex), "label");
  if (n->hide) gtk_widget_add_css_class(ex, "xp-du-hidden"); else gtk_widget_remove_css_class(ex, "xp-du-hidden");
  if (n->fold) gtk_widget_add_css_class(ex, "xp-du-folded"); else gtk_widget_remove_css_class(ex, "xp-du-folded");
  gtk_widget_set_tooltip_text(l, n->hide ? "Hidden in the map (right click, Show in map)" :
                                 n->fold ? "Its contents are hidden in the map (right click, Show contents in map)" : NULL);
}

static void name_setup(GtkSignalListItemFactory *f, GtkListItem *li, gpointer d) {
  GtkWidget *ex = gtk_tree_expander_new();
  GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *sw = gtk_drawing_area_new();
  gtk_widget_set_size_request(sw, 10, 10);
  gtk_widget_set_valign(sw, GTK_ALIGN_CENTER);
  GtkWidget *l = gtk_label_new(NULL);
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
  gtk_box_append(GTK_BOX(h), sw);
  gtk_box_append(GTK_BOX(h), l);
  gtk_tree_expander_set_child(GTK_TREE_EXPANDER(ex), h);
  g_object_set_data(G_OBJECT(ex), "label", l);
  g_object_set_data(G_OBJECT(ex), "swatch", sw);
  gtk_list_item_set_child(li, ex);
}

static void swatch_draw(GtkDrawingArea *a, cairo_t *cr, int w, int h, gpointer d) {
  int c = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(a), "cat"));
  cairo_set_source_rgb(cr, cat_rgb[c][0], cat_rgb[c][1], cat_rgb[c][2]);
  cairo_rectangle(cr, 0, 0, w, h);
  cairo_fill(cr);
}

static void name_bind(GtkSignalListItemFactory *f, GtkListItem *li, gpointer d) {
  GtkWidget *ex = gtk_list_item_get_child(li);
  gtk_tree_expander_set_list_row(GTK_TREE_EXPANDER(ex), gtk_list_item_get_item(li));
  Node *n = row_node(li);
  if (!n) return;
  GtkWidget *l = g_object_get_data(G_OBJECT(ex), "label");
  Ui *u = d;
  char *dn = g_filename_display_name(n->parent || !u->du ? n->name : u->du->root_path);
  gtk_label_set_text(GTK_LABEL(l), dn);
  g_free(dn);
  GtkWidget *sw = g_object_get_data(G_OBJECT(ex), "swatch");
  g_object_set_data(G_OBJECT(sw), "cat", GINT_TO_POINTER(n->cat));
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(sw), swatch_draw, NULL, NULL);
  mark_cell(ex, n);
}

/* The share bar is drawn here: a GtkProgressBar has a theme minimum width
 * (150 px in GTK's own theme), so in a narrower column it ran over the next
 * one, and its rounded fill drew a dot even at 0%. This one is exactly as wide
 * as its column and the fill is cut by the rounded trough. */
static void rounded(cairo_t *cr, double x, double y, double w, double h, double r) {
  r = MIN(r, MIN(w, h) / 2);
  cairo_new_sub_path(cr);
  cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
  cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
  cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
  cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
  cairo_close_path(cr);
}

static void share_draw(GtkDrawingArea *a, cairo_t *cr, int w, int h, gpointer data) {
  if (w < 2) return;
  double fr = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(a), "fr")) / 100000.0;
  GdkRGBA c;
  gtk_widget_get_color(GTK_WIDGET(a), &c);
  double bh = MIN(h, 8), y = (h - bh) / 2;
  rounded(cr, 0, y, w, bh, bh / 2);
  cairo_set_source_rgba(cr, c.red, c.green, c.blue, 0.2);
  cairo_fill_preserve(cr);
  if (fr <= 0) { cairo_new_path(cr); return; }
  cairo_clip(cr);
  cairo_set_source_rgba(cr, c.red, c.green, c.blue, 1);
  cairo_rectangle(cr, 0, y, w * fr, bh);
  cairo_fill(cr);
}

static GtkWidget *share_new(void) {
  GtkWidget *b = gtk_drawing_area_new();
  gtk_widget_add_css_class(b, "xp-du-share");
  gtk_widget_set_hexpand(b, TRUE);
  gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(b), 14);
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(b), share_draw, NULL, NULL);
  return b;
}

static void share_set(GtkWidget *b, double fr) {
  g_object_set_data(G_OBJECT(b), "fr", GUINT_TO_POINTER((guint)(CLAMP(fr, 0, 1) * 100000)));
  gtk_widget_queue_draw(b);
}

static void bar_setup(GtkSignalListItemFactory *f, GtkListItem *li, gpointer d) { gtk_list_item_set_child(li, share_new()); }
static void bar_bind(GtkSignalListItemFactory *f, GtkListItem *li, gpointer d) {
  Node *n = row_node(li);
  if (!n) return;
  share_set(gtk_list_item_get_child(li), n->parent && n->parent->size ? (double)n->size / n->parent->size : 1.0);
}

static void text_setup(GtkSignalListItemFactory *f, GtkListItem *li, gpointer d) {
  GtkWidget *l = gtk_label_new(NULL);
  gtk_label_set_xalign(GTK_LABEL(l), 1);
  gtk_list_item_set_child(li, l);
}
static void text_bind(GtkSignalListItemFactory *f, GtkListItem *li, gpointer d) {
  Node *n = row_node(li);
  if (!n) return;
  int col = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(f), "col"));
  char *s = NULL;
  if (col == 0) s = xp_format_size(n->size);
  else if (col == 1) s = g_strdup_printf("%.1f%%", n->parent && n->parent->size ? 100.0 * n->size / n->parent->size : 100.0);
  else s = n->dir ? g_strdup_printf("%'" G_GUINT64_FORMAT, n->items - 1) : g_strdup("");
  gtk_label_set_text(GTK_LABEL(gtk_list_item_get_child(li)), s);
  g_free(s);
}

static GtkColumnViewColumn *add_col(Ui *u, const char *title, GCallback setup, GCallback bind, int col, int width) {
  GtkListItemFactory *f = gtk_signal_list_item_factory_new();
  g_object_set_data(G_OBJECT(f), "col", GINT_TO_POINTER(col));
  g_signal_connect(f, "setup", setup, u);
  g_signal_connect(f, "bind", bind, u);
  GtkColumnViewColumn *c = gtk_column_view_column_new(title, f);
  gtk_column_view_column_set_resizable(c, TRUE);
  if (width > 0) gtk_column_view_column_set_fixed_width(c, width);
  else gtk_column_view_column_set_expand(c, TRUE);
  gtk_column_view_append_column(GTK_COLUMN_VIEW(u->colview), c);
  g_object_unref(c);
  return c;
}

/* Name stretches to fill the list, but GTK gives a stretching column back
 * whatever another column takes, so dragging the Share border to the right
 * shrank Name and the border stayed where it was. Like the Details view
 * (tab.c col_width_changed): the first drag freezes every column at the
 * width it has on screen, from then on a drag changes only that column and
 * the list scrolls sideways when the columns are wider than the window.
 * The widths are remembered; "Size columns to fit" goes back to stretching. */
static gboolean du_freezing;

static void du_cols_policy(Ui *u) {
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(u->list_sw), GTK_POLICY_AUTOMATIC,
                                 GTK_POLICY_AUTOMATIC);
}

static void du_cols_note(Ui *u) {
  GString *s = g_string_new(NULL);
  for (int i = 0; i < 5; i++)
    g_string_append_printf(s, "%s%d", i ? "," : "", MAX(gtk_column_view_column_get_fixed_width(u->cols[i]), 0));
  if (g_strcmp0(xp_set->du_cols, s->str)) {
    g_free(xp_set->du_cols);
    xp_set->du_cols = g_string_free(s, FALSE);
    xp_settings_save_soon();
  } else g_string_free(s, TRUE);
}

static void du_col_width_changed(GtkColumnViewColumn *c, GParamSpec *ps, Ui *u) {
  if (du_freezing || !u->colview) return;
  if (!u->cols_sized) {
    du_freezing = TRUE;
    u->cols_sized = TRUE;
    GtkWidget *header = gtk_widget_get_first_child(u->colview);
    while (header && g_strcmp0(gtk_widget_get_css_name(header), "header")) header = gtk_widget_get_next_sibling(header);
    GtkWidget *title = header ? gtk_widget_get_first_child(header) : NULL;   /* one per column, in order */
    /* a title is narrower than its column (padding): learn by how much from a
     * column whose width is known, or Name lost ~20 px on the first drag */
    int pad = 0;
    GtkWidget *t2 = title;
    for (int i = 0; i < 5 && t2; i++, t2 = gtk_widget_get_next_sibling(t2))
      if (u->cols[i] != c && !gtk_column_view_column_get_expand(u->cols[i]) && gtk_column_view_column_get_fixed_width(u->cols[i]) > 0
          && gtk_widget_get_width(t2) > 0) {
        pad = MAX(gtk_column_view_column_get_fixed_width(u->cols[i]) - gtk_widget_get_width(t2), 0);
        break;
      }
    for (int i = 0; i < 5; i++, title = title ? gtk_widget_get_next_sibling(title) : NULL) {
      if (u->cols[i] != c && gtk_column_view_column_get_expand(u->cols[i]) && title) {
        int w = gtk_widget_get_width(title);
        if (w > 0) gtk_column_view_column_set_fixed_width(u->cols[i], w + pad);
      }
      gtk_column_view_column_set_expand(u->cols[i], FALSE);
    }
    du_cols_policy(u);
    du_freezing = FALSE;
  }
  /* never narrower than its title (it spilled over the next one), never wider than the
   * list: past the window edge GTK keeps scrolling and the column grew without end */
  static const int minw[5] = {80, 60, 44, 56, 56};
  int i = 0;
  while (i < 5 && u->cols[i] != c) i++;
  int fw = gtk_column_view_column_get_fixed_width(c), lw = gtk_widget_get_width(u->list_sw), maxw = lw > 0 ? MAX(lw, 200) : G_MAXINT;
  if (i < 5 && (fw < minw[i] || fw > maxw)) {   /* GTK may also leave -1 here */
    du_freezing = TRUE;
    gtk_column_view_column_set_fixed_width(c, CLAMP(fw, minw[i], maxw));
    du_freezing = FALSE;
  }
  xp_colview_ellipsize_titles(u->colview);
  du_cols_note(u);
}

static const int du_col_def[5] = {-1, 120, 64, 100, 86};

static void du_cols_fit(Ui *u) {
  du_freezing = TRUE;
  for (int i = 0; i < 5; i++) {
    gtk_column_view_column_set_fixed_width(u->cols[i], du_col_def[i]);
    gtk_column_view_column_set_expand(u->cols[i], du_col_def[i] < 0);
  }
  u->cols_sized = FALSE;
  du_cols_policy(u);
  du_freezing = FALSE;
  if (xp_set->du_cols && *xp_set->du_cols) { g_free(xp_set->du_cols); xp_set->du_cols = g_strdup(""); xp_settings_save_soon(); }
}

static void du_cols_restore(Ui *u) {
  char **v = xp_set->du_cols && *xp_set->du_cols ? g_strsplit(xp_set->du_cols, ",", -1) : NULL;
  if (v && g_strv_length(v) == 5) {
    int w[5];
    gboolean good = TRUE;
    for (int i = 0; i < 5; i++) { w[i] = atoi(v[i]); if (w[i] < 8 || w[i] > 4000) good = FALSE; }
    if (good) {
      du_freezing = TRUE;
      for (int i = 0; i < 5; i++) {
        gtk_column_view_column_set_expand(u->cols[i], FALSE);
        gtk_column_view_column_set_fixed_width(u->cols[i], w[i]);
      }
      u->cols_sized = TRUE;
      du_freezing = FALSE;
    }
  }
  g_strfreev(v);
  du_cols_policy(u);
}

/* ------------------------------------------------------------ treemap */
static guint add_rect(Ui *u, Node *n, double x, double y, double w, double h, int depth) {
  Rect r = {x, y, w, h, n, 0, (guint16)MIN(depth, 65535), 0};
  g_array_append_val(u->rects, r);
  return u->rects->len - 1;
}

static void lay(Ui *u, Node *n, double x, double y, double w, double h, int depth);

static void squarify(Ui *u, GPtrArray *k, double x, double y, double w, double h, int depth) {
  double remaining = 0;
  for (guint i = 0; i < k->len; i++) remaining += ((Node *)k->pdata[i])->size;
  guint i = 0, n = k->len;
  while (i < n && remaining > 0 && w >= 1 && h >= 1) {
    if (!((Node *)k->pdata[i])->size) break;
    double scale = (w * h) / remaining;
    gboolean horiz = w >= h;
    double s = horiz ? h : w;
    guint j = i;
    double sum = 0, best = G_MAXDOUBLE;
    double rmax = ((Node *)k->pdata[i])->size * scale;
    while (j < n) {
      Node *c = k->pdata[j];
      if (!c->size) break;
      double a = c->size * scale, ns = sum + a;
      double worst = MAX(s * s * rmax / (ns * ns), ns * ns / (s * s * a));
      if (j > i && worst > best) break;
      best = worst; sum = ns; j++;
    }
    double t = sum / s, off = 0;
    if (j == i || !(t > 0)) break;
    for (guint q = i; q < j; q++) {
      Node *c = k->pdata[q];
      double len = c->size * scale / t;
      if (horiz) lay(u, c, x, y + off, t, len, depth); else lay(u, c, x + off, y, len, t, depth);
      off += len;
    }
    if (horiz) { x += t; w -= t; } else { y += t; h -= t; }
    remaining -= sum / scale;
    i = j;
  }
}

/* what a folder shows inside it on the map: its children minus the hidden
 * ones and, for a whole drive, its free space as one more box (SpaceSniffer) */
static gboolean ghost_here(Ui *u, Node *n) {
  return n == u->zoom && !n->parent && u->du->is_mount && u->du->fs_free && xp_set->du_free;
}

static GPtrArray *map_kids(Ui *u, Node *n) {
  gboolean ghost = ghost_here(u, n);
  if (!ghost && !u->du->n_hidden) return n->kids;
  GPtrArray *a = g_ptr_array_sized_new((n->kids ? n->kids->len : 0) + 1);
  Node *g = NULL;
  if (ghost) {
    g = &u->ghost;
    memset(g, 0, sizeof *g);
    g->parent = n; g->name = "Free space"; g->size = u->du->fs_free; g->ghost = 1; g->cat = C_OTHER; g->items = 1;
  }
  if (n->kids) for (guint i = 0; i < n->kids->len; i++) {
    Node *c = n->kids->pdata[i];
    if (c->hide) continue;
    if (g && c->size < g->size) { g_ptr_array_add(a, g); g = NULL; }
    g_ptr_array_add(a, c);
  }
  if (g) g_ptr_array_add(a, g);
  return a;
}

/* cushions (WinDirStat): children fill the whole box. Boxes (SpaceSniffer): a
 * folder keeps a strip with its name on top and a frame, its children go inside.
 * A folder past the detail level, or closed by hand, stays one box. */
static void lay(Ui *u, Node *n, double x, double y, double w, double h, int depth) {
  if (w < 0.5 || h < 0.5) return;
  guint k = add_rect(u, n, x, y, w, h, depth);
  gboolean open = n == u->zoom || (!n->fold && (!xp_set->du_depth || depth < xp_set->du_depth));
  GPtrArray *kids = open && ((n->kids && n->kids->len) || ghost_here(u, n)) ? map_kids(u, n) : NULL;
  if (kids && kids->len) {
    if (u->lstyle == 0) {
      if (w >= 10 && h >= 10) {
        double hdr = w >= 36 && h >= u->hdr_h * 2 ? u->hdr_h : 2, pad = 2;
        g_array_index(u->rects, Rect, k).hdr = hdr > 2 ? hdr : 0;
        if (w - 2 * pad >= 2 && h - hdr - pad >= 2) squarify(u, kids, x + pad, y + hdr, w - 2 * pad, h - hdr - pad, depth + 1);
      }
    } else if (w * h >= 9) squarify(u, kids, x, y, w, h, depth + 1);
  }
  if (kids && kids != n->kids) g_ptr_array_free(kids, TRUE);
  g_array_index(u->rects, Rect, k).end = u->rects->len;
}

/* the free space: an empty, dashed box with its size, like SpaceSniffer */
static void ghost_paint(Ui *u, cairo_t *cr, Rect *r, PangoLayout *pl, int lh) {
  cairo_set_source_rgb(cr, 0.10, 0.11, 0.12);
  cairo_rectangle(cr, r->x, r->y, r->w, r->h);
  cairo_fill(cr);
  if (r->w > 6 && r->h > 6) {
    static const double dash[] = {5, 4};
    cairo_save(cr);
    cairo_set_dash(cr, dash, 2, 0);
    cairo_set_line_width(cr, 1);
    cairo_set_source_rgba(cr, 0.75, 0.78, 0.82, 0.7);
    cairo_rectangle(cr, r->x + 2.5, r->y + 2.5, r->w - 5, r->h - 5);
    cairo_stroke(cr);
    cairo_restore(cr);
  }
  if (r->w < 50 || r->h < lh + 6) return;
  char *sz = xp_format_size(r->n->size);
  gboolean two = r->h >= 2 * lh + 8;
  char *t = two ? g_strdup_printf("Free space\n%s", sz) : g_strdup_printf("Free space %s", sz);
  cairo_save(cr);
  cairo_rectangle(cr, r->x, r->y, r->w, r->h);
  cairo_clip(cr);
  pango_layout_set_single_paragraph_mode(pl, FALSE);
  pango_layout_set_alignment(pl, PANGO_ALIGN_CENTER);
  pango_layout_set_attributes(pl, NULL);
  pango_layout_set_text(pl, t, -1);
  pango_layout_set_width(pl, (int)((r->w - 8) * PANGO_SCALE));
  int th;
  pango_layout_get_pixel_size(pl, NULL, &th);
  cairo_set_source_rgba(cr, 0.80, 0.83, 0.87, 0.9);
  cairo_move_to(cr, r->x + 4, r->y + (r->h - th) / 2);
  pango_cairo_show_layout(cr, pl);
  pango_layout_set_alignment(pl, PANGO_ALIGN_LEFT);
  pango_layout_set_single_paragraph_mode(pl, TRUE);
  cairo_restore(cr);
  g_free(sz); g_free(t);
}

static PangoLayout *small_layout(Ui *u, cairo_t *cr, int *lh) {
  PangoLayout *pl = gtk_widget_create_pango_layout(u->map, NULL);
  PangoFontDescription *fd = pango_font_description_copy(pango_context_get_font_description(pango_layout_get_context(pl)));
  pango_font_description_set_size(fd, pango_font_description_get_size(fd) * 85 / 100);
  pango_layout_set_font_description(pl, fd);
  pango_font_description_free(fd);
  pango_layout_set_ellipsize(pl, PANGO_ELLIPSIZE_END);
  pango_layout_set_single_paragraph_mode(pl, TRUE);
  pango_cairo_update_layout(cr, pl);
  pango_layout_set_text(pl, "Ag", -1);
  pango_layout_get_pixel_size(pl, NULL, lh);
  return pl;
}

static void map_paint(Ui *u, cairo_t *cr);
static void boxes_paint(Ui *u, cairo_t *cr);

static void outline(cairo_t *cr, Rect *r, double lw, double rr, double g, double b) {
  cairo_set_source_rgb(cr, rr, g, b);
  cairo_set_line_width(cr, lw);
  cairo_rectangle(cr, r->x + lw / 2, r->y + lw / 2, MAX(1, r->w - lw), MAX(1, r->h - lw));
  cairo_stroke(cr);
}

static void map_draw(GtkDrawingArea *a, cairo_t *cr, int w, int h, gpointer d) {
  Ui *u = d;
  if (!u->du || !u->du->done || !u->zoom) return;
  int sc = gtk_widget_get_scale_factor(GTK_WIDGET(a));
  if (u->lw != w || u->lh != h || u->lzoom != u->zoom || u->lscale != sc || u->lstyle != xp_set->du_style || !u->img) {
    u->lstyle = xp_set->du_style;
    if (!u->hdr_h) {
      PangoLayout *pl = gtk_widget_create_pango_layout(GTK_WIDGET(a), "Ag");
      PangoFontDescription *fd = pango_font_description_copy(pango_context_get_font_description(pango_layout_get_context(pl)));
      pango_font_description_set_size(fd, pango_font_description_get_size(fd) * 85 / 100);
      pango_layout_set_font_description(pl, fd);
      int lh;
      pango_layout_get_pixel_size(pl, NULL, &lh);
      u->hdr_h = MAX(13, lh + 3);
      pango_font_description_free(fd);
      g_object_unref(pl);
    }
    g_array_set_size(u->rects, 0);
    u->hover_i = -1;
    lay(u, u->zoom, 0, 0, w, h, 0);
    u->lw = w; u->lh = h; u->lzoom = u->zoom; u->lscale = sc;
    /* Every leaf is a gradient; with the software renderer GTK replays the whole
     * drawing whenever anything over the map changes, which made hovering slow on
     * big disks. Draw it once into a picture and show that. */
    if (u->img) cairo_surface_destroy(u->img);
    u->img = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w * sc, h * sc);
    cairo_surface_set_device_scale(u->img, sc, sc);
    cairo_t *ic = cairo_create(u->img);
    if (u->lstyle == 0) boxes_paint(u, ic); else map_paint(u, ic);
    cairo_destroy(ic);
  }
  cairo_set_source_surface(cr, u->img, 0, 0);
  cairo_paint(cr);
  if (u->hover_i >= 0 && u->hover_i < (int)u->rects->len) {
    Rect *r = &g_array_index(u->rects, Rect, u->hover_i);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.18);
    cairo_rectangle(cr, r->x, r->y, r->w, r->h);
    cairo_fill(cr);
    if (r->w > 4 && r->h > 4) outline(cr, r, 1, 1, 1, 1);
  }
  if (u->selected) {
    for (Node *s = u->selected; s; s = s->parent) {
      if (s == u->zoom) break;   /* the whole map: a frame around everything only looked like a glitch */
      for (guint i = 0; i < u->rects->len; i++) {
        Rect *r = &g_array_index(u->rects, Rect, i);
        if (r->n != s) continue;
        outline(cr, r, 3, 1, 1, 1);
        Rect in = {r->x + 1, r->y + 1, r->w - 2, r->h - 2, NULL, 0, 0, 0};
        outline(cr, &in, 1, 0, 0, 0);
        return;
      }
    }
  }
}

static gboolean leaf_at(Ui *u, guint i) {
  Rect *r = &g_array_index(u->rects, Rect, i);
  return !r->n->kids || !r->n->kids->len || (i + 1 < u->rects->len ? g_array_index(u->rects, Rect, i + 1).n->parent != r->n : TRUE);
}

static void map_paint(Ui *u, cairo_t *cr) {
  cairo_set_source_rgb(cr, 0.2, 0.2, 0.22);
  cairo_paint(cr);
  PangoLayout *pl = NULL;
  int lh = 0;
  for (guint i = 0; i < u->rects->len; i++) {
    Rect *r = &g_array_index(u->rects, Rect, i);
    if (!leaf_at(u, i)) continue;
    if (r->n->ghost) {
      if (!pl) pl = small_layout(u, cr, &lh);
      ghost_paint(u, cr, r, pl, lh);
      continue;
    }
    const double *c = cat_rgb[r->n->cat];
    /* cushion look: light top left, darker bottom right */
    cairo_pattern_t *p = cairo_pattern_create_linear(r->x, r->y, r->x + r->w, r->y + r->h);
    cairo_pattern_add_color_stop_rgb(p, 0, MIN(1, c[0] * 1.35), MIN(1, c[1] * 1.35), MIN(1, c[2] * 1.35));
    cairo_pattern_add_color_stop_rgb(p, 1, c[0] * 0.62, c[1] * 0.62, c[2] * 0.62);
    cairo_set_source(cr, p);
    cairo_rectangle(cr, r->x, r->y, r->w, r->h);
    cairo_fill(cr);
    cairo_pattern_destroy(p);
    if (r->w > 3 && r->h > 3) {
      cairo_set_source_rgba(cr, 0, 0, 0, 0.35);
      cairo_set_line_width(cr, 1);
      cairo_rectangle(cr, r->x + 0.5, r->y + 0.5, r->w - 1, r->h - 1);
      cairo_stroke(cr);
    }
  }
  if (pl) g_object_unref(pl);
}

/* text in a box, cut with "..." when too long; dark or light by the color under it */
static void box_text(cairo_t *cr, PangoLayout *pl, const char *t, double x, double y, double w, double bg_lum, gboolean bold) {
  pango_layout_set_text(pl, t, -1);
  pango_layout_set_width(pl, (int)(w * PANGO_SCALE));
  PangoAttrList *al = NULL;
  if (bold) {
    al = pango_attr_list_new();
    pango_attr_list_insert(al, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
  }
  pango_layout_set_attributes(pl, al);
  if (al) pango_attr_list_unref(al);
  double v = bg_lum > 0.55 ? 0.08 : 0.97;
  cairo_set_source_rgb(cr, v, v, v);
  cairo_move_to(cr, x, y);
  pango_cairo_show_layout(cr, pl);
}

static double lum(double r, double g, double b) { return 0.2126 * r + 0.7152 * g + 0.0722 * b; }

static void boxes_paint(Ui *u, cairo_t *cr) {
  cairo_set_source_rgb(cr, 0.16, 0.17, 0.19);
  cairo_paint(cr);
  int lh;
  PangoLayout *pl = small_layout(u, cr, &lh);
  for (guint i = 0; i < u->rects->len; i++) {
    Rect *r = &g_array_index(u->rects, Rect, i);
    Node *n = r->n;
    if (n->ghost) { ghost_paint(u, cr, r, pl, lh); continue; }
    double cr_, cg, cb;
    if (n->dir) {
      /* folders: warm frames that get darker the deeper they sit */
      double k = MAX(0.45, 1.0 - 0.09 * (r->depth % 7));
      cr_ = 0.86 * k; cg = 0.78 * k; cb = 0.60 * k;
    } else {
      const double *c = cat_rgb[n->cat];
      cr_ = c[0] * 0.7 + 0.3; cg = c[1] * 0.7 + 0.3; cb = c[2] * 0.7 + 0.3;
    }
    if (n->dir && !leaf_at(u, i)) {
      cairo_set_source_rgb(cr, cr_, cg, cb);
      cairo_rectangle(cr, r->x, r->y, r->w, r->h);
      cairo_fill(cr);
    } else {
      /* a soft top to bottom shade, so neighbours of the same kind stay apart */
      cairo_pattern_t *p = cairo_pattern_create_linear(r->x, r->y, r->x, r->y + r->h);
      cairo_pattern_add_color_stop_rgb(p, 0, MIN(1, cr_ * 1.12), MIN(1, cg * 1.12), MIN(1, cb * 1.12));
      cairo_pattern_add_color_stop_rgb(p, 1, cr_ * 0.85, cg * 0.85, cb * 0.85);
      cairo_set_source(cr, p);
      cairo_rectangle(cr, r->x, r->y, r->w, r->h);
      cairo_fill(cr);
      cairo_pattern_destroy(p);
    }
    if (r->w > 2 && r->h > 2) {
      cairo_set_source_rgba(cr, 0, 0, 0, n->dir ? 0.55 : 0.4);
      cairo_set_line_width(cr, 1);
      cairo_rectangle(cr, r->x + 0.5, r->y + 0.5, r->w - 1, r->h - 1);
      cairo_stroke(cr);
    }
    double L = lum(cr_, cg, cb);
    if (r->hdr > 0 && r->w >= 36) {
      char *dn = g_filename_display_name(n->parent || !u->du ? n->name : u->du->root_path);
      char *sz = xp_format_size(n->size);
      char *t = g_strdup_printf("%s  %s", dn, sz);
      cairo_save(cr);
      cairo_rectangle(cr, r->x, r->y, r->w, r->hdr);
      cairo_clip(cr);
      box_text(cr, pl, t, r->x + 4, r->y + (r->hdr - lh) / 2, r->w - 8, L, TRUE);
      cairo_restore(cr);
      g_free(dn); g_free(sz); g_free(t);
    } else if (leaf_at(u, i) && r->w >= 44 && r->h >= lh + 4) {
      char *dn = g_filename_display_name(n->name);
      cairo_save(cr);
      cairo_rectangle(cr, r->x, r->y, r->w, r->h);
      cairo_clip(cr);
      gboolean two = r->h >= 2 * lh + 6;
      double y0 = r->y + (two ? (r->h - 2 * lh) / 2 : (r->h - lh) / 2);
      if (r->h >= 3 * lh) y0 = r->y + 3;   /* big boxes: name at the top, like SpaceSniffer */
      box_text(cr, pl, dn, r->x + 4, y0, r->w - 8, L, n->dir);
      if (n->dir && n->kids && n->kids->len && r->w >= 14 && r->h >= 14) {
        /* a closed folder: a folded corner says there is more inside */
        cairo_set_source_rgba(cr, 0, 0, 0, 0.35);
        cairo_move_to(cr, r->x + r->w - 1, r->y + r->h - 11);
        cairo_line_to(cr, r->x + r->w - 1, r->y + r->h - 1);
        cairo_line_to(cr, r->x + r->w - 11, r->y + r->h - 1);
        cairo_close_path(cr);
        cairo_fill(cr);
      }
      if (two) {
        char *sz = xp_format_size(n->size);
        box_text(cr, pl, sz, r->x + 4, y0 + lh, r->w - 8, L, FALSE);
        g_free(sz);
      }
      cairo_restore(cr);
      g_free(dn);
    }
  }
  g_object_unref(pl);
}

static int rect_at(Ui *u, double x, double y) {
  if (!u->rects) return -1;
  /* rects are parent first, then its children: step into the one under the
   * pointer and skip whole subtrees otherwise, instead of testing all of them */
  int hit = -1;
  for (guint i = 0; i < u->rects->len;) {
    Rect *r = &g_array_index(u->rects, Rect, i);
    if (x >= r->x && y >= r->y && x < r->x + r->w && y < r->y + r->h) { hit = i; i++; }
    else i = MAX(r->end, i + 1);
  }
  return hit;
}

static Node *node_at(Ui *u, double x, double y) {
  int i = rect_at(u, x, y);
  return i >= 0 ? g_array_index(u->rects, Rect, i).n : NULL;
}

static gboolean map_tooltip(GtkWidget *wd, int x, int y, gboolean kb, GtkTooltip *tip, Ui *u) {
  Node *n = node_at(u, x, y);
  if (!n || !u->du) return FALSE;
  if (n->ghost) {
    char *s = xp_format_size(n->size), *t = g_strdup_printf("Free space on this drive\n%s", s);
    gtk_tooltip_set_text(tip, t);
    g_free(s); g_free(t);
    return TRUE;
  }
  char *p = node_label(u->du, n), *s = xp_format_size(n->size);
  char *t = g_strdup_printf("%s\n%s  (%s)", p, s, cat_name[n->cat]);
  gtk_tooltip_set_text(tip, t);
  g_free(p); g_free(s); g_free(t);
  return TRUE;
}

static void update_zoom_label(Ui *u);

/* the line over the map names what is under the pointer right away; the
 * tooltip only comes after GTK's hover delay */
static void map_motion(GtkEventControllerMotion *c, double x, double y, Ui *u) {
  int hi = rect_at(u, x, y);
  Node *n = hi >= 0 ? g_array_index(u->rects, Rect, hi).n : NULL;
  if (hi != u->hover_i) { u->hover_i = hi; gtk_widget_queue_draw(u->map); }
  if (n == u->hover) return;
  u->hover = n;
  if (!n) { update_zoom_label(u); return; }
  char *p = n->ghost ? g_strdup("Free space on this drive") : node_label(u->du, n), *s = xp_format_size(n->size);
  char *t = g_strdup_printf("%s, %s%s%s", p, s, n->ghost ? "" : ", ",
                            n->ghost ? "" : n->dir ? (n->fold ? "folder, contents hidden" : "folder") : cat_name[n->cat]);
  gtk_label_set_text(GTK_LABEL(u->zoom_l), t);
  g_free(p); g_free(s); g_free(t);
}

static void map_leave(GtkEventControllerMotion *c, Ui *u) {
  u->hover = NULL;
  if (u->hover_i >= 0) { u->hover_i = -1; gtk_widget_queue_draw(u->map); }
  update_zoom_label(u);
}

/* ------------------------------------------------------------ selection */
static void update_zoom_label(Ui *u) {
  if (!u->du || !u->zoom) return;
  char *p = node_label(u->du, u->zoom), *s = xp_format_size(u->zoom->size);
  char *t = g_strdup_printf("Map of %s, %s", p, s);
  gtk_label_set_text(GTK_LABEL(u->zoom_l), t);
  g_free(p); g_free(s); g_free(t);
}

static void reveal(Ui *u, Node *target) {
  GPtrArray *chain = g_ptr_array_new();
  for (Node *n = target; n; n = n->parent) g_ptr_array_insert(chain, 0, n);
  GtkTreeListRow *row = gtk_tree_list_model_get_row(u->tree, 0);
  for (guint i = 1; i < chain->len && row; i++) {
    gtk_tree_list_row_set_expanded(row, TRUE);
    guint idx = 0;
    Node *par = chain->pdata[i - 1];
    if (!par->kids || !g_ptr_array_find(par->kids, chain->pdata[i], &idx)) break;
    GtkTreeListRow *c = gtk_tree_list_row_get_child_row(row, idx);
    g_object_unref(row);
    row = c;
  }
  if (row) {
    guint pos = gtk_tree_list_row_get_position(row);
    u->selected = target;
    gtk_single_selection_set_selected(u->sel, pos);
    gtk_column_view_scroll_to(GTK_COLUMN_VIEW(u->colview), pos, NULL, GTK_LIST_SCROLL_FOCUS, NULL);
    g_object_unref(row);
  }
  g_ptr_array_free(chain, TRUE);
  gtk_widget_queue_draw(u->map);
}

static void sel_changed(GtkSelectionModel *m, guint p, guint n, Ui *u) {
  GtkTreeListRow *r = gtk_single_selection_get_selected_item(u->sel);
  if (!r) return;
  XpDuItem *i = gtk_tree_list_row_get_item(r);
  if (i) { u->selected = i->n; g_object_unref(i); }
  gtk_widget_queue_draw(u->map);
}

/* Right opens a folder (or steps into it), Left closes it (or goes to its parent), like Details */
static gboolean tree_key(GtkEventControllerKey *k, guint kv, guint code, GdkModifierType m, Ui *u) {
  if (m & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK | GDK_SHIFT_MASK)) return FALSE;
  gboolean right = kv == GDK_KEY_Right || kv == GDK_KEY_KP_Right;
  if (!right && kv != GDK_KEY_Left && kv != GDK_KEY_KP_Left) return FALSE;
  GtkTreeListRow *row = gtk_single_selection_get_selected_item(u->sel);
  if (!row) return FALSE;
  guint pos = gtk_tree_list_row_get_position(row), to = G_MAXUINT;
  gboolean exp = gtk_tree_list_row_is_expandable(row), open = gtk_tree_list_row_get_expanded(row);
  if (right && exp && !open) gtk_tree_list_row_set_expanded(row, TRUE);
  else if (right && exp) to = pos + 1;
  else if (!right && exp && open) gtk_tree_list_row_set_expanded(row, FALSE);
  else if (!right) {
    GtkTreeListRow *par = gtk_tree_list_row_get_parent(row);
    if (par) { to = gtk_tree_list_row_get_position(par); g_object_unref(par); }
  }
  if (to != G_MAXUINT && to < g_list_model_get_n_items(G_LIST_MODEL(u->sel))) {
    gtk_single_selection_set_selected(u->sel, to);
    gtk_column_view_scroll_to(GTK_COLUMN_VIEW(u->colview), to, NULL, GTK_LIST_SCROLL_FOCUS, NULL);
  }
  return TRUE;
}

static void open_node(Ui *u, Node *n) {
  char *p = node_path(u->du, n);
  GFile *f = g_file_new_for_path(p);
  if (n->dir) { char *uri = g_file_get_uri(f); xp_window_add_tab(u->t->win, uri, TRUE); g_free(uri); }
  else xp_open_file(u->t->win, f, NULL);
  g_object_unref(f); g_free(p);
}

static void zoom_to(Ui *u, Node *n) {
  while (n && !n->dir) n = n->parent;
  if (!n) return;
  u->zoom = n;
  update_zoom_label(u);
  gtk_widget_queue_draw(u->map);
}

static void row_activate(GtkColumnView *cv, guint pos, Ui *u) {
  GtkTreeListRow *r = g_list_model_get_item(G_LIST_MODEL(u->sel), pos);
  if (!r) return;
  XpDuItem *i = gtk_tree_list_row_get_item(r);
  if (i) { if (i->n->dir) zoom_to(u, i->n); else open_node(u, i->n); g_object_unref(i); }
  g_object_unref(r);
}

/* ------------------------------------------------------------ actions */
typedef struct { Ui *u; Node *n; char *path; int tries; guint src; } Gone;

static void rebuild(Ui *u);

static void gone_free(Gone *g) {
  g->u->gones = g_slist_remove(g->u->gones, g);
  g_free(g->path); g_free(g);
}

static void gones_cancel(Ui *u) {
  while (u->gones) { Gone *g = u->gones->data; g_source_remove(g->src); gone_free(g); }
}

static gboolean inside(Node *n, Node *top) {
  for (; n; n = n->parent) if (n == top) return TRUE;
  return FALSE;
}

static void cat_subtract(XpDu *d, Node *n) {
  if (!n->kids) { if (!n->dir) d->cat_total[n->cat] -= MIN(d->cat_total[n->cat], n->size); return; }
  for (guint i = 0; i < n->kids->len; i++) cat_subtract(d, n->kids->pdata[i]);
}

static guint count_hidden(Node *n) {
  guint c = n->hide || n->fold;
  if (n->kids) for (guint i = 0; i < n->kids->len; i++) c += count_hidden(n->kids->pdata[i]);
  return c;
}

static void changed_soon(Ui *u);

static gboolean check_gone(gpointer d) {
  Gone *g = d;
  Ui *u = g->u;
  if (u->du && g_atomic_int_get(&u->du->writing)) return G_SOURCE_CONTINUE;   /* the cache writer still reads the tree */
  if (g_file_test(g->path, G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK) && ++g->tries < 120) return G_SOURCE_CONTINUE;
  Node *n = g->tries < 120 ? g->n : NULL;
  gone_free(g);
  if (!n || !n->parent || !u->du) return G_SOURCE_REMOVE;
  Node *par = n->parent;
  /* other deletions waited for inside this folder went with it */
  for (GSList *l = u->gones; l;) {
    Gone *o = l->data;
    l = l->next;
    if (inside(o->n, n)) { g_source_remove(o->src); gone_free(o); }
  }
  if (inside(u->zoom, n)) u->zoom = par;
  gboolean had = inside(u->selected, n);
  if (had) u->selected = NULL;
  u->hover = NULL;
  g_array_set_size(u->rects, 0);
  for (Node *p = par; p; p = p->parent) { p->size -= MIN(p->size, n->size); p->items -= MIN(p->items, n->items); }
  cat_subtract(u->du, n);
  g_ptr_array_remove(par->kids, n);
  changed_soon(u);
  u->du->n_hidden -= MIN(u->du->n_hidden, count_hidden(n));
  Node *keep = had ? par : u->selected;
  rebuild(u);          /* the rows let go of the old nodes first */
  n->parent = NULL;
  free_node(n);
  if (keep) reveal(u, keep);
  return G_SOURCE_REMOVE;
}

static void set_view(Ui *u, int v);

static gboolean force_next;

static void rescan(Ui *u) {
  if (!u->du) return;
  GFile *f = g_file_new_for_path(u->du->root_path);
  XpDu *old = u->t->du;
  u->t->du = NULL;
  if (old) { old->dirty = FALSE; xp_du_free(old); }   /* the new scan is remembered instead */
  force_next = TRUE;
  xp_du_scan(u->t, f);
  force_next = FALSE;
  g_object_unref(f);
}

/* ------------------------------------------------------------ hiding in the map */
static void cells_mark(GtkWidget *w) {
  for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
    if (GTK_IS_TREE_EXPANDER(c)) {
      GtkTreeListRow *r = gtk_tree_expander_get_list_row(GTK_TREE_EXPANDER(c));
      XpDuItem *i = r ? gtk_tree_list_row_get_item(r) : NULL;
      if (i) { mark_cell(c, i->n); g_object_unref(i); }
    } else cells_mark(c);
  }
}

static gboolean save_soon(gpointer data) {
  Ui *u = data;
  u->save_src = 0;
  if (u->du) {
    if (g_atomic_int_get(&u->du->writing)) { u->save_src = g_timeout_add(500, save_soon, u); return G_SOURCE_REMOVE; }
    save_later(u->du);
  }
  return G_SOURCE_REMOVE;
}

/* another tab or the next start reads the cache: write the change soon,
 * once the clicks stop */
static void changed_soon(Ui *u) {
  u->du->dirty = TRUE;
  if (u->save_src) g_source_remove(u->save_src);
  u->save_src = g_timeout_add(1500, save_soon, u);
}

static void hidden_changed(Ui *u) {
  changed_soon(u);
  u->lzoom = NULL;   /* lay the map out again */
  gtk_widget_queue_draw(u->map);
  cells_mark(u->colview);
}

static void set_flag(XpDu *d, Node *n, int which, gboolean on) {
  gboolean before = n->hide || n->fold;
  if (which == 0) n->hide = on; else n->fold = on;
  gboolean after = n->hide || n->fold;
  if (before && !after) d->n_hidden--;
  else if (!before && after) d->n_hidden++;
}

static void unhide_all(XpDu *d, Node *n) {
  n->hide = n->fold = 0;
  if (n->kids) for (guint i = 0; i < n->kids->len; i++) unhide_all(d, n->kids->pdata[i]);
}

static void depth_update(Ui *u) {
  int dl = xp_set->du_depth;
  char *t = dl ? g_strdup_printf(dl == 1 ? "%d level" : "%d levels", dl) : g_strdup("All levels");
  gtk_label_set_text(GTK_LABEL(u->depth_l), t);
  g_free(t);
}

/* "-": one level less than the map draws now; "+": one more, past 9 is all */
static void depth_step(Ui *u, int step) {
  int dl = xp_set->du_depth;
  if (step < 0) {
    int deepest = 0;
    for (guint i = 0; i < u->rects->len; i++) deepest = MAX(deepest, g_array_index(u->rects, Rect, i).depth);
    if (!dl) dl = CLAMP(deepest, 2, 10);
    dl = MAX(1, MIN(dl, 10) - 1);
  } else if (dl) dl = dl >= 9 ? 0 : dl + 1;
  if (dl == xp_set->du_depth) return;
  xp_set->du_depth = dl;
  xp_settings_save_soon();
  depth_update(u);
  u->lzoom = NULL;
  gtk_widget_queue_draw(u->map);
}

static void act(GSimpleAction *a, GVariant *v, gpointer d) {
  Ui *u = d;
  const char *name = g_action_get_name(G_ACTION(a));
  Node *n = u->selected;
  if (!strcmp(name, "fit-columns")) { du_cols_fit(u); return; }
  if (!u->du || !u->du->done) return;
  if (!strcmp(name, "zoom-out")) { if (u->zoom && u->zoom->parent) zoom_to(u, u->zoom->parent); return; }
  if (!strcmp(name, "zoom-root")) { zoom_to(u, u->du->root); return; }
  if (!strcmp(name, "rescan")) { rescan(u); return; }
  if (!strcmp(name, "less-detail") || !strcmp(name, "more-detail")) { depth_step(u, name[0] == 'l' ? -1 : 1); return; }
  if (!strcmp(name, "unhide-all")) { unhide_all(u->du, u->du->root); u->du->n_hidden = 0; hidden_changed(u); return; }
  if (!n || n->ghost) return;
  if (!strcmp(name, "hide")) {
    if (!n->parent) return;
    set_flag(u->du, n, 0, !n->hide);
    if (n->hide && inside(u->zoom, n)) u->zoom = n->parent;
    hidden_changed(u);
    return;
  }
  if (!strcmp(name, "fold")) {
    if (!n->dir) return;
    set_flag(u->du, n, 1, !n->fold);
    hidden_changed(u);
    return;
  }
  char *p = node_path(u->du, n);
  GFile *f = g_file_new_for_path(p);
  if (!strcmp(name, "open")) open_node(u, n);
  else if (!strcmp(name, "zoom-in")) { zoom_to(u, n); if (xp_set->du_view == 1 || xp_set->du_view == 3) set_view(u, 0); }
  else if (!strcmp(name, "show")) {
    GFile *par = g_file_get_parent(f);
    if (par) {
      char *uri = g_file_get_uri(par), *e = g_uri_escape_string(n->name, NULL, FALSE);
      char *loc = g_strdup_printf("%s#select=%s", uri, e);
      xp_window_add_tab(u->t->win, loc, TRUE);
      g_free(uri); g_free(e); g_free(loc); g_object_unref(par);
    }
  } else if (!strcmp(name, "trash") || !strcmp(name, "delete")) {
    GList *l = g_list_append(NULL, f);
    if (!strcmp(name, "trash")) xp_ops_trash(u->t->win, l); else xp_ops_delete(u->t->win, l, TRUE);
    g_list_free(l);
    Gone *g = g_new0(Gone, 1);
    g->u = u; g->n = n; g->path = g_strdup(p);
    g->src = g_timeout_add(500, check_gone, g);
    u->gones = g_slist_prepend(u->gones, g);
  } else if (!strcmp(name, "properties")) {
    GList *l = g_list_append(NULL, f);
    xp_properties_show(u->t->win, l);
    g_list_free(l);
  } else if (!strcmp(name, "terminal")) {
    char *dir = n->dir ? g_strdup(p) : g_path_get_dirname(p);
    GError *e = NULL;
    if (!xp_open_terminal(dir, &e)) { xp_toast(u->t->win, "%s", e->message); g_error_free(e); }
    g_free(dir);
  } else if (!strcmp(name, "copy-path")) {
    gdk_clipboard_set_text(gtk_widget_get_clipboard(u->map), p);
    xp_toast(u->t->win, "Path copied");
  }
  g_object_unref(f);
  g_free(p);
}

static void show_menu(Ui *u, GtkWidget *w, double x, double y) {
  GMenu *m = g_menu_new();
  g_menu_append(m, "Open", "du.open");
  g_menu_append(m, "Show in folder", "du.show");
  g_menu_append(m, "Zoom map here", "du.zoom-in");
  g_menu_append(m, "Zoom out", "du.zoom-out");
  g_menu_append(m, "Copy path", "du.copy-path");
  g_menu_append(m, "Open in Terminal", "du.terminal");
  /* hiding only changes the map, nothing on the drive */
  GMenu *sh = g_menu_new();
  Node *n = u->selected;
  if (n && n->dir && n->kids && n->kids->len) g_menu_append(sh, n->fold ? "Show contents in map" : "Hide contents in map", "du.fold");
  if (n && n->parent) g_menu_append(sh, n->hide ? "Show in map" : "Hide in map", "du.hide");
  if (u->du && u->du->n_hidden) {
    char *t = g_strdup_printf("Show everything hidden (%u)", u->du->n_hidden);
    g_menu_append(sh, t, "du.unhide-all");
    g_free(t);
  }
  g_menu_append_section(m, NULL, G_MENU_MODEL(sh));
  g_object_unref(sh);
  GMenu *s2 = g_menu_new();
  g_menu_append(s2, "Move to Recycle Bin", "du.trash");
  g_menu_append(s2, "Delete permanently", "du.delete");
  g_menu_append_section(m, NULL, G_MENU_MODEL(s2));
  GMenu *s3 = g_menu_new();
  g_menu_append(s3, "Properties", "du.properties");
  g_menu_append_section(m, NULL, G_MENU_MODEL(s3));
  if (u->menu) gtk_widget_unparent(u->menu);
  u->menu = gtk_popover_menu_new_from_model(G_MENU_MODEL(m));
  g_object_add_weak_pointer(G_OBJECT(u->menu), (gpointer *)&u->menu);
  /* parented to the page, not the list: a column view does not give its
   * popovers a size, so the list's menu came out cut (no Properties) */
  graphene_point_t pt;
  if (!gtk_widget_compute_point(w, u->page, &GRAPHENE_POINT_INIT((float)x, (float)y), &pt)) pt = GRAPHENE_POINT_INIT((float)x, (float)y);
  gtk_widget_set_parent(u->menu, u->page);
  gtk_popover_set_has_arrow(GTK_POPOVER(u->menu), FALSE);
  gtk_widget_set_halign(u->menu, GTK_ALIGN_START);
  gtk_popover_set_pointing_to(GTK_POPOVER(u->menu), &(GdkRectangle){(int)pt.x, (int)pt.y, 1, 1});
  gtk_popover_popup(GTK_POPOVER(u->menu));
  g_object_unref(m); g_object_unref(s2); g_object_unref(s3);
}

static void map_click(GtkGestureClick *g, int np, double x, double y, Ui *u) {
  guint b = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g));
  if (b == 8) { if (u->zoom && u->zoom->parent) zoom_to(u, u->zoom->parent); return; }   /* mouse back button */
  Node *n = node_at(u, x, y);
  if (!n || n->ghost) return;
  reveal(u, n);
  if (b == 3) show_menu(u, u->map, x, y);
  else if (np == 2) { if (n->dir) zoom_to(u, n); else open_node(u, n); }
}

static void header_menu(Ui *u, double x, double y) {
  GMenu *m = g_menu_new();
  g_menu_append(m, "Size columns to fit", "du.fit-columns");
  /* on the page, like the Details header menu: popovers of a column view are
   * not given a size, so they did not show */
  graphene_point_t pt;
  if (!gtk_widget_compute_point(u->colview, u->page, &GRAPHENE_POINT_INIT((float)x, (float)y), &pt))
    pt = GRAPHENE_POINT_INIT((float)x, (float)y);
  GtkWidget *pop = gtk_popover_menu_new_from_model(G_MENU_MODEL(m));
  gtk_widget_set_parent(pop, u->page);
  gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
  gtk_widget_set_halign(pop, GTK_ALIGN_START);
  gtk_popover_set_pointing_to(GTK_POPOVER(pop), &(GdkRectangle){(int)pt.x, (int)pt.y, 1, 1});
  xp_popover_drop_on_close(pop);
  gtk_popover_popup(GTK_POPOVER(pop));
  g_object_unref(m);
}

/* the column titles have their own menu, not the one of the selected item */
static void header_click(GtkGestureClick *g, int np, double x, double y, Ui *u) {
  GtkWidget *pick = gtk_widget_pick(u->colview, x, y, GTK_PICK_DEFAULT);
  for (GtkWidget *w = pick; w && w != u->colview; w = gtk_widget_get_parent(w))
    if (!g_strcmp0(gtk_widget_get_css_name(w), "header")) {
      gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
      header_menu(u, x, y);
      return;
    }
  gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_DENIED);
}

static void list_click(GtkGestureClick *g, int np, double x, double y, Ui *u) {
  GtkWidget *pick = gtk_widget_pick(u->colview, x, y, GTK_PICK_DEFAULT);
  /* select the row under the pointer first */
  for (GtkWidget *w = pick; w && w != u->colview; w = gtk_widget_get_parent(w)) {
    if (GTK_IS_TREE_EXPANDER(w)) {
      GtkTreeListRow *r = gtk_tree_expander_get_list_row(GTK_TREE_EXPANDER(w));
      if (r) {
        gtk_single_selection_set_selected(u->sel, gtk_tree_list_row_get_position(r));
      }
      break;
    }
  }
  show_menu(u, u->colview, x, y);
}

/* ------------------------------------------------------------ overview */
static GtkWidget *ov_label(const char *t, const char *cls, float xa) {
  GtkWidget *l = gtk_label_new(t);
  gtk_label_set_xalign(GTK_LABEL(l), xa);
  gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
  if (cls) gtk_widget_add_css_class(l, cls);
  return l;
}

static GtkWidget *ov_card(Ui *u, const char *title) {
  GtkWidget *c = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_add_css_class(c, "xp-du-card");
  if (title) {
    GtkWidget *h = ov_label(title, "xp-du-card-title", 0);
    gtk_box_append(GTK_BOX(c), h);
  }
  gtk_box_append(GTK_BOX(u->ov_box), c);
  return c;
}

/* drive bar: this folder, the rest of the drive, free space */
typedef struct { double part[3]; } DriveBar;
static void drive_draw(GtkDrawingArea *a, cairo_t *cr, int w, int h, gpointer data) {
  DriveBar *b = data;
  static const double col[3][3] = {{0.00, 0.47, 0.83}, {0.55, 0.57, 0.62}, {0.80, 0.82, 0.85}};
  double x = 0, tot = b->part[0] + b->part[1] + b->part[2];
  if (tot <= 0) return;
  cairo_save(cr);
  double r = 4;
  cairo_new_sub_path(cr);
  cairo_arc(cr, w - r, r, r, -G_PI / 2, 0);
  cairo_arc(cr, w - r, h - r, r, 0, G_PI / 2);
  cairo_arc(cr, r, h - r, r, G_PI / 2, G_PI);
  cairo_arc(cr, r, r, r, G_PI, 3 * G_PI / 2);
  cairo_close_path(cr);
  cairo_clip(cr);
  for (int i = 0; i < 3; i++) {
    double ww = w * b->part[i] / tot;
    if (b->part[i] > 0 && ww < 4) ww = 4;   /* a small folder on a big drive still shows */
    if (i == 2) ww = MAX(0, w - x);
    cairo_set_source_rgb(cr, col[i][0], col[i][1], col[i][2]);
    cairo_rectangle(cr, x, 0, ww, h);
    cairo_fill(cr);
    x += ww;
  }
  cairo_restore(cr);
}

static void dot_draw(GtkDrawingArea *a, cairo_t *cr, int w, int h, gpointer data) {
  const double *c = data;
  cairo_set_source_rgb(cr, c[0], c[1], c[2]);
  cairo_arc(cr, w / 2.0, h / 2.0, MIN(w, h) / 2.0, 0, 2 * G_PI);
  cairo_fill(cr);
}

static GtkWidget *dot(const double *rgb, int size) {
  GtkWidget *d = gtk_drawing_area_new();
  gtk_widget_set_size_request(d, size, size);
  gtk_widget_set_valign(d, GTK_ALIGN_CENTER);
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(d), dot_draw, (gpointer)rgb, NULL);
  return d;
}

/* the bar asks for 140 px but can give way down to 56 px to the name in a narrow window */
static void bar_measure(GtkWidget *w, GtkOrientation o, int for_size, int *min, int *nat, int *mb, int *nb) {
  if (o == GTK_ORIENTATION_HORIZONTAL) { *min = 56; *nat = 140; }
  else { *min = *nat = 14; }
}

static void bar_allocate(GtkWidget *w, int width, int height, int baseline) {
  GtkWidget *c = gtk_widget_get_first_child(w);
  if (c) gtk_widget_allocate(c, width, height, -1, NULL);
}

static GtkWidget *bar_of(double fr) {
  GtkWidget *b = share_new();
  share_set(b, fr);
  /* the drawing area draws only with its own allocation: size it through a holder */
  GtkWidget *hold = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_layout_manager(hold, gtk_custom_layout_new(NULL, bar_measure, bar_allocate));
  gtk_widget_set_valign(hold, GTK_ALIGN_CENTER);
  gtk_widget_set_hexpand(hold, FALSE);   /* the bar inside expands; that must not reach the row */
  gtk_box_append(GTK_BOX(hold), b);
  return hold;
}

static const double drive_rgb[3][3] = {{0.00, 0.47, 0.83}, {0.55, 0.57, 0.62}, {0.80, 0.82, 0.85}};

/* row of a list: [dot] name ... extra | bar | size | % */
static GtkWidget *ov_row(GtkWidget *list, const double *rgb, const char *name, const char *sub, const char *extra,
                         double fr, guint64 size, double pct, Node *n) {
  GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  gtk_widget_set_margin_top(h, 3); gtk_widget_set_margin_bottom(h, 3);
  gtk_widget_set_margin_start(h, 6); gtk_widget_set_margin_end(h, 6);
  gtk_box_append(GTK_BOX(h), dot(rgb, 10));
  GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_hexpand(v, TRUE);
  gtk_widget_set_size_request(v, 60, -1);   /* a narrow window shrinks the bar before the name */
  GtkWidget *nl = ov_label(name, NULL, 0);
  gtk_label_set_ellipsize(GTK_LABEL(nl), PANGO_ELLIPSIZE_MIDDLE);
  gtk_box_append(GTK_BOX(v), nl);
  if (sub) {
    GtkWidget *sl = ov_label(sub, "dim-label", 0);
    gtk_label_set_ellipsize(GTK_LABEL(sl), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_add_css_class(sl, "xp-du-sub");
    gtk_box_append(GTK_BOX(v), sl);
  }
  gtk_box_append(GTK_BOX(h), v);
  if (extra) {
    GtkWidget *el = ov_label(extra, "dim-label", 1);
    gtk_label_set_ellipsize(GTK_LABEL(el), PANGO_ELLIPSIZE_NONE);
    gtk_box_append(GTK_BOX(h), el);
  }
  gtk_box_append(GTK_BOX(h), bar_of(fr));
  char *s = xp_format_size(size), *p = g_strdup_printf("%.1f%%", pct);
  GtkWidget *szl = ov_label(s, NULL, 1);
  gtk_widget_set_size_request(szl, 80, -1);
  gtk_box_append(GTK_BOX(h), szl);
  GtkWidget *pl = ov_label(p, "dim-label", 1);
  gtk_widget_set_size_request(pl, 52, -1);
  gtk_box_append(GTK_BOX(h), pl);
  g_free(s); g_free(p);
  GtkWidget *row = gtk_list_box_row_new();
  gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), h);
  gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), n != NULL);
  if (n) {
    g_object_set_data(G_OBJECT(row), "node", n);
    gtk_widget_set_tooltip_text(row, n->dir ? "Double click to see it in the tree and map. Right click for more." :
                                              "Double click to find it in the tree. Right click for more.");
  }
  gtk_list_box_append(GTK_LIST_BOX(list), row);
  return row;
}

static void ov_activated(GtkListBox *lb, GtkListBoxRow *row, Ui *u) {
  Node *n = g_object_get_data(G_OBJECT(row), "node");
  if (!n || !u->du) return;
  int v = u->last_view >= 0 && u->last_view <= 2 ? u->last_view : 0;
  set_view(u, v);
  if (n->dir && v != 1) zoom_to(u, n);
  else if (!n->dir && v != 1 && n->parent) zoom_to(u, n->parent);
  reveal(u, n);
}

static void ov_click(GtkGestureClick *g, int np, double x, double y, Ui *u) {
  GtkWidget *lb = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
  GtkListBoxRow *row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(lb), (int)y);
  Node *n = row ? g_object_get_data(G_OBJECT(row), "node") : NULL;
  if (!n) return;
  u->selected = n;
  show_menu(u, lb, x, y);
}

static GtkWidget *ov_list(Ui *u, GtkWidget *card) {
  GtkWidget *lb = gtk_list_box_new();
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(lb), GTK_SELECTION_NONE);
  gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(lb), FALSE);
  gtk_widget_add_css_class(lb, "xp-du-list");
  g_signal_connect(lb, "row-activated", G_CALLBACK(ov_activated), u);
  GtkGesture *g = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(g), 3);
  g_signal_connect(g, "pressed", G_CALLBACK(ov_click), u);
  gtk_widget_add_controller(lb, GTK_EVENT_CONTROLLER(g));
  gtk_box_append(GTK_BOX(card), lb);
  return lb;
}

/* the biggest files anywhere: a small sorted array, one walk over the tree */
#define TOP_FILES 15
static void top_files(Node *n, Node **top, guint *nt) {
  if (!n->kids) return;
  for (guint i = 0; i < n->kids->len; i++) {
    Node *c = n->kids->pdata[i];
    if (c->dir) { top_files(c, top, nt); continue; }
    if (*nt == TOP_FILES && c->size <= top[TOP_FILES - 1]->size) break;   /* kids are sorted by size */
    guint k = *nt < TOP_FILES ? (*nt)++ : TOP_FILES - 1;
    while (k > 0 && top[k - 1]->size < c->size) { top[k] = top[k - 1]; k--; }
    top[k] = c;
  }
}

static void ov_clear(Ui *u) {
  GtkWidget *c;
  while ((c = gtk_widget_get_first_child(u->ov_box))) gtk_box_remove(GTK_BOX(u->ov_box), c);
  u->ov_dirty = TRUE;
}

static void real_clicked(GtkButton *b, Ui *u) { gtk_check_button_set_active(GTK_CHECK_BUTTON(u->real_ck), TRUE); }

static char *pct_str(guint64 part, guint64 whole) {
  return g_strdup_printf("%.0f%%", whole ? 100.0 * part / whole : 0.0);
}

static void ov_build(Ui *u) {
  XpDu *d = u->du;
  ov_clear(u);
  u->ov_dirty = FALSE;
  if (!d || !d->root) return;
  Node *root = d->root;
  char *tot = xp_format_size(root->size);

  /* where: the folder and its drive */
  GtkWidget *c = ov_card(u, NULL);
  char *dn = g_filename_display_name(d->root_path);
  gtk_box_append(GTK_BOX(c), ov_label(dn, "xp-big", 0));
  g_free(dn);
  char *line = g_strdup_printf("%s on disk in %'" G_GUINT64_FORMAT " file%s and %'" G_GUINT64_FORMAT " folder%s", tot,
                               d->files, d->files == 1 ? "" : "s", d->dirs, d->dirs == 1 ? "" : "s");
  gtk_box_append(GTK_BOX(c), ov_label(line, NULL, 0));
  g_free(line);
  struct statvfs sv;
  if (statvfs(d->root_path, &sv) == 0 && sv.f_blocks) {
    guint64 fr = sv.f_frsize ? sv.f_frsize : sv.f_bsize;
    guint64 total = (guint64)sv.f_blocks * fr, avail = (guint64)sv.f_bavail * fr;
    guint64 used = total - MIN(total, (guint64)sv.f_bfree * fr);
    guint64 here = MIN(root->size, used);
    DriveBar *db = g_new(DriveBar, 1);
    db->part[0] = here; db->part[1] = used - here; db->part[2] = total - MIN(total, used);
    GtkWidget *bar = gtk_drawing_area_new();
    gtk_widget_set_size_request(bar, -1, 16);
    gtk_widget_set_margin_top(bar, 6);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(bar), drive_draw, db, g_free);
    gtk_box_append(GTK_BOX(c), bar);
    GtkWidget *leg = gtk_flow_box_new();   /* wraps in a narrow window */
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(leg), GTK_SELECTION_NONE);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(leg), 18);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(leg), 3);
    gtk_widget_add_css_class(leg, "xp-du-legend");
    char *a = xp_format_size(here), *b = xp_format_size(used - here), *f = xp_format_size(avail), *t = xp_format_size(total);
    char *pa = pct_str(here, total), *pb = pct_str(used - here, total), *pf = pct_str(avail, total);
    char *la = g_strdup_printf("This folder  %s  (%s)", a, pa), *lb2 = g_strdup_printf("Rest of the drive  %s  (%s)", b, pb);
    char *lf = g_strdup_printf("Free  %s  (%s)", f, pf);
    const char *txt[3] = {la, lb2, lf};
    for (int i = 0; i < 3; i++) {
      GtkWidget *hb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
      gtk_box_append(GTK_BOX(hb), dot(drive_rgb[i], 10));
      GtkWidget *ll = ov_label(txt[i], NULL, 0);
      gtk_label_set_ellipsize(GTK_LABEL(ll), PANGO_ELLIPSIZE_NONE);   /* wrap the item, never cut it */
      gtk_box_append(GTK_BOX(hb), ll);
      gtk_flow_box_append(GTK_FLOW_BOX(leg), hb);
      gtk_widget_set_focusable(gtk_widget_get_parent(hb), FALSE);
    }
    gtk_box_append(GTK_BOX(c), leg);
    char *fsl = g_strdup_printf("Drive size %s%s%s%s%s", t, d->fstype ? ", " : "", d->fstype ? d->fstype : "",
                                d->fsmethod ? ", compression " : "", d->fsmethod ? d->fsmethod : "");
    gtk_box_append(GTK_BOX(c), ov_label(fsl, "dim-label", 0));
    g_free(a); g_free(b); g_free(f); g_free(t); g_free(pa); g_free(pb); g_free(pf);
    g_free(la); g_free(lb2); g_free(lf); g_free(fsl);
  }

  /* compression: the space files take against what they hold */
  if (d->fskind != XP_FSC_NONE || d->apparent > root->size + root->size / 20) {
    GtkWidget *cc = ov_card(u, d->fskind != XP_FSC_NONE ? "Compression" : "Space saved");
    char *ap = xp_format_size(d->apparent);
    if (d->fskind == XP_FSC_BTRFS && d->helper_ok) {
      static const char *an[4] = {"Not compressed", "zlib", "lzo", "zstd"};
      guint64 saved = 0;
      for (int a = 0; a < 4; a++) {
        guint64 disk = d->algo[a][0], unc = d->algo[a][1];
        if (!unc && !disk) continue;
        char *ds = xp_format_size(disk), *us = xp_format_size(unc), *t;
        if (a == 0) t = g_strdup_printf("%s  %s", an[a], ds);
        else {
          saved += unc > disk ? unc - disk : 0;
          t = g_strdup_printf("%s  %s of data in %s on disk, %.0f%% smaller", an[a], us, ds, unc ? 100.0 * (unc - MIN(unc, disk)) / unc : 0.0);
        }
        gtk_box_append(GTK_BOX(cc), ov_label(t, NULL, 0));
        g_free(ds); g_free(us); g_free(t);
      }
      char *sv2 = xp_format_size(saved);
      char *t = g_strdup_printf("Compression saves %s here. Sizes in Disk usage are the real space on disk.", sv2);
      gtk_box_append(GTK_BOX(cc), ov_label(t, "xp-ok", 0));
      g_free(sv2); g_free(t);
    } else if (d->fskind == XP_FSC_BTRFS) {
      char *t = g_strdup_printf("This btrfs drive %s. Sizes here are before compression, as the kernel tells every program but root.",
                                d->fsmethod ? "compresses new files" : "can hold compressed files");
      GtkWidget *l = ov_label(t, NULL, 0);
      gtk_label_set_wrap(GTK_LABEL(l), TRUE);
      gtk_box_append(GTK_BOX(cc), l);
      g_free(t);
      if (d->helper_err) {
        char *e = g_strdup_printf("The real size was not read: %s.", d->helper_err);
        GtkWidget *el = ov_label(e, "error", 0);
        gtk_label_set_wrap(GTK_LABEL(el), TRUE);
        gtk_box_append(GTK_BOX(cc), el);
        g_free(e);
      }
      char *hp = xp_fscomp_helper_path();
      if (hp) {
        GtkWidget *b = gtk_button_new_with_label("Show the real size on disk");
        gtk_widget_set_halign(b, GTK_ALIGN_START);
        gtk_widget_add_css_class(b, "suggested-action");
        if (!xp_fscomp_helper_auto()) gtk_widget_set_tooltip_text(b, "Asks for the administrator password once, then reads the compressed size of every file.");
        g_signal_connect(b, "clicked", G_CALLBACK(real_clicked), u);
        gtk_box_append(GTK_BOX(cc), b);
      } else {
        GtkWidget *nl = ov_label("The real size needs the small xplora-fscomp helper that comes with the Xplora packages "
                                 "(pacman, deb, rpm). The AppImage cannot run it as administrator.", "dim-label", 0);
        gtk_label_set_wrap(GTK_LABEL(nl), TRUE);
        gtk_box_append(GTK_BOX(cc), nl);
      }
      g_free(hp);
    } else {
      char *t;
      if (d->fskind == XP_FSC_F2FS)
        t = g_strdup_printf("F2FS%s%s. F2FS keeps the space it saves reserved unless it is released, so files take %s on disk here and hold %s.",
                            d->fsmethod ? " compresses with " : "", d->fsmethod ? d->fsmethod : "", tot, ap);
      else if (d->fskind != XP_FSC_NONE)
        t = g_strdup_printf("%s%s%s. Sizes here are already the real space on disk: files hold %s and take %s.",
                            xp_fscomp_kind_name(d->fskind), d->fsmethod ? " compresses with " : " can compress files",
                            d->fsmethod ? d->fsmethod : "", ap, tot);
      else
        t = g_strdup_printf("Files hold %s but take %s on disk: some are sparse (their empty parts take no space) "
                            "or compressed by the drive.", ap, tot);
      GtkWidget *l = ov_label(t, NULL, 0);
      gtk_label_set_wrap(GTK_LABEL(l), TRUE);
      gtk_box_append(GTK_BOX(cc), l);
      g_free(t);
      if (d->apparent > root->size) {
        char *sv2 = xp_format_size(d->apparent - root->size);
        char *t2 = g_strdup_printf("Saved %s", sv2);
        gtk_box_append(GTK_BOX(cc), ov_label(t2, "xp-ok", 0));
        g_free(sv2); g_free(t2);
      }
    }
    g_free(ap);
  }

  /* kinds of files */
  int order[C_N], no = 0;
  for (int k = 1; k < C_N; k++) if (d->cat_total[k] || d->cat_count[k]) order[no++] = k;
  for (int i = 1; i < no; i++) {
    int k = order[i], j = i;
    while (j > 0 && d->cat_total[order[j - 1]] < d->cat_total[k]) { order[j] = order[j - 1]; j--; }
    order[j] = k;
  }
  guint64 maxc = no ? d->cat_total[order[0]] : 0;
  if (no) {
    GtkWidget *kc = ov_card(u, "Kinds of files");
    GtkWidget *lb = ov_list(u, kc);
    for (int i = 0; i < no; i++) {
      int k = order[i];
      char *cnt = g_strdup_printf("%'" G_GUINT64_FORMAT " file%s", d->cat_count[k], d->cat_count[k] == 1 ? "" : "s");
      ov_row(lb, cat_rgb[k], cat_name[k], NULL, cnt, maxc ? (double)d->cat_total[k] / maxc : 0, d->cat_total[k],
             root->size ? 100.0 * d->cat_total[k] / root->size : 0, NULL);
      g_free(cnt);
    }
  }

  /* biggest folders right here */
  guint nd = 0;
  if (root->kids) for (guint i = 0; i < root->kids->len && nd < 10; i++) if (((Node *)root->kids->pdata[i])->dir) nd++;
  if (nd) {
    GtkWidget *fc = ov_card(u, "Biggest folders here");
    GtkWidget *lb = ov_list(u, fc);
    guint64 max = 0;
    guint shown = 0;
    for (guint i = 0; i < root->kids->len && shown < 10; i++) {
      Node *n = root->kids->pdata[i];
      if (!n->dir) continue;
      if (!max) max = n->size;
      char *nm = g_filename_display_name(n->name);
      char *cnt = g_strdup_printf("%'" G_GUINT64_FORMAT " item%s", n->items - 1, n->items == 2 ? "" : "s");
      ov_row(lb, cat_rgb[C_DIR], nm, NULL, cnt, max ? (double)n->size / max : 0, n->size,
             root->size ? 100.0 * n->size / root->size : 0, n);
      g_free(nm); g_free(cnt);
      shown++;
    }
  }

  /* biggest files anywhere below */
  Node *top[TOP_FILES];
  guint nt = 0;
  top_files(root, top, &nt);
  if (nt) {
    GtkWidget *fc = ov_card(u, "Biggest files");
    GtkWidget *lb = ov_list(u, fc);
    for (guint i = 0; i < nt; i++) {
      Node *n = top[i];
      char *nm = g_filename_display_name(n->name);
      char *dir = n->parent ? node_label(d, n->parent) : NULL;
      ov_row(lb, cat_rgb[n->cat], nm, dir, NULL, top[0]->size ? (double)n->size / top[0]->size : 0, n->size,
             root->size ? 100.0 * n->size / root->size : 0, n);
      g_free(nm); g_free(dir);
    }
  }
  g_free(tot);
}

/* ------------------------------------------------------------ views */
static gboolean have_helper(void) {
  char *h = xp_fscomp_helper_path();
  gboolean ok = h != NULL;
  g_free(h);
  return ok;
}

static void apply_view(Ui *u) {
  int v = xp_set->du_view;
  u->quiet = TRUE;
  for (int i = 0; i < 4; i++) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(u->view_btn[i]), i == v);
  u->quiet = FALSE;
  gtk_widget_set_visible(u->list_sw, v != 2);
  gtk_widget_set_visible(u->mapbox, v != 1);
  /* map only controls fade out instead of going away: they are taller than the
   * view buttons, so hiding them made the row shorter, the list jumped up and
   * bits of their text stayed on screen */
  for (int i = 0; i < 2; i++) {
    GtkWidget *w = i ? u->depth_box : u->style_dd;
    gboolean on = v == 0 || v == 2;
    gtk_widget_set_opacity(w, on ? 1 : 0);
    gtk_widget_set_can_target(w, on);
    gtk_widget_set_sensitive(w, on);
  }
  gtk_widget_set_visible(u->free_ck, (v == 0 || v == 2) && u->du && u->du->done && u->du->is_mount && u->du->fs_free);
  if (!u->sel) return;   /* still scanning */
  if (v == 3) {
    if (u->ov_dirty) ov_build(u);
    gtk_stack_set_visible_child_name(GTK_STACK(u->stack), "overview");
  } else gtk_stack_set_visible_child_name(GTK_STACK(u->stack), "result");
}

static void set_view(Ui *u, int v) {
  if (v != 3) u->last_view = v;
  if (xp_set->du_view != v) { xp_set->du_view = v; xp_settings_save_soon(); }
  apply_view(u);
}

static void view_toggled(GtkToggleButton *b, Ui *u) {
  if (u->quiet || !gtk_toggle_button_get_active(b)) return;
  for (int i = 0; i < 4; i++) if (u->view_btn[i] == GTK_WIDGET(b)) set_view(u, i);
}

static void style_changed(GObject *o, GParamSpec *ps, Ui *u) {
  int s = (int)gtk_drop_down_get_selected(GTK_DROP_DOWN(o));
  if (s < 0 || s > 1 || s == xp_set->du_style) return;
  xp_set->du_style = s;
  xp_settings_save_soon();
  gtk_widget_queue_draw(u->map);
}

static void free_toggled(GtkCheckButton *b, Ui *u) {
  if (u->quiet) return;
  xp_set->du_free = gtk_check_button_get_active(b);
  xp_settings_save_soon();
  u->lzoom = NULL;
  gtk_widget_queue_draw(u->map);
}

static void real_toggled(GtkCheckButton *b, Ui *u) {
  if (u->quiet) return;
  gboolean on = gtk_check_button_get_active(b);
  xp_set->du_btrfs_real = on;
  xp_settings_save_soon();
  if (on && !xp_fscomp_helper_auto()) u->ask_helper = TRUE;   /* asked by hand: polkit may want a password */
  rescan(u);
}

/* ------------------------------------------------------------ build */
static void legend_build(Ui *u) {
  GtkWidget *c;
  while ((c = gtk_widget_get_first_child(u->legend))) gtk_flow_box_remove(GTK_FLOW_BOX(u->legend), c);
  /* biggest kind first, in the same order as Kinds of files in the Overview */
  int ord[C_N], n = 0;
  for (int k = 1; k < C_N; k++) if (u->du->cat_total[k]) ord[n++] = k;
  for (int a = 1; a < n; a++)
    for (int b = a; b > 0 && u->du->cat_total[ord[b]] > u->du->cat_total[ord[b - 1]]; b--) { int x = ord[b]; ord[b] = ord[b - 1]; ord[b - 1] = x; }
  for (int j = 0; j < n; j++) {
    int k = ord[j];
    GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *sw = gtk_drawing_area_new();
    gtk_widget_set_size_request(sw, 10, 10);
    gtk_widget_set_valign(sw, GTK_ALIGN_CENTER);
    g_object_set_data(G_OBJECT(sw), "cat", GINT_TO_POINTER(k));
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(sw), swatch_draw, NULL, NULL);
    char *s = xp_format_size(u->du->cat_total[k]);
    char *t = g_strdup_printf("%s %s", cat_name[k], s);
    GtkWidget *l = gtk_label_new(t);
    gtk_widget_add_css_class(l, "dim-label");
    gtk_box_append(GTK_BOX(h), sw);
    gtk_box_append(GTK_BOX(h), l);
    gtk_flow_box_append(GTK_FLOW_BOX(u->legend), h);
    g_free(s); g_free(t);
  }
}

static void rebuild(Ui *u) {
  GListStore *rs = g_list_store_new(XP_TYPE_DU_ITEM);
  XpDuItem *ri = item_new(u->du, u->du->root);
  g_list_store_append(rs, ri);
  g_object_unref(ri);
  XpDu *d = du_ref(u->du);
  u->tree = gtk_tree_list_model_new(G_LIST_MODEL(rs), FALSE, FALSE, create_kids, d, (GDestroyNotify)du_unref);
  GtkSingleSelection *old = u->sel;
  u->sel = gtk_single_selection_new(G_LIST_MODEL(u->tree));
  gtk_single_selection_set_can_unselect(u->sel, TRUE);
  g_signal_connect(u->sel, "selection-changed", G_CALLBACK(sel_changed), u);
  gtk_column_view_set_model(GTK_COLUMN_VIEW(u->colview), GTK_SELECTION_MODEL(u->sel));
  if (old) g_object_unref(old);
  GtkTreeListRow *r = gtk_tree_list_model_get_row(u->tree, 0);
  if (r) { gtk_tree_list_row_set_expanded(r, TRUE); g_object_unref(r); }
  /* the first row shows selected without a selection-changed signal: the
   * menu's Open, Properties... acted on nothing until another click */
  sel_changed(NULL, 0, 0, u);
  if (!u->zoom) u->zoom = u->du->root;
  u->lzoom = NULL;
  update_zoom_label(u);
  legend_build(u);
  gtk_widget_queue_draw(u->map);
  /* the overview points at nodes; build it again from the tree as it is now */
  ov_clear(u);
  if (xp_set->du_view == 3 && gtk_widget_get_mapped(u->stack) &&
      !g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(u->stack)), "overview")) ov_build(u);
}

static gboolean tick(gpointer d) {
  Ui *u = d;
  XpDu *du = u->du;
  if (!du) { u->timer = 0; return G_SOURCE_REMOVE; }
  double secs = ((du->done ? du->t1 : g_get_monotonic_time()) - du->t0) / 1e6;
  char *s = xp_format_size(du->bytes);
  char *t = g_strdup_printf("%'" G_GUINT64_FORMAT " files, %'" G_GUINT64_FORMAT " folders, %s  (%.1f s)",
                            du->files, du->dirs, s, secs);
  if (!g_atomic_int_get(&du->done)) {
    if (g_atomic_int_get(&du->saving)) { g_free(t); t = g_strdup_printf("%'" G_GUINT64_FORMAT " files, %'" G_GUINT64_FORMAT " folders, %s. Remembering the result...", du->files, du->dirs, s); }
    gtk_label_set_text(GTK_LABEL(u->scan_l), t);
    g_free(s); g_free(t);
    return G_SOURCE_CONTINUE;
  }
  du->t1 = g_get_monotonic_time();
  secs = du->scan_us ? du->scan_us / 1e6 : (du->t1 - du->t0) / 1e6;
  g_free(t);
  char *when = NULL;
  if (du->cached && du->when) {
    GDateTime *dt = g_date_time_new_from_unix_local(du->when / G_USEC_PER_SEC);
    GDateTime *now = g_date_time_new_now_local();
    gboolean today = g_date_time_get_year(dt) == g_date_time_get_year(now) && g_date_time_get_day_of_year(dt) == g_date_time_get_day_of_year(now);
    char *ts = g_date_time_format(dt, today ? "today %H:%M" : "%d %b %Y %H:%M");
    when = g_strdup_printf(". Result remembered from %s, Scan again for a fresh one", ts);
    g_free(ts);
    g_date_time_unref(dt); g_date_time_unref(now);
  }
  char *note = NULL;
  if (du->fskind == XP_FSC_BTRFS && du->helper_ok) note = g_strdup(", real size after btrfs compression");
  else if (du->fskind == XP_FSC_BTRFS) note = g_strdup(du->helper_err ? ", btrfs sizes before compression (real size not read)" : ", btrfs sizes before compression");
  else if (du->fskind != XP_FSC_NONE && du->fsmethod) note = g_strdup_printf(", after %s compression", xp_fscomp_kind_name(du->fskind));
  t = g_strdup_printf("%'" G_GUINT64_FORMAT " file%s, %'" G_GUINT64_FORMAT " folder%s, %s on disk%s, scanned in %.1f s%s%s",
                      du->files, du->files == 1 ? "" : "s", du->dirs, du->dirs == 1 ? "" : "s", s, note ? note : "", secs,
                      du->denied ? ", some folders were not readable" : "",
                      du->partial ? " (stopped, partial result)" : when ? when : "");
  gtk_label_set_text(GTK_LABEL(u->status), t);
  g_free(s); g_free(t); g_free(note); g_free(when);
  u->zoom = NULL; u->selected = NULL; u->hover = NULL;
  u->timer = 0;
  /* the check shows what the result really is */
  u->quiet = TRUE;
  gtk_widget_set_visible(u->real_ck, du->fskind == XP_FSC_BTRFS && have_helper());
  gtk_check_button_set_active(GTK_CHECK_BUTTON(u->real_ck), du->helper_ok);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(u->free_ck), xp_set->du_free);
  u->quiet = FALSE;
  rebuild(u);
  apply_view(u);
  return G_SOURCE_REMOVE;
}

static void stop_clicked(GtkButton *b, Ui *u) { if (u->du) g_cancellable_cancel(u->du->cancel); }
static void onefs_toggled(GtkCheckButton *b, Ui *u) { g_object_set_data(G_OBJECT(u->page), "one-fs", GINT_TO_POINTER(gtk_check_button_get_active(b))); }

static guint n_scans;   /* for the tests */

void xp_du_scan(XpTab *t, GFile *root) {
  Ui *u = g_object_get_data(G_OBJECT(t->du_page), "ui");
  char *path = g_file_get_path(root);
  if (!path) { xp_toast(t->win, "Disk usage works on local folders and mounted drives."); return; }
  if (u->drop_src) { g_source_remove(u->drop_src); u->drop_src = 0; }
  if (t->du && !strcmp(t->du->root_path, path)) { g_free(path); return; }   /* keep the result */
  if (u->save_src) { g_source_remove(u->save_src); u->save_src = 0; }
  if (t->du) { xp_du_free(t->du); t->du = NULL; }
  gtk_label_set_text(GTK_LABEL(u->status), "");
  XpDu *d = g_new0(XpDu, 1);
  d->ref = 3;   /* tab + thread + page */
  d->tab = t;
  d->root_path = path;
  d->cancel = g_cancellable_new();
  d->names = g_string_chunk_new(64 * 1024);
  d->hl = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
  d->one_fs = !GPOINTER_TO_INT(g_object_get_data(G_OBJECT(u->page), "one-fs"));
  d->root = g_new0(Node, 1);
  d->root->dir = TRUE;
  d->root->items = 1;
  d->root->name = d->root_path;
  d->fskind = xp_fscomp_kind(path);
  d->force = force_next;
  if (d->fskind == XP_FSC_BTRFS && xp_set->du_btrfs_real && (u->ask_helper || xp_fscomp_helper_auto())) d->use_helper = TRUE;
  u->ask_helper = FALSE;
  d->t0 = g_get_monotonic_time();
  t->du = d;
  gones_cancel(u);
  XpDu *prev = u->du;
  u->du = d;
  u->zoom = NULL; u->selected = NULL; u->hover = NULL;
  gtk_column_view_set_model(GTK_COLUMN_VIEW(u->colview), NULL);
  g_clear_object(&u->sel);
  u->tree = NULL;
  g_array_set_size(u->rects, 0);
  u->lzoom = NULL;
  if (u->img) { cairo_surface_destroy(u->img); u->img = NULL; }
  ov_clear(u);
  if (prev) du_unref(prev);
  char *pl = g_filename_display_name(path);
  gtk_label_set_text(GTK_LABEL(u->path_l), pl);
  g_free(pl);
  gtk_label_set_text(GTK_LABEL(u->scan_l), "Starting...");
  gtk_stack_set_visible_child_name(GTK_STACK(u->stack), "scan");
  n_scans++;
  g_thread_unref(g_thread_new("xp-du", scan_thread, d));
  if (!u->timer) u->timer = g_timeout_add(200, tick, u);
}

/* A scan of a whole drive holds tens of megabytes. When the tab goes
 * elsewhere the result stays for a minute, so Back is instant, then it goes
 * and the memory is given back; coming back later reads the remembered copy
 * from the cache (see cache_save), not the drive. */
static gboolean drop_now(gpointer data) {
  Ui *u = data;
  XpTab *t = u->t;
  u->drop_src = 0;
  if (!t->du || !g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(t->stack)), "du")) return G_SOURCE_REMOVE;
  if (u->timer) { g_source_remove(u->timer); u->timer = 0; }
  gones_cancel(u);
  if (u->save_src) { g_source_remove(u->save_src); u->save_src = 0; }
  xp_du_free(t->du);   /* writes the cache again first when something was hidden or deleted */
  t->du = NULL;
  u->zoom = u->selected = u->hover = u->lzoom = NULL;
  u->hover_i = -1;
  gtk_column_view_set_model(GTK_COLUMN_VIEW(u->colview), NULL);
  g_clear_object(&u->sel);
  u->tree = NULL;
  g_array_set_size(u->rects, 0);
  if (u->img) { cairo_surface_destroy(u->img); u->img = NULL; }
  ov_clear(u);
  for (GtkWidget *c; (c = gtk_widget_get_first_child(u->legend));) gtk_flow_box_remove(GTK_FLOW_BOX(u->legend), c);
  if (u->du) { du_unref(u->du); u->du = NULL; }
  xp_trim_memory();
  return G_SOURCE_REMOVE;
}

void xp_du_left(XpTab *t) {
  Ui *u = t->du_page ? g_object_get_data(G_OBJECT(t->du_page), "ui") : NULL;
  if (!u || !t->du) return;
  if (u->drop_src) g_source_remove(u->drop_src);
  const char *e = g_getenv("XPLORA_TEST_DU_KEEP");   /* seconds, for the tests */
  u->drop_src = g_timeout_add_seconds(e ? (guint)atoi(e) : 60, drop_now, u);
}

static void ui_free(Ui *u) {
  if (u->timer) g_source_remove(u->timer);
  if (u->save_src) g_source_remove(u->save_src);
  if (u->drop_src) g_source_remove(u->drop_src);
  gones_cancel(u);
  if (u->menu) {
    g_object_remove_weak_pointer(G_OBJECT(u->menu), (gpointer *)&u->menu);
    if (gtk_widget_get_parent(u->menu)) gtk_widget_unparent(u->menu);
  }
  g_clear_object(&u->sel);
  if (u->du) du_unref(u->du);
  g_array_free(u->rects, TRUE);
  if (u->img) cairo_surface_destroy(u->img);
  g_free(u);
}

/* a fixed 260 px list left a tall window with a thin map strip under a
 * mostly empty list: the list keeps a share of the height (45% at first,
 * what the divider was dragged to afterwards) when the window changes */
static void split_fit(GtkPaned *p, GParamSpec *ps, Ui *u) {
  int max = 0, h = gtk_widget_get_height(GTK_WIDGET(p));
  g_object_get(p, "max-position", &max, NULL);
  if (h < 200 || max <= 0) return;
  u->split_max = max;
  int want = CLAMP((int)((u->split > 0 ? u->split : 0.45) * h), MIN(120, max), max);
  u->split_busy = TRUE;
  u->split_want = want;
  if (want != gtk_paned_get_position(p)) gtk_paned_set_position(p, want);
  u->split_busy = FALSE;
}

/* moved while the room for it stayed the same: the hand did it, not a
 * window resize (GTK only moves it by itself when max-position changes) */
static void split_moved(GtkPaned *p, GParamSpec *ps, Ui *u) {
  int max = 0, h = gtk_widget_get_height(GTK_WIDGET(p));
  g_object_get(p, "max-position", &max, NULL);
  if (!u->split_busy && max == u->split_max && gtk_paned_get_position(p) != u->split_want && h >= 200) u->split = (double)gtk_paned_get_position(p) / h;
}

static GtkWidget *tool_btn(const char *icon, const char *label, const char *action) {
  GtkWidget *b = gtk_button_new_from_icon_name(icon);
  gtk_widget_set_tooltip_text(b, label);
  gtk_widget_add_css_class(b, "flat");
  gtk_actionable_set_action_name(GTK_ACTIONABLE(b), action);
  return b;
}

GtkWidget *xp_du_page_new(XpTab *t) {
  Ui *u = g_new0(Ui, 1);
  u->t = t;
  u->rects = g_array_new(FALSE, FALSE, sizeof(Rect));
  u->page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class(u->page, "xp-du");
  g_object_set_data_full(G_OBJECT(u->page), "ui", u, (GDestroyNotify)ui_free);

  GSimpleActionGroup *ag = g_simple_action_group_new();
  const char *names[] = {"open", "show", "zoom-in", "zoom-out", "zoom-root", "rescan", "trash", "delete", "properties", "terminal",
                         "copy-path", "hide", "fold", "unhide-all", "less-detail", "more-detail", "fit-columns"};
  for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
    GSimpleAction *a = g_simple_action_new(names[i], NULL);
    g_signal_connect(a, "activate", G_CALLBACK(act), u);
    g_action_map_add_action(G_ACTION_MAP(ag), G_ACTION(a));
    g_object_unref(a);
  }
  gtk_widget_insert_action_group(u->page, "du", G_ACTION_GROUP(ag));
  g_object_set_data(G_OBJECT(u->page), "ag", ag);
  g_object_unref(ag);

  GtkWidget *bars = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  gtk_widget_add_css_class(bars, "xp-cmdbar");
  GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  GtkWidget *title = gtk_label_new("Disk usage");
  gtk_widget_add_css_class(title, "xp-big");
  gtk_widget_set_margin_start(title, 8); gtk_widget_set_margin_end(title, 8);
  gtk_box_append(GTK_BOX(bar), title);
  u->path_l = gtk_label_new("");
  gtk_label_set_ellipsize(GTK_LABEL(u->path_l), PANGO_ELLIPSIZE_MIDDLE);
  gtk_widget_add_css_class(u->path_l, "dim-label");
  gtk_widget_set_hexpand(u->path_l, TRUE);
  gtk_label_set_xalign(GTK_LABEL(u->path_l), 0);
  gtk_box_append(GTK_BOX(bar), u->path_l);
  gtk_box_append(GTK_BOX(bar), tool_btn("go-up-symbolic", "Zoom the map out one level", "du.zoom-out"));
  gtk_box_append(GTK_BOX(bar), tool_btn("zoom-fit-best-symbolic", "Show the whole map", "du.zoom-root"));
  gtk_box_append(GTK_BOX(bar), tool_btn("user-trash-symbolic", "Move the selected item to the Recycle Bin", "du.trash"));
  gtk_box_append(GTK_BOX(bar), tool_btn("view-refresh-symbolic", "Scan again. Results are remembered, so coming back shows the last one at once", "du.rescan"));
  u->one_fs = gtk_check_button_new_with_label("Other drives");
  gtk_widget_set_tooltip_text(u->one_fs, "Off: stay on the drive of this folder, like du -x. Applies on Rescan.");
  g_signal_connect(u->one_fs, "toggled", G_CALLBACK(onefs_toggled), u);
  gtk_box_append(GTK_BOX(bar), u->one_fs);
  gtk_box_append(GTK_BOX(bars), bar);

  /* second row: how to look at the result */
  /* view buttons and map tools wrap onto two lines in a narrow window instead
   * of making the page wider than the window (everything on the right was cut) */
  GtkWidget *flow = u->views_row = gtk_flow_box_new();
  gtk_widget_add_css_class(flow, "xp-du-views");
  gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(flow), GTK_SELECTION_NONE);
  gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(flow), 1);
  gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(flow), 2);
  gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(flow), 4);
  gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(flow), 2);
  gtk_flow_box_set_activate_on_single_click(GTK_FLOW_BOX(flow), FALSE);
  GtkWidget *vb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_widget_set_halign(vb, GTK_ALIGN_END);
  gtk_widget_set_hexpand(vb, TRUE);
  GtkWidget *seg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class(seg, "linked");
  /* index = du_view: tree and map, tree, map, overview; shown overview first */
  static const char *vl[4] = {"Tree and map", "Tree", "Map", "Overview"};
  static const char *vi[4] = {"view-dual-symbolic", "view-list-symbolic", "view-grid-symbolic", "drive-harddisk-symbolic"};
  static const char *vt[4] = {"The folder tree on top, the map of boxes below", "Only the folder tree, sorted by size",
                              "Only the map: every box is as big as the space it takes", "The drive, kinds of files, biggest folders and files"};
  static const int vorder[4] = {3, 0, 1, 2};
  for (int k = 0; k < 4; k++) {
    int i = vorder[k];
    GtkWidget *b = gtk_toggle_button_new();
    GtkWidget *hb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_append(GTK_BOX(hb), gtk_image_new_from_icon_name(vi[i]));
    gtk_box_append(GTK_BOX(hb), gtk_label_new(vl[i]));
    gtk_button_set_child(GTK_BUTTON(b), hb);
    gtk_widget_set_tooltip_text(b, vt[i]);
    if (k) gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(b), GTK_TOGGLE_BUTTON(u->view_btn[vorder[0]]));
    g_signal_connect(b, "toggled", G_CALLBACK(view_toggled), u);
    u->view_btn[i] = b;
    gtk_box_append(GTK_BOX(seg), b);
  }
  gtk_flow_box_append(GTK_FLOW_BOX(flow), seg);
  u->real_ck = gtk_check_button_new_with_label("Real size after compression");
  gtk_widget_set_tooltip_text(u->real_ck, "btrfs tells programs the size before compression. On: read the real space every "
                                          "file takes with the xplora-fscomp helper (system permission, your own file rights).");
  gtk_widget_set_visible(u->real_ck, FALSE);
  u->quiet = TRUE;
  gtk_check_button_set_active(GTK_CHECK_BUTTON(u->real_ck), xp_set->du_btrfs_real);
  u->quiet = FALSE;
  g_signal_connect(u->real_ck, "toggled", G_CALLBACK(real_toggled), u);
  gtk_box_append(GTK_BOX(vb), u->real_ck);
  u->free_ck = gtk_check_button_new_with_label("Free space");
  gtk_widget_set_tooltip_text(u->free_ck, "Show the free space of the drive as one more box in the map");
  gtk_widget_set_visible(u->free_ck, FALSE);
  g_signal_connect(u->free_ck, "toggled", G_CALLBACK(free_toggled), u);
  gtk_box_append(GTK_BOX(vb), u->free_ck);
  u->depth_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class(u->depth_box, "linked");
  gtk_widget_set_tooltip_text(u->depth_box, "How many levels of folders the map draws inside each other. "
                                            "Fewer levels make a full drive easier to read; double click a box to go inside.");
  GtkWidget *dm = gtk_button_new_with_label("\u2212"), *dp = gtk_button_new_with_label("+");
  gtk_widget_set_tooltip_text(dm, "Less detail: fewer levels of folders");
  gtk_widget_set_tooltip_text(dp, "More detail: more levels of folders");
  gtk_actionable_set_action_name(GTK_ACTIONABLE(dm), "du.less-detail");
  gtk_actionable_set_action_name(GTK_ACTIONABLE(dp), "du.more-detail");
  u->depth_l = gtk_label_new("");
  gtk_label_set_width_chars(GTK_LABEL(u->depth_l), 9);
  gtk_widget_add_css_class(u->depth_l, "xp-du-depth");
  gtk_box_append(GTK_BOX(u->depth_box), dm);
  gtk_box_append(GTK_BOX(u->depth_box), u->depth_l);
  gtk_box_append(GTK_BOX(u->depth_box), dp);
  gtk_box_append(GTK_BOX(vb), u->depth_box);
  depth_update(u);
  const char *styles[] = {"Boxes with names", "Cushions", NULL};
  u->style_dd = gtk_drop_down_new_from_strings(styles);
  gtk_widget_set_tooltip_text(u->style_dd, "Map style. Boxes: folders are frames with their name and size, files inside. "
                                           "Cushions: only files, shaded by kind.");
  gtk_drop_down_set_selected(GTK_DROP_DOWN(u->style_dd), CLAMP(xp_set->du_style, 0, 1));
  g_signal_connect(u->style_dd, "notify::selected", G_CALLBACK(style_changed), u);
  gtk_box_append(GTK_BOX(vb), u->style_dd);
  gtk_flow_box_append(GTK_FLOW_BOX(flow), vb);
  for (GtkWidget *c = gtk_widget_get_first_child(flow); c; c = gtk_widget_get_next_sibling(c)) gtk_widget_set_focusable(c, FALSE);
  gtk_box_append(GTK_BOX(bars), flow);
  gtk_box_append(GTK_BOX(u->page), bars);

  u->stack = gtk_stack_new();
  gtk_widget_set_vexpand(u->stack, TRUE);
  /* scanning page */
  GtkWidget *sc = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_set_valign(sc, GTK_ALIGN_CENTER);
  gtk_widget_set_halign(sc, GTK_ALIGN_CENTER);
  GtkWidget *sp = gtk_spinner_new();
  gtk_spinner_start(GTK_SPINNER(sp));
  gtk_widget_set_size_request(sp, 32, 32);
  gtk_box_append(GTK_BOX(sc), sp);
  GtkWidget *sl = gtk_label_new("Scanning");
  gtk_widget_add_css_class(sl, "xp-big");
  gtk_box_append(GTK_BOX(sc), sl);
  u->scan_l = gtk_label_new("");
  gtk_widget_add_css_class(u->scan_l, "dim-label");
  gtk_box_append(GTK_BOX(sc), u->scan_l);
  GtkWidget *stop = gtk_button_new_with_label("Stop");
  gtk_widget_set_halign(stop, GTK_ALIGN_CENTER);
  g_signal_connect(stop, "clicked", G_CALLBACK(stop_clicked), u);
  gtk_box_append(GTK_BOX(sc), stop);
  gtk_stack_add_named(GTK_STACK(u->stack), sc, "scan");

  /* result page: list on top, treemap below */
  GtkWidget *paned = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
  u->colview = gtk_column_view_new(NULL);
  g_signal_connect(u->colview, "map", G_CALLBACK(xp_colview_ellipsize_titles), NULL);
  GtkEventController *tk = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(tk, GTK_PHASE_CAPTURE);
  g_signal_connect(tk, "key-pressed", G_CALLBACK(tree_key), u);
  gtk_widget_add_controller(u->colview, tk);
  gtk_widget_add_css_class(u->colview, "xp-files");
  u->cols[0] = add_col(u, "Name", G_CALLBACK(name_setup), G_CALLBACK(name_bind), 0, du_col_def[0]);
  u->cols[1] = add_col(u, "Share", G_CALLBACK(bar_setup), G_CALLBACK(bar_bind), 0, du_col_def[1]);
  u->cols[2] = add_col(u, "%", G_CALLBACK(text_setup), G_CALLBACK(text_bind), 1, du_col_def[2]);
  u->cols[3] = add_col(u, "Size", G_CALLBACK(text_setup), G_CALLBACK(text_bind), 0, du_col_def[3]);
  u->cols[4] = add_col(u, "Items", G_CALLBACK(text_setup), G_CALLBACK(text_bind), 2, du_col_def[4]);
  g_signal_connect(u->colview, "activate", G_CALLBACK(row_activate), u);
  GtkGesture *lg = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(lg), 3);
  g_signal_connect(lg, "pressed", G_CALLBACK(list_click), u);
  gtk_widget_add_controller(u->colview, GTK_EVENT_CONTROLLER(lg));
  GtkGesture *hg = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(hg), 3);
  gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(hg), GTK_PHASE_CAPTURE);
  g_signal_connect(hg, "pressed", G_CALLBACK(header_click), u);
  gtk_widget_add_controller(u->colview, GTK_EVENT_CONTROLLER(hg));
  GtkWidget *ls = u->list_sw = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(ls), u->colview);
  /* columns fit the width (long names get ellipsized) until a border is dragged */
  du_cols_restore(u);
  for (int i = 0; i < 5; i++) g_signal_connect(u->cols[i], "notify::fixed-width", G_CALLBACK(du_col_width_changed), u);
  gtk_widget_set_size_request(ls, -1, 120);
  gtk_paned_set_start_child(GTK_PANED(paned), ls);
  gtk_paned_set_resize_start_child(GTK_PANED(paned), TRUE);

  GtkWidget *mapbox = u->mapbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  u->zoom_l = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(u->zoom_l), 0);
  gtk_label_set_ellipsize(GTK_LABEL(u->zoom_l), PANGO_ELLIPSIZE_MIDDLE);
  gtk_widget_add_css_class(u->zoom_l, "dim-label");
  gtk_widget_set_margin_start(u->zoom_l, 8);
  gtk_box_append(GTK_BOX(mapbox), u->zoom_l);
  u->map = gtk_drawing_area_new();
  gtk_widget_set_vexpand(u->map, TRUE);
  gtk_widget_set_size_request(u->map, -1, 120);
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(u->map), map_draw, u, NULL);
  gtk_widget_set_has_tooltip(u->map, TRUE);
  g_signal_connect(u->map, "query-tooltip", G_CALLBACK(map_tooltip), u);
  GtkEventController *mm = gtk_event_controller_motion_new();
  g_signal_connect(mm, "motion", G_CALLBACK(map_motion), u);
  g_signal_connect(mm, "leave", G_CALLBACK(map_leave), u);
  gtk_widget_add_controller(u->map, mm);
  GtkGesture *mg = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(mg), 0);
  g_signal_connect(mg, "pressed", G_CALLBACK(map_click), u);
  gtk_widget_add_controller(u->map, GTK_EVENT_CONTROLLER(mg));
  gtk_box_append(GTK_BOX(mapbox), u->map);
  /* a flow box wraps, so many categories never force the page wider than the window */
  u->legend = gtk_flow_box_new();
  gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(u->legend), GTK_SELECTION_NONE);
  gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(u->legend), 14);
  gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(u->legend), 12);
  gtk_widget_set_can_focus(u->legend, FALSE);
  gtk_widget_set_margin_start(u->legend, 8);
  gtk_widget_set_margin_bottom(u->legend, 4);
  gtk_box_append(GTK_BOX(mapbox), u->legend);
  gtk_paned_set_end_child(GTK_PANED(paned), mapbox);
  gtk_paned_set_shrink_end_child(GTK_PANED(paned), FALSE);
  gtk_paned_set_shrink_start_child(GTK_PANED(paned), FALSE);
  gtk_paned_set_position(GTK_PANED(paned), 260);
  g_signal_connect(paned, "notify::max-position", G_CALLBACK(split_fit), u);
  g_signal_connect(paned, "notify::position", G_CALLBACK(split_moved), u);
  gtk_stack_add_named(GTK_STACK(u->stack), paned, "result");
  /* overview page, built when it is first shown */
  GtkWidget *os = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(os), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  u->ov_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_add_css_class(u->ov_box, "xp-du-ov");
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(os), u->ov_box);
  gtk_stack_add_named(GTK_STACK(u->stack), os, "overview");
  u->ov_dirty = TRUE;
  u->hover_i = -1;
  u->last_view = xp_set->du_view <= 2 ? xp_set->du_view : 0;
  gtk_box_append(GTK_BOX(u->page), u->stack);

  u->status = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(u->status), 0);
  gtk_widget_add_css_class(u->status, "xp-status");
  gtk_widget_set_margin_start(u->status, 8);
  gtk_widget_set_margin_end(u->status, 8);
  /* the long "Result remembered from..." line made the page wider than a narrow window */
  gtk_label_set_ellipsize(GTK_LABEL(u->status), PANGO_ELLIPSIZE_END);
  gtk_box_append(GTK_BOX(u->page), u->status);
  apply_view(u);
  /* when the window is at its smallest the content area is narrower than the page:
     scroll sideways instead of cutting the right edge off */
  GtkWidget *outer = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(outer), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(outer), u->page);
  g_object_set_data(G_OBJECT(outer), "ui", u);
  return outer;
}

/* ------------------------------------------------------------ tests */
static guint count_rows(GtkWidget *w) {
  guint n = 0;
  for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
    if (GTK_IS_LIST_BOX_ROW(c)) n++;
    else n += count_rows(c);
  }
  return n;
}

static void dump_labels(GtkWidget *w, GString *s) {
  for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
    if (GTK_IS_LABEL(c)) { g_string_append(s, gtk_label_get_text(GTK_LABEL(c))); g_string_append_c(s, '|'); }
    else dump_labels(c, s);
  }
}

static Node *find_name(Node *n, const char *name) {
  if (n->parent && !strcmp(n->name, name)) return n;
  if (n->kids) for (guint i = 0; i < n->kids->len; i++) { Node *r = find_name(n->kids->pdata[i], name); if (r) return r; }
  return NULL;
}

void xp_du_test(XpTab *t, const char *cmd) {
  Ui *u = t->du_page ? g_object_get_data(G_OBJECT(t->du_page), "ui") : NULL;
  if (!u) { printf("XPDU none\n"); fflush(stdout); return; }
  if (g_str_has_prefix(cmd, "view ")) set_view(u, CLAMP(atoi(cmd + 5), 0, 3));
  else if (g_str_has_prefix(cmd, "style ")) gtk_drop_down_set_selected(GTK_DROP_DOWN(u->style_dd), CLAMP(atoi(cmd + 6), 0, 1));
  else if (g_str_has_prefix(cmd, "real ")) gtk_check_button_set_active(GTK_CHECK_BUTTON(u->real_ck), atoi(cmd + 5) != 0);
  else if (g_str_has_prefix(cmd, "zoom ") && u->du && u->du->done) { Node *n = find_name(u->du->root, cmd + 5); if (n) zoom_to(u, n); }
  else if ((g_str_has_prefix(cmd, "hide ") || g_str_has_prefix(cmd, "fold ")) && u->du && u->du->done) {
    Node *n = find_name(u->du->root, cmd + 5);
    if (n) { u->selected = n; GAction *a = g_action_map_lookup_action(G_ACTION_MAP(g_object_get_data(G_OBJECT(u->page), "ag")), cmd[0] == 'h' ? "hide" : "fold"); g_action_activate(a, NULL); }
  } else if ((!strcmp(cmd, "unhide") || !strcmp(cmd, "less") || !strcmp(cmd, "more") || !strcmp(cmd, "rescan")) && u->du && u->du->done) {
    const char *an = !strcmp(cmd, "unhide") ? "unhide-all" : !strcmp(cmd, "less") ? "less-detail" : !strcmp(cmd, "more") ? "more-detail" : "rescan";
    g_action_activate(g_action_map_lookup_action(G_ACTION_MAP(g_object_get_data(G_OBJECT(u->page), "ag")), an), NULL);
  } else if (g_str_has_prefix(cmd, "free ")) gtk_check_button_set_active(GTK_CHECK_BUTTON(u->free_ck), atoi(cmd + 5) != 0);
  else if (g_str_has_prefix(cmd, "ovactivate ") && u->du) {
    /* activate the overview row whose name is given */
    Node *n = find_name(u->du->root, cmd + 11);
    if (n) {
      GtkListBoxRow *row = NULL;
      GSList *todo = g_slist_prepend(NULL, u->ov_box);
      while (todo && !row) {
        GtkWidget *w = todo->data;
        todo = g_slist_delete_link(todo, todo);
        for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
          if (GTK_IS_LIST_BOX_ROW(c) && g_object_get_data(G_OBJECT(c), "node") == n) { row = GTK_LIST_BOX_ROW(c); break; }
          todo = g_slist_prepend(todo, c);
        }
      }
      g_slist_free(todo);
      if (row) g_signal_emit_by_name(gtk_widget_get_parent(GTK_WIDGET(row)), "row-activated", row);
    }
  } else if (!strcmp(cmd, "dump")) {
    XpDu *d = u->du;
    int ghost = 0, deepest = 0;
    for (guint i = 0; i < u->rects->len; i++) {
      Rect *r = &g_array_index(u->rects, Rect, i);
      if (r->n->ghost) ghost = 1;
      deepest = MAX(deepest, r->depth);
    }
    GString *ov = g_string_new(NULL);
    dump_labels(u->ov_box, ov);
    for (char *q = ov->str; *q; q++) if (*q == ' ') *q = '_';
    char *er = g_strdup(d && d->helper_err ? d->helper_err : "-"), *me = g_strdup(d && d->fsmethod ? d->fsmethod : "-");
    for (char *q = er; *q; q++) if (*q == ' ' || *q == '\n') *q = '_';
    for (char *q = me; *q; q++) if (*q == ' ') *q = '_';
    /* on screen column widths, list width, and whether they stretch */
    GString *cw = g_string_new(NULL);
    GtkWidget *hd = gtk_widget_get_first_child(u->colview);
    while (hd && g_strcmp0(gtk_widget_get_css_name(hd), "header")) hd = gtk_widget_get_next_sibling(hd);
    for (GtkWidget *ti = hd ? gtk_widget_get_first_child(hd) : NULL; ti; ti = gtk_widget_get_next_sibling(ti))
      g_string_append_printf(cw, "%d,", gtk_widget_get_width(ti));
    g_string_append_printf(cw, "%d/%d", gtk_widget_get_width(u->colview), gtk_widget_get_width(u->list_sw));
    GtkWidget *pn = gtk_widget_get_parent(u->list_sw);
    int pmax = 0;
    g_object_get(pn, "max-position", &pmax, NULL);
    {
      GString *mw = g_string_new(NULL);
      GtkWidget *ws[] = {u->page, gtk_widget_get_first_child(u->page), u->views_row, u->stack, u->list_sw, u->mapbox, u->ov_box};
      for (guint k = 0; k < G_N_ELEMENTS(ws); k++) {
        int mn = 0;
        if (ws[k]) gtk_widget_measure(ws[k], GTK_ORIENTATION_HORIZONTAL, -1, &mn, NULL, NULL, NULL);
        g_string_append_printf(mw, "%d,", mn);
      }
      for (GtkWidget *c = gtk_widget_get_first_child(u->stack); c; c = gtk_widget_get_next_sibling(c)) {
        int mn = 0; gtk_widget_measure(c, GTK_ORIENTATION_HORIZONTAL, -1, &mn, NULL, NULL, NULL);
        g_string_append_printf(mw, "s%d,", mn);
      }
      printf("XPDU minw=%s ", mw->str);
      g_string_free(mw, TRUE);
    }
    printf("cw=%s sized=%d vbh=%d split=%d/%d/%d ", cw->str, u->cols_sized, gtk_widget_get_height(u->views_row),
           gtk_paned_get_position(GTK_PANED(pn)), pmax, (int)(u->split * 100));
    g_string_free(cw, TRUE);
    printf("view=%d page=%s style=%d list=%d map=%d rects=%u zoom=%s sel=%s ovrows=%u realvis=%d real=%d done=%d "
           "fskind=%d helper=%d use_helper=%d size=%" G_GUINT64_FORMAT " apparent=%" G_GUINT64_FORMAT " files=%" G_GUINT64_FORMAT
           " algo=%" G_GUINT64_FORMAT ",%" G_GUINT64_FORMAT ",%" G_GUINT64_FORMAT ",%" G_GUINT64_FORMAT " err=%s method=%s scans=%u cached=%d mount=%d ghost=%d freevis=%d hidden=%u depth=%d deepest=%d ov=%s\n",
           xp_set->du_view, gtk_stack_get_visible_child_name(GTK_STACK(u->stack)), xp_set->du_style,
           gtk_widget_get_visible(u->list_sw), gtk_widget_get_visible(u->mapbox), u->rects->len,
           u->zoom ? u->zoom->name : "-", u->selected ? u->selected->name : "-", count_rows(u->ov_box),
           gtk_widget_get_visible(u->real_ck), gtk_check_button_get_active(GTK_CHECK_BUTTON(u->real_ck)),
           d ? d->done : -1, d ? d->fskind : -1, d ? d->helper_ok : -1, d ? d->use_helper : -1, d ? d->root->size : 0,
           d ? d->apparent : 0, d ? d->files : 0, d ? d->algo[3][0] : 0, d ? d->algo[3][1] : 0, d ? d->algo[0][0] : 0,
           d ? d->algo[1][0] + d->algo[2][0] : 0, er, me, n_scans, d ? d->cached : -1, d ? d->is_mount : -1, ghost,
           gtk_widget_get_visible(u->free_ck), d ? d->n_hidden : 0, xp_set->du_depth, deepest, ov->str);
    fflush(stdout);
    g_free(er); g_free(me);
    g_string_free(ov, TRUE);
  }
}
