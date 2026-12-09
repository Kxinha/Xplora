/* Disk usage, in the spirit of WinDirStat/QDirStat: a fast scan thread,
 * a size sorted tree and a squarified treemap colored by file kind. */
#define _GNU_SOURCE
#include "xplora.h"
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/vfs.h>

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
} Node;

struct _XpDu {
  gint ref;
  XpTab *tab;
  char *root_path;
  GCancellable *cancel;
  Node *root;
  GStringChunk *names;
  guint64 files, dirs, bytes, denied;
  guint64 cat_total[C_N];
  gboolean done, one_fs;
  gint64 t0, t1;
  GHashTable *hl;
};

typedef struct { double x, y, w, h; Node *n; guint end; } Rect;   /* end: index after its subtree */

typedef struct {
  XpTab *t;
  XpDu *du;
  GtkWidget *page, *stack, *status, *path_l, *scan_l, *colview, *map, *legend, *one_fs, *zoom_l;
  GtkTreeListModel *tree;
  GtkSingleSelection *sel;
  Node *zoom, *selected, *hover;
  GArray *rects;
  int lw, lh, lscale; Node *lzoom;
  cairo_surface_t *img;  /* the drawn map, so hovering and redraws only paint one picture */
  guint timer;
  GSList *gones;         /* Gone*, deletions being waited for */
  GtkWidget *menu;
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

static void scan_dir(XpDu *d, Node *n, int fd, dev_t dev) {
  DIR *dir = fdopendir(fd);
  if (!dir) { close(fd); return; }
  struct dirent *e;
  while ((e = readdir(dir))) {
    if (g_cancellable_is_cancelled(d->cancel)) break;
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    struct stat st;
    if (fstatat(fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
    Node *c = g_new0(Node, 1);
    c->parent = n;
    c->name = g_string_chunk_insert(d->names, e->d_name);
    c->cat = categorize(e->d_name, &st);
    c->items = 1;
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
      gboolean count = TRUE;
      if (st.st_nlink > 1 && !S_ISDIR(st.st_mode)) {
        guint64 *k = g_new(guint64, 1);
        *k = ((guint64)st.st_dev << 40) ^ st.st_ino;
        if (!g_hash_table_add(d->hl, k)) count = FALSE;
      }
      c->size = count ? (guint64)st.st_blocks * 512 : 0;
      __atomic_add_fetch(&d->files, 1, __ATOMIC_RELAXED);
      __atomic_add_fetch(&d->bytes, c->size, __ATOMIC_RELAXED);
    }
    if (!n->kids) n->kids = g_ptr_array_new();
    g_ptr_array_add(n->kids, c);
  }
  closedir(dir);
  /* totals and order */
  if (n->kids) {
    for (guint i = 0; i < n->kids->len; i++) {
      Node *c = n->kids->pdata[i];
      n->size += c->size;
      n->items += c->items;
    }
    g_ptr_array_sort(n->kids, cmp_size);
  }
}

static void cat_totals(XpDu *d, Node *n) {
  if (!n->kids) { if (!n->dir) d->cat_total[n->cat] += n->size; return; }
  for (guint i = 0; i < n->kids->len; i++) cat_totals(d, n->kids->pdata[i]);
}

static gpointer scan_thread(gpointer data) {
  XpDu *d = data;
  struct stat st;
  int fd = open(d->root_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd >= 0 && fstat(fd, &st) == 0) {
    d->root->size = (guint64)st.st_blocks * 512;
    scan_dir(d, d->root, fd, st.st_dev);
  } else if (fd >= 0) close(fd);
  cat_totals(d, d->root);
  g_hash_table_destroy(d->hl);
  d->hl = NULL;
  g_atomic_int_set(&d->done, TRUE);
  du_unref(d);
  return NULL;
}

static void free_node(Node *n) {
  if (n->kids) { for (guint i = 0; i < n->kids->len; i++) free_node(n->kids->pdata[i]); g_ptr_array_free(n->kids, TRUE); }
  g_free(n);
}

static void du_unref(XpDu *d) {
  if (!g_atomic_int_dec_and_test(&d->ref)) return;
  free_node(d->root);
  g_string_chunk_free(d->names);
  if (d->hl) g_hash_table_destroy(d->hl);
  g_object_unref(d->cancel);
  g_free(d->root_path);
  g_free(d);
}

void xp_du_free(XpDu *d) {
  if (!d) return;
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
}

static void bar_setup(GtkSignalListItemFactory *f, GtkListItem *li, gpointer d) {
  GtkWidget *b = gtk_progress_bar_new();
  gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
  gtk_widget_add_css_class(b, "xp-du-bar");
  gtk_list_item_set_child(li, b);
}
static void bar_bind(GtkSignalListItemFactory *f, GtkListItem *li, gpointer d) {
  Node *n = row_node(li);
  if (!n) return;
  double fr = n->parent && n->parent->size ? (double)n->size / n->parent->size : 1.0;
  gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(gtk_list_item_get_child(li)), fr);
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

/* ------------------------------------------------------------ treemap */
static guint add_rect(Ui *u, Node *n, double x, double y, double w, double h) {
  Rect r = {x, y, w, h, n, 0};
  g_array_append_val(u->rects, r);
  return u->rects->len - 1;
}

static void lay(Ui *u, Node *n, double x, double y, double w, double h);

static void squarify(Ui *u, GPtrArray *k, double x, double y, double w, double h) {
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
      if (horiz) lay(u, c, x, y + off, t, len); else lay(u, c, x + off, y, len, t);
      off += len;
    }
    if (horiz) { x += t; w -= t; } else { y += t; h -= t; }
    remaining -= sum / scale;
    i = j;
  }
}

static void lay(Ui *u, Node *n, double x, double y, double w, double h) {
  if (w < 0.5 || h < 0.5) return;
  guint k = add_rect(u, n, x, y, w, h);
  if (n->kids && n->kids->len && w * h >= 9) squarify(u, n->kids, x, y, w, h);
  g_array_index(u->rects, Rect, k).end = u->rects->len;
}

static void map_paint(Ui *u, cairo_t *cr);

static void map_draw(GtkDrawingArea *a, cairo_t *cr, int w, int h, gpointer d) {
  Ui *u = d;
  if (!u->du || !u->du->done || !u->zoom) return;
  int sc = gtk_widget_get_scale_factor(GTK_WIDGET(a));
  if (u->lw != w || u->lh != h || u->lzoom != u->zoom || u->lscale != sc || !u->img) {
    g_array_set_size(u->rects, 0);
    lay(u, u->zoom, 0, 0, w, h);
    u->lw = w; u->lh = h; u->lzoom = u->zoom; u->lscale = sc;
    /* Every leaf is a gradient; with the software renderer GTK replays the whole
     * drawing whenever anything over the map changes, which made hovering slow on
     * big disks. Draw it once into a picture and show that. */
    if (u->img) cairo_surface_destroy(u->img);
    u->img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w * sc, h * sc);
    cairo_surface_set_device_scale(u->img, sc, sc);
    cairo_t *ic = cairo_create(u->img);
    map_paint(u, ic);
    cairo_destroy(ic);
  }
  cairo_set_source_surface(cr, u->img, 0, 0);
  cairo_paint(cr);
  if (u->selected) {
    for (Node *s = u->selected; s; s = s->parent) {
      for (guint i = 0; i < u->rects->len; i++) {
        Rect *r = &g_array_index(u->rects, Rect, i);
        if (r->n != s) continue;
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_set_line_width(cr, 3);
        cairo_rectangle(cr, r->x + 1.5, r->y + 1.5, MAX(1, r->w - 3), MAX(1, r->h - 3));
        cairo_stroke_preserve(cr);
        cairo_set_source_rgb(cr, 0, 0, 0);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);
        return;
      }
    }
  }
}

static void map_paint(Ui *u, cairo_t *cr) {
  for (guint i = 0; i < u->rects->len; i++) {
    Rect *r = &g_array_index(u->rects, Rect, i);
    gboolean leaf = !r->n->kids || !r->n->kids->len || (i + 1 < u->rects->len ? g_array_index(u->rects, Rect, i + 1).n->parent != r->n : TRUE);
    if (!leaf) continue;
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
}

static Node *node_at(Ui *u, double x, double y) {
  if (!u->rects) return NULL;
  /* rects are parent first, then its children: step into the one under the
   * pointer and skip whole subtrees otherwise, instead of testing all of them */
  Node *hit = NULL;
  for (guint i = 0; i < u->rects->len;) {
    Rect *r = &g_array_index(u->rects, Rect, i);
    if (x >= r->x && y >= r->y && x < r->x + r->w && y < r->y + r->h) { hit = r->n; i++; }
    else i = MAX(r->end, i + 1);
  }
  return hit;
}

static gboolean map_tooltip(GtkWidget *wd, int x, int y, gboolean kb, GtkTooltip *tip, Ui *u) {
  Node *n = node_at(u, x, y);
  if (!n || !u->du) return FALSE;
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
  Node *n = node_at(u, x, y);
  if (n == u->hover) return;
  u->hover = n;
  if (!n) { update_zoom_label(u); return; }
  char *p = node_label(u->du, n), *s = xp_format_size(n->size);
  char *t = g_strdup_printf("%s, %s, %s", p, s, n->dir ? "folder" : cat_name[n->cat]);
  gtk_label_set_text(GTK_LABEL(u->zoom_l), t);
  g_free(p); g_free(s); g_free(t);
}

static void map_leave(GtkEventControllerMotion *c, Ui *u) {
  u->hover = NULL;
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

static gboolean check_gone(gpointer d) {
  Gone *g = d;
  Ui *u = g->u;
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
  Node *keep = had ? par : u->selected;
  rebuild(u);          /* the rows let go of the old nodes first */
  n->parent = NULL;
  free_node(n);
  if (keep) reveal(u, keep);
  return G_SOURCE_REMOVE;
}

static void act(GSimpleAction *a, GVariant *v, gpointer d) {
  Ui *u = d;
  const char *name = g_action_get_name(G_ACTION(a));
  Node *n = u->selected;
  if (!u->du || !u->du->done) return;
  if (!strcmp(name, "zoom-out")) { if (u->zoom && u->zoom->parent) zoom_to(u, u->zoom->parent); return; }
  if (!strcmp(name, "zoom-root")) { zoom_to(u, u->du->root); return; }
  if (!strcmp(name, "rescan")) {
    GFile *f = g_file_new_for_path(u->du->root_path);
    XpDu *old = u->t->du;
    u->t->du = NULL;
    if (old) xp_du_free(old);
    xp_du_scan(u->t, f);
    g_object_unref(f);
    return;
  }
  if (!n) return;
  char *p = node_path(u->du, n);
  GFile *f = g_file_new_for_path(p);
  if (!strcmp(name, "open")) open_node(u, n);
  else if (!strcmp(name, "zoom-in")) zoom_to(u, n);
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
  gtk_widget_set_parent(u->menu, w);
  /* the list or the map going away takes its menu along */
  g_signal_connect_object(w, "destroy", G_CALLBACK(gtk_widget_unparent), u->menu, G_CONNECT_SWAPPED);
  gtk_popover_set_has_arrow(GTK_POPOVER(u->menu), FALSE);
  gtk_popover_set_pointing_to(GTK_POPOVER(u->menu), &(GdkRectangle){(int)x, (int)y, 1, 1});
  gtk_popover_popup(GTK_POPOVER(u->menu));
  g_object_unref(m); g_object_unref(s2); g_object_unref(s3);
}

static void map_click(GtkGestureClick *g, int np, double x, double y, Ui *u) {
  Node *n = node_at(u, x, y);
  if (!n) return;
  guint b = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g));
  reveal(u, n);
  if (b == 3) show_menu(u, u->map, x, y);
  else if (np == 2) { if (n->dir) zoom_to(u, n); else open_node(u, n); }
}

static void list_click(GtkGestureClick *g, int np, double x, double y, Ui *u) {
  /* select the row under the pointer first */
  GtkWidget *pick = gtk_widget_pick(u->colview, x, y, GTK_PICK_DEFAULT);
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

/* ------------------------------------------------------------ build */
static void legend_build(Ui *u) {
  GtkWidget *c;
  while ((c = gtk_widget_get_first_child(u->legend))) gtk_flow_box_remove(GTK_FLOW_BOX(u->legend), c);
  for (int k = 1; k < C_N; k++) {
    if (!u->du->cat_total[k]) continue;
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
  if (!u->zoom) u->zoom = u->du->root;
  u->lzoom = NULL;
  update_zoom_label(u);
  legend_build(u);
  gtk_widget_queue_draw(u->map);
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
    gtk_label_set_text(GTK_LABEL(u->scan_l), t);
    g_free(s); g_free(t);
    return G_SOURCE_CONTINUE;
  }
  du->t1 = g_get_monotonic_time();
  secs = (du->t1 - du->t0) / 1e6;
  g_free(t);
  t = g_strdup_printf("%'" G_GUINT64_FORMAT " file%s, %'" G_GUINT64_FORMAT " folder%s, %s on disk, scanned in %.1f s%s%s",
                      du->files, du->files == 1 ? "" : "s", du->dirs, du->dirs == 1 ? "" : "s", s, secs, du->denied ? ", some folders were not readable" : "",
                      g_cancellable_is_cancelled(du->cancel) ? " (stopped, partial result)" : "");
  gtk_label_set_text(GTK_LABEL(u->status), t);
  g_free(s); g_free(t);
  u->zoom = NULL; u->selected = NULL; u->hover = NULL;
  rebuild(u);
  gtk_stack_set_visible_child_name(GTK_STACK(u->stack), "result");
  u->timer = 0;
  return G_SOURCE_REMOVE;
}

static void stop_clicked(GtkButton *b, Ui *u) { if (u->du) g_cancellable_cancel(u->du->cancel); }
static void onefs_toggled(GtkCheckButton *b, Ui *u) { g_object_set_data(G_OBJECT(u->page), "one-fs", GINT_TO_POINTER(gtk_check_button_get_active(b))); }

void xp_du_scan(XpTab *t, GFile *root) {
  Ui *u = g_object_get_data(G_OBJECT(t->du_page), "ui");
  char *path = g_file_get_path(root);
  if (!path) { xp_toast(t->win, "Disk usage works on local folders and mounted drives."); return; }
  if (t->du && !strcmp(t->du->root_path, path)) { g_free(path); return; }   /* keep the result */
  if (t->du) { xp_du_free(t->du); t->du = NULL; }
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
  d->root->name = d->root_path;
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
  if (prev) du_unref(prev);
  char *pl = g_filename_display_name(path);
  gtk_label_set_text(GTK_LABEL(u->path_l), pl);
  g_free(pl);
  gtk_label_set_text(GTK_LABEL(u->scan_l), "Starting...");
  gtk_stack_set_visible_child_name(GTK_STACK(u->stack), "scan");
  g_thread_unref(g_thread_new("xp-du", scan_thread, d));
  if (!u->timer) u->timer = g_timeout_add(200, tick, u);
}

static void ui_free(Ui *u) {
  if (u->timer) g_source_remove(u->timer);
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
  const char *names[] = {"open", "show", "zoom-in", "zoom-out", "zoom-root", "rescan", "trash", "delete", "properties", "terminal", "copy-path"};
  for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
    GSimpleAction *a = g_simple_action_new(names[i], NULL);
    g_signal_connect(a, "activate", G_CALLBACK(act), u);
    g_action_map_add_action(G_ACTION_MAP(ag), G_ACTION(a));
    g_object_unref(a);
  }
  gtk_widget_insert_action_group(u->page, "du", G_ACTION_GROUP(ag));
  g_object_unref(ag);

  GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_widget_add_css_class(bar, "xp-cmdbar");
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
  gtk_box_append(GTK_BOX(bar), tool_btn("view-refresh-symbolic", "Scan again", "du.rescan"));
  u->one_fs = gtk_check_button_new_with_label("Other drives");
  gtk_widget_set_tooltip_text(u->one_fs, "Off: stay on the drive of this folder, like du -x. Applies on Rescan.");
  g_signal_connect(u->one_fs, "toggled", G_CALLBACK(onefs_toggled), u);
  gtk_box_append(GTK_BOX(bar), u->one_fs);
  gtk_box_append(GTK_BOX(u->page), bar);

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
  gtk_widget_add_css_class(u->colview, "xp-files");
  add_col(u, "Name", G_CALLBACK(name_setup), G_CALLBACK(name_bind), 0, -1);
  add_col(u, "Share", G_CALLBACK(bar_setup), G_CALLBACK(bar_bind), 0, 120);
  add_col(u, "%", G_CALLBACK(text_setup), G_CALLBACK(text_bind), 1, 64);
  add_col(u, "Size", G_CALLBACK(text_setup), G_CALLBACK(text_bind), 0, 100);
  add_col(u, "Items", G_CALLBACK(text_setup), G_CALLBACK(text_bind), 2, 86);
  g_signal_connect(u->colview, "activate", G_CALLBACK(row_activate), u);
  GtkGesture *lg = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(lg), 3);
  g_signal_connect(lg, "pressed", G_CALLBACK(list_click), u);
  gtk_widget_add_controller(u->colview, GTK_EVENT_CONTROLLER(lg));
  GtkWidget *ls = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(ls), u->colview);
  /* columns always fit the width, long names get ellipsized */
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(ls), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_widget_set_size_request(ls, -1, 120);
  gtk_paned_set_start_child(GTK_PANED(paned), ls);
  gtk_paned_set_resize_start_child(GTK_PANED(paned), TRUE);

  GtkWidget *mapbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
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
  gtk_stack_add_named(GTK_STACK(u->stack), paned, "result");
  gtk_box_append(GTK_BOX(u->page), u->stack);

  u->status = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(u->status), 0);
  gtk_widget_add_css_class(u->status, "xp-status");
  gtk_widget_set_margin_start(u->status, 8);
  gtk_box_append(GTK_BOX(u->page), u->status);
  return u->page;
}
