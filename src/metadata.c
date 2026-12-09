/* File metadata: read every tag of any file (ExifTool), edit them, remove them
 * from one or many files, plus the extended attributes Linux keeps next to a
 * file (notes, download origin). ExifTool writes most image, video and PDF
 * formats; MP3, FLAC, Ogg, MKV, WebM, AVI and WAV are rewritten with FFmpeg
 * (streams copied, never re encoded). Reading runs in one long lived ExifTool
 * (-stay_open) on a background thread, so the metadata columns stay fast. */
#include "xplora.h"
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <utime.h>
#include <glib/gstdio.h>

/* ------------------------------------------------------------ tools */
static char *find_tool(const char *name) {
  char *p = xp_find_program(name);
  if (p) return p;
  const char *ad = g_getenv("APPDIR");
  if (ad) {
    p = g_build_filename(ad, "usr/lib/xplora/bin", name, NULL);
    if (g_file_test(p, G_FILE_TEST_IS_EXECUTABLE)) return p;
    g_free(p);
  }
  /* Arch keeps Perl scripts out of the default PATH of a desktop session */
  const char *extra[] = {"/usr/bin/vendor_perl", "/usr/bin/site_perl", "/usr/local/bin"};
  for (guint i = 0; i < G_N_ELEMENTS(extra); i++) {
    p = g_build_filename(extra[i], name, NULL);
    if (g_file_test(p, G_FILE_TEST_IS_EXECUTABLE)) return p;
    g_free(p);
  }
  return NULL;
}

const char *xp_meta_exiftool(void) {
  static gsize once; static char *p;
  if (g_once_init_enter(&once)) { p = find_tool("exiftool"); g_once_init_leave(&once, 1); }
  return p;
}
const char *xp_meta_ffmpeg(void) {
  static gsize once; static char *p;
  if (g_once_init_enter(&once)) { p = find_tool("ffmpeg"); g_once_init_leave(&once, 1); }
  return p;
}
static const char *ffprobe(void) {
  static gsize once; static char *p;
  if (g_once_init_enter(&once)) { p = find_tool("ffprobe"); g_once_init_leave(&once, 1); }
  return p;
}

/* what ExifTool can write: tag names and file extensions, asked once */
static GHashTable *w_tags, *w_ext;
static void load_lists(void) {
  static gsize once;
  if (!g_once_init_enter(&once)) return;
  GHashTable *tags = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  GHashTable *ext = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  const char *et = xp_meta_exiftool();
  for (int k = 0; et && k < 2; k++) {
    char *out = NULL;
    const char *argv[] = {et, k ? "-listwf" : "-listw", NULL};
    if (g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &out, NULL, NULL, NULL) && out) {
      char *nl = strchr(out, '\n');
      char **w = g_strsplit_set(nl ? nl : "", " \n\t", -1);
      for (int i = 0; w[i]; i++) if (*w[i]) g_hash_table_add(k ? ext : tags, g_ascii_strdown(w[i], -1));
      g_strfreev(w);
    }
    g_free(out);
  }
  w_tags = tags; w_ext = ext;
  g_once_init_leave(&once, 1);
}

static char *ext_of(const char *path) {
  const char *b = strrchr(path, '/');
  const char *d = strrchr(b ? b : path, '.');
  return d && d[1] ? g_ascii_strdown(d + 1, -1) : g_strdup("");
}

static gboolean et_can_write(const char *path) {
  load_lists();
  char *e = ext_of(path);
  gboolean r = *e && g_hash_table_contains(w_ext, e);
  g_free(e);
  return r;
}

/* formats FFmpeg rewrites (streams copied); Ogg keeps tags on the stream */
static const char *ff_exts[] = {"mp3", "flac", "ogg", "oga", "opus", "spx", "mkv", "mka", "webm", "avi",
                                "wav", "wma", "wmv", "asf", "wv", NULL};
static gboolean ff_can_write(const char *path) {
  if (!xp_meta_ffmpeg()) return FALSE;
  char *e = ext_of(path);
  gboolean r = g_strv_contains(ff_exts, e);
  g_free(e);
  return r;
}
static gboolean ff_stream_tags(const char *path) {
  char *e = ext_of(path);
  gboolean r = !strcmp(e, "ogg") || !strcmp(e, "oga") || !strcmp(e, "opus") || !strcmp(e, "spx");
  g_free(e);
  return r;
}

/* ------------------------------------------------------------ fields */
typedef struct { char *group, *tag, *value; } Field;
static void field_free(Field *f) { g_free(f->group); g_free(f->tag); g_free(f->value); g_free(f); }

/* a small JSON reader, enough for ExifTool's -j output */
static const char *jws(const char *p) { while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++; return p; }
static char *jstr(const char **pp) {
  const char *p = *pp + 1;
  GString *s = g_string_new(NULL);
  while (*p && *p != '"') {
    if (*p == '\\' && p[1]) {
      p++;
      switch (*p) {
      case 'n': g_string_append_c(s, '\n'); break;
      case 't': g_string_append_c(s, '\t'); break;
      case 'r': g_string_append_c(s, '\r'); break;
      case 'b': case 'f': break;
      case 'u': {
        char hex[5] = {0};
        for (int i = 0; i < 4 && p[1 + i]; i++) hex[i] = p[1 + i];
        gunichar c = (gunichar)strtoul(hex, NULL, 16);
        p += strlen(hex);
        if (c >= 0xD800 && c < 0xDC00 && p[1] == '\\' && p[2] == 'u') {
          char lo[5] = {0};
          for (int i = 0; i < 4 && p[3 + i]; i++) lo[i] = p[3 + i];
          gunichar l = (gunichar)strtoul(lo, NULL, 16);
          if (l >= 0xDC00 && l < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (l - 0xDC00); p += 2 + strlen(lo); }
        }
        if (g_unichar_validate(c)) g_string_append_unichar(s, c);
        break;
      }
      default: g_string_append_c(s, *p);
      }
      p++;
    } else g_string_append_c(s, *p++);
  }
  if (*p == '"') p++;
  *pp = p;
  return g_string_free(s, FALSE);
}
static char *jval(const char **pp) {
  const char *p = jws(*pp);
  char *r;
  if (*p == '"') r = jstr(&p);
  else if (*p == '[' || *p == '{') {
    char close = *p == '[' ? ']' : '}';
    gboolean obj = *p == '{';
    p++;
    GString *s = g_string_new(NULL);
    for (int guard = 0; *p && guard < 100000; guard++) {
      p = jws(p);
      if (*p == close) { p++; break; }
      if (s->len) g_string_append(s, ", ");
      if (obj && *p == '"') {
        char *k = jstr(&p);
        g_string_append_printf(s, "%s: ", k);
        g_free(k);
        p = jws(p);
        if (*p == ':') p++;
      }
      char *v = jval(&p);
      g_string_append(s, v);
      g_free(v);
      p = jws(p);
      if (*p == ',') p++;
      else if (*p != close) break;
    }
    r = g_string_free(s, FALSE);
  } else {
    const char *st = p;
    while (*p && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\n' && *p != '\r') p++;
    r = g_strndup(st, p - st);
  }
  *pp = p;
  return r;
}
static GPtrArray *parse_json(const char *s) {
  GPtrArray *a = g_ptr_array_new_with_free_func((GDestroyNotify)field_free);
  const char *p = jws(s ? s : "");
  if (*p != '[') return a;
  p = jws(p + 1);
  if (*p != '{') return a;
  p++;
  for (int guard = 0; *p && guard < 100000; guard++) {
    p = jws(p);
    if (*p == '}' || *p != '"') break;
    char *k = jstr(&p);
    p = jws(p);
    if (*p == ':') p++;
    char *v = jval(&p);
    p = jws(p);
    if (*p == ',') p++;
    if (strcmp(k, "SourceFile")) {
      Field *f = g_new0(Field, 1);
      char *c = strchr(k, ':');
      f->group = c ? g_strndup(k, c - k) : g_strdup("");
      f->tag = g_strdup(c ? c + 1 : k);
      f->value = v; v = NULL;
      g_ptr_array_add(a, f);
    }
    g_free(k); g_free(v);
  }
  return a;
}

/* tag "Artist" matches Artist and Comment-und matches Comment; "ID3:Title"
 * also checks the group (ID3 matches ID3v2_4) */
static gboolean tag_match(const Field *f, const char *spec) {
  const char *c = strchr(spec, ':');
  const char *t = c ? c + 1 : spec;
  if (c && g_ascii_strncasecmp(f->group, spec, c - spec)) return FALSE;
  size_t n = strlen(t);
  return !g_ascii_strncasecmp(f->tag, t, n) && (f->tag[n] == 0 || f->tag[n] == '-');
}
static const char *fields_lookup(GPtrArray *a, const char *spec) {
  for (guint i = 0; a && i < a->len; i++) if (tag_match(a->pdata[i], spec)) return ((Field *)a->pdata[i])->value;
  return NULL;
}

static gboolean tag_writable(const Field *f) {
  if (!strcmp(f->group, "System")) return !g_ascii_strcasecmp(f->tag, "FileModifyDate");
  if (!strcmp(f->group, "File")) return !g_ascii_strcasecmp(f->tag, "Comment");
  if (!strcmp(f->group, "Composite") || !strcmp(f->group, "ExifTool")) return FALSE;
  if (g_str_has_prefix(f->value ? f->value : "", "(Binary data")) return FALSE;
  load_lists();
  char *t = g_ascii_strdown(f->tag, -1);
  char *dash = strchr(t, '-');
  if (dash) *dash = 0;
  gboolean r = g_hash_table_contains(w_tags, t);
  g_free(t);
  return r;
}

/* ------------------------------------------------------------ ExifTool reader */
typedef void (*ReadCb)(GPtrArray *fields, const char *err, gpointer data);
typedef struct { char *path; gboolean fast; GPtrArray *fields; char *err; ReadCb cb; gpointer data; } Job;

static GThreadPool *pool;
static GSubprocess *et_proc;
static GOutputStream *et_in;
static GDataInputStream *et_out;

/* ExifTool is a Perl program that holds 25 to 55 MB, so it leaves when nothing asked
 * it anything for a while; the next question starts it again. */
#define ET_IDLE_SECONDS 20
static guint et_idle_src;

static void et_stop(void) {
  if (et_proc) g_subprocess_force_exit(et_proc);
  g_clear_object(&et_out);
  et_in = NULL;
  g_clear_object(&et_proc);
}
static gboolean et_start(void) {
  if (et_proc) return TRUE;
  const char *et = xp_meta_exiftool();
  if (!et) return FALSE;
  et_proc = g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
                             NULL, et, "-stay_open", "True", "-@", "-", NULL);
  if (!et_proc) return FALSE;
  et_in = g_subprocess_get_stdin_pipe(et_proc);
  et_out = g_data_input_stream_new(g_subprocess_get_stdout_pipe(et_proc));
  return TRUE;
}
static char *et_run(const char *args) {
  for (int attempt = 0; attempt < 2; attempt++) {
    if (!et_start()) return NULL;
    char *cmd = g_strdup_printf("%s-execute\n", args);
    gboolean ok = g_output_stream_write_all(et_in, cmd, strlen(cmd), NULL, NULL, NULL) && g_output_stream_flush(et_in, NULL, NULL);
    g_free(cmd);
    GString *s = g_string_new(NULL);
    while (ok) {
      gsize n;
      char *line = g_data_input_stream_read_line(et_out, &n, NULL, NULL);
      if (!line) { ok = FALSE; break; }
      if (!strcmp(line, "{ready}")) {
        g_free(line);
        char *out = g_utf8_make_valid(s->str, s->len);   /* old tags and names may not be UTF-8 */
        g_string_free(s, TRUE);
        return out;
      }
      g_string_append(s, line);
      g_string_append_c(s, '\n');
      g_free(line);
    }
    g_string_free(s, TRUE);
    et_stop();   /* it died: start a new one and try once more */
  }
  return NULL;
}

/* ffprobe tags, for the formats FFmpeg writes */
static char *unflat(const char *v) {
  GString *s = g_string_new(NULL);
  if (*v == '"') v++;
  for (; *v; v++) {
    if (*v == '\\' && v[1]) {
      v++;
      g_string_append_c(s, *v == 'n' ? '\n' : *v == 't' ? '\t' : *v == 'r' ? '\r' : *v);
    } else g_string_append_c(s, *v);
  }
  if (s->len && s->str[s->len - 1] == '"') g_string_truncate(s, s->len - 1);
  return g_string_free(s, FALSE);
}
static void ff_read(const char *path, GPtrArray *into) {
  if (!ffprobe()) return;
  gboolean st = ff_stream_tags(path);
  const char *argv[] = {ffprobe(), "-v", "error", st ? "-select_streams" : "-show_entries", st ? "a:0" : "format_tags",
                        st ? "-show_entries" : "-of", st ? "stream_tags" : "flat=s=_", st ? "-of" : path, st ? "flat=s=_" : NULL,
                        st ? path : NULL, NULL};
  char *out = NULL;
  if (!g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &out, NULL, NULL, NULL) || !out) return;
  char **lines = g_strsplit(out, "\n", -1);
  for (int i = 0; lines[i]; i++) {
    char *t = strstr(lines[i], "_tags_");
    char *eq = t ? strchr(t, '=') : NULL;
    if (!eq) continue;
    Field *f = g_new0(Field, 1);
    f->group = g_strdup("FFmpeg");
    f->tag = g_ascii_strdown(t + 6, eq - t - 6);
    f->value = unflat(eq + 1);
    g_ptr_array_add(into, f);
  }
  g_strfreev(lines);
  g_free(out);
}

static gboolean job_done(gpointer d);
static void worker(gpointer data, gpointer u) {
  Job *j = data;
  if (!j->path) { et_stop(); g_free(j); return; }
  struct stat sb = {0};
  if (!j->fast) load_lists();
  /* a named pipe or a device would make the tools wait for ever */
  if (stat(j->path, &sb) != 0 || !S_ISREG(sb.st_mode)) j->err = g_strdup("Only regular files keep metadata");
  else if (!xp_meta_exiftool()) j->err = g_strdup("ExifTool is not installed");
  else if (strpbrk(j->path, "\n\r")) j->err = g_strdup("This file name can't be passed to ExifTool");
  else {
    char *args = g_strdup_printf("-j\n-G1\n-a\n-s\n-sep\n, \n-api\nlargefilesupport=1\n%s%s\n", j->fast ? "-fast\n" : "", j->path);
    char *out = et_run(args);
    g_free(args);
    if (!out) j->err = g_strdup("ExifTool stopped working");
    else {
      j->fields = parse_json(out);
      if (!j->fields->len) { g_free(j->err); j->err = g_strdup("ExifTool could not read this file"); }
    }
    g_free(out);
  }
  if (!j->fast && S_ISREG(sb.st_mode) && ff_can_write(j->path)) {
    if (!j->fields) j->fields = g_ptr_array_new_with_free_func((GDestroyNotify)field_free);
    ff_read(j->path, j->fields);
  }
  g_idle_add(job_done, j);
}
static gboolean et_idle(gpointer d) {
  et_idle_src = 0;
  if (pool) g_thread_pool_push(pool, g_new0(Job, 1), NULL);   /* no path: stop ExifTool, on its own thread */
  return G_SOURCE_REMOVE;
}
void xp_meta_idle_shutdown(void) {
  if (et_proc) g_subprocess_force_exit(et_proc);
}

static gboolean job_done(gpointer d) {
  Job *j = d;
  if (et_idle_src) g_source_remove(et_idle_src);
  et_idle_src = g_timeout_add_seconds(ET_IDLE_SECONDS, et_idle, NULL);
  j->cb(j->fields, j->err, j->data);
  if (j->fields) g_ptr_array_unref(j->fields);
  g_free(j->err); g_free(j->path); g_free(j);
  return G_SOURCE_REMOVE;
}
static void read_async(const char *path, gboolean fast, ReadCb cb, gpointer data) {
  if (!pool) pool = g_thread_pool_new(worker, NULL, 1, FALSE, NULL);
  Job *j = g_new0(Job, 1);
  j->path = g_strdup(path); j->fast = fast; j->cb = cb; j->data = data;
  g_thread_pool_push(pool, j, NULL);
}

/* ------------------------------------------------------------ extended attributes */
static GPtrArray *xattr_list(const char *path) {
  GPtrArray *a = g_ptr_array_new_with_free_func((GDestroyNotify)field_free);
  ssize_t n = llistxattr(path, NULL, 0);
  if (n <= 0) return a;
  char *buf = g_malloc(n + 1);
  n = llistxattr(path, buf, n);
  for (ssize_t i = 0; i < n; i += strlen(buf + i) + 1) {
    const char *name = buf + i;
    if (!g_str_has_prefix(name, "user.")) continue;
    ssize_t vn = lgetxattr(path, name, NULL, 0);
    if (vn < 0 || vn > 65536) continue;
    char *v = g_malloc0(vn + 1);
    lgetxattr(path, name, v, vn);
    Field *f = g_new0(Field, 1);
    f->group = g_strdup("xattr");
    f->tag = g_strdup(name);
    f->value = g_utf8_validate(v, vn, NULL) ? g_strdup(v) : g_strdup_printf("(%zd bytes of binary data)", vn);
    g_free(v);
    g_ptr_array_add(a, f);
  }
  g_free(buf);
  return a;
}
static gboolean xattr_set(const char *path, const char *name, const char *v, char **err) {
  int r = v && *v ? lsetxattr(path, name, v, strlen(v), 0) : lremovexattr(path, name);
  if (r != 0 && !(errno == ENODATA && !(v && *v))) {
    if (err) *err = g_strdup_printf("%s: %s", name, errno == ENOTSUP ? "this drive does not keep extended attributes" : g_strerror(errno));
    return FALSE;
  }
  return TRUE;
}
static int xattr_clear(const char *path) {
  GPtrArray *a = xattr_list(path);
  int n = 0;
  for (guint i = 0; i < a->len; i++) if (lremovexattr(path, ((Field *)a->pdata[i])->tag) == 0) n++;
  g_ptr_array_unref(a);
  return n;
}
static void xattr_copy(const char *from, const char *to) {
  GPtrArray *a = xattr_list(from);
  for (guint i = 0; i < a->len; i++) {
    Field *f = a->pdata[i];
    ssize_t vn = lgetxattr(from, f->tag, NULL, 0);
    if (vn < 0) continue;
    char *v = g_malloc(vn + 1);
    if (lgetxattr(from, f->tag, v, vn) == vn) lsetxattr(to, f->tag, v, vn, 0);
    g_free(v);
  }
  g_ptr_array_unref(a);
}

char *xp_note_get(const char *path) {
  char buf[1024];
  ssize_t n = path ? lgetxattr(path, "user.xdg.comment", buf, sizeof buf - 1) : -1;
  if (n < 0 && path && errno == ERANGE) {   /* a long note */
    char *big = g_malloc(65537);
    n = lgetxattr(path, "user.xdg.comment", big, 65536);
    if (n > 0) { big[n] = 0; if (g_utf8_validate(big, n, NULL)) return big; }
    g_free(big);
    return NULL;
  }
  if (n <= 0) return NULL;
  buf[n] = 0;
  return g_utf8_validate(buf, n, NULL) ? g_strdup(buf) : NULL;
}
gboolean xp_note_set(const char *path, const char *text, char **err) {
  return xattr_set(path, "user.xdg.comment", text, err);
}

/* ------------------------------------------------------------ column values */
typedef struct { gint64 mtime; goffset size; GPtrArray *fields; } CEntry;
static GHashTable *ccache, *cpending, *cwaiting;
static guint col_refresh_src;

static void centry_free(CEntry *e) { if (e->fields) g_ptr_array_unref(e->fields); g_free(e); }
static void clabel_gone(gpointer d, GObject *was) { if (cwaiting) g_hash_table_remove(cwaiting, was); }

static void set_col_text(GtkWidget *l, GPtrArray *fields) {
  const char *tag = g_object_get_data(G_OBJECT(l), "xp-meta-tag");
  const char *v = tag ? fields_lookup(fields, tag) : NULL;
  char *one = v ? g_strdup(v) : NULL;
  if (one) g_strdelimit(one, "\n\r\t", ' ');
  gtk_label_set_text(GTK_LABEL(l), one ? one : "");
  gtk_widget_set_tooltip_text(l, v && strlen(v) > 40 ? v : NULL);
  g_free(one);
}

static gboolean spec_match(const char *group, const char *tag, const char *spec) {
  Field f = {(char *)group, (char *)tag, NULL};
  return tag_match(&f, spec);
}

/* Files wait here, one is read at a time: leaving a folder of 2,000 photos drops
 * the ones nobody looks at any more. */
static GQueue col_queue = G_QUEUE_INIT;
static gboolean col_busy;
static void col_read_done(GPtrArray *fields, const char *err, gpointer data);

static gboolean col_wanted(const char *path) {
  GHashTableIter it;
  gpointer k;
  g_hash_table_iter_init(&it, cwaiting);
  while (g_hash_table_iter_next(&it, &k, NULL))
    if (!g_strcmp0(g_object_get_data(G_OBJECT(k), "xp-meta-path"), path)) return TRUE;
  return FALSE;
}
static void col_pump(void) {
  char *p;
  while (!col_busy && (p = g_queue_pop_head(&col_queue))) {
    if (col_wanted(p)) { col_busy = TRUE; read_async(p, TRUE, col_read_done, p); }
    else { g_hash_table_remove(cpending, p); g_free(p); }
  }
}

static void col_read_done(GPtrArray *fields, const char *err, gpointer data) {
  char *path = data;
  struct stat st;
  g_hash_table_remove(cpending, path);
  col_busy = FALSE;
  if (stat(path, &st) == 0) {
    if (g_hash_table_size(ccache) >= 4000) g_hash_table_remove_all(ccache);
    CEntry *e = g_new0(CEntry, 1);
    e->mtime = st.st_mtime; e->size = st.st_size;
    /* a photo has a hundred fields; keep only those a column shows */
    e->fields = g_ptr_array_new_with_free_func((GDestroyNotify)field_free);
    for (guint i = 0; fields && i < fields->len; i++) {
      Field *s = fields->pdata[i];
      if (!xp_cols_wants(s->group, s->tag, spec_match)) continue;
      Field *f = g_new0(Field, 1);
      f->group = g_strdup(s->group); f->tag = g_strdup(s->tag); f->value = g_strdup(s->value);
      g_ptr_array_add(e->fields, f);
    }
    g_hash_table_replace(ccache, g_strdup(path), e);
  }
  GHashTableIter it;
  gpointer k;
  g_hash_table_iter_init(&it, cwaiting);
  while (g_hash_table_iter_next(&it, &k, NULL)) {
    const char *p = g_object_get_data(G_OBJECT(k), "xp-meta-path");
    if (p && !strcmp(p, path)) {
      set_col_text(k, fields);
      g_object_weak_unref(G_OBJECT(k), clabel_gone, NULL);
      g_hash_table_iter_remove(&it);
    }
  }
  g_free(path);
  col_pump();
}

void xp_meta_column_unbind(GtkWidget *label) {
  g_object_set_data(G_OBJECT(label), "xp-meta-path", NULL);
  g_object_set_data(G_OBJECT(label), "xp-meta-tag", NULL);
  if (cwaiting && g_hash_table_remove(cwaiting, label)) g_object_weak_unref(G_OBJECT(label), clabel_gone, NULL);
}

void xp_meta_column_forget_all(void) { if (ccache) g_hash_table_remove_all(ccache); }

void xp_meta_column_bind(GtkWidget *label, GFileInfo *info, const char *tag) {
  if (!ccache) {
    ccache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)centry_free);
    cpending = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    cwaiting = g_hash_table_new(g_direct_hash, g_direct_equal);
  }
  GFile *f = info ? xp_info_file(info) : NULL;
  const char *p = f && g_file_info_get_file_type(info) == G_FILE_TYPE_REGULAR ? g_file_peek_path(f) : NULL;
  g_object_set_data_full(G_OBJECT(label), "xp-meta-path", g_strdup(p), g_free);
  g_object_set_data_full(G_OBJECT(label), "xp-meta-tag", g_strdup(tag), g_free);
  gtk_label_set_text(GTK_LABEL(label), "");
  gtk_widget_set_tooltip_text(label, NULL);
  if (!p || !tag || !*tag || !xp_meta_exiftool() || g_str_has_prefix(p, "/proc/") || g_str_has_prefix(p, "/sys/")) return;
  CEntry *e = g_hash_table_lookup(ccache, p);
  gint64 mt = (gint64)g_file_info_get_attribute_uint64(info, "time::modified");
  if (e && e->size == g_file_info_get_size(info) && (!mt || e->mtime == mt)) { set_col_text(label, e->fields); return; }
  if (!g_hash_table_contains(cwaiting, label)) {
    g_hash_table_add(cwaiting, label);
    g_object_weak_ref(G_OBJECT(label), clabel_gone, NULL);
  }
  if (!g_hash_table_contains(cpending, p)) {
    g_hash_table_add(cpending, g_strdup(p));
    g_queue_push_tail(&col_queue, g_strdup(p));
    col_pump();
  }
}

static gboolean col_refresh(gpointer d) {
  col_refresh_src = 0;
  GPtrArray *all = xp_all_tabs();
  for (guint i = 0; i < all->len; i++) xp_tab_refresh_items(all->pdata[i]);
  g_ptr_array_free(all, TRUE);
  xp_cols_refresh_notes();
  return G_SOURCE_REMOVE;
}
void xp_meta_forget(const char *path) {
  if (ccache && path) g_hash_table_remove(ccache, path);
  if (!col_refresh_src) col_refresh_src = g_timeout_add(150, col_refresh, NULL);
}

/* ------------------------------------------------------------ writing */
static char *et_escape(const char *v) {
  GString *s = g_string_new(NULL);
  for (const char *p = v ? v : ""; *p; p++) {
    if (*p == '&') g_string_append(s, "&amp;");
    else if (*p == '\n') g_string_append(s, "&#xa;");
    else if (*p == '\r') g_string_append(s, "&#xd;");
    else g_string_append_c(s, *p);
  }
  return g_string_free(s, FALSE);
}

/* run a tool, collect its messages; TRUE when it worked */
static gboolean run_tool(const char *const *argv, char **err) {
  GError *e = NULL;
  GSubprocess *p = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE, &e);
  if (!p) { if (err) *err = g_strdup(e->message); g_error_free(e); return FALSE; }
  char *out = NULL, *er = NULL;
  g_subprocess_communicate_utf8(p, NULL, NULL, &out, &er, NULL);
  gboolean ok = g_subprocess_get_if_exited(p) && g_subprocess_get_exit_status(p) == 0;
  /* ExifTool says "0 image files updated" with only a warning when a tag can't be written */
  if (ok && out && ((strstr(out, "0 image files updated") && !strstr(out, "unchanged")) ||
                    g_str_has_prefix(out, "    0 image files created") || strstr(out, "\n    0 image files created"))) ok = FALSE;
  if (!ok && err) {
    GString *m = g_string_new(NULL);
    char **lines = g_strsplit(er && *er ? er : out ? out : "", "\n", -1);
    for (int i = 0; lines[i]; i++) {
      char *l = g_strstrip(lines[i]);
      if (!*l || g_str_has_prefix(l, "Nothing to do") || strstr(l, "files updated") || strstr(l, "files unchanged") || strstr(l, "files created")) continue;
      if (m->len) g_string_append(m, "\n");
      g_string_append(m, l);
      if (m->len > 400) break;
    }
    g_strfreev(lines);
    if (!m->len) g_string_append(m, "it did not work");
    *err = g_string_free(m, FALSE);
  }
  g_free(out); g_free(er);
  g_object_unref(p);
  return ok;
}

/* temp_beside declared early so et_write and rm_one can write atomically to a
 * hidden temp file instead of letting ExifTool create a visible *_exiftool_tmp
 * (which can leave a 0-byte ghost row in GTK's GtkDirectoryList). */
static char *temp_beside(const char *path) {
  char *dir = g_path_get_dirname(path), *base = g_path_get_basename(path);
  char *t = NULL;
  static gint count;   /* two threads never get the same name */
  for (int i = 0; i < 100; i++) {
    char *name = g_strdup_printf(".xplora-%d-%d-%s", (int)getpid(), g_atomic_int_add(&count, 1), base);
    t = g_build_filename(dir, name, NULL);
    g_free(name);
    if (!g_file_test(t, G_FILE_TEST_EXISTS)) break;
    g_clear_pointer(&t, g_free);
  }
  g_free(dir); g_free(base);
  return t;
}

static gboolean et_write(const char *path, GPtrArray *assigns /* "Tag=value" */, gboolean keep_date, char **err) {
  struct stat st;
  if (stat(path, &st) != 0) { *err = g_strdup(g_strerror(errno)); return FALSE; }
  if (strpbrk(path, "\n\r")) { *err = g_strdup("This file name can't be passed to ExifTool"); return FALSE; }
  for (guint i = 0; i < assigns->len; i++) {
    const char *s = assigns->pdata[i], *eq = strchr(s, '=');
    /* "Tag<=file" would read another file into the tag */
    const char *bad = strpbrk(s, "<\n\r");
    if (!eq || eq == s || (bad && bad < eq)) {
      *err = g_strdup("That is not a field name");
      return FALSE;
    }
  }
  char *tmp = temp_beside(path);
  if (!tmp) { *err = g_strdup("no room for a temporary file"); return FALSE; }
  char *argfile = g_build_filename(g_get_tmp_dir(), "xplora-et-XXXXXX", NULL);
  int fd = g_mkstemp(argfile);
  if (fd < 0) { *err = g_strdup(g_strerror(errno)); g_free(argfile); g_free(tmp); return FALSE; }
  GString *a = g_string_new("-E\n-sep\n, \n-api\nlargefilesupport=1\n");
  if (keep_date) g_string_append(a, "-P\n");
  g_string_append_printf(a, "-o\n%s\n", tmp);
  for (guint i = 0; i < assigns->len; i++) {
    const char *s = assigns->pdata[i];
    const char *eq = strchr(s, '=');
    char *v = et_escape(eq ? eq + 1 : "");
    g_string_append_printf(a, "-%.*s=%s\n", (int)(eq ? eq - s : (long)strlen(s)), s, v);
    g_free(v);
  }
  g_string_append_printf(a, "%s\n", path);
  gboolean ok = write(fd, a->str, a->len) == (ssize_t)a->len;
  close(fd);
  g_string_free(a, TRUE);
  if (ok) {
    const char *argv[] = {xp_meta_exiftool(), "-@", argfile, NULL};
    ok = run_tool(argv, err) && g_file_test(tmp, G_FILE_TEST_EXISTS);
    if (!ok && !*err) *err = g_strdup("ExifTool could not write those fields");
  } else *err = g_strdup("could not write a temporary file");
  if (ok) {
    chmod(tmp, st.st_mode & 07777);
    xattr_copy(path, tmp);
    if (keep_date) { struct utimbuf ut = {st.st_atime, st.st_mtime}; utime(tmp, &ut); }
    if (rename(tmp, path) != 0) { *err = g_strdup(g_strerror(errno)); ok = FALSE; }
  }
  if (!ok) g_unlink(tmp);
  g_unlink(argfile);
  g_free(argfile); g_free(tmp);
  return ok;
}

/* FFmpeg rewrite into a temporary file next to the original, then rename it
 * over the original (or keep it as the copy) */

static gboolean ff_rewrite(const char *path, const char *dest, GPtrArray *meta /* "key=value" */, gboolean strip, gboolean keep_cover,
                           gboolean keep_date, gboolean keep_xattr, char **err) {
  struct stat st;
  if (stat(path, &st) != 0) { *err = g_strdup(g_strerror(errno)); return FALSE; }
  char *tmp = dest ? NULL : temp_beside(path);
  if (!dest && !tmp) { *err = g_strdup("no room for a temporary file"); return FALSE; }
  GPtrArray *av = g_ptr_array_new_with_free_func(g_free);
  const char *base[] = {xp_meta_ffmpeg(), "-nostdin", "-hide_banner", "-v", "error", "-y", "-i", path, "-map", "0", "-c", "copy"};
  for (guint i = 0; i < G_N_ELEMENTS(base); i++) g_ptr_array_add(av, g_strdup(base[i]));
  char *e = ext_of(path);
  gboolean st_tags = ff_stream_tags(path);
  if (strip) {
    const char *s[] = {"-map_metadata", "-1", "-map_metadata:s", "-1", "-map_chapters", "-1", "-fflags", "+bitexact",
                       "-flags:v", "+bitexact", "-flags:a", "+bitexact"};
    for (guint i = 0; i < G_N_ELEMENTS(s); i++) g_ptr_array_add(av, g_strdup(s[i]));
    gboolean audio = !strcmp(e, "mp3") || !strcmp(e, "flac") || !strcmp(e, "oga") || !strcmp(e, "spx") || !strcmp(e, "ogg") || !strcmp(e, "opus") ||
                     !strcmp(e, "wma") || !strcmp(e, "wv");
    if (audio && !keep_cover) { g_ptr_array_add(av, g_strdup("-map")); g_ptr_array_add(av, g_strdup("-0:v?")); }
    if (!strcmp(e, "mp3")) { g_ptr_array_add(av, g_strdup("-write_id3v1")); g_ptr_array_add(av, g_strdup("0")); }
  } else {
    if (!strcmp(e, "mp3")) { g_ptr_array_add(av, g_strdup("-id3v2_version")); g_ptr_array_add(av, g_strdup("3")); }
    for (guint i = 0; meta && i < meta->len; i++) {
      g_ptr_array_add(av, g_strdup(st_tags ? "-metadata:s:a:0" : "-metadata"));
      g_ptr_array_add(av, g_strdup(meta->pdata[i]));
    }
  }
  g_ptr_array_add(av, g_strdup(dest ? dest : tmp));
  g_ptr_array_add(av, NULL);
  gboolean ok = run_tool((const char *const *)av->pdata, err);
  const char *out = dest ? dest : tmp;
  if (ok) {
    chmod(out, st.st_mode & 07777);
    if (keep_xattr) xattr_copy(path, out);
    if (keep_date) { struct utimbuf ut = {st.st_atime, st.st_mtime}; utime(out, &ut); }
    if (!dest && rename(tmp, path) != 0) { *err = g_strdup(g_strerror(errno)); ok = FALSE; }
  }
  if (!ok) g_unlink(out);
  g_ptr_array_unref(av);
  g_free(tmp); g_free(e);
  return ok;
}

/* ------------------------------------------------------------ editor */
typedef enum { K_ET, K_FF, K_XATTR } Kind;
typedef struct Ed Ed;
typedef struct {
  Ed *e;
  Kind kind;
  char *key;          /* Group:Tag, Tag, ffmpeg key or user.xxx */
  char *orig;         /* NULL for a field added now */
  GtkWidget *entry;   /* GtkEntry or GtkTextView */
  GtkWidget *row;
  char *find;         /* lower case text the filter looks at */
  gboolean deleted;
} Row;

struct Ed {
  XpWindow *w;
  char *path;
  GtkWidget *root, *status, *search, *list, *save, *add, *remove;
  GPtrArray *rows;
  gboolean et_w, ff_w, busy, alive;
  int nfields;
  char *state;
};

static GPtrArray *editors;   /* Ed*, newest last, for the test hook */

static void row_free(Row *r) { g_free(r->key); g_free(r->orig); g_free(r->find); g_free(r); }

static char *row_text(Row *r) {
  if (GTK_IS_TEXT_VIEW(r->entry)) {
    GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(r->entry));
    GtkTextIter s, en;
    gtk_text_buffer_get_bounds(b, &s, &en);
    return gtk_text_buffer_get_text(b, &s, &en, FALSE);
  }
  return g_strdup(gtk_editable_get_text(GTK_EDITABLE(r->entry)));
}
static gboolean row_dirty(Row *r) {
  if (r->deleted) return r->orig != NULL;
  char *t = row_text(r);
  gboolean d = g_strcmp0(t, r->orig ? r->orig : "") != 0;
  g_free(t);
  return d;
}
static int ed_dirty(Ed *e) {
  int n = 0;
  for (guint i = 0; i < e->rows->len; i++) if (row_dirty(e->rows->pdata[i])) n++;
  return n;
}
static void ed_update(Ed *e) {
  if (!e->alive) return;
  int d = ed_dirty(e);
  gtk_widget_set_sensitive(e->save, d > 0 && !e->busy);
  gtk_widget_set_sensitive(e->add, !e->busy);
  gtk_widget_set_sensitive(e->remove, !e->busy);
  char *s = d ? g_strdup_printf("Save %d change%s", d, d == 1 ? "" : "s") : g_strdup("Save");
  gtk_button_set_label(GTK_BUTTON(e->save), s);
  g_free(s);
}
static void row_changed(gpointer w, Row *r) { ed_update(r->e); }

static char *humanize(const char *tag) {
  GString *s = g_string_new(NULL);
  for (const char *p = tag; *p; p++) {
    if (p > tag && g_ascii_isupper(*p) && (g_ascii_islower(p[-1]) || (p[1] && g_ascii_islower(p[1]) && g_ascii_isupper(p[-1]))))
      g_string_append_c(s, ' ');
    g_string_append_c(s, *p);
  }
  return g_string_free(s, FALSE);
}

static void row_delete(GtkButton *b, Row *r) {
  r->deleted = TRUE;
  if (GTK_IS_TEXT_VIEW(r->entry)) gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(r->entry)), "", -1);
  else gtk_editable_set_text(GTK_EDITABLE(r->entry), "");
  gtk_widget_add_css_class(r->row, "xp-meta-deleted");
  gtk_widget_set_sensitive(r->entry, FALSE);
  ed_update(r->e);
}

static GtkWidget *ed_grid(Ed *e, const char *title) {
  GtkWidget *h = gtk_label_new(title);
  gtk_label_set_xalign(GTK_LABEL(h), 0);
  gtk_widget_add_css_class(h, "heading");
  gtk_widget_add_css_class(h, "xp-meta-group");
  gtk_widget_set_margin_top(h, 10);
  gtk_box_append(GTK_BOX(e->list), h);
  GtkWidget *g = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(g), 4);
  gtk_grid_set_column_spacing(GTK_GRID(g), 10);
  gtk_box_append(GTK_BOX(e->list), g);
  g_object_set_data(G_OBJECT(g), "xp-head", h);
  return g;
}

static Row *add_row(Ed *e, GtkWidget *grid, Kind kind, const char *key, const char *label, const char *tip, const char *value,
                    gboolean editable, gboolean new_field) {
  int r = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(grid), "xp-n"));
  g_object_set_data(G_OBJECT(grid), "xp-n", GINT_TO_POINTER(r + 1));
  GtkWidget *k = gtk_label_new(label);
  gtk_label_set_xalign(GTK_LABEL(k), 1);
  gtk_label_set_ellipsize(GTK_LABEL(k), PANGO_ELLIPSIZE_END);
  gtk_label_set_width_chars(GTK_LABEL(k), 18);
  gtk_label_set_max_width_chars(GTK_LABEL(k), 22);
  gtk_widget_set_valign(k, GTK_ALIGN_START);
  gtk_widget_set_margin_top(k, editable ? 6 : 0);
  gtk_widget_add_css_class(k, "xp-kv-key");
  gtk_widget_set_tooltip_text(k, tip);
  gtk_grid_attach(GTK_GRID(grid), k, 0, r, 1, 1);
  Row *row = NULL;
  GtkWidget *v;
  if (editable) {
    row = g_new0(Row, 1);
    row->e = e; row->kind = kind; row->key = g_strdup(key);
    row->orig = new_field ? NULL : g_strdup(value ? value : "");
    { char *fl = g_strdup_printf("%s %s", tip ? tip : "", label ? label : ""); row->find = g_utf8_strdown(fl, -1); g_free(fl); }
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_hexpand(box, TRUE);
    if (value && strchr(value, '\n')) {
      GtkWidget *tv = gtk_text_view_new();
      gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(tv), GTK_WRAP_WORD_CHAR);
      gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv)), value, -1);
      gtk_widget_add_css_class(tv, "xp-meta-text");
      gtk_widget_set_hexpand(tv, TRUE);
      g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv)), "changed", G_CALLBACK(row_changed), row);
      GtkWidget *fr = gtk_frame_new(NULL);
      gtk_frame_set_child(GTK_FRAME(fr), tv);
      gtk_widget_set_hexpand(fr, TRUE);
      gtk_box_append(GTK_BOX(box), fr);
      row->entry = tv;
    } else {
      GtkWidget *en = gtk_entry_new();
      gtk_editable_set_text(GTK_EDITABLE(en), value ? value : "");
      gtk_widget_set_hexpand(en, TRUE);
      g_signal_connect(en, "changed", G_CALLBACK(row_changed), row);
      gtk_box_append(GTK_BOX(box), en);
      row->entry = en;
    }
    g_object_set_data(G_OBJECT(row->entry), "xp-meta-key", row->key);
    if (!new_field && value && *value) {
      GtkWidget *x = gtk_button_new_from_icon_name("edit-delete-symbolic");
      gtk_widget_add_css_class(x, "flat");
      gtk_widget_set_valign(x, GTK_ALIGN_START);
      gtk_widget_set_tooltip_text(x, "Remove this field from the file");
      g_signal_connect(x, "clicked", G_CALLBACK(row_delete), row);
      gtk_box_append(GTK_BOX(box), x);
    }
    v = box;
    row->row = box;
    g_ptr_array_add(e->rows, row);
  } else {
    v = gtk_label_new(value);
    gtk_label_set_xalign(GTK_LABEL(v), 0);
    gtk_label_set_selectable(GTK_LABEL(v), TRUE);
    gtk_label_set_wrap(GTK_LABEL(v), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(v), PANGO_WRAP_WORD_CHAR);
    gtk_widget_set_hexpand(v, TRUE);
    gtk_widget_set_focusable(v, FALSE);
    char *f = g_strdup_printf("%s %s %s", tip ? tip : "", label, value ? value : "");
    g_object_set_data_full(G_OBJECT(v), "xp-find", g_utf8_strdown(f, -1), g_free);
    g_free(f);
  }
  g_object_set_data(G_OBJECT(v), "xp-key-label", k);
  gtk_grid_attach(GTK_GRID(grid), v, 1, r, 1, 1);
  return row;
}

/* common fields shown first, by kind of file */
typedef struct { const char *label, *key; } Common;
static const Common c_image[] = {{"Title", "Title"}, {"Description", "ImageDescription"}, {"Author", "Artist"},
  {"Copyright", "Copyright"}, {"Tags", "Subject"}, {"Rating (0 to 5)", "Rating"}, {"Date taken", "DateTimeOriginal"},
  {"Comment", "UserComment"}, {NULL, NULL}};
static const Common c_media[] = {{"Title", "Title"}, {"Artist", "Artist"}, {"Album", "Album"}, {"Genre", "Genre"},
  {"Year", "ContentCreateDate"}, {"Comment", "Comment"}, {"Description", "Description"}, {"Copyright", "Copyright"}, {NULL, NULL}};
static const Common c_pdf[] = {{"Title", "Title"}, {"Author", "Author"}, {"Subject", "Subject"}, {"Keywords", "Keywords"},
  {"Creator", "Creator"}, {"Producer", "Producer"}, {NULL, NULL}};
static const Common c_ffa[] = {{"Title", "title"}, {"Artist", "artist"}, {"Album", "album"}, {"Album artist", "album_artist"},
  {"Year", "date"}, {"Genre", "genre"}, {"Track", "track"}, {"Comment", "comment"}, {"Composer", "composer"},
  {"Copyright", "copyright"}, {NULL, NULL}};
static const Common c_ffv[] = {{"Title", "title"}, {"Artist", "artist"}, {"Year", "date"}, {"Genre", "genre"},
  {"Comment", "comment"}, {"Description", "description"}, {"Copyright", "copyright"}, {NULL, NULL}};

static gboolean filter_changed_widget(GtkWidget *w, const char *q);
static void ed_filter(GtkEditable *s, Ed *e) {
  char *q = g_utf8_strdown(gtk_editable_get_text(s), -1);
  for (GtkWidget *c = gtk_widget_get_first_child(e->list); c; c = gtk_widget_get_next_sibling(c)) {
    if (!GTK_IS_GRID(c)) continue;
    gboolean any = filter_changed_widget(c, q);
    gtk_widget_set_visible(c, any);
    GtkWidget *h = g_object_get_data(G_OBJECT(c), "xp-head");
    if (h) gtk_widget_set_visible(h, any);
  }
  g_free(q);
}
static gboolean filter_changed_widget(GtkWidget *grid, const char *q) {
  gboolean any = FALSE;
  for (GtkWidget *c = gtk_widget_get_first_child(grid); c; c = gtk_widget_get_next_sibling(c)) {
    GtkWidget *k = g_object_get_data(G_OBJECT(c), "xp-key-label");
    if (!k) continue;
    const char *f = g_object_get_data(G_OBJECT(c), "xp-find");
    char *own = NULL;
    if (!f) {
      for (guint i = 0; i < editors->len; i++) {
        Ed *e = editors->pdata[i];
        for (guint j = 0; j < e->rows->len; j++) {
          Row *r = e->rows->pdata[j];
          if (r->row == c) { char *t = row_text(r); own = g_strdup_printf("%s %s", r->find, t); g_free(t); }
        }
      }
      char *lo = own ? g_utf8_strdown(own, -1) : NULL;
      g_free(own); own = lo;
      f = own;
    }
    gboolean show = !*q || (f && strstr(f, q)) || strstr(gtk_label_get_text(GTK_LABEL(k)), q);
    gtk_widget_set_visible(c, show);
    gtk_widget_set_visible(k, show);
    if (show) any = TRUE;
    g_free(own);
  }
  return any;
}

static void ed_load(Ed *e);
static void ed_set_status(Ed *e, const char *s, gboolean err) {
  if (!e->alive) return;
  gtk_label_set_text(GTK_LABEL(e->status), s);
  if (err) gtk_widget_add_css_class(e->status, "error"); else gtk_widget_remove_css_class(e->status, "error");
  gtk_widget_set_tooltip_text(e->status, err ? s : NULL);
}

static void ed_clear(Ed *e) {
  GtkWidget *c;
  while ((c = gtk_widget_get_first_child(e->list))) gtk_box_remove(GTK_BOX(e->list), c);
  g_ptr_array_set_size(e->rows, 0);
}

static const char *kind_of(Ed *e, GPtrArray *f, const Common **common) {
  const char *mime = fields_lookup(f, "File:MIMEType");
  *common = NULL;
  if (e->ff_w) { *common = mime && g_str_has_prefix(mime, "video/") ? c_ffv : c_ffa; return mime; }
  if (!e->et_w) return mime;
  if (mime && g_str_has_prefix(mime, "image/")) *common = c_image;
  else if (mime && (g_str_has_prefix(mime, "video/") || g_str_has_prefix(mime, "audio/"))) *common = c_media;
  else if (mime && !strcmp(mime, "application/pdf")) *common = c_pdf;
  return mime;
}

static void ed_read_done(GPtrArray *fields, const char *err, gpointer data) {
  Ed *e = data;
  e->busy = FALSE;
  /* known only now: asking ExifTool what it can write takes a third of a second */
  e->et_w = e->path && xp_meta_exiftool() && et_can_write(e->path);
  e->ff_w = e->path && !e->et_w && ff_can_write(e->path);
  if (!e->alive) { g_free(e->state); g_free(e->path); g_ptr_array_unref(e->rows); g_free(e); return; }
  ed_clear(e);
  GPtrArray *xa = xattr_list(e->path);
  const Common *common;
  const char *mime = fields ? kind_of(e, fields, &common) : (common = NULL, NULL);
  /* common fields */
  GtkWidget *g = ed_grid(e, "Common");
  for (int i = 0; common && common[i].label; i++) {
    const char *v = NULL;
    if (e->ff_w) { for (guint k = 0; fields && k < fields->len; k++) { Field *f = fields->pdata[k]; if (!strcmp(f->group, "FFmpeg") && !g_ascii_strcasecmp(f->tag, common[i].key)) v = f->value; } }
    else v = fields_lookup(fields, common[i].key);
    add_row(e, g, e->ff_w ? K_FF : K_ET, common[i].key, common[i].label, common[i].key, v, TRUE, v == NULL);
  }
  char *note = xp_note_get(e->path);
  add_row(e, g, K_XATTR, "user.xdg.comment", "Note", "user.xdg.comment (shown by Dolphin too)", note, TRUE, note == NULL);
  g_free(note);
  /* every field, by group */
  int n = 0;
  const char *cur = NULL;
  GtkWidget *gg = NULL;
  for (guint i = 0; fields && i < fields->len; i++) {
    Field *f = fields->pdata[i];
    if (!strcmp(f->group, "ExifTool")) continue;
    if (!cur || strcmp(cur, f->group)) {
      cur = f->group;
      gg = ed_grid(e, !strcmp(f->group, "FFmpeg") ? "Tags FFmpeg writes" : f->group);
    }
    gboolean ffrow = !strcmp(f->group, "FFmpeg");
    gboolean w = ffrow ? TRUE : e->et_w && tag_writable(f);
    char *key = ffrow ? g_strdup(f->tag) : g_strdup_printf("%s:%s", f->group, f->tag);
    char *lab = ffrow ? g_strdup(f->tag) : humanize(f->tag);
    add_row(e, gg, ffrow ? K_FF : K_ET, key, lab, key, f->value, w, FALSE);
    g_free(key); g_free(lab);
    n++;
  }
  if (xa->len) {
    GtkWidget *xg = ed_grid(e, "Extended attributes");
    for (guint i = 0; i < xa->len; i++) {
      Field *f = xa->pdata[i];
      if (!strcmp(f->tag, "user.xdg.comment")) continue;
      add_row(e, xg, K_XATTR, f->tag, f->tag + 5, f->tag, f->value, !g_str_has_suffix(f->value, " bytes of binary data)"), FALSE);
      n++;
    }
  }
  e->nfields = n;
  GString *st = g_string_new(NULL);
  if (err && !fields) {
    g_string_append(st, err);
    if (!xp_meta_exiftool())
      g_string_append(st, ". Install it to see and edit every field (Arch perl-image-exiftool, Debian and Ubuntu "
                          "libimage-exiftool-perl, Fedora perl-Image-ExifTool).");
  } else {
    const char *ft = fields_lookup(fields, "File:FileType");
    g_string_append_printf(st, "%s%s%d fields. ", ft ? ft : mime ? mime : "", ft || mime ? ", " : "", n);
    if (e->et_w) g_string_append(st, "Fields with a box can be edited.");
    else if (e->ff_w) g_string_append(st, "Tags are rewritten with FFmpeg, the audio and video are only copied.");
    else g_string_append(st, "This file type can only be read. The note and extended attributes can be edited.");
  }
  ed_set_status(e, st->str, err && !fields);
  g_string_free(st, TRUE);
  g_ptr_array_unref(xa);
  g_free(e->state);
  e->state = g_strdup_printf("ready,rows=%u,fields=%d,et_w=%d,ff_w=%d", e->rows->len, n, e->et_w, e->ff_w);
  ed_filter(GTK_EDITABLE(e->search), e);
  ed_update(e);
}

static void ed_load(Ed *e) {
  e->busy = TRUE;
  g_free(e->state); e->state = g_strdup("loading");
  ed_set_status(e, "Reading…", FALSE);
  ed_update(e);
  read_async(e->path, FALSE, ed_read_done, e);
}

/* saving runs in a thread: ExifTool and FFmpeg can take a while on big videos */
typedef struct { Ed *e; GPtrArray *et, *ff, *xa; char *err; gboolean ok; } Save;
static gboolean save_done(gpointer d) {
  Save *s = d;
  Ed *e = s->e;
  xp_meta_forget(e->path);
  if (!e->alive) { g_free(e->state); g_free(e->path); g_ptr_array_unref(e->rows); g_free(e); }
  else {
    if (s->ok) { if (g_list_find(xp_windows(), e->w)) xp_toast(e->w, "Metadata saved"); ed_load(e); }
    else {
      e->busy = FALSE;
      char *m = g_strdup_printf("Could not save: %s", s->err ? s->err : "unknown error");
      ed_set_status(e, m, TRUE);
      g_free(e->state); e->state = g_strdup_printf("error:%s", s->err ? s->err : "");
      g_strdelimit(e->state, "\n ", '_');
      g_free(m);
      ed_update(e);
    }
  }
  g_ptr_array_unref(s->et); g_ptr_array_unref(s->ff); g_ptr_array_unref(s->xa);
  g_free(s->err); g_free(s);
  return G_SOURCE_REMOVE;
}
static gpointer save_thread(gpointer d) {
  Save *s = d;
  /* through a link, the file it points to is the one that changes: never replace the link */
  char *real = realpath(s->e->path, NULL);
  const char *path = real ? real : s->e->path;
  s->ok = TRUE;
  for (guint i = 0; s->ok && i + 1 < s->xa->len; i += 2) s->ok = xattr_set(path, s->xa->pdata[i], s->xa->pdata[i + 1], &s->err);
  if (s->ok && s->et->len) s->ok = et_write(path, s->et, FALSE, &s->err);
  if (s->ok && s->ff->len) s->ok = ff_rewrite(path, NULL, s->ff, FALSE, TRUE, FALSE, TRUE, &s->err);
  free(real);
  g_idle_add(save_done, s);
  return NULL;
}
static void ed_save(GtkButton *b, Ed *e) {
  if (e->busy || !ed_dirty(e)) return;
  Save *s = g_new0(Save, 1);
  s->e = e;
  s->et = g_ptr_array_new_with_free_func(g_free);
  s->ff = g_ptr_array_new_with_free_func(g_free);
  s->xa = g_ptr_array_new_with_free_func(g_free);
  for (guint i = 0; i < e->rows->len; i++) {
    Row *r = e->rows->pdata[i];
    if (!row_dirty(r)) continue;
    char *t = r->deleted ? g_strdup("") : row_text(r);
    if (r->kind == K_XATTR) {
      char *name = g_str_has_prefix(r->key, "user.") ? g_strdup(r->key) : g_strdup_printf("user.%s", r->key);
      g_ptr_array_add(s->xa, name);
      g_ptr_array_add(s->xa, g_strdup(t));
    } else g_ptr_array_add(r->kind == K_FF ? s->ff : s->et, g_strdup_printf("%s=%s", r->key, t));
    g_free(t);
  }
  e->busy = TRUE;
  g_free(e->state); e->state = g_strdup("saving");
  ed_set_status(e, "Saving…", FALSE);
  ed_update(e);
  g_thread_unref(g_thread_new("xp-meta-save", save_thread, s));
}

/* Add field: Tag, Group:Tag, an FFmpeg key, or user.name for an extended attribute */
static Row *ed_add_field(Ed *e, const char *name, const char *value) {
  if (!name || !*name) return NULL;
  GtkWidget *g = NULL;
  for (GtkWidget *c = gtk_widget_get_last_child(e->list); c; c = gtk_widget_get_prev_sibling(c))
    if (GTK_IS_GRID(c) && g_object_get_data(G_OBJECT(c), "xp-added")) { g = c; break; }
  if (!g) { g = ed_grid(e, "Added now"); g_object_set_data(G_OBJECT(g), "xp-added", GINT_TO_POINTER(1)); }
  Kind k = g_str_has_prefix(name, "user.") || !(e->et_w || e->ff_w) ? K_XATTR : e->ff_w ? K_FF : K_ET;
  Row *r = add_row(e, g, k, name, name, name, "", TRUE, TRUE);
  if (value && r) gtk_editable_set_text(GTK_EDITABLE(r->entry), value);
  ed_update(e);
  return r;
}
static void add_go(GtkWidget *w, GtkWidget *pop) {
  Ed *e = g_object_get_data(G_OBJECT(pop), "ed");
  GtkWidget *n = g_object_get_data(G_OBJECT(pop), "name"), *v = g_object_get_data(G_OBJECT(pop), "value");
  char *name = g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(n))));
  Row *r = ed_add_field(e, name, gtk_editable_get_text(GTK_EDITABLE(v)));
  g_free(name);
  if (r) { gtk_popover_popdown(GTK_POPOVER(pop)); gtk_widget_grab_focus(r->entry); }
}
static void ed_add_clicked(GtkButton *b, Ed *e) {
  GtkWidget *pop = gtk_popover_new();
  GtkWidget *g = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(g), 6); gtk_grid_set_column_spacing(GTK_GRID(g), 8);
  gtk_widget_set_margin_start(g, 6); gtk_widget_set_margin_end(g, 6); gtk_widget_set_margin_top(g, 6); gtk_widget_set_margin_bottom(g, 6);
  GtkWidget *nl = gtk_label_new("Field"), *vl = gtk_label_new("Value");
  gtk_label_set_xalign(GTK_LABEL(nl), 1); gtk_label_set_xalign(GTK_LABEL(vl), 1);
  GtkWidget *n = gtk_entry_new(), *v = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(n), e->ff_w ? "for example title, artist" : e->et_w ? "for example Title, XMP-dc:Creator" : "user.name");
  gtk_widget_set_size_request(n, 260, -1);
  GtkWidget *hint = gtk_label_new(e->et_w ? "Any ExifTool tag name. Start with user. for an extended attribute."
                                  : e->ff_w ? "Any tag name. Start with user. for an extended attribute."
                                            : "This type only keeps extended attributes (user.name).");
  gtk_widget_add_css_class(hint, "dim-label");
  gtk_label_set_wrap(GTK_LABEL(hint), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(hint), 40);
  GtkWidget *ok = gtk_button_new_with_label("Add");
  gtk_widget_add_css_class(ok, "suggested-action");
  gtk_widget_set_halign(ok, GTK_ALIGN_END);
  gtk_grid_attach(GTK_GRID(g), nl, 0, 0, 1, 1); gtk_grid_attach(GTK_GRID(g), n, 1, 0, 1, 1);
  gtk_grid_attach(GTK_GRID(g), vl, 0, 1, 1, 1); gtk_grid_attach(GTK_GRID(g), v, 1, 1, 1, 1);
  gtk_grid_attach(GTK_GRID(g), hint, 0, 2, 2, 1); gtk_grid_attach(GTK_GRID(g), ok, 1, 3, 1, 1);
  gtk_popover_set_child(GTK_POPOVER(pop), g);
  g_object_set_data(G_OBJECT(pop), "ed", e);
  g_object_set_data(G_OBJECT(pop), "name", n);
  g_object_set_data(G_OBJECT(pop), "value", v);
  g_signal_connect(ok, "clicked", G_CALLBACK(add_go), pop);
  g_signal_connect(v, "activate", G_CALLBACK(add_go), pop);
  gtk_widget_set_parent(pop, GTK_WIDGET(b));
  xp_popover_drop_on_close(pop);
  gtk_popover_popup(GTK_POPOVER(pop));
}

static void ed_remove_clicked(GtkButton *b, Ed *e) {
  GList *l = g_list_append(NULL, g_file_new_for_path(e->path));
  xp_meta_remove_dialog(g_list_find(xp_windows(), e->w) ? e->w : NULL, l);
  g_list_free_full(l, g_object_unref);
}

static void ed_destroy(GtkWidget *w, Ed *e) {
  e->alive = FALSE;
  if (editors) g_ptr_array_remove(editors, e);
  if (!e->busy) { g_free(e->state); g_free(e->path); g_ptr_array_unref(e->rows); g_free(e); }
}

GtkWidget *xp_meta_editor_new(XpWindow *w, GFile *f) {
  Ed *e = g_new0(Ed, 1);
  e->w = w;
  e->path = g_file_get_path(f);
  if (!e->path) e->path = g_strdup("");
  e->rows = g_ptr_array_new_with_free_func((GDestroyNotify)row_free);
  e->alive = TRUE;
  GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_add_css_class(v, "xp-meta-editor");
  gtk_widget_set_margin_start(v, 12); gtk_widget_set_margin_end(v, 12);
  gtk_widget_set_margin_top(v, 10); gtk_widget_set_margin_bottom(v, 10);
  e->root = v;
  e->status = gtk_label_new(NULL);
  gtk_label_set_xalign(GTK_LABEL(e->status), 0);
  gtk_label_set_wrap(GTK_LABEL(e->status), TRUE);
  gtk_label_set_wrap_mode(GTK_LABEL(e->status), PANGO_WRAP_WORD_CHAR);
  gtk_widget_add_css_class(e->status, "dim-label");
  gtk_box_append(GTK_BOX(v), e->status);
  e->search = gtk_search_entry_new();
  gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(e->search), "Filter fields");
  g_signal_connect(e->search, "search-changed", G_CALLBACK(ed_filter), e);
  gtk_box_append(GTK_BOX(v), e->search);
  GtkWidget *sc = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sc), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_widget_set_vexpand(sc, TRUE);
  e->list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  gtk_widget_set_margin_end(e->list, 12);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sc), e->list);
  gtk_box_append(GTK_BOX(v), sc);
  GtkWidget *bb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  e->add = gtk_button_new_with_label("Add field");
  g_signal_connect(e->add, "clicked", G_CALLBACK(ed_add_clicked), e);
  e->remove = gtk_button_new_with_label("Remove all…");
  gtk_widget_set_tooltip_text(e->remove, "Remove every field that can be removed, or make a clean copy");
  g_signal_connect(e->remove, "clicked", G_CALLBACK(ed_remove_clicked), e);
  GtkWidget *sp = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_hexpand(sp, TRUE);
  e->save = gtk_button_new_with_label("Save");
  gtk_widget_add_css_class(e->save, "suggested-action");
  g_signal_connect(e->save, "clicked", G_CALLBACK(ed_save), e);
  gtk_box_append(GTK_BOX(bb), e->add); gtk_box_append(GTK_BOX(bb), e->remove);
  gtk_box_append(GTK_BOX(bb), sp); gtk_box_append(GTK_BOX(bb), e->save);
  gtk_box_append(GTK_BOX(v), bb);
  g_signal_connect(v, "destroy", G_CALLBACK(ed_destroy), e);
  if (!editors) editors = g_ptr_array_new();
  g_ptr_array_add(editors, e);
  ed_update(e);
  ed_load(e);
  return v;
}

void xp_meta_edit_dialog(XpWindow *w, GFile *f) {
  char *bn = g_file_get_basename(f);
  char *t = g_strdup_printf("Metadata of %s", bn);
  GtkWidget *d = xp_dialog_new(w, t, 640);
  gtk_window_set_default_size(GTK_WINDOW(d), 640, 640);
  gtk_window_set_modal(GTK_WINDOW(d), FALSE);
  GtkWidget *ed = xp_meta_editor_new(w, f);
  gtk_widget_set_margin_start(ed, 0); gtk_widget_set_margin_end(ed, 0); gtk_widget_set_margin_top(ed, 0);
  gtk_box_append(GTK_BOX(xp_dialog_body(d)), ed);
  GtkWidget *cb = xp_dialog_button(d, "_Close", FALSE, NULL, NULL);
  g_signal_connect_swapped(cb, "clicked", G_CALLBACK(gtk_window_destroy), d);
  gtk_window_present(GTK_WINDOW(d));
  g_free(t); g_free(bn);
}

/* ------------------------------------------------------------ remove metadata */
typedef struct {
  XpWindow *w;
  GPtrArray *paths;
  gboolean copy, keep_look, keep_cover, keep_date, xattrs;
  GtkWidget *dlg, *progress, *go;
  int done, skipped, failed, at;
  GString *errs;
  GPtrArray *made;   /* new copies, to select them afterwards */
  gint stop;         /* atomic: the window was closed, the files left stay as they are */
} Rm;

static char *copy_name(const char *path) {
  char *dir = g_path_get_dirname(path), *base = g_path_get_basename(path);
  const char *dot = strrchr(base, '.');
  if (dot == base) dot = NULL;
  char *stem = dot ? g_strndup(base, dot - base) : g_strdup(base);
  char *r = NULL;
  for (int i = 1; i < 1000 && !r; i++) {
    char *n = i == 1 ? g_strdup_printf("%s (no metadata)%s", stem, dot ? dot : "") : g_strdup_printf("%s (no metadata %d)%s", stem, i, dot ? dot : "");
    char *p = g_build_filename(dir, n, NULL);
    if (!g_file_test(p, G_FILE_TEST_EXISTS)) r = p; else g_free(p);
    g_free(n);
  }
  g_free(dir); g_free(base); g_free(stem);
  return r;
}

typedef struct { Rm *r; int at; } Tick;
static gboolean rm_tick(gpointer d) {
  Tick *t = d;
  if (t->r->progress) {
    char *s = g_strdup_printf("Working… %d of %u", t->at, t->r->paths->len);
    gtk_label_set_text(GTK_LABEL(t->r->progress), s);
    g_free(s);
  }
  g_free(t);
  return G_SOURCE_REMOVE;
}

static gboolean rm_one(Rm *r, const char *path, char **err) {
  struct stat st;
  if (lstat(path, &st) != 0) { *err = g_strdup(g_strerror(errno)); return FALSE; }
  if (!S_ISREG(st.st_mode)) { *err = g_strdup("not a regular file"); return FALSE; }
  char *dest = r->copy ? copy_name(path) : NULL;
  if (r->copy && !dest) { *err = g_strdup("too many copies already"); return FALSE; }
  gboolean ok = TRUE, did = FALSE;
  if (xp_meta_exiftool() && et_can_write(path)) {
    char *tmp = dest ? NULL : temp_beside(path);
    if (!dest && !tmp) { *err = g_strdup("no room for a temporary file"); g_free(dest); return FALSE; }
    const char *out = dest ? dest : tmp;
    GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
    g_ptr_array_add(a, g_strdup(xp_meta_exiftool()));
    g_ptr_array_add(a, g_strdup("-E")); g_ptr_array_add(a, g_strdup("-all="));
    if (r->keep_look) { g_ptr_array_add(a, g_strdup("-tagsfromfile")); g_ptr_array_add(a, g_strdup("@"));
                        g_ptr_array_add(a, g_strdup("-ColorSpaceTags")); g_ptr_array_add(a, g_strdup("-Orientation")); }
    if (r->keep_date) g_ptr_array_add(a, g_strdup("-P"));
    g_ptr_array_add(a, g_strdup("-o")); g_ptr_array_add(a, g_strdup(out));
    g_ptr_array_add(a, g_strdup(path));
    g_ptr_array_add(a, NULL);
    ok = run_tool((const char *const *)a->pdata, err);
    if (ok && !g_file_test(out, G_FILE_TEST_EXISTS)) { ok = FALSE; *err = g_strdup("ExifTool could not clean it"); }
    g_ptr_array_unref(a);
    did = TRUE;
    if (ok) {
      chmod(out, st.st_mode & 07777);
      if (!r->xattrs) xattr_copy(path, out);
      if (r->keep_date) { struct utimbuf ut = {st.st_atime, st.st_mtime}; utime(out, &ut); }
      if (!dest && rename(tmp, path) != 0) { *err = g_strdup(g_strerror(errno)); ok = FALSE; }
    }
    if (!ok) g_unlink(out);
    g_free(tmp);
  } else if (ff_can_write(path)) {
    ok = ff_rewrite(path, dest, NULL, TRUE, r->keep_cover, r->keep_date, !r->xattrs, err);
    did = TRUE;
  } else if (dest) {
    /* nothing inside the file we can clean: the copy just leaves the attributes behind */
    GFile *s = g_file_new_for_path(path), *d = g_file_new_for_path(dest);
    GError *e = NULL;
    ok = g_file_copy(s, d, r->keep_date ? G_FILE_COPY_NONE : G_FILE_COPY_TARGET_DEFAULT_MODIFIED_TIME, NULL, NULL, NULL, &e);
    if (!ok) { *err = g_strdup(e->message); g_error_free(e); }
    g_object_unref(s); g_object_unref(d);
    did = TRUE;
  }
  if (ok && dest && !r->xattrs) xattr_copy(path, dest);
  if (ok && r->xattrs) {
    const char *target = dest ? dest : path;
    if (xattr_clear(target) > 0) did = TRUE;
  }
  if (ok && dest && did) g_ptr_array_add(r->made, g_strdup(dest));
  g_free(dest);
  if (ok && !did) { *err = NULL; return FALSE; }   /* skipped: nothing to clean */
  return ok;
}

static gboolean rm_done(gpointer d) {
  Rm *r = d;
  for (guint i = 0; i < r->paths->len; i++) {
    const char *p = r->paths->pdata[i];
    xp_meta_forget(p);
    if (!r->copy && editors)
      for (guint k = 0; k < editors->len; k++) {
        Ed *e = editors->pdata[k];
        if (e->alive && !e->busy && e->path && !strcmp(e->path, p)) ed_load(e);
      }
  }
  if (r->w && g_list_find(xp_windows(), r->w)) {
    if (r->made->len) {
      GPtrArray *fs = g_ptr_array_new_with_free_func(g_object_unref);
      for (guint i = 0; i < r->made->len; i++) g_ptr_array_add(fs, g_file_new_for_path(r->made->pdata[i]));
      xp_ops_created(r->w, fs);
      g_ptr_array_unref(fs);
    }
    if (r->failed) xp_toast(r->w, "Metadata removed from %d file%s, %d failed. %s", r->done, r->done == 1 ? "" : "s", r->failed, r->errs->str);
    else if (r->skipped && !r->done) xp_toast(r->w, "Nothing to remove: these file types keep no metadata Xplora can clean");
    else xp_toast(r->w, r->copy ? "Made %d clean cop%s" : "Metadata removed from %d file%s", r->done,
                  r->copy ? (r->done == 1 ? "y" : "ies") : (r->done == 1 ? "" : "s"));
  }
  printf("XPMETARM done=%d skipped=%d failed=%d %s\n", r->done, r->skipped, r->failed, r->errs->str);
  fflush(stdout);
  if (r->dlg) gtk_window_destroy(GTK_WINDOW(r->dlg));
  g_ptr_array_unref(r->paths); g_ptr_array_unref(r->made);
  g_string_free(r->errs, TRUE);
  g_free(r);
  return G_SOURCE_REMOVE;
}
static gpointer rm_thread(gpointer d) {
  Rm *r = d;
  load_lists();
  for (guint i = 0; i < r->paths->len && !g_atomic_int_get(&r->stop); i++) {
    Tick *t = g_new0(Tick, 1);
    t->r = r; t->at = i + 1;
    g_idle_add(rm_tick, t);
    char *err = NULL;
    const char *p = r->paths->pdata[i];
    if (rm_one(r, p, &err)) r->done++;
    else if (!err) r->skipped++;
    else {
      r->failed++;
      if (r->errs->len < 300) {
        char *bn = g_path_get_basename(p);
        char *one = g_strdup(err);
        char *nl = strchr(one, '\n');
        if (nl) *nl = 0;
        g_string_append_printf(r->errs, "%s%s: %s", r->errs->len ? "; " : "", bn, one);
        g_free(bn); g_free(one);
      }
    }
    g_free(err);
  }
  g_idle_add(rm_done, r);
  return NULL;
}

static gboolean get_check(GtkWidget *dlg, const char *name) {
  return gtk_check_button_get_active(GTK_CHECK_BUTTON(g_object_get_data(G_OBJECT(dlg), name)));
}
static void rm_gone(GtkWidget *w, Rm *r) {
  r->dlg = NULL; r->progress = NULL; r->go = NULL;
  g_atomic_int_set(&r->stop, 1);
}
static void rm_go(GtkButton *b, Rm *r) {
  r->copy = get_check(r->dlg, "copy");
  r->keep_look = get_check(r->dlg, "look");
  r->keep_cover = get_check(r->dlg, "cover");
  r->keep_date = get_check(r->dlg, "date");
  r->xattrs = get_check(r->dlg, "xattr");
  gtk_widget_set_sensitive(r->go, FALSE);
  gtk_widget_set_visible(r->progress, TRUE);
  g_signal_handlers_disconnect_by_data(r->dlg, r);
  g_signal_connect(r->dlg, "destroy", G_CALLBACK(rm_gone), r);
  g_thread_unref(g_thread_new("xp-meta-rm", rm_thread, r));
}
static void rm_cancel(GtkWidget *w, Rm *r) {
  g_ptr_array_unref(r->paths); g_ptr_array_unref(r->made); g_string_free(r->errs, TRUE); g_free(r);
}

static GtkWidget *check(GtkWidget *box, GtkWidget *dlg, const char *name, const char *label, gboolean on, GtkWidget *group) {
  GtkWidget *c = gtk_check_button_new_with_mnemonic(label);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(c), on);
  if (group) gtk_check_button_set_group(GTK_CHECK_BUTTON(c), GTK_CHECK_BUTTON(group));
  gtk_box_append(GTK_BOX(box), c);
  if (name) g_object_set_data(G_OBJECT(dlg), name, c);
  return c;
}

void xp_meta_remove_dialog(XpWindow *w, GList *files) {
  Rm *r = g_new0(Rm, 1);
  r->w = w;
  r->paths = g_ptr_array_new_with_free_func(g_free);
  r->made = g_ptr_array_new_with_free_func(g_free);
  r->errs = g_string_new(NULL);
  for (GList *l = files; l; l = l->next) {
    char *p = g_file_get_path(l->data);
    if (p) g_ptr_array_add(r->paths, p);
  }
  if (!r->paths->len) { rm_cancel(NULL, r); if (w) xp_toast(w, "Metadata can only be removed from files on this computer"); return; }
  GtkWidget *d = xp_dialog_new(w, "Remove Properties", 460);
  r->dlg = d;
  GtkWidget *body = xp_dialog_body(d);
  char *head;
  if (r->paths->len == 1) { char *bn = g_path_get_basename(r->paths->pdata[0]); head = g_strdup_printf("Remove the properties of “%s”", bn); g_free(bn); }
  else head = g_strdup_printf("Remove the properties of %u files", r->paths->len);
  xp_dialog_label(body, head, "heading");
  g_free(head);
  GtkWidget *inplace = check(body, d, "inplace", "Remove them from the _original file", TRUE, NULL);
  check(body, d, "copy", "Create a _copy with all possible properties removed", FALSE, inplace);
  GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
  gtk_widget_set_margin_top(sep, 4); gtk_widget_set_margin_bottom(sep, 4);
  gtk_box_append(GTK_BOX(body), sep);
  check(body, d, "look", "Keep _orientation and color profile, so photos look the same", TRUE, NULL);
  check(body, d, "cover", "Keep the cover _art of songs", TRUE, NULL);
  check(body, d, "date", "Keep the _date modified", TRUE, NULL);
  check(body, d, "xattr", "Also remove _extended attributes (notes, tags, download address)", TRUE, NULL);
  GString *missing = g_string_new(NULL);
  if (!xp_meta_exiftool()) g_string_append(missing, "ExifTool is not installed, so photos, videos and PDFs can't be cleaned. ");
  if (!xp_meta_ffmpeg()) g_string_append(missing, "FFmpeg is not installed, so MP3, FLAC, Ogg, MKV and WebM can't be cleaned.");
  if (missing->len) xp_dialog_label(body, missing->str, "dim-label");
  g_string_free(missing, TRUE);
  xp_dialog_label(body, "This can't be undone. Hidden data in unusual places (inside the picture itself, a PDF's old "
                        "revisions) may stay.", "dim-label");
  r->progress = xp_dialog_label(body, "", NULL);
  gtk_widget_set_visible(r->progress, FALSE);
  r->go = xp_dialog_button(d, "_Remove", TRUE, G_CALLBACK(rm_go), r);
  GtkWidget *c = xp_dialog_button(d, "_Cancel", FALSE, NULL, NULL);
  g_signal_connect_swapped(c, "clicked", G_CALLBACK(gtk_window_destroy), d);
  g_signal_connect(d, "destroy", G_CALLBACK(rm_cancel), r);
  gtk_window_present(GTK_WINDOW(d));
}

/* ------------------------------------------------------------ test hook
 * "Key=value" sets a field of the newest editor, "+Key=value" adds one,
 * "-Key" removes one, "!save" saves. */
gboolean xp_meta_test(const char *spec) {
  if (!editors || !editors->len || !spec) return FALSE;
  Ed *e = editors->pdata[editors->len - 1];
  if (!strcmp(spec, "!save")) { if (!ed_dirty(e)) return FALSE; ed_save(NULL, e); return TRUE; }
  if (*spec == '+') {
    const char *eq = strchr(spec, '=');
    char *k = g_strndup(spec + 1, eq ? eq - spec - 1 : (long)strlen(spec + 1));
    Row *r = ed_add_field(e, k, eq ? eq + 1 : "");
    g_free(k);
    return r != NULL;
  }
  gboolean del = *spec == '-';
  const char *s = del ? spec + 1 : spec;
  const char *eq = strchr(s, '=');
  char *k = g_strndup(s, eq ? eq - s : (long)strlen(s));
  gboolean hit = FALSE;
  for (guint i = 0; i < e->rows->len && !hit; i++) {
    Row *r = e->rows->pdata[i];
    if (g_ascii_strcasecmp(r->key, k)) continue;
    hit = TRUE;
    if (del) row_delete(NULL, r);
    else if (GTK_IS_TEXT_VIEW(r->entry)) gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(r->entry)), eq ? eq + 1 : "", -1);
    else gtk_editable_set_text(GTK_EDITABLE(r->entry), eq ? eq + 1 : "");
  }
  g_free(k);
  return hit;
}
const char *xp_meta_test_state(void) {
  if (!editors || !editors->len) return "-";
  Ed *e = editors->pdata[editors->len - 1];
  return e->state ? e->state : "-";
}
