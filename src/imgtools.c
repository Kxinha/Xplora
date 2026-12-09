/* Image tools from the right click menu: resize to a preset (like PowerToys
 * Image Resizer, never bigger than the original), rotate in place, convert to
 * JPG, PNG or WebP. New files land next to the originals and can be undone. */
#include "xplora.h"
#include <string.h>
#include <glib/gstdio.h>
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>

typedef struct {
  XpWindow *w;
  GPtrArray *src;      /* GFile* */
  char *op;
  XpProg *prog;
  GPtrArray *made;     /* GFile* new files */
  GString *errors;
  guint rotated;
} Img;

static gboolean writable(const char *fmt) {
  gboolean r = FALSE;
  GSList *l = gdk_pixbuf_get_formats();
  for (GSList *x = l; x; x = x->next)
    if (!strcmp(gdk_pixbuf_format_get_name(x->data), fmt) && gdk_pixbuf_format_is_writable(x->data)) r = TRUE;
  g_slist_free(l);
  return r;
}

gboolean xp_img_is_image(GFileInfo *i) {
  const char *ct = xp_info_content_type(i);
  if (!ct || xp_info_is_dir(i)) return FALSE;
  char *mime = g_content_type_get_mime_type(ct);
  gboolean r = mime && g_str_has_prefix(mime, "image/") && !strstr(mime, "svg");
  if (r) {
    /* only what gdk-pixbuf can read */
    r = FALSE;
    GSList *l = gdk_pixbuf_get_formats();
    for (GSList *x = l; x && !r; x = x->next) {
      char **mt = gdk_pixbuf_format_get_mime_types(x->data);
      for (int k = 0; mt && mt[k]; k++) if (!g_ascii_strcasecmp(mt[k], mime)) r = TRUE;
      g_strfreev(mt);
    }
    g_slist_free(l);
  }
  g_free(mime);
  return r;
}

/* "photo.jpg" -> "photo (Small).jpg", or "photo.webp" for a new type; never overwrites */
static char *out_path(const char *path, const char *tag, const char *ext) {
  char *dir = g_path_get_dirname(path), *base = g_path_get_basename(path);
  char *dot = strrchr(base, '.');
  const char *oldext = dot && dot != base ? dot + 1 : NULL;
  if (dot && dot != base) *dot = 0;
  const char *e = ext ? ext : oldext;
  char *res = NULL;
  for (int n = 1; n < 1000 && !res; n++) {
    char *name = n == 1 ? (tag ? g_strdup_printf("%s (%s)%s%s", base, tag, e ? "." : "", e ? e : "")
                               : g_strdup_printf("%s%s%s", base, e ? "." : "", e ? e : ""))
                        : (tag ? g_strdup_printf("%s (%s) (%d)%s%s", base, tag, n, e ? "." : "", e ? e : "")
                               : g_strdup_printf("%s (%d)%s%s", base, n, e ? "." : "", e ? e : ""));
    char *p = g_build_filename(dir, name, NULL);
    if (!g_file_test(p, G_FILE_TEST_EXISTS)) res = p; else g_free(p);
    g_free(name);
  }
  g_free(dir); g_free(base);
  return res;
}

static const char *fmt_for_ext(const char *path) {
  const char *dot = strrchr(path, '.');
  if (!dot) return NULL;
  dot++;
  if (!g_ascii_strcasecmp(dot, "jpg") || !g_ascii_strcasecmp(dot, "jpeg") || !g_ascii_strcasecmp(dot, "jfif")) return "jpeg";
  if (!g_ascii_strcasecmp(dot, "png")) return "png";
  if (!g_ascii_strcasecmp(dot, "webp")) return "webp";
  if (!g_ascii_strcasecmp(dot, "bmp")) return "bmp";
  if (!g_ascii_strcasecmp(dot, "tif") || !g_ascii_strcasecmp(dot, "tiff")) return "tiff";
  if (!g_ascii_strcasecmp(dot, "avif")) return "avif";
  if (!g_ascii_strcasecmp(dot, "ico")) return "ico";
  return NULL;
}

/* WebP without a writable WebP loader: PNG in a temp file, then ffmpeg */
static gboolean save_webp_ffmpeg(GdkPixbuf *pb, const char *out, GError **err) {
  char *ff = xp_find_program("ffmpeg");
  if (!ff) { g_set_error(err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "WebP needs webp-pixbuf-loader or ffmpeg"); return FALSE; }
  char *tmp = g_strdup_printf("%s.xplora-tmp.png", out);
  gboolean ok = gdk_pixbuf_save(pb, tmp, "png", err, NULL);
  if (ok) {
    const char *argv[] = {ff, "-loglevel", "error", "-y", "-i", tmp, "-quality", "90", out, NULL};
    int st = 0;
    ok = g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL, NULL, NULL, NULL, NULL, &st, err) &&
         g_spawn_check_wait_status(st, err);
  }
  g_unlink(tmp);
  g_free(tmp); g_free(ff);
  return ok;
}

static gboolean save(GdkPixbuf *pb, const char *out, const char *fmt, GError **err) {
  if (!pb) { g_set_error(err, G_IO_ERROR, G_IO_ERROR_FAILED, "not enough memory"); return FALSE; }
  if (!strcmp(fmt, "webp") && !writable("webp")) return save_webp_ffmpeg(pb, out, err);
  if (!strcmp(fmt, "jpeg")) {
    /* JPEG has no transparency: put it on white like Windows Paint does */
    GdkPixbuf *flat = NULL;
    if (gdk_pixbuf_get_has_alpha(pb)) {
      int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
      flat = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, w, h);
      if (!flat) { g_set_error(err, G_IO_ERROR, G_IO_ERROR_FAILED, "not enough memory"); return FALSE; }
      gdk_pixbuf_fill(flat, 0xffffffff);
      gdk_pixbuf_composite(pb, flat, 0, 0, w, h, 0, 0, 1, 1, GDK_INTERP_NEAREST, 255);
    }
    gboolean ok = gdk_pixbuf_save(flat ? flat : pb, out, "jpeg", err, "quality", "92", NULL);
    if (flat) g_object_unref(flat);
    return ok;
  }
  if (!strcmp(fmt, "webp")) return gdk_pixbuf_save(pb, out, "webp", err, "quality", "90", NULL);
  return gdk_pixbuf_save(pb, out, fmt, err, NULL);
}

static void one(Img *m, GFile *f) {
  char *path = g_file_get_path(f);
  if (!path) return;
  GError *e = NULL;
  GdkPixbuf *raw = gdk_pixbuf_new_from_file(path, &e);
  GdkPixbuf *pb = raw ? gdk_pixbuf_apply_embedded_orientation(raw) : NULL;
  if (raw) g_object_unref(raw);
  char *bn = g_path_get_basename(path);
  if (!pb) {
    g_string_append_printf(m->errors, "%s: %s\n", bn, e ? e->message : "could not read the image");
    g_clear_error(&e); g_free(bn); g_free(path);
    return;
  }
  const char *op = m->op;
  const char *srcfmt = fmt_for_ext(path);
  if (g_str_has_prefix(op, "resize-")) {
    static const struct { const char *id, *tag; int w, h; } P[] = {
      {"resize-small", "Small", 854, 480}, {"resize-medium", "Medium", 1366, 768},
      {"resize-large", "Large", 1920, 1080}, {"resize-phone", "Phone", 320, 568}};
    int k = 0;
    for (guint i = 0; i < G_N_ELEMENTS(P); i++) if (!strcmp(P[i].id, op)) k = i;
    int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
    /* fit inside the box, turned to match the picture (a portrait photo gets 480 x 854) */
    int bw = P[k].w, bh = P[k].h;
    if ((h > w) != (bh > bw)) { int t = bw; bw = bh; bh = t; }
    double sc = MIN((double)bw / w, (double)bh / h);
    if (sc > 1) sc = 1;   /* never bigger than the original */
    int nw = MAX(1, (int)(w * sc + 0.5)), nh = MAX(1, (int)(h * sc + 0.5));
    GdkPixbuf *r = sc < 1 ? gdk_pixbuf_scale_simple(pb, nw, nh, GDK_INTERP_HYPER) : g_object_ref(pb);
    const char *fmt = srcfmt && writable(srcfmt) ? srcfmt : "png";
    char *out = out_path(path, P[k].tag, srcfmt && writable(srcfmt) ? NULL : "png");
    if (out && save(r, out, fmt, &e)) g_ptr_array_add(m->made, g_file_new_for_path(out));
    else g_string_append_printf(m->errors, "%s: %s\n", bn, e ? e->message : "could not save");
    g_clear_error(&e);
    g_free(out);
    g_clear_object(&r);
  } else if (g_str_has_prefix(op, "rotate-")) {
    GdkPixbuf *r = gdk_pixbuf_rotate_simple(pb, !strcmp(op, "rotate-right") ? GDK_PIXBUF_ROTATE_CLOCKWISE
                                                                             : GDK_PIXBUF_ROTATE_COUNTERCLOCKWISE);
    if (!srcfmt || !writable(srcfmt)) {
      g_string_append_printf(m->errors, "%s: this type of image can't be saved, convert it first\n", bn);
    } else {
      /* a link stays a link: the picture it points at is the one turned */
      char *real = realpath(path, NULL);
      if (real) { g_free(path); path = g_strdup(real); free(real); }
      char *dir = g_path_get_dirname(path);
      char *tmp = g_build_filename(dir, ".xplora-rotate-XXXXXX", NULL);
      int fd = g_mkstemp(tmp);
      if (fd >= 0) close(fd);
      struct stat st;
      gboolean have_st = g_stat(path, &st) == 0;
      if (fd >= 0 && save(r, tmp, srcfmt, &e)) {
        if (have_st) g_chmod(tmp, st.st_mode & 07777);
        if (g_rename(tmp, path) == 0) m->rotated++;
        else { g_string_append_printf(m->errors, "%s: %s\n", bn, g_strerror(errno)); g_unlink(tmp); }
      } else {
        g_string_append_printf(m->errors, "%s: %s\n", bn, e ? e->message : "could not save");
        if (fd >= 0) g_unlink(tmp);
      }
      g_clear_error(&e);
      g_free(tmp); g_free(dir);
    }
    g_clear_object(&r);
  } else if (g_str_has_prefix(op, "to-")) {
    const char *ext = op + 3;
    const char *fmt = !strcmp(ext, "jpg") ? "jpeg" : ext;
    char *out = out_path(path, NULL, ext);
    if (out && save(pb, out, fmt, &e)) g_ptr_array_add(m->made, g_file_new_for_path(out));
    else g_string_append_printf(m->errors, "%s: %s\n", bn, e ? e->message : "could not save");
    g_clear_error(&e);
    g_free(out);
  }
  g_object_unref(pb);
  g_free(bn); g_free(path);
}

static void img_thread(GTask *task, gpointer s, gpointer data, GCancellable *c) {
  Img *m = data;
  for (guint i = 0; i < m->src->len && !g_cancellable_is_cancelled(c); i++) {
    char *bn = g_file_get_basename(m->src->pdata[i]);
    xp_prog_set(m->prog, i, m->src->len, bn);
    g_free(bn);
    one(m, m->src->pdata[i]);
  }
  g_task_return_boolean(task, TRUE);
}

static void img_done(GObject *o, GAsyncResult *r, gpointer d) {
  Img *m = d;
  XpWindow *w = g_list_find(xp_windows(), m->w) ? m->w : NULL;
  xp_prog_free(m->prog);
  if (w && m->made->len) xp_ops_created(w, m->made);
  if (w && m->rotated) {
    char *s = g_strdup_printf("Rotated %u image%s.", m->rotated, m->rotated == 1 ? "" : "s");
    xp_toast(w, "%s", s);
    for (guint i = 0; i < m->src->len; i++) { char *u = g_file_get_uri(m->src->pdata[i]); xp_thumb_forget(u); g_free(u); }
    g_free(s);
    GPtrArray *a = xp_all_tabs();   /* thumbnails of rotated files are stale */
    for (guint i = 0; i < a->len; i++) xp_tab_refresh_items(a->pdata[i]);
    g_ptr_array_free(a, TRUE);
  }
  if (w && m->errors->len) {
    GtkAlertDialog *ad = gtk_alert_dialog_new("Some images could not be changed");
    gtk_alert_dialog_set_detail(ad, m->errors->str);
    gtk_alert_dialog_show(ad, GTK_WINDOW(w->win));
    g_object_unref(ad);
  }
  g_ptr_array_free(m->src, TRUE);
  g_ptr_array_unref(m->made);
  g_string_free(m->errors, TRUE);
  g_free(m->op);
  g_free(m);
}

void xp_img_run(XpWindow *w, GList *files, const char *op) {
  Img *m = g_new0(Img, 1);
  m->w = w;
  m->op = g_strdup(op);
  m->src = g_ptr_array_new_with_free_func(g_object_unref);
  for (GList *l = files; l; l = l->next) if (g_file_is_native(l->data)) g_ptr_array_add(m->src, g_object_ref(l->data));
  m->made = g_ptr_array_new_with_free_func(g_object_unref);
  m->errors = g_string_new(NULL);
  GFile *par = m->src->len ? g_file_get_parent(m->src->pdata[0]) : NULL;
  m->prog = xp_prog_new(w, g_str_has_prefix(op, "resize") ? "Resizing images" : g_str_has_prefix(op, "rotate") ?
                        "Rotating images" : "Converting images", par);
  if (par) g_object_unref(par);
  GTask *t = g_task_new(NULL, xp_prog_cancellable(m->prog), img_done, m);
  g_task_set_task_data(t, m, NULL);
  g_task_run_in_thread(t, img_thread);
  g_object_unref(t);
}
