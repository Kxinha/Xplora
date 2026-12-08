/* Thumbnails: reuse the freedesktop cache (~/.cache/thumbnails, shared with
 * Dolphin/Gwenview/Nautilus), generate missing ones for images in a thread
 * and keep a small LRU of textures. */
#include "xplora.h"
#include <string.h>
#include <sys/stat.h>
#include <glib/gstdio.h>
#include <gdk-pixbuf/gdk-pixbuf.h>

#define LRU_MAX 400

static GHashTable *lru_map;   /* key "size:uri" -> GList* node in lru (data = Entry*) */
static GQueue lru = G_QUEUE_INIT;
typedef struct { char *key; GdkTexture *tex; } Entry;

static GdkTexture *lru_get(const char *key) {
  if (!lru_map) return NULL;
  GList *n = g_hash_table_lookup(lru_map, key);
  if (!n) return NULL;
  g_queue_unlink(&lru, n);
  g_queue_push_head_link(&lru, n);
  return ((Entry *)n->data)->tex;
}

static void lru_put(const char *key, GdkTexture *t) {
  if (!lru_map) lru_map = g_hash_table_new(g_str_hash, g_str_equal);
  if (g_hash_table_contains(lru_map, key)) return;
  Entry *e = g_new0(Entry, 1);
  e->key = g_strdup(key); e->tex = g_object_ref(t);
  g_queue_push_head(&lru, e);
  g_hash_table_insert(lru_map, e->key, lru.head);
  while (lru.length > LRU_MAX) {
    Entry *old = g_queue_pop_tail(&lru);
    g_hash_table_remove(lru_map, old->key);
    g_object_unref(old->tex); g_free(old->key); g_free(old);
  }
}

static const char *dir_for(int size) {
  return size <= 128 ? "normal" : size <= 256 ? "large" : "x-large";
}
/* Texture size kept in memory. Small Details icons (up to 32 px) keep a 64 px
 * copy, a quarter of the memory of the 128 px one the icon views use. */
static int px_for(int size) { return size <= 32 ? 64 : size <= 128 ? 128 : size <= 256 ? 256 : 512; }
/* size of the file in the shared cache: the freedesktop sizes start at 128 */
static int store_for(int px) { return px < 128 ? 128 : px; }

static GdkPixbuf *shrink(GdkPixbuf *pb, int px) {
  int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
  if (w <= px && h <= px) return pb;
  double k = (double)px / MAX(w, h);
  GdkPixbuf *s = gdk_pixbuf_scale_simple(pb, MAX(1, (int)(w * k + .5)), MAX(1, (int)(h * k + .5)), GDK_INTERP_BILINEAR);
  g_object_unref(pb);
  return s;
}

static char *thumb_path(const char *uri, int size) {
  char *md5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, uri, -1);
  char *name = g_strconcat(md5, ".png", NULL);
  char *p = g_build_filename(g_get_user_cache_dir(), "thumbnails", dir_for(size), name, NULL);
  g_free(md5); g_free(name);
  return p;
}

static gboolean can_generate(const char *ct, goffset sz) {
  if (!ct || sz > 64 * 1024 * 1024) return FALSE;
  if (!g_str_has_prefix(ct, "image/")) return FALSE;
  static GHashTable *mimes;
  if (!mimes) {
    mimes = g_hash_table_new(g_str_hash, g_str_equal);
    GSList *fmts = gdk_pixbuf_get_formats();
    for (GSList *l = fmts; l; l = l->next) {
      char **m = gdk_pixbuf_format_get_mime_types(l->data);
      for (int i = 0; m && m[i]; i++) g_hash_table_add(mimes, g_strdup(m[i]));
      g_strfreev(m);
    }
    g_slist_free(fmts);
  }
  return g_hash_table_contains(mimes, ct);
}

typedef struct {
  char *uri, *path, *ct, *key;
  gint64 mtime;
  goffset size;
  int px;
} Job;

static void job_free(Job *j) { g_free(j->uri); g_free(j->path); g_free(j->ct); g_free(j->key); g_free(j); }

/* valid if newer than the file and Thumb::MTime matches when present */
static GdkPixbuf *load_cached(const char *tp, gint64 mtime) {
  struct stat st;
  if (stat(tp, &st) != 0 || st.st_mtime < mtime) return NULL;
  GdkPixbuf *pb = gdk_pixbuf_new_from_file(tp, NULL);
  if (!pb) return NULL;
  const char *m = gdk_pixbuf_get_option(pb, "tEXt::Thumb::MTime");
  if (m && g_ascii_strtoll(m, NULL, 10) != mtime) { g_object_unref(pb); return NULL; }
  return pb;
}

static void thumb_thread(GTask *task, gpointer so, gpointer data, GCancellable *c) {
  Job *j = data;
  GdkPixbuf *pb = NULL;
  /* the row scrolled away before its turn came: skip the work */
  if (g_task_return_error_if_cancelled(task)) return;
  int st = store_for(j->px);
  /* any size from the cache, largest useful first */
  int tries[] = {st, st <= 128 ? 256 : 128};
  for (int i = 0; i < 2 && !pb; i++) {
    char *tp = thumb_path(j->uri, tries[i]);
    pb = load_cached(tp, j->mtime);
    g_free(tp);
  }
  if (!pb && j->path && can_generate(j->ct, j->size) && !g_cancellable_is_cancelled(c)) {
    GdkPixbuf *src = gdk_pixbuf_new_from_file_at_scale(j->path, st, st, TRUE, NULL);
    if (src) {
      pb = gdk_pixbuf_apply_embedded_orientation(src);
      g_object_unref(src);
      /* save it in the shared cache; never cache thumbnails of the cache itself */
      if (!strstr(j->path, "/.cache/thumbnails/")) {
        char *tp = thumb_path(j->uri, st);
        char *dir = g_path_get_dirname(tp);
        g_mkdir_with_parents(dir, 0700);
        char *mt = g_strdup_printf("%" G_GINT64_FORMAT, j->mtime);
        char *sz = g_strdup_printf("%" G_GOFFSET_FORMAT, j->size);
        char *tmp = g_strdup_printf("%s.xp%u", tp, g_random_int());
        if (gdk_pixbuf_save(pb, tmp, "png", NULL, "tEXt::Thumb::URI", j->uri, "tEXt::Thumb::MTime", mt,
                            "tEXt::Thumb::Size", sz, "tEXt::Software", "Xplora", NULL)) {
          g_chmod(tmp, 0600);
          g_rename(tmp, tp);
        } else g_unlink(tmp);
        g_free(tp); g_free(dir); g_free(mt); g_free(sz); g_free(tmp);
      }
    }
  }
  if (pb) {
    pb = shrink(pb, j->px);
    GdkTexture *t = xp_texture_from_pixbuf(pb);
    g_object_unref(pb);
    g_task_return_pointer(task, t, g_object_unref);
  } else g_task_return_pointer(task, NULL, NULL);
}

void xp_thumb_cancel(GtkWidget *img) {
  GCancellable *c = g_object_get_data(G_OBJECT(img), "xp-thumb-c");
  if (c) g_cancellable_cancel(c);
  g_object_set_data(G_OBJECT(img), "xp-thumb-c", NULL);
}

static void thumb_done(GObject *o, GAsyncResult *r, gpointer d) {
  GtkWidget *img = d;
  Job *j = g_task_get_task_data(G_TASK(r));
  GdkTexture *t = g_task_propagate_pointer(G_TASK(r), NULL);
  GCancellable *c = g_task_get_cancellable(G_TASK(r));
  if (c && g_object_get_data(G_OBJECT(img), "xp-thumb-c") == c) g_object_set_data(G_OBJECT(img), "xp-thumb-c", NULL);
  if (t) {
    lru_put(j->key, t);
    const char *want = g_object_get_data(G_OBJECT(img), "xp-thumb");
    if (!g_strcmp0(want, j->key)) gtk_image_set_from_paintable(GTK_IMAGE(img), GDK_PAINTABLE(t));
    g_object_unref(t);
  }
  g_object_unref(img);
}

void xp_thumb_request(GtkWidget *img, GFileInfo *info, int size) {
  xp_thumb_cancel(img);
  g_object_set_data(G_OBJECT(img), "xp-thumb", NULL);
  if (g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR) return;
  const char *ct = g_file_info_get_content_type(info);
  gboolean has_cache = g_file_info_get_attribute_byte_string(info, "thumbnail::path") != NULL;
  if (!has_cache && !can_generate(ct, g_file_info_get_size(info))) return;
  GFile *f = xp_info_file(info);
  if (!f) return;
  char *uri = g_file_get_uri(f);
  int px = px_for(size);
  char *key = g_strdup_printf("%d:%s", px, uri);
  GdkTexture *t = lru_get(key);
  if (t) {
    gtk_image_set_from_paintable(GTK_IMAGE(img), GDK_PAINTABLE(t));
    g_free(uri); g_free(key);
    return;
  }
  g_object_set_data_full(G_OBJECT(img), "xp-thumb", g_strdup(key), g_free);
  Job *j = g_new0(Job, 1);
  j->uri = uri; j->key = key; j->px = px;
  j->path = g_file_get_path(f);
  j->ct = g_strdup(ct);
  j->mtime = g_file_info_get_attribute_uint64(info, "time::modified");
  j->size = g_file_info_get_size(info);
  GCancellable *c = g_cancellable_new();
  g_object_set_data_full(G_OBJECT(img), "xp-thumb-c", c, g_object_unref);
  GTask *task = g_task_new(NULL, c, thumb_done, g_object_ref(img));
  g_task_set_return_on_cancel(task, FALSE);
  g_task_set_task_data(task, j, (GDestroyNotify)job_free);
  g_task_set_priority(task, G_PRIORITY_LOW);
  g_task_run_in_thread(task, thumb_thread);
  g_object_unref(task);
}

/* ------------------------------------------------------------ preview pane */
typedef struct { GFile *f; int size; } Prev;
static void prev_free(Prev *p) { g_object_unref(p->f); g_free(p); }

static void prev_thread(GTask *task, gpointer so, gpointer data, GCancellable *c) {
  Prev *p = data;
  GdkPixbuf *pb = NULL;
  char *path = g_file_get_path(p->f);
  GFileInfo *i = g_file_query_info(p->f, "standard::content-type,standard::size,time::modified", 0, c, NULL);
  const char *ct = i ? g_file_info_get_content_type(i) : NULL;
  if (path && i && can_generate(ct, g_file_info_get_size(i))) {
    GdkPixbuf *src = gdk_pixbuf_new_from_file_at_scale(path, p->size, p->size, TRUE, NULL);
    if (src) { pb = gdk_pixbuf_apply_embedded_orientation(src); g_object_unref(src); }
  }
  if (!pb && i) {
    /* videos, PDFs and others: whatever another app put in the cache */
    char *uri = g_file_get_uri(p->f);
    int sizes[] = {512, 256, 128};
    for (int k = 0; k < 3 && !pb; k++) {
      char *tp = thumb_path(uri, sizes[k]);
      pb = load_cached(tp, g_file_info_get_attribute_uint64(i, "time::modified"));
      g_free(tp);
    }
    g_free(uri);
  }
  g_free(path);
  if (i) g_object_unref(i);
  if (pb) {
    GdkTexture *t = xp_texture_from_pixbuf(pb);
    g_object_unref(pb);
    g_task_return_pointer(task, t, g_object_unref);
  } else g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "no preview");
}

void xp_thumb_load_preview(GFile *f, int size, GCancellable *c, GAsyncReadyCallback cb, gpointer data) {
  Prev *p = g_new0(Prev, 1);
  p->f = g_object_ref(f); p->size = size;
  GTask *task = g_task_new(NULL, c, cb, data);
  g_task_set_task_data(task, p, (GDestroyNotify)prev_free);
  g_task_run_in_thread(task, prev_thread);
  g_object_unref(task);
}

GdkTexture *xp_thumb_load_preview_finish(GAsyncResult *res, GError **err) {
  return g_task_propagate_pointer(G_TASK(res), err);
}
