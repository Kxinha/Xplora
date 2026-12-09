/* Thumbnails: reuse the freedesktop cache (~/.cache/thumbnails, shared with
 * Dolphin/Gwenview/Nautilus), generate missing ones in a small bounded worker
 * pool using GTK4's in-process decoders (avoiding glycin sandbox subprocesses
 * for PNG/JPEG/TIFF) and keep a byte-budgeted LRU of textures. */
#include "xplora.h"
#include <string.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <glib/gstdio.h>
#include <gdk-pixbuf/gdk-pixbuf.h>

#define LRU_MAX_BYTES  (8 * 1024 * 1024)
#define LRU_TRIM_BYTES (2 * 1024 * 1024)

static GHashTable *lru_map;   /* key "px:mtime:uri" -> GList* node in lru (data = Entry*) */
static GQueue lru = G_QUEUE_INIT;
static gsize lru_bytes;
typedef struct { char *key, *uri; GdkTexture *tex; gsize bytes; } Entry;

static void lru_evict_to(gsize budget) {
  while (lru.length && lru_bytes > budget) {
    Entry *old = g_queue_pop_tail(&lru);
    g_hash_table_remove(lru_map, old->key);
    lru_bytes = lru_bytes > old->bytes ? lru_bytes - old->bytes : 0;
    g_object_unref(old->tex);
    g_free(old->key); g_free(old->uri); g_free(old);
  }
}

static GdkTexture *lru_get(const char *key) {
  if (!lru_map) return NULL;
  GList *n = g_hash_table_lookup(lru_map, key);
  if (!n) return NULL;
  g_queue_unlink(&lru, n);
  g_queue_push_head_link(&lru, n);
  return ((Entry *)n->data)->tex;
}

static void lru_put(const char *key, const char *uri, GdkTexture *t) {
  if (!lru_map) lru_map = g_hash_table_new(g_str_hash, g_str_equal);
  if (g_hash_table_contains(lru_map, key)) return;
  gsize b = (gsize)gdk_texture_get_width(t) * (gsize)gdk_texture_get_height(t) * 4;
  Entry *e = g_new0(Entry, 1);
  e->key = g_strdup(key); e->uri = g_strdup(uri); e->tex = g_object_ref(t); e->bytes = b;
  g_queue_push_head(&lru, e);
  g_hash_table_insert(lru_map, e->key, lru.head);
  lru_bytes += b;
  lru_evict_to(LRU_MAX_BYTES);
}

void xp_thumb_forget(const char *uri) {
  if (!lru_map || !uri) return;
  for (GList *l = lru.head, *nx; l; l = nx) {
    nx = l->next;
    Entry *e = l->data;
    if (!strcmp(e->uri, uri)) {
      g_hash_table_remove(lru_map, e->key);
      g_queue_delete_link(&lru, l);
      lru_bytes = lru_bytes > e->bytes ? lru_bytes - e->bytes : 0;
      g_object_unref(e->tex); g_free(e->key); g_free(e->uri); g_free(e);
    }
  }
}

void xp_thumbs_trim(void) {
  if (lru_bytes > LRU_TRIM_BYTES) {
    lru_evict_to(LRU_TRIM_BYTES);
    xp_trim_memory();
  }
}

static const char *dir_for(int size) {
  return size <= 128 ? "normal" : size <= 256 ? "large" : "x-large";
}
/* Texture size kept in memory: match view icon sizes closely to avoid 4x-7x bloat */
static int px_for(int size) { return size <= 64 ? 64 : size <= 128 ? 128 : size <= 256 ? 256 : 512; }
/* Size of the file in the shared cache: freedesktop sizes start at 128 */
static int store_for(int px) { return px < 128 ? 128 : px; }

static char *thumb_path(const char *uri, int size) {
  char *md5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, uri, -1);
  char *name = g_strconcat(md5, ".png", NULL);
  char *p = g_build_filename(g_get_user_cache_dir(), "thumbnails", dir_for(size), name, NULL);
  g_free(md5); g_free(name);
  return p;
}

static gboolean can_generate_sz(const char *ct, goffset sz, goffset max_sz) {
  if (!ct || sz <= 0 || sz > max_sz) return FALSE;
  if (!g_str_has_prefix(ct, "image/")) return FALSE;
  static gsize once;
  static GHashTable *mimes;
  if (g_once_init_enter(&once)) {
    GHashTable *m = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    /* Always include GTK4 built-in formats */
    g_hash_table_add(m, g_strdup("image/png"));
    g_hash_table_add(m, g_strdup("image/jpeg"));
    g_hash_table_add(m, g_strdup("image/tiff"));
    GSList *fmts = gdk_pixbuf_get_formats();
    for (GSList *l = fmts; l; l = l->next) {
      char **v = gdk_pixbuf_format_get_mime_types(l->data);
      for (int i = 0; v && v[i]; i++) g_hash_table_add(m, g_strdup(v[i]));
      g_strfreev(v);
    }
    g_slist_free(fmts);
    mimes = m;
    g_once_init_leave(&once, 1);
  }
  return g_hash_table_contains(mimes, ct);
}

static gboolean can_generate(const char *ct, goffset sz) {
  return can_generate_sz(ct, sz, 64 * 1024 * 1024);
}

static gboolean may_have_external_thumb(const char *ct) {
  if (!ct) return FALSE;
  return g_str_has_prefix(ct, "video/") || !strcmp(ct, "application/pdf") ||
         !strcmp(ct, "application/postscript") || g_str_has_prefix(ct, "image/");
}

/* ------------------------------------------------ pure-C PNG metadata & writer */
static guint32 crc32_update(guint32 crc, const guchar *buf, gsize len) {
  static gsize once;
  static guint32 tab[256];
  if (g_once_init_enter(&once)) {
    for (guint32 n = 0; n < 256; n++) {
      guint32 c = n;
      for (int k = 0; k < 8; k++) c = (c & 1) ? (0xedb88320u ^ (c >> 1)) : (c >> 1);
      tab[n] = c;
    }
    g_once_init_leave(&once, 1);
  }
  for (gsize i = 0; i < len; i++) crc = tab[(crc ^ buf[i]) & 0xff] ^ (crc >> 8);
  return crc;
}

static void be32(guchar *p, guint32 v) {
  p[0] = (v >> 24) & 0xff; p[1] = (v >> 16) & 0xff; p[2] = (v >> 8) & 0xff; p[3] = v & 0xff;
}

static void png_append_chunk(GByteArray *out, const char type[4], const guchar *data, gsize len) {
  guchar hdr[8];
  be32(hdr, (guint32)len);
  memcpy(hdr + 4, type, 4);
  g_byte_array_append(out, hdr, 8);
  if (len) g_byte_array_append(out, data, (guint)len);
  guint32 c = crc32_update(0xffffffffu, (const guchar *)type, 4);
  if (len) c = crc32_update(c, data, len);
  c ^= 0xffffffffu;
  guchar cb[4]; be32(cb, c);
  g_byte_array_append(out, cb, 4);
}

static void png_append_text(GByteArray *out, const char *k, const char *v) {
  if (!k || !v) return;
  gsize kl = strlen(k), vl = strlen(v);
  guchar *buf = g_malloc(kl + 1 + vl);
  memcpy(buf, k, kl); buf[kl] = 0; memcpy(buf + kl + 1, v, vl);
  png_append_chunk(out, "tEXt", buf, kl + 1 + vl);
  g_free(buf);
}

/* Read Thumb::MTime from a PNG's tEXt chunks without spawning gdk-pixbuf/glycin */
static gboolean png_check_mtime(const char *path, gint64 want_mtime) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return FALSE;
  guchar sig[8];
  if (read(fd, sig, 8) != 8 || memcmp(sig, "\x89PNG\r\n\x1a\n", 8) != 0) { close(fd); return FALSE; }
  gboolean ok = TRUE;
  for (int guard = 0; guard < 64; guard++) {
    guchar ch[8];
    if (read(fd, ch, 8) != 8) break;
    guint32 len = ((guint32)ch[0] << 24) | ((guint32)ch[1] << 16) | ((guint32)ch[2] << 8) | ch[3];
    if (!memcmp(ch + 4, "IEND", 4)) break;
    if (!memcmp(ch + 4, "tEXt", 4) && len > 0 && len < 4096) {
      char *buf = g_malloc(len + 1);
      if (read(fd, buf, len) == (ssize_t)len) {
        buf[len] = 0;
        if (!strcmp(buf, "Thumb::MTime")) {
          const char *val = buf + strlen("Thumb::MTime") + 1;
          if (val < buf + len && g_ascii_strtoll(val, NULL, 10) != want_mtime) ok = FALSE;
          g_free(buf);
          break;
        }
      }
      g_free(buf);
      if (lseek(fd, 4, SEEK_CUR) < 0) break;
    } else {
      if (lseek(fd, (off_t)len + 4, SEEK_CUR) < 0) break;
    }
  }
  close(fd);
  return ok;
}

/* Write RGBA8888 pixels as a PNG with freedesktop Thumb::* tEXt chunks using
 * GLib's built-in GZlibCompressor (fast level 1, zero external subprocesses). */
static gboolean write_thumb_png(const char *dest, const guchar *rgba, int w, int h, int stride,
                                const char *uri, gint64 mtime, goffset fsize) {
  if (w <= 0 || h <= 0) return FALSE;
  gsize raw_len = (gsize)h * (1 + (gsize)w * 4);
  guchar *raw = g_malloc(raw_len);
  for (int y = 0; y < h; y++) {
    guchar *dst = raw + (gsize)y * (1 + (gsize)w * 4);
    dst[0] = 0; /* filter None */
    memcpy(dst + 1, rgba + (gsize)y * stride, (gsize)w * 4);
  }
  GZlibCompressor *zc = g_zlib_compressor_new(G_ZLIB_COMPRESSOR_FORMAT_ZLIB, 1);
  GByteArray *idat = g_byte_array_sized_new((guint)MAX(256, raw_len / 2));
  gsize in_off = 0;
  guchar obuf[16384];
  gboolean zok = TRUE;
  while (zok) {
    gsize r = 0, wr = 0;
    GConverterFlags fl = in_off >= raw_len ? G_CONVERTER_INPUT_AT_END : G_CONVERTER_NO_FLAGS;
    GConverterResult cr = g_converter_convert(G_CONVERTER(zc), raw + in_off, raw_len - in_off,
                                              obuf, sizeof obuf, fl, &r, &wr, NULL);
    in_off += r;
    if (wr) g_byte_array_append(idat, obuf, (guint)wr);
    if (cr == G_CONVERTER_FINISHED) break;
    if (cr == G_CONVERTER_ERROR) { zok = FALSE; break; }
  }
  g_object_unref(zc);
  g_free(raw);
  if (!zok) { g_byte_array_unref(idat); return FALSE; }

  GByteArray *png = g_byte_array_sized_new(idat->len + 512);
  g_byte_array_append(png, (const guchar *)"\x89PNG\r\n\x1a\n", 8);
  guchar ihdr[13];
  be32(ihdr, (guint32)w); be32(ihdr + 4, (guint32)h);
  ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0; /* 8-bit RGBA */
  png_append_chunk(png, "IHDR", ihdr, 13);
  char mt[32], sz[32];
  g_snprintf(mt, sizeof mt, "%" G_GINT64_FORMAT, mtime);
  g_snprintf(sz, sizeof sz, "%" G_GOFFSET_FORMAT, fsize);
  png_append_text(png, "Thumb::URI", uri);
  png_append_text(png, "Thumb::MTime", mt);
  png_append_text(png, "Thumb::Size", sz);
  png_append_text(png, "Software", "Xplora");
  png_append_chunk(png, "IDAT", idat->data, idat->len);
  png_append_chunk(png, "IEND", NULL, 0);
  g_byte_array_unref(idat);

  char *dir = g_path_get_dirname(dest);
  g_mkdir_with_parents(dir, 0700);
  char *tmpl = g_strdup_printf("%s.xpXXXXXX", dest);
  int fd = g_mkstemp_full(tmpl, O_RDWR | O_CLOEXEC, 0600);
  gboolean ok = FALSE;
  if (fd >= 0) {
    gsize left = png->len, off = 0;
    ok = TRUE;
    while (left > 0) {
      ssize_t n = write(fd, png->data + off, left);
      if (n <= 0) { ok = FALSE; break; }
      off += (gsize)n; left -= (gsize)n;
    }
    if (close(fd) != 0) ok = FALSE;
    if (ok && g_rename(tmpl, dest) != 0) ok = FALSE;
    if (!ok) g_unlink(tmpl);
  }
  g_free(tmpl); g_free(dir);
  g_byte_array_unref(png);
  return ok;
}

/* ------------------------------------------------ fast in-process decode & scale */
/* The orientation a camera wrote in a JPEG (1 to 8); 1 when there is none. */
static int jpeg_orientation(const char *path) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return 1;
  int ori = 1;
  guchar h[4];
  guchar *b = NULL;
  off_t pos = 2;
  if (pread(fd, h, 2, 0) != 2 || h[0] != 0xff || h[1] != 0xd8) goto out;
  for (int guard = 0; guard < 32; guard++) {
    if (pread(fd, h, 4, pos) != 4 || h[0] != 0xff || h[1] == 0xda || h[1] == 0xd9) goto out;
    guint len = (guint)h[2] << 8 | h[3];
    if (len < 2) goto out;
    if (h[1] != 0xe1) { pos += 2 + len; continue; }
    guint n = len - 2;
    b = g_malloc(n + 1);
    if (pread(fd, b, n, pos + 4) != (ssize_t)n) goto out;
    if (n < 14 || memcmp(b, "Exif\0\0", 6)) { g_clear_pointer(&b, g_free); pos += 2 + len; continue; }
    const guchar *t = b + 6;
    n -= 6;
    gboolean le = t[0] == 'I';
#define U16(o) (le ? (guint)t[o] | (guint)t[(o) + 1] << 8 : (guint)t[o] << 8 | t[(o) + 1])
    guint ifd = le ? U16(4) | U16(6) << 16 : U16(4) << 16 | U16(6);
    if (ifd > n || n - ifd < 2) goto out;
    guint cnt = U16(ifd);
    for (guint i = 0; i < cnt; i++) {
      gsize o = (gsize)ifd + 2 + (gsize)i * 12;
      if (o + 12 > n) goto out;
      if (U16(o) == 0x112) { guint v = U16(o + 8); if (v >= 1 && v <= 8) ori = (int)v; goto out; }
    }
#undef U16
    goto out;
  }
out:
  g_free(b);
  close(fd);
  return ori;
}

/* The texture no larger than max_px, turned the right way up. Averages every pixel of
 * the source (so a 48 megapixel photo does not shimmer) straight from its own buffer.
 * out_rgba gets straight RGBA for the PNG writer. */
static GdkTexture *shrink(GdkTexture *src, int max_px, int ori, guchar **out_rgba, int *out_w, int *out_h) {
  int sw = gdk_texture_get_width(src), sh = gdk_texture_get_height(src);
  if (sw <= 0 || sh <= 0) return NULL;
  int dw = sw, dh = sh;
  if (sw > max_px || sh > max_px) {
    double k = (double)max_px / MAX(sw, sh);
    dw = CLAMP((int)(sw * k + 0.5), 1, sw);
    dh = CLAMP((int)(sh * k + 0.5), 1, sh);
  }
  int nch;
  GdkTextureDownloader *dl = gdk_texture_downloader_new(src);
  switch (gdk_texture_get_format(src)) {
  case GDK_MEMORY_R8G8B8: case GDK_MEMORY_B8G8R8: case GDK_MEMORY_G8:
  case GDK_MEMORY_R16G16B16: case GDK_MEMORY_G16:
    nch = 3; gdk_texture_downloader_set_format(dl, GDK_MEMORY_R8G8B8); break;
  default:
    nch = 4; gdk_texture_downloader_set_format(dl, GDK_MEMORY_R8G8B8A8); break;
  }
  gsize stride = 0;
  GBytes *gb = gdk_texture_downloader_download_bytes(dl, &stride);
  gdk_texture_downloader_free(dl);
  if (!gb) return NULL;
  const guchar *sp = g_bytes_get_data(gb, NULL);

  gboolean swap = ori >= 5;
  int ow = swap ? dh : dw, oh = swap ? dw : dh;
  guchar *rgba = g_malloc((gsize)ow * oh * 4);
  for (int y = 0; y < dh; y++) {
    int y0 = (int)((gint64)y * sh / dh), y1 = (int)((gint64)(y + 1) * sh / dh);
    if (y1 <= y0) y1 = y0 + 1;
    for (int x = 0; x < dw; x++) {
      int x0 = (int)((gint64)x * sw / dw), x1 = (int)((gint64)(x + 1) * sw / dw);
      if (x1 <= x0) x1 = x0 + 1;
      guint64 r = 0, g = 0, bl = 0, al = 0, n = (guint64)(x1 - x0) * (guint64)(y1 - y0);
      for (int yy = y0; yy < y1; yy++) {
        const guchar *p = sp + (gsize)yy * stride + (gsize)x0 * nch;
        if (nch == 3) for (int xx = x0; xx < x1; xx++, p += 3) { r += p[0]; g += p[1]; bl += p[2]; }
        else for (int xx = x0; xx < x1; xx++, p += 4) {
          guint a = p[3];
          r += p[0] * a; g += p[1] * a; bl += p[2] * a; al += a;
        }
      }
      guint64 div = nch == 3 ? n : al;
      int ox, oy;
      switch (ori) {
      case 2: ox = dw - 1 - x; oy = y; break;
      case 3: ox = dw - 1 - x; oy = dh - 1 - y; break;
      case 4: ox = x; oy = dh - 1 - y; break;
      case 5: ox = y; oy = x; break;
      case 6: ox = dh - 1 - y; oy = x; break;
      case 7: ox = dh - 1 - y; oy = dw - 1 - x; break;
      case 8: ox = y; oy = dw - 1 - x; break;
      default: ox = x; oy = y;
      }
      guchar *q = rgba + ((gsize)oy * ow + ox) * 4;
      q[0] = div ? (guchar)((r + div / 2) / div) : 0;
      q[1] = div ? (guchar)((g + div / 2) / div) : 0;
      q[2] = div ? (guchar)((bl + div / 2) / div) : 0;
      q[3] = nch == 3 ? 255 : (guchar)((al + n / 2) / n);
    }
  }
  g_bytes_unref(gb);

  /* GTK's own pixel layout, so drawing it needs no conversion */
  guchar *pix = out_rgba ? g_malloc((gsize)ow * oh * 4) : rgba;
  for (gsize i = 0, e = (gsize)ow * oh; i < e; i++) {
    const guchar *s = rgba + i * 4;
    guint a = s[3], r = (s[0] * a + 127) / 255, g = (s[1] * a + 127) / 255, bl = (s[2] * a + 127) / 255;
    guint32 v = (guint32)a << 24 | (guint32)r << 16 | (guint32)g << 8 | bl;
    memcpy(pix + i * 4, &v, 4);
  }
  if (out_rgba) { *out_rgba = rgba; *out_w = ow; *out_h = oh; }
  GBytes *pb = g_bytes_new_take(pix, (gsize)ow * oh * 4);
  GdkTexture *tex = gdk_memory_texture_new(ow, oh, GDK_MEMORY_DEFAULT, pb, (gsize)ow * 4);
  g_bytes_unref(pb);
  return tex;
}

static GdkTexture *load_cached_tex(const char *tp, gint64 mtime, int target_px) {
  struct stat st;
  if (stat(tp, &st) != 0 || !png_check_mtime(tp, mtime)) return NULL;
  GdkTexture *raw = gdk_texture_new_from_filename(tp, NULL);
  if (!raw) return NULL;
  GdkTexture *res = shrink(raw, target_px, 1, NULL, NULL, NULL);
  g_object_unref(raw);
  return res;
}

/* GTK reads PNG, JPEG and TIFF by itself, with no helper process. Very large files go
 * through gdk-pixbuf, which can shrink while it reads. */
static GdkTexture *decode_image_tex(const char *path, const char *ct, goffset fsize, int max_px,
                                    guchar **out_rgba, int *out_w, int *out_h) {
  gboolean jpeg = !strcmp(ct, "image/jpeg");
  if ((jpeg || !strcmp(ct, "image/png") || !strcmp(ct, "image/tiff")) && fsize < 48 * 1024 * 1024) {
    GdkTexture *raw = gdk_texture_new_from_filename(path, NULL);
    if (raw) {
      GdkTexture *t = shrink(raw, max_px, jpeg ? jpeg_orientation(path) : 1, out_rgba, out_w, out_h);
      g_object_unref(raw);
      return t;
    }
  }
  GdkPixbuf *src = gdk_pixbuf_new_from_file_at_scale(path, max_px, max_px, TRUE, NULL);
  if (!src) return NULL;
  GdkPixbuf *pb = gdk_pixbuf_apply_embedded_orientation(src);
  g_object_unref(src);
  if (!pb) return NULL;
  GdkTexture *raw = xp_texture_from_pixbuf(pb);
  g_object_unref(pb);
  if (!raw) return NULL;
  GdkTexture *t = shrink(raw, max_px, 1, out_rgba, out_w, out_h);
  g_object_unref(raw);
  return t;
}

/* ------------------------------------------------ bounded worker pool */
typedef struct {
  char *uri, *path, *ct, *key;
  gint64 mtime;
  goffset size;
  int px;
  gint wanted;        /* atomic: how many images still want it */
  gboolean skipped;   /* nobody wanted it when its turn came */
  GPtrArray *imgs;    /* the images waiting, main thread only */
  GdkTexture *tex;    /* result produced by worker */
} Job;

static GThreadPool *thumb_pool;
static GHashTable *inflight;   /* key -> Job*, main thread only */

static void job_free(Job *j) {
  g_ptr_array_unref(j->imgs);
  g_clear_object(&j->tex);
  g_free(j->uri); g_free(j->path); g_free(j->ct); g_free(j->key);
  g_free(j);
}

static gboolean thumb_done_idle(gpointer d) {
  Job *j = d;
  if (j->skipped && j->imgs->len) {   /* scrolled back to it meanwhile */
    j->skipped = FALSE;
    g_thread_pool_push(thumb_pool, j, NULL);
    return G_SOURCE_REMOVE;
  }
  g_hash_table_remove(inflight, j->key);
  if (j->tex) lru_put(j->key, j->uri, j->tex);
  for (guint i = 0; i < j->imgs->len; i++) {
    GtkWidget *w = j->imgs->pdata[i];
    g_object_set_data(G_OBJECT(w), "xp-thumb", NULL);
    if (j->tex) gtk_image_set_from_paintable(GTK_IMAGE(w), GDK_PAINTABLE(j->tex));
  }
  job_free(j);
  if (!g_hash_table_size(inflight)) xp_trim_memory();   /* the full size pictures are gone */
  return G_SOURCE_REMOVE;
}

static void thumb_worker(gpointer data, gpointer u) {
  Job *j = data;
  if (!g_atomic_int_get(&j->wanted)) { j->skipped = TRUE; g_idle_add(thumb_done_idle, j); return; }
  int st = store_for(j->px);
  GdkTexture *tex = NULL;
  /* Check shared cache: exact target size first, then larger sizes (never upscale 128 -> 256) */
  int tries[3] = {st, st < 256 ? 256 : 0, st < 512 ? 512 : 0};
  for (int i = 0; i < 3 && !tex; i++) {
    if (!tries[i]) continue;
    char *tp = thumb_path(j->uri, tries[i]);
    tex = load_cached_tex(tp, j->mtime, j->px);
    g_free(tp);
  }
  if (!tex && j->path && can_generate(j->ct, j->size)) {
    guchar *rgba = NULL; int rw = 0, rh = 0;
    gboolean want_save = !strstr(j->path, "/.cache/thumbnails/");
    GdkTexture *full = decode_image_tex(j->path, j->ct, j->size, st, want_save ? &rgba : NULL, &rw, &rh);
    if (full) {
      if (want_save && rgba) {
        char *tp = thumb_path(j->uri, st);
        write_thumb_png(tp, rgba, rw, rh, rw * 4, j->uri, j->mtime, j->size);
        g_free(tp);
      }
      g_free(rgba);
      tex = j->px < st ? shrink(full, j->px, 1, NULL, NULL, NULL) : g_object_ref(full);
      g_object_unref(full);
    }
  }
  j->tex = tex;
  g_idle_add(thumb_done_idle, j);
}

void xp_thumb_cancel(GtkWidget *img) {
  const char *key = img ? g_object_get_data(G_OBJECT(img), "xp-thumb") : NULL;
  if (!key) return;
  Job *j = inflight ? g_hash_table_lookup(inflight, key) : NULL;
  if (j && g_ptr_array_remove_fast(j->imgs, img)) g_atomic_int_add(&j->wanted, -1);
  g_object_set_data(G_OBJECT(img), "xp-thumb", NULL);
}

void xp_thumb_request(GtkWidget *img, GFileInfo *info, int size) {
  xp_thumb_cancel(img);
  if (g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR) return;
  const char *ct = xp_info_content_type(info);
  goffset fsz = g_file_info_get_size(info);
  if (!can_generate(ct, fsz) && !may_have_external_thumb(ct)) return;
  GFile *f = xp_info_file(info);
  if (!f) return;
  char *uri = g_file_get_uri(f);
  int px = px_for(size);
  gint64 mtime = (gint64)g_file_info_get_attribute_uint64(info, "time::modified");
  char *key = g_strdup_printf("%d:%" G_GINT64_FORMAT ":%s", px, mtime, uri);
  GdkTexture *t = lru_get(key);
  if (t) {
    gtk_image_set_from_paintable(GTK_IMAGE(img), GDK_PAINTABLE(t));
    g_free(uri); g_free(key);
    return;
  }
  g_object_set_data_full(G_OBJECT(img), "xp-thumb", g_strdup(key), g_free);
  if (!inflight) inflight = g_hash_table_new(g_str_hash, g_str_equal);
  Job *same = g_hash_table_lookup(inflight, key);
  if (same) {
    g_ptr_array_add(same->imgs, g_object_ref(img));
    g_atomic_int_add(&same->wanted, 1);
    g_free(uri); g_free(key);
    return;
  }
  if (!thumb_pool) {
    thumb_pool = g_thread_pool_new(thumb_worker, NULL, 2, FALSE, NULL);
    g_thread_pool_set_max_idle_time(3000);
  }
  Job *j = g_new0(Job, 1);
  j->uri = uri; j->key = key; j->px = px;
  j->path = g_file_get_path(f);
  j->ct = g_strdup(ct);
  j->mtime = mtime;
  j->size = fsz;
  j->imgs = g_ptr_array_new_with_free_func(g_object_unref);
  g_ptr_array_add(j->imgs, g_object_ref(img));
  j->wanted = 1;
  g_hash_table_insert(inflight, j->key, j);
  g_thread_pool_push(thumb_pool, j, NULL);
}

/* ------------------------------------------------------------ preview pane */
typedef struct { GFile *f; int size; } Prev;
static void prev_free(Prev *p) { g_object_unref(p->f); g_free(p); }

static void prev_thread(GTask *task, gpointer so, gpointer data, GCancellable *c) {
  Prev *p = data;
  if (g_task_return_error_if_cancelled(task)) return;
  GdkTexture *tex = NULL;
  char *path = g_file_get_path(p->f);
  GFileInfo *i = g_file_query_info(p->f, "standard::content-type,standard::size,time::modified", 0, c, NULL);
  const char *ct = i ? g_file_info_get_content_type(i) : NULL;
  if (path && i && !g_cancellable_is_cancelled(c) && can_generate_sz(ct, g_file_info_get_size(i), 300 * 1024 * 1024)) {
    tex = decode_image_tex(path, ct, g_file_info_get_size(i), p->size, NULL, NULL, NULL);
  }
  if (!tex && i && !g_cancellable_is_cancelled(c)) {
    /* videos, PDFs and others: whatever another app put in the cache */
    char *uri = g_file_get_uri(p->f);
    int sizes[] = {512, 256, 128};
    gint64 mt = (gint64)g_file_info_get_attribute_uint64(i, "time::modified");
    for (int k = 0; k < 3 && !tex; k++) {
      char *tp = thumb_path(uri, sizes[k]);
      tex = load_cached_tex(tp, mt, p->size);
      g_free(tp);
    }
    g_free(uri);
  }
  g_free(path);
  if (i) g_object_unref(i);
  if (tex) g_task_return_pointer(task, tex, g_object_unref);
  else g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "no preview");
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
  xp_trim_memory();
  return g_task_propagate_pointer(G_TASK(res), err);
}
