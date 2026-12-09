/* Archives: compress to ZIP, 7z, TAR.GZ/XZ/ZST, TAR and RAR, extract here, to a
 * folder or anywhere, passwords, progress with Cancel, and browsing inside an
 * archive like a folder.
 *
 * libarchive does the work in process. It is loaded with dlopen the first time
 * an archive is touched, so Xplora does not pay its memory (it pulls ICU and
 * libxml2) when nobody compresses anything. Encrypted 7z and RAR files go to the
 * 7z, unrar or rar programs; RAR archives are made by RARLAB's own rar, which
 * Xplora downloads from rarlab.com on request (its license forbids bundling). */
#include "xplora.h"
#include <archive.h>
#include <archive_entry.h>
#include <dlfcn.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <glib/gstdio.h>

/* ------------------------------------------------------------ libarchive via dlopen */
#define LA_LIST(X) \
  X(archive_read_new) X(archive_read_support_filter_all) X(archive_read_support_format_all) \
  X(archive_read_support_format_raw) X(archive_read_add_passphrase) X(archive_read_open_filename) \
  X(archive_read_next_header) X(archive_read_data_block) X(archive_read_free) X(archive_error_string) \
  X(archive_filter_bytes) X(archive_entry_pathname_utf8) X(archive_entry_pathname) X(archive_entry_is_encrypted) \
  X(archive_entry_hardlink) X(archive_entry_copy_pathname) X(archive_entry_copy_hardlink) X(archive_entry_size) \
  X(archive_entry_filetype) X(archive_entry_new) X(archive_entry_free) X(archive_entry_copy_stat) \
  X(archive_entry_copy_symlink) X(archive_write_disk_new) X(archive_write_disk_set_options) X(archive_write_header) \
  X(archive_write_data_block) X(archive_write_finish_entry) X(archive_write_close) X(archive_write_free) \
  X(archive_write_new) X(archive_write_set_format_zip) X(archive_write_set_format_7zip) \
  X(archive_write_set_format_pax_restricted) X(archive_write_add_filter_gzip) X(archive_write_add_filter_xz) \
  X(archive_write_add_filter_zstd) X(archive_write_set_options) X(archive_write_set_passphrase) \
  X(archive_write_open_filename) X(archive_write_data) X(archive_entry_set_size) X(archive_format)

#define LA_PTR(f) static __typeof__(f) *p_##f;
LA_LIST(LA_PTR)

static gboolean la_load(void) {
  static gsize once;
  static gboolean ok;
  if (g_once_init_enter(&once)) {
    void *h = NULL;
    if (xp_appdir) {
      char *p = g_build_filename(xp_appdir, "usr", "lib", "libarchive.so.13", NULL);
      h = dlopen(p, RTLD_NOW | RTLD_LOCAL);
      g_free(p);
    }
    if (!h) h = dlopen("libarchive.so.13", RTLD_NOW | RTLD_LOCAL);
    ok = h != NULL;
#define LA_SYM(f) if (ok && !(p_##f = dlsym(h, #f))) { g_warning("libarchive: no %s", #f); ok = FALSE; }
    LA_LIST(LA_SYM)
    g_once_init_leave(&once, 1);
  }
  return ok;
}

#define archive_read_new p_archive_read_new
#define archive_read_support_filter_all p_archive_read_support_filter_all
#define archive_read_support_format_all p_archive_read_support_format_all
#define archive_read_support_format_raw p_archive_read_support_format_raw
#define archive_read_add_passphrase p_archive_read_add_passphrase
#define archive_read_open_filename p_archive_read_open_filename
#define archive_read_next_header p_archive_read_next_header
#define archive_read_data_block p_archive_read_data_block
#define archive_read_free p_archive_read_free
#define archive_error_string p_archive_error_string
#define archive_filter_bytes p_archive_filter_bytes
#define archive_entry_pathname_utf8 p_archive_entry_pathname_utf8
#define archive_entry_pathname p_archive_entry_pathname
#define archive_entry_is_encrypted p_archive_entry_is_encrypted
#define archive_entry_hardlink p_archive_entry_hardlink
#define archive_entry_copy_pathname p_archive_entry_copy_pathname
#define archive_entry_copy_hardlink p_archive_entry_copy_hardlink
#define archive_entry_size p_archive_entry_size
#define archive_entry_filetype p_archive_entry_filetype
#define archive_entry_new p_archive_entry_new
#define archive_entry_free p_archive_entry_free
#define archive_entry_copy_stat p_archive_entry_copy_stat
#define archive_entry_copy_symlink p_archive_entry_copy_symlink
#define archive_write_disk_new p_archive_write_disk_new
#define archive_write_disk_set_options p_archive_write_disk_set_options
#define archive_write_header p_archive_write_header
#define archive_write_data_block p_archive_write_data_block
#define archive_write_finish_entry p_archive_write_finish_entry
#define archive_write_close p_archive_write_close
#define archive_write_free p_archive_write_free
#define archive_write_new p_archive_write_new
#define archive_write_set_format_zip p_archive_write_set_format_zip
#define archive_write_set_format_7zip p_archive_write_set_format_7zip
#define archive_write_set_format_pax_restricted p_archive_write_set_format_pax_restricted
#define archive_write_add_filter_gzip p_archive_write_add_filter_gzip
#define archive_write_add_filter_xz p_archive_write_add_filter_xz
#define archive_write_add_filter_zstd p_archive_write_add_filter_zstd
#define archive_write_set_options p_archive_write_set_options
#define archive_write_set_passphrase p_archive_write_set_passphrase
#define archive_write_open_filename p_archive_write_open_filename
#define archive_write_data p_archive_write_data
#define archive_entry_set_size p_archive_entry_set_size
#define archive_format p_archive_format

/* ------------------------------------------------------------ names */
static const char *multi_ext[] = {".tar.gz", ".tar.bz2", ".tar.xz", ".tar.zst", ".tar.lz4", ".tar.lzma", ".tar.lz",
  ".tar.Z", ".tgz", ".tbz", ".tbz2", ".txz", ".tzst", ".tlz", ".zip", ".7z", ".rar", ".tar", ".iso", ".cab", ".cpio",
  ".xar", ".lha", ".lzh", ".gz", ".bz2", ".xz", ".zst", ".lz4", ".lzma", ".Z", NULL};
static const char *raw_ext[] = {".gz", ".bz2", ".xz", ".zst", ".lz4", ".lzma", ".Z", NULL};

static const char *archive_ext(const char *name) {
  for (int i = 0; multi_ext[i]; i++) {
    size_t n = strlen(name), e = strlen(multi_ext[i]);
    if (n > e && !g_ascii_strcasecmp(name + n - e, multi_ext[i])) return name + n - e;
  }
  return NULL;
}

gboolean xp_archive_is_archive_name(const char *name) { return name && archive_ext(name) != NULL; }

gboolean xp_archive_is_archive(GFileInfo *i) {
  if (xp_info_is_dir(i)) return FALSE;
  if (xp_archive_is_archive_name(g_file_info_get_name(i))) return TRUE;
  const char *ct = xp_info_content_type(i);
  if (!ct) return FALSE;
  static const char *types[] = {"application/zip", "application/x-tar", "application/x-compressed-tar",
    "application/x-bzip-compressed-tar", "application/x-xz-compressed-tar", "application/x-zstd-compressed-tar",
    "application/x-7z-compressed", "application/vnd.rar", "application/x-rar", "application/gzip",
    "application/x-cpio", "application/x-iso9660-image", "application/x-lzma-compressed-tar",
    "application/x-bzip2-compressed-tar", "application/x-xz", "application/zstd", NULL};
  for (int k = 0; types[k]; k++) if (g_content_type_is_a(ct, types[k])) return TRUE;
  return FALSE;
}

static gboolean is_raw(const char *name) {
  const char *e = archive_ext(name);
  if (!e) return FALSE;
  for (int i = 0; raw_ext[i]; i++) if (!g_ascii_strcasecmp(e, raw_ext[i])) return TRUE;
  return FALSE;
}

/* "Photos.tar.gz" -> "Photos", "x.part1.rar" -> "x" */
static char *stem_of(const char *name) {
  const char *e = archive_ext(name);
  char *s = e && e > name ? g_strndup(name, e - name) : g_strdup(name);
  char *p = g_strrstr(s, ".part");
  if (p && p[5] && strspn(p + 5, "0123456789") == strlen(p + 5)) *p = 0;
  if (!*s) { g_free(s); s = g_strdup("Archive"); }
  return s;
}

static char *find_tool(const char *const *names) {
  for (int i = 0; names[i]; i++) {
    char *p = xp_find_program(names[i]);
    if (p) return p;
  }
  return NULL;
}

static char *rar_home(void) { return g_build_filename(g_get_user_data_dir(), "xplora", "rar", NULL); }

char *xp_archive_rar_path(void) {
  char *p = g_find_program_in_path("rar");
  if (p) return p;
  char *h = rar_home();
  p = g_build_filename(h, "rar", NULL);
  g_free(h);
  if (g_file_test(p, G_FILE_TEST_IS_EXECUTABLE)) return p;
  g_free(p);
  if (g_file_test("/opt/xplora/rar/rar", G_FILE_TEST_IS_EXECUTABLE)) return g_strdup("/opt/xplora/rar/rar");
  return NULL;
}

static char *unrar_path(void) {
  char *p = g_find_program_in_path("unrar");
  if (p) return p;
  char *r = xp_archive_rar_path();
  if (!r) return NULL;
  char *d = g_path_get_dirname(r);
  p = g_build_filename(d, "unrar", NULL);
  g_free(d);
  if (g_file_test(p, G_FILE_TEST_IS_EXECUTABLE)) { g_free(r); return p; }
  g_free(p);
  return r;   /* rar extracts too */
}

/* ------------------------------------------------------------ small fs helpers */
static void rm_rf(const char *path) {
  struct stat st;
  if (lstat(path, &st) != 0) return;
  if (S_ISDIR(st.st_mode)) {
    chmod(path, 0700);
    DIR *d = opendir(path);
    if (d) {
      struct dirent *de;
      while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        char *c = g_build_filename(path, de->d_name, NULL);
        rm_rf(c);
        g_free(c);
      }
      closedir(d);
    }
    rmdir(path);
  } else unlink(path);
}

static GPtrArray *list_dir(const char *path) {
  GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
  DIR *d = opendir(path);
  if (!d) return a;
  struct dirent *de;
  while ((de = readdir(d))) {
    if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
    g_ptr_array_add(a, g_strdup(de->d_name));
  }
  closedir(d);
  return a;
}

/* a free name in dir: "x", "x (2)"... keeps .tar.gz style endings together */
static char *free_name(const char *dir, const char *name, gboolean is_dir) {
  char *p = g_build_filename(dir, name, NULL);
  struct stat st;
  gboolean taken = lstat(p, &st) == 0;
  g_free(p);
  if (!taken) return g_strdup(name);
  const char *dot = is_dir ? NULL : archive_ext(name);
  if (!dot && !is_dir) { dot = strrchr(name, '.'); if (dot == name) dot = NULL; }
  char *base = dot ? g_strndup(name, dot - name) : g_strdup(name);
  const char *ext = dot ? dot : "";
  for (int i = 2; i < 100000; i++) {
    char *n = g_strdup_printf("%s (%d)%s", base, i, ext);
    char *q = g_build_filename(dir, n, NULL);
    gboolean t = lstat(q, &st) == 0;
    g_free(q);
    if (!t) { g_free(base); return n; }
    g_free(n);
  }
  g_free(base);
  return g_strdup(name);
}

/* ------------------------------------------------------------ external programs */
enum { XR_OK, XR_ERROR, XR_NEEDPASS, XR_WRONGPASS, XR_CANCEL, XR_EXTERNAL };

typedef struct {
  GMainLoop *loop;
  GSubprocess *sp;
  GBytes *out;
  XpProg *prog;
  GCancellable *cancel;
  guint64 total;
  char *label;
  int pid;
} Run;

static void run_done(GObject *o, GAsyncResult *r, gpointer d) {
  Run *x = d;
  g_subprocess_communicate_finish(G_SUBPROCESS(o), r, &x->out, NULL, NULL);
  g_main_loop_quit(x->loop);
}

static gboolean run_tick(gpointer d) {
  Run *x = d;
  if (x->cancel && g_cancellable_is_cancelled(x->cancel)) { g_subprocess_force_exit(x->sp); return G_SOURCE_CONTINUE; }
  if (x->prog && x->total) {
    /* how much the program has read so far: good enough for a progress bar */
    char *path = g_strdup_printf("/proc/%d/io", x->pid), *txt = NULL;
    if (g_file_get_contents(path, &txt, NULL, NULL)) {
      char *r = strstr(txt, "rchar: ");
      if (r) xp_prog_set(x->prog, MIN(g_ascii_strtoull(r + 7, NULL, 10), x->total), x->total, x->label);
    }
    g_free(txt); g_free(path);
  }
  return G_SOURCE_CONTINUE;
}

/* runs argv and waits; *out gets stdout+stderr. -1 when canceled, else the exit code */
static int run_tool(const char *const *argv, const char *cwd, guint64 total, const char *label,
                    XpProg *p, GCancellable *c, char **out) {
  GMainContext *ctx = g_main_context_new();
  g_main_context_push_thread_default(ctx);
  GSubprocessLauncher *l = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                                     G_SUBPROCESS_FLAGS_STDERR_MERGE);
  if (cwd) g_subprocess_launcher_set_cwd(l, cwd);
  g_subprocess_launcher_setenv(l, "LC_ALL", "C.UTF-8", TRUE);
  GError *e = NULL;
  GSubprocess *sp = g_subprocess_launcher_spawnv(l, argv, &e);
  int rc;
  if (!sp) {
    if (out) *out = g_strdup(e->message);
    g_error_free(e);
    rc = 127;
  } else {
    Run x = {g_main_loop_new(ctx, FALSE), sp, NULL, p, c, total, g_strdup(label), g_subprocess_get_identifier(sp) ? atoi(g_subprocess_get_identifier(sp)) : 0};
    GSource *ts = g_timeout_source_new(200);
    g_source_set_callback(ts, run_tick, &x, NULL);
    g_source_attach(ts, ctx);
    GBytes *none = g_bytes_new_static("", 0);   /* stdin closed at once: a password prompt gets EOF */
    g_subprocess_communicate_async(sp, none, NULL, run_done, &x);
    g_bytes_unref(none);
    g_main_loop_run(x.loop);
    g_source_destroy(ts); g_source_unref(ts);
    g_subprocess_wait(sp, NULL, NULL);
    if (c && g_cancellable_is_cancelled(c)) rc = -1;
    else rc = g_subprocess_get_if_exited(sp) ? g_subprocess_get_exit_status(sp) : 255;
    if (out) {
      gsize n = 0;
      const char *d = x.out ? g_bytes_get_data(x.out, &n) : NULL;
      *out = d ? g_strndup(d, n) : g_strdup("");
    }
    if (x.out) g_bytes_unref(x.out);
    g_main_loop_unref(x.loop);
    g_free(x.label);
    g_object_unref(sp);
  }
  g_object_unref(l);
  g_main_context_pop_thread_default(ctx);
  g_main_context_unref(ctx);
  return rc;
}

static gboolean says_password(const char *out) {
  if (!out) return FALSE;
  char *low = g_ascii_strdown(out, -1);
  gboolean r = strstr(low, "wrong password") || strstr(low, "incorrect password") || strstr(low, "password is incorrect") ||
               strstr(low, "enter password");
  g_free(low);
  return r;
}

/* last useful line of a program's output, for the error dialog */
static char *last_line(const char *out) {
  char **v = g_strsplit(out ? out : "", "\n", -1);
  char *r = NULL;
  for (int i = g_strv_length(v) - 1; i >= 0 && !r; i--) {
    char *s = g_strstrip(g_strdup(v[i]));
    for (char *q = s; *q; q++) if (*q == '\b') *q = ' ';
    g_strstrip(s);
    if (*s && !g_str_has_prefix(s, "All OK")) r = s; else g_free(s);
  }
  g_strfreev(v);
  return r ? r : g_strdup("unknown error");
}

/* ------------------------------------------------------------ extract (worker thread) */
typedef struct {
  char *arc, *out, *password;   /* archive path, folder to fill, password or NULL */
  XpProg *prog;
  GCancellable *cancel;
  char *err;
} One;

/* entry name inside the archive -> safe relative path, NULL to skip */
static char *safe_rel(const char *name) {
  if (!name) return NULL;
  while (*name == '/') name++;
  char **parts = g_strsplit(name, "/", -1);
  GString *s = g_string_new(NULL);
  gboolean bad = FALSE;
  for (int i = 0; parts[i]; i++) {
    if (!*parts[i] || !strcmp(parts[i], ".")) continue;
    if (!strcmp(parts[i], "..")) { bad = TRUE; break; }
    if (s->len) g_string_append_c(s, '/');
    g_string_append(s, parts[i]);
  }
  g_strfreev(parts);
  if (bad || !s->len) { g_string_free(s, TRUE); return NULL; }
  return g_string_free(s, FALSE);
}

static int pass_error(One *o, const char *msg) {
  if (msg && strstr(msg, "assphrase")) return o->password ? XR_WRONGPASS : XR_NEEDPASS;
  if (msg && (strstr(msg, "ncrypt") || strstr(msg, "rypto") || strstr(msg, "nsupported") || strstr(msg, "not supported")))
    return XR_EXTERNAL;
  g_free(o->err); o->err = g_strdup(msg ? msg : "unknown error");
  return XR_ERROR;
}

static int la_extract(One *o) {
  if (!la_load()) return XR_EXTERNAL;
  struct archive *a = archive_read_new();
  archive_read_support_filter_all(a);
  archive_read_support_format_all(a);
  char *bn = g_path_get_basename(o->arc);
  gboolean raw = is_raw(bn);
  if (raw) archive_read_support_format_raw(a);
  if (o->password) archive_read_add_passphrase(a, o->password);
  struct stat ast;
  guint64 total = stat(o->arc, &ast) == 0 ? (guint64)ast.st_size : 0;
  if (archive_read_open_filename(a, o->arc, 1 << 16) != ARCHIVE_OK) {
    int r = pass_error(o, archive_error_string(a));
    if (r == XR_ERROR) r = XR_EXTERNAL;   /* maybe 7z or unrar can */
    archive_read_free(a); g_free(bn);
    return r;
  }
  char *rp = realpath(o->out, NULL);   /* a folder reached through a link is fine, links inside the archive are not */
  char *out = g_strdup(rp ? rp : o->out);
  free(rp);
  struct archive *dk = archive_write_disk_new();
  archive_write_disk_set_options(dk, ARCHIVE_EXTRACT_TIME | ARCHIVE_EXTRACT_PERM | ARCHIVE_EXTRACT_SECURE_SYMLINKS |
                                 ARCHIVE_EXTRACT_SECURE_NODOTDOT | ARCHIVE_EXTRACT_UNLINK);
  struct archive_entry *e;
  int r, res = XR_OK, n = 0;
  guint64 shown = 0;
  while ((r = archive_read_next_header(a, &e)) == ARCHIVE_OK || r == ARCHIVE_WARN) {
    if (g_cancellable_is_cancelled(o->cancel)) { res = XR_CANCEL; break; }
    const char *nm = archive_entry_pathname_utf8(e);
    if (!nm) nm = archive_entry_pathname(e);
    char *rel = NULL;
    if (raw) { char *s = stem_of(bn); rel = safe_rel(s); g_free(s); }
    else rel = safe_rel(nm);
    if (!rel) continue;
    if (archive_entry_is_encrypted(e) && !o->password) { g_free(rel); res = XR_NEEDPASS; break; }
    char *full = g_build_filename(out, rel, NULL);
    archive_entry_copy_pathname(e, full);
    const char *hl = archive_entry_hardlink(e);
    if (hl) {
      char *hr = safe_rel(hl);
      if (!hr) { g_free(rel); g_free(full); continue; }
      char *hf = g_build_filename(out, hr, NULL);
      archive_entry_copy_hardlink(e, hf);
      g_free(hf); g_free(hr);
    }
    if (o->prog) xp_prog_set(o->prog, shown, total, rel);
    n++;
    if (archive_write_header(dk, e) < ARCHIVE_WARN) {
      g_free(o->err); o->err = g_strdup_printf("%s: %s", rel, archive_error_string(dk));
      g_free(rel); g_free(full);
      res = XR_ERROR; break;
    }
    const void *buf; size_t sz; la_int64_t off;
    int rr;
    while ((rr = archive_read_data_block(a, &buf, &sz, &off)) == ARCHIVE_OK || rr == ARCHIVE_WARN) {
      if (archive_write_data_block(dk, buf, sz, off) < ARCHIVE_WARN) {
        g_free(o->err); o->err = g_strdup_printf("%s: %s", rel, archive_error_string(dk));
        rr = ARCHIVE_FATAL; res = XR_ERROR; break;
      }
      if (g_cancellable_is_cancelled(o->cancel)) { rr = ARCHIVE_FATAL; res = XR_CANCEL; break; }
      guint64 at = archive_filter_bytes(a, -1);
      if (at > shown && at <= total) shown = at;
      if (o->prog) xp_prog_set(o->prog, shown, total, NULL);
    }
    if (rr != ARCHIVE_EOF && res == XR_OK) res = pass_error(o, archive_error_string(a));
    archive_write_finish_entry(dk);
    g_free(rel); g_free(full);
    if (res != XR_OK) break;
  }
  if (res == XR_OK && (r == ARCHIVE_FATAL || (n > 0 && r != ARCHIVE_EOF))) res = pass_error(o, archive_error_string(a));
  if (res == XR_OK && n == 0) res = XR_EXTERNAL;   /* nothing understood: let 7z try */
  archive_write_close(dk);
  archive_write_free(dk);
  archive_read_free(a);
  g_free(bn); g_free(out);
  return res;
}

static int tool_extract(One *o) {
  const char *sevens[] = {"7z", "7zz", "7za", NULL};
  char *bn = g_path_get_basename(o->arc);
  char *low = g_ascii_strdown(bn, -1);
  gboolean rar = g_str_has_suffix(low, ".rar");
  g_free(low);
  char *tool = find_tool(sevens);
  gboolean seven = tool != NULL;
  if (tool && rar && g_str_has_suffix(tool, "7za")) { g_free(tool); tool = NULL; seven = FALSE; }
  if (!tool && rar) tool = unrar_path();
  if (!tool) {
    g_free(o->err);
    o->err = g_strdup(rar ? "This RAR file needs 7-Zip (package 7zip) or unrar to open." :
                            "This archive needs 7-Zip (package 7zip) to open.");
    g_free(bn);
    return XR_ERROR;
  }
  struct stat st;
  guint64 total = stat(o->arc, &st) == 0 ? (guint64)st.st_size : 0;
  char *pw = g_strdup_printf("-p%s", o->password ? o->password : (seven ? "" : "-"));
  char *outarg = seven ? g_strdup_printf("-o%s", o->out) : g_strdup_printf("%s/", o->out);
  char *outp = NULL;
  int rc;
  if (seven) {
    const char *argv[] = {tool, "x", "-y", "-bsp0", "-bso0", pw, outarg, "--", o->arc, NULL};
    rc = run_tool(argv, NULL, total, bn, o->prog, o->cancel, &outp);
  } else {
    const char *argv[] = {tool, "x", "-y", "-o+", pw, "--", o->arc, outarg, NULL};
    rc = run_tool(argv, NULL, total, bn, o->prog, o->cancel, &outp);
  }
  int res;
  if (rc < 0) res = XR_CANCEL;
  else if (says_password(outp)) res = o->password ? XR_WRONGPASS : XR_NEEDPASS;
  else if (rc == 0 || (seven && rc == 1)) res = XR_OK;
  else { g_free(o->err); o->err = last_line(outp); res = XR_ERROR; }
  g_free(outp); g_free(pw); g_free(outarg); g_free(tool); g_free(bn);
  return res;
}

static int extract_one(One *o) {
  int r = la_extract(o);
  if (r == XR_EXTERNAL || r == XR_NEEDPASS || r == XR_WRONGPASS) {
    /* libarchive can't do encrypted 7z and RAR, 7z can; for ZIP it tells right */
    if (r == XR_EXTERNAL) {
      rm_rf(o->out); g_mkdir_with_parents(o->out, 0700);
      r = tool_extract(o);
    }
  }
  return r;
}

/* ------------------------------------------------------------ extract jobs (main thread) */
enum { EX_HERE = XP_EX_HERE, EX_FOLDER = XP_EX_FOLDER, EX_TO = XP_EX_CHOOSE, EX_CACHE = 99 };

typedef struct {
  XpWindow *w;
  XpTab *tab;                 /* EX_CACHE: the tab that opens the archive */
  GPtrArray *arcs;            /* GFile* */
  guint idx;
  int mode;
  GFile *dest;                /* folder (EX_TO: the folder chosen) */
  gboolean each_sub;          /* EX_TO with several archives: one folder per archive */
  gboolean show_after;
  char *password;
  XpProg *prog;
  GPtrArray *results;         /* GFile* created */
  GString *errors;
  char *cache_dir;            /* EX_CACHE */
  /* thread side */
  One one;
  int code;
} Ex;

static void ex_next(Ex *x);

static gboolean tab_alive(XpTab *t) { return xp_tab_alive(t); }

static XpWindow *live_win(XpWindow *w) {
  if (w && g_list_find(xp_windows(), w)) return w;
  return xp_windows() ? xp_windows()->data : NULL;
}

static gboolean is_real_dir(const char *dir, const char *name) {
  char *p = g_build_filename(dir, name, NULL);
  struct stat st;
  gboolean r = lstat(p, &st) == 0 && S_ISDIR(st.st_mode);
  g_free(p);
  return r;
}

static void ex_thread(GTask *task, gpointer so, gpointer d, GCancellable *c) {
  Ex *x = d;
  GFile *arc = x->arcs->pdata[x->idx];
  char *arcp = g_file_get_path(arc);
  char *destp = x->dest ? g_file_get_path(x->dest) : NULL;
  char *bn = g_file_get_basename(arc);
  char *stem = stem_of(bn);
  x->code = XR_OK;
  if (!arcp || (!destp && x->mode != EX_CACHE)) {
    g_free(x->one.err);
    x->one.err = g_strdup(arcp ? "pick a folder on this computer" : "copy it to this computer first");
    x->code = XR_ERROR;
  }
  GPtrArray *made = g_ptr_array_new_with_free_func(g_free);
  char *target = NULL;   /* EX_TO: real folder for this archive */
  if (x->code == XR_OK && x->mode == EX_TO) {
    if (x->each_sub) { char *n = free_name(destp, stem, TRUE); target = g_build_filename(destp, n, NULL); g_free(n); }
    else target = g_strdup(destp);
    if (g_mkdir_with_parents(target, 0755) != 0) {
      x->one.err = g_strdup_printf("Can't create %s: %s", target, g_strerror(errno));
      x->code = XR_ERROR;
    }
  }
  const char *base = x->mode == EX_TO ? target : destp;
  char *tmp = NULL;
  if (x->code == XR_OK) {
    char *tpl = x->mode == EX_CACHE ? g_strdup_printf("%s.tmp-XXXXXX", x->cache_dir)
                                    : g_build_filename(base, ".xplora-extract-XXXXXX", NULL);
    tmp = g_mkdtemp_full(tpl, 0700);
    if (!tmp) { x->one.err = g_strdup_printf("Can't write in %s: %s", base, g_strerror(errno)); x->code = XR_ERROR; g_free(tpl); }
  }
  if (x->code == XR_OK) {
    x->one.arc = arcp; x->one.out = tmp; x->one.password = x->password;
    x->one.prog = x->prog; x->one.cancel = xp_prog_cancellable(x->prog);
    x->code = extract_one(&x->one);
    x->one.arc = x->one.out = x->one.password = NULL;
  }
  if (x->code == XR_OK) {
    chmod(tmp, 0755);
    GPtrArray *kids = list_dir(tmp);
    if (x->mode == EX_CACHE) {
      rm_rf(x->cache_dir);
      if (g_rename(tmp, x->cache_dir) == 0) g_ptr_array_add(made, g_strdup(x->cache_dir));
      else { x->one.err = g_strdup(g_strerror(errno)); x->code = XR_ERROR; }
    } else if (x->mode == EX_FOLDER && kids->len != 1) {
      char *n = free_name(base, stem, TRUE), *to = g_build_filename(base, n, NULL);
      if (g_rename(tmp, to) == 0) g_ptr_array_add(made, g_strdup(to)); else { x->one.err = g_strdup(g_strerror(errno)); x->code = XR_ERROR; }
      g_free(n); g_free(to);
    } else {
      for (guint i = 0; i < kids->len; i++) {
        char *from = g_build_filename(tmp, kids->pdata[i], NULL);
        char *n = free_name(base, kids->pdata[i], is_real_dir(tmp, kids->pdata[i])), *to = g_build_filename(base, n, NULL);
        if (g_rename(from, to) == 0) g_ptr_array_add(made, g_strdup(to));
        else if (x->code == XR_OK) { x->one.err = g_strdup_printf("%s: %s", n, g_strerror(errno)); x->code = XR_ERROR; }
        g_free(from); g_free(n); g_free(to);
      }
      rm_rf(tmp);
      if (x->mode == EX_TO) { g_ptr_array_set_size(made, 0); g_ptr_array_add(made, g_strdup(target)); }
    }
    g_ptr_array_unref(kids);
  } else if (tmp) rm_rf(tmp);
  if (x->code != XR_OK && x->mode == EX_TO && x->each_sub && target) rmdir(target);
  g_task_return_pointer(task, made, (GDestroyNotify)g_ptr_array_unref);
  g_free(tmp); g_free(arcp); g_free(destp); g_free(bn); g_free(stem); g_free(target);
}

static void ex_finish(Ex *x) {
  XpWindow *w = live_win(x->w);
  gboolean cancelled = g_cancellable_is_cancelled(xp_prog_cancellable(x->prog));
  xp_prog_free(x->prog);
  if (x->mode == EX_CACHE) {
    if (x->results->len && tab_alive(x->tab)) {
      char *u = g_file_get_uri(x->results->pdata[0]);
      xp_tab_go(x->tab, u, TRUE);
      g_free(u);
    }
  } else if (x->results->len) {
    xp_ops_created(w, x->results);
    if (x->show_after && w) {
      GFile *f = x->results->pdata[0];
      char *u = g_file_get_uri(f);
      xp_window_add_tab(w, u, TRUE);
      g_free(u);
    } else if (w && !x->errors->len) xp_toast(w, "Extracted %u archive%s.", x->arcs->len, x->arcs->len == 1 ? "" : "s");
  }
  if (x->errors->len && w) {
    GtkAlertDialog *ad = gtk_alert_dialog_new("Some archives could not be extracted");
    gtk_alert_dialog_set_detail(ad, x->errors->str);
    gtk_alert_dialog_show(ad, GTK_WINDOW(w->win));
    g_object_unref(ad);
  } else if (cancelled && w) xp_toast(w, "Canceled.");
  g_ptr_array_unref(x->arcs); g_ptr_array_unref(x->results);
  g_string_free(x->errors, TRUE);
  if (x->dest) g_object_unref(x->dest);
  g_free(x->password); g_free(x->cache_dir); g_free(x->one.err);
  g_free(x);
}

/* --- password prompt */
typedef struct { Ex *x; GtkWidget *dlg, *entry; gboolean answered; } PassAsk;

static void pass_ok(GtkWidget *b, PassAsk *p) {
  p->answered = TRUE;
  g_free(p->x->password);
  p->x->password = g_strdup(gtk_editable_get_text(GTK_EDITABLE(p->entry)));
  gtk_window_destroy(GTK_WINDOW(p->dlg));
  xp_prog_hold(p->x->prog, FALSE);
  ex_next(p->x);
  g_free(p);
}

static void pass_skip(GtkWidget *b, PassAsk *p) {
  p->answered = TRUE;
  char *bn = g_file_get_basename(p->x->arcs->pdata[p->x->idx]);
  g_string_append_printf(p->x->errors, "%s: skipped, no password\n", bn);
  g_free(bn);
  p->x->idx++;
  g_clear_pointer(&p->x->password, g_free);
  gtk_window_destroy(GTK_WINDOW(p->dlg));
  xp_prog_hold(p->x->prog, FALSE);
  ex_next(p->x);
  g_free(p);
}

/* closed by hand, or along with its window */
static void pass_close(GtkWidget *w, PassAsk *p) {
  if (!p->answered) {
    p->answered = TRUE;
    g_cancellable_cancel(xp_prog_cancellable(p->x->prog));
    p->x->idx = p->x->arcs->len;
    Ex *x = p->x;
    g_free(p);
    ex_next(x);
  }
}

static void ask_password(Ex *x, gboolean wrong) {
  xp_prog_hold(x->prog, TRUE);
  PassAsk *p = g_new0(PassAsk, 1);
  p->x = x;
  p->dlg = xp_dialog_new(live_win(x->w), "Enter password", 400);
  GtkWidget *body = xp_dialog_body(p->dlg);
  char *bn = g_file_get_basename(x->arcs->pdata[x->idx]);
  char *t = g_strdup_printf("%s is protected by a password.", bn);
  xp_dialog_label(body, t, NULL);
  if (wrong) xp_dialog_label(body, "That password is not right. Try again.", "error");
  p->entry = gtk_password_entry_new();
  gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(p->entry), TRUE);
  g_object_set(p->entry, "activates-default", TRUE, "placeholder-text", "Password", NULL);
  gtk_box_append(GTK_BOX(body), p->entry);
  xp_dialog_button(p->dlg, "Skip", FALSE, G_CALLBACK(pass_skip), p);
  xp_dialog_button(p->dlg, "OK", TRUE, G_CALLBACK(pass_ok), p);
  g_signal_connect(p->dlg, "destroy", G_CALLBACK(pass_close), p);
  gtk_window_present(GTK_WINDOW(p->dlg));
  gtk_widget_grab_focus(p->entry);
  g_free(bn); g_free(t);
}

static void ex_done(GObject *o, GAsyncResult *res, gpointer d) {
  Ex *x = d;
  GPtrArray *made = g_task_propagate_pointer(G_TASK(res), NULL);
  GFile *arc = x->arcs->pdata[x->idx];
  char *bn = g_file_get_basename(arc);
  switch (x->code) {
  case XR_OK:
    for (guint i = 0; made && i < made->len; i++) g_ptr_array_add(x->results, g_file_new_for_path(made->pdata[i]));
    x->idx++;
    break;
  case XR_NEEDPASS: case XR_WRONGPASS:
    if (made) g_ptr_array_unref(made);
    ask_password(x, x->code == XR_WRONGPASS);
    g_free(bn);
    return;
  case XR_CANCEL:
    x->idx = x->arcs->len;
    break;
  default:
    g_string_append_printf(x->errors, "%s: %s\n", bn, x->one.err ? x->one.err : "failed");
    x->idx++;
  }
  g_clear_pointer(&x->one.err, g_free);
  if (made) g_ptr_array_unref(made);
  g_free(bn);
  ex_next(x);
}

static void ex_next(Ex *x) {
  if (x->idx >= x->arcs->len || g_cancellable_is_cancelled(xp_prog_cancellable(x->prog))) { ex_finish(x); return; }
  GTask *task = g_task_new(NULL, NULL, ex_done, x);
  g_task_set_task_data(task, x, NULL);
  g_task_run_in_thread(task, ex_thread);
  g_object_unref(task);
}

static Ex *ex_new(XpWindow *w, GList *files, GFile *dest, int mode) {
  Ex *x = g_new0(Ex, 1);
  x->w = w; x->mode = mode;
  x->arcs = g_ptr_array_new_with_free_func(g_object_unref);
  for (GList *l = files; l; l = l->next) g_ptr_array_add(x->arcs, g_object_ref(l->data));
  x->dest = dest ? g_object_ref(dest) : NULL;
  x->results = g_ptr_array_new_with_free_func(g_object_unref);
  x->errors = g_string_new(NULL);
  char *bn = g_file_get_basename(x->arcs->pdata[0]);
  char *title = x->arcs->len == 1 ? g_strdup_printf(mode == EX_CACHE ? "Opening %s" : "Extracting %s", bn)
                                   : g_strdup_printf("Extracting %u archives", x->arcs->len);
  x->prog = xp_prog_new(w, title, mode == EX_CACHE ? NULL : dest);
  g_free(bn); g_free(title);
  return x;
}

/* --- "Extract all" dialog, like Windows "Extract Compressed (Zipped) Folders" */
typedef struct { XpWindow *w; GList *files; GtkWidget *dlg, *entry, *show; gboolean many; } ExAll;

static void exall_free(ExAll *e) { g_list_free_full(e->files, g_object_unref); g_free(e); }

static void exall_go(GtkWidget *b, ExAll *e) {
  const char *t = gtk_editable_get_text(GTK_EDITABLE(e->entry));
  char *exp = t[0] == '~' && (!t[1] || t[1] == '/') ? g_build_filename(g_get_home_dir(), t + 1, NULL) : g_strdup(t);
  GFile *dest = g_file_new_for_commandline_arg(exp);
  Ex *x = ex_new(live_win(e->w), e->files, dest, EX_TO);
  x->each_sub = e->many;
  x->show_after = gtk_check_button_get_active(GTK_CHECK_BUTTON(e->show));
  gtk_window_destroy(GTK_WINDOW(e->dlg));
  ex_next(x);
  g_object_unref(dest); g_free(exp);
}

static void exall_browse_done(GObject *o, GAsyncResult *r, gpointer d) {
  GtkWidget *entry = d;   /* the dialog may have been closed meanwhile */
  GFile *f = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(o), r, NULL);
  if (f) {
    char *p = xp_file_display_path(f);
    if (gtk_widget_get_root(entry)) gtk_editable_set_text(GTK_EDITABLE(entry), p);
    g_free(p); g_object_unref(f);
  }
  g_object_unref(entry);
}

static void exall_browse(GtkWidget *b, ExAll *e) {
  GtkFileDialog *fd = gtk_file_dialog_new();
  gtk_file_dialog_set_title(fd, "Select a destination");
  GFile *cur = g_file_new_for_commandline_arg(gtk_editable_get_text(GTK_EDITABLE(e->entry)));
  GFile *par = g_file_query_exists(cur, NULL) ? g_object_ref(cur) : g_file_get_parent(cur);
  if (par) gtk_file_dialog_set_initial_folder(fd, par);
  gtk_file_dialog_select_folder(fd, GTK_WINDOW(e->dlg), NULL, exall_browse_done, g_object_ref(e->entry));
  g_object_unref(fd); g_object_unref(cur); if (par) g_object_unref(par);
}

static void exall_cancel(GtkWidget *b, ExAll *e) { gtk_window_destroy(GTK_WINDOW(e->dlg)); }

static void extract_all_dialog(XpWindow *w, GList *files, GFile *dir) {
  ExAll *e = g_new0(ExAll, 1);
  e->w = w;
  for (GList *l = files; l; l = l->next) e->files = g_list_append(e->files, g_object_ref(l->data));
  e->many = files->next != NULL;
  e->dlg = xp_dialog_new(w, "Extract all", 520);
  g_object_set_data_full(G_OBJECT(e->dlg), "xp-exall", e, (GDestroyNotify)exall_free);
  GtkWidget *body = xp_dialog_body(e->dlg);
  xp_dialog_label(body, "Select a destination and extract files", "xp-big");
  xp_dialog_label(body, e->many ? "Each archive goes to its own folder inside this one:" : "Files will be extracted to this folder:", NULL);
  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  e->entry = gtk_entry_new();
  gtk_widget_set_hexpand(e->entry, TRUE);
  g_object_set(e->entry, "activates-default", TRUE, NULL);
  char *dp = xp_file_display_path(dir);
  char *def;
  if (e->many) def = g_strdup(dp);
  else {
    char *bn = g_file_get_basename(files->data), *st = stem_of(bn);
    def = g_build_filename(dp, st, NULL);
    g_free(bn); g_free(st);
  }
  gtk_editable_set_text(GTK_EDITABLE(e->entry), def);
  g_free(dp); g_free(def);
  GtkWidget *br = gtk_button_new_with_mnemonic("_Browse...");
  g_signal_connect(br, "clicked", G_CALLBACK(exall_browse), e);
  gtk_box_append(GTK_BOX(row), e->entry);
  gtk_box_append(GTK_BOX(row), br);
  gtk_box_append(GTK_BOX(body), row);
  e->show = gtk_check_button_new_with_label("Show extracted files when complete");
  gtk_check_button_set_active(GTK_CHECK_BUTTON(e->show), TRUE);
  gtk_box_append(GTK_BOX(body), e->show);
  xp_dialog_button(e->dlg, "Cancel", FALSE, G_CALLBACK(exall_cancel), e);
  xp_dialog_button(e->dlg, "Extract", TRUE, G_CALLBACK(exall_go), e);
  gtk_window_present(GTK_WINDOW(e->dlg));
  gtk_widget_grab_focus(e->entry);
}

void xp_archive_extract(XpWindow *w, GList *files, GFile *dest, XpExMode mode) {
  if (!files || !dest) return;
  if (mode == XP_EX_CHOOSE) { extract_all_dialog(w, files, dest); return; }
  Ex *x = ex_new(w, files, dest, mode);
  ex_next(x);
}

/* ------------------------------------------------------------ browse inside an archive */
static char *cache_root(void) { return g_build_filename(g_get_user_cache_dir(), "xplora", "archives", NULL); }

static GHashTable *src_map;   /* key -> archive uri */

static char *read_src(const char *key) {
  if (!src_map) src_map = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  const char *u = g_hash_table_lookup(src_map, key);
  if (u) return g_strdup(u);
  char *root = cache_root();
  char *sf = g_strdup_printf("%s/%s.src", root, key), *txt = NULL;
  g_free(root);
  if (!g_file_get_contents(sf, &txt, NULL, NULL)) { g_free(sf); return NULL; }
  g_free(sf);
  g_strstrip(txt);
  g_hash_table_insert(src_map, g_strdup(key), g_strdup(txt));
  return txt;
}

GFile *xp_archive_view_source(GFile *f, char **inner) {
  if (inner) *inner = NULL;
  if (!f || !g_file_is_native(f)) return NULL;
  char *p = g_file_get_path(f), *root = cache_root();
  GFile *r = NULL;
  size_t n = strlen(root);
  if (p && !strncmp(p, root, n) && p[n] == '/') {
    const char *k = p + n + 1, *sl = strchr(k, '/');
    char *key = sl ? g_strndup(k, sl - k) : g_strdup(k);
    if (!strchr(key, '.')) {
      char *u = read_src(key);
      if (u) {
        r = g_file_new_for_uri(u);
        if (inner) *inner = g_strdup(sl ? sl + 1 : "");
      }
      g_free(u);
    }
    g_free(key);
  }
  g_free(p); g_free(root);
  return r;
}

/* what the address bar shows for a folder inside an open archive: /home/me/a.zip/docs */
char *xp_archive_display_path(GFile *f) {
  char *inner = NULL;
  GFile *a = xp_archive_view_source(f, &inner);
  if (!a) return NULL;
  char *ap = xp_file_display_path(a);
  char *r = inner && *inner ? g_build_filename(ap, inner, NULL) : g_strdup(ap);
  g_free(ap); g_free(inner);
  g_object_unref(a);
  return r;
}

/* "/home/me/a.zip/docs" typed in the address bar -> the folder Xplora opened it in */
char *xp_archive_map_virtual(const char *path) {
  if (!path || path[0] != '/') return NULL;
  char *p = g_strdup(path);
  char *r = NULL;
  for (char *sl = p + strlen(p); sl > p; ) {
    *sl = 0;
    struct stat st;
    if (stat(p, &st) == 0) {
      if (S_ISREG(st.st_mode) && xp_archive_is_archive_name(p)) {
        GFile *f = g_file_new_for_path(p);
        char *u = g_file_get_uri(f), *root = cache_root();
        char *seed = g_strdup_printf("%s|%" G_GUINT64_FORMAT "|%" G_GINT64_FORMAT, u, (guint64)st.st_size, (gint64)st.st_mtime);
        char *key = g_compute_checksum_for_string(G_CHECKSUM_SHA1, seed, -1);
        key[16] = 0;
        char *dir = g_build_filename(root, key, path + strlen(p), NULL);
        if (g_file_test(dir, G_FILE_TEST_IS_DIR)) { GFile *df = g_file_new_for_path(dir); r = g_file_get_uri(df); g_object_unref(df); }
        g_free(dir); g_free(key); g_free(seed); g_free(root); g_free(u);
        g_object_unref(f);
      }
      break;
    }
    char *prev = strrchr(p, '/');
    if (!prev) break;
    sl = prev;
    if (sl == p) break;
  }
  g_free(p);
  return r;
}

gboolean xp_archive_browse(XpTab *t, GFile *arc) {
  if (!g_file_is_native(arc)) return FALSE;
  GFileInfo *i = g_file_query_info(arc, "standard::size,time::modified", 0, NULL, NULL);
  if (!i) return FALSE;
  char *u = g_file_get_uri(arc), *root = cache_root();
  char *seed = g_strdup_printf("%s|%" G_GUINT64_FORMAT "|%" G_GINT64_FORMAT, u, (guint64)g_file_info_get_size(i),
                               (gint64)g_file_info_get_attribute_uint64(i, "time::modified"));
  g_object_unref(i);
  char *key = g_compute_checksum_for_string(G_CHECKSUM_SHA1, seed, -1);
  key[16] = 0;
  char *dir = g_build_filename(root, key, NULL);
  char *sf = g_strdup_printf("%s.src", dir);
  g_mkdir_with_parents(root, 0700);
  char *line = g_strdup_printf("%s\n", u);
  g_file_set_contents(sf, line, -1, NULL);   /* also marks it as used now, for the cleanup */
  if (src_map) g_hash_table_remove(src_map, key);
  if (g_file_test(dir, G_FILE_TEST_IS_DIR)) {
    GFile *df = g_file_new_for_path(dir);
    char *du = g_file_get_uri(df);
    xp_tab_go(t, du, TRUE);
    g_free(du); g_object_unref(df);
  } else {
    GList *l = g_list_append(NULL, arc);
    GFile *rf = g_file_new_for_path(root);
    Ex *x = ex_new(t->win, l, rf, EX_CACHE);
    x->tab = t;
    x->cache_dir = g_strdup(dir);
    g_object_unref(rf);
    g_list_free(l);
    ex_next(x);
  }
  g_free(line); g_free(sf); g_free(dir); g_free(key); g_free(seed); g_free(u); g_free(root);
  return TRUE;
}

/* archives not opened for 3 days leave the cache */
static void clean_thread(GTask *task, gpointer so, gpointer d, GCancellable *c) {
  char *root = cache_root();
  GPtrArray *kids = list_dir(root);
  gint64 now = g_get_real_time() / G_USEC_PER_SEC;
  for (guint i = 0; i < kids->len; i++) {
    const char *k = kids->pdata[i];
    char *p = g_build_filename(root, k, NULL);
    struct stat st;
    if (strstr(k, ".tmp-")) { if (lstat(p, &st) == 0 && now - st.st_mtime > 86400) rm_rf(p); }
    else if (!strchr(k, '.')) {
      char *sf = g_strdup_printf("%s.src", p);
      if (stat(sf, &st) != 0 || now - st.st_mtime > 3 * 86400) { rm_rf(p); unlink(sf); }
      g_free(sf);
    }
    g_free(p);
  }
  g_ptr_array_unref(kids);
  g_free(root);
  g_task_return_boolean(task, TRUE);
}

static gboolean clean_later(gpointer d) {
  GTask *t = g_task_new(NULL, NULL, NULL, NULL);
  g_task_run_in_thread(t, clean_thread);
  g_object_unref(t);
  return G_SOURCE_REMOVE;
}

void xp_archive_init(void) { g_timeout_add_seconds(60, clean_later, NULL); }

/* ------------------------------------------------------------ compress */
typedef struct { const char *id, *label, *ext; } Fmt;
static const Fmt fmts[] = {
  {"zip", "ZIP file", ".zip"}, {"7z", "7z file", ".7z"}, {"tgz", "TAR.GZ file", ".tar.gz"},
  {"txz", "TAR.XZ file", ".tar.xz"}, {"tzst", "TAR.ZST file", ".tar.zst"}, {"tar", "TAR file", ".tar"},
  {"rar", "RAR file", ".rar"},
};
enum { F_ZIP, F_7Z, F_TGZ, F_TXZ, F_TZST, F_TAR, F_RAR, F_N };
static const char *level_names[] = {"Store (no compression)", "Fastest", "Fast", "Normal", "Maximum", "Ultra", NULL};

static int fmt_index(const char *id) {
  for (int i = 0; i < F_N; i++) if (id && !strcmp(fmts[i].id, id)) return i;
  return F_ZIP;
}

typedef struct { char *path, *rel; struct stat st; } Item;

static void item_free(Item *i) { g_free(i->path); g_free(i->rel); g_free(i); }

static gint by_str(gconstpointer a, gconstpointer b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void scan(GPtrArray *items, const char *path, const char *rel, guint64 *total, GCancellable *c) {
  if (g_cancellable_is_cancelled(c)) return;
  Item *it = g_new0(Item, 1);
  if (lstat(path, &it->st) != 0) { g_free(it); return; }
  it->path = g_strdup(path); it->rel = g_strdup(rel);
  if (!S_ISREG(it->st.st_mode) && !S_ISDIR(it->st.st_mode) && !S_ISLNK(it->st.st_mode)) { item_free(it); return; }
  g_ptr_array_add(items, it);
  if (S_ISREG(it->st.st_mode)) *total += it->st.st_size;
  if (S_ISDIR(it->st.st_mode)) {
    GPtrArray *kids = list_dir(path);
    g_ptr_array_sort(kids, by_str);
    for (guint i = 0; i < kids->len; i++) {
      char *cp = g_build_filename(path, kids->pdata[i], NULL), *cr = g_strdup_printf("%s/%s", rel, (char *)kids->pdata[i]);
      scan(items, cp, cr, total, c);
      g_free(cp); g_free(cr);
    }
    g_ptr_array_unref(kids);
  }
}

typedef struct {
  XpWindow *w;
  GPtrArray *files;           /* GFile* */
  GFile *out;
  int fmt, level;
  char *password;
  gboolean enc_names, zipcrypto;
  XpProg *prog;
  int code;
  char *err;
} Cp;

static void opt(struct archive *a, const char *o) { archive_write_set_options(a, o); }

static int la_compress(Cp *c, gboolean *need_tool) {
  if (!la_load()) { c->err = g_strdup("libarchive is not installed (package libarchive)."); return XR_ERROR; }
  GCancellable *can = xp_prog_cancellable(c->prog);
  struct archive *a = archive_write_new();
  int lv = CLAMP(c->level, 0, 5);
  char *o = NULL;
  switch (c->fmt) {
  case F_ZIP: {
    static const int L[] = {0, 1, 3, 6, 8, 9};
    archive_write_set_format_zip(a);
    if (lv == 0) opt(a, "zip:compression=store");
    else { opt(a, "zip:compression=deflate"); o = g_strdup_printf("zip:compression-level=%d", L[lv]); opt(a, o); }
    opt(a, "zip:hdrcharset=UTF-8");
    if (c->password && *c->password) {
      if (archive_write_set_options(a, c->zipcrypto ? "zip:encryption=zipcrypt" : "zip:encryption=aes256") != ARCHIVE_OK ||
          archive_write_set_passphrase(a, c->password) != ARCHIVE_OK) {
        archive_write_free(a); g_free(o);
        *need_tool = TRUE;
        return XR_EXTERNAL;
      }
    }
    break;
  }
  case F_7Z: {
    static const int L[] = {0, 1, 3, 5, 7, 9};
    archive_write_set_format_7zip(a);
    opt(a, lv == 0 ? "7zip:compression=store" : "7zip:compression=lzma2");
    o = g_strdup_printf("7zip:compression-level=%d", L[lv]); opt(a, o);
    break;
  }
  default: {
    archive_write_set_format_pax_restricted(a);
    if (c->fmt == F_TGZ) {
      static const int L[] = {1, 1, 3, 6, 8, 9};
      archive_write_add_filter_gzip(a); o = g_strdup_printf("gzip:compression-level=%d", L[lv]);
    } else if (c->fmt == F_TXZ) {
      static const int L[] = {0, 1, 3, 6, 8, 9};
      archive_write_add_filter_xz(a); o = g_strdup_printf("xz:compression-level=%d", L[lv]); opt(a, "xz:threads=0");
    } else if (c->fmt == F_TZST) {
      static const int L[] = {1, 1, 3, 9, 15, 19};
      archive_write_add_filter_zstd(a); o = g_strdup_printf("zstd:compression-level=%d", L[lv]); opt(a, "zstd:threads=0");
    }
    if (o) opt(a, o);
  }
  }
  g_free(o);
  char *outp = g_file_get_path(c->out);
  if (!outp) {
    c->err = g_strdup("pick a folder on this computer");
    archive_write_free(a);
    return XR_ERROR;
  }
  if (archive_write_open_filename(a, outp) != ARCHIVE_OK) {
    c->err = g_strdup(archive_error_string(a));
    archive_write_free(a); g_free(outp);
    return XR_ERROR;
  }
  GPtrArray *items = g_ptr_array_new_with_free_func((GDestroyNotify)item_free);
  guint64 total = 0, done = 0;
  for (guint i = 0; i < c->files->len; i++) {
    char *p = g_file_get_path(c->files->pdata[i]), *b = g_file_get_basename(c->files->pdata[i]);
    if (p) scan(items, p, b, &total, can);
    g_free(p); g_free(b);
  }
  int res = XR_OK;
  char *buf = g_malloc(1 << 17);
  struct archive_entry *e = archive_entry_new();
  for (guint i = 0; i < items->len && res == XR_OK; i++) {
    Item *it = items->pdata[i];
    if (g_cancellable_is_cancelled(can)) { res = XR_CANCEL; break; }
    xp_prog_set(c->prog, done, total, it->rel);
    archive_entry_free(e);
    e = archive_entry_new();
    archive_entry_copy_stat(e, &it->st);
    archive_entry_copy_pathname(e, it->rel);
    int fd = -1;
    if (S_ISLNK(it->st.st_mode)) {
      char tgt[4096]; ssize_t n = readlink(it->path, tgt, sizeof tgt - 1);
      if (n < 0) continue;
      tgt[n] = 0;
      archive_entry_copy_symlink(e, tgt);
      archive_entry_set_size(e, 0);
    } else if (S_ISDIR(it->st.st_mode)) archive_entry_set_size(e, 0);
    else {
      fd = open(it->path, O_RDONLY | O_CLOEXEC);
      if (fd < 0) { c->err = g_strdup_printf("%s: %s", it->rel, g_strerror(errno)); res = XR_ERROR; break; }
    }
    if (archive_write_header(a, e) < ARCHIVE_WARN) {
      c->err = g_strdup_printf("%s: %s", it->rel, archive_error_string(a));
      if (fd >= 0) close(fd);
      res = XR_ERROR; break;
    }
    if (fd >= 0) {
      ssize_t n;
      while ((n = read(fd, buf, 1 << 17)) > 0) {
        if (archive_write_data(a, buf, n) < 0) { c->err = g_strdup_printf("%s: %s", it->rel, archive_error_string(a)); res = XR_ERROR; break; }
        done += n;
        xp_prog_set(c->prog, done, total, NULL);
        if (g_cancellable_is_cancelled(can)) { res = XR_CANCEL; break; }
      }
      if (n < 0 && res == XR_OK) { c->err = g_strdup_printf("%s: %s", it->rel, g_strerror(errno)); res = XR_ERROR; }
      close(fd);
    }
  }
  archive_entry_free(e);
  g_free(buf);
  if (res == XR_OK && archive_write_close(a) != ARCHIVE_OK) { c->err = g_strdup(archive_error_string(a)); res = XR_ERROR; }
  archive_write_free(a);
  g_ptr_array_unref(items);
  if (res != XR_OK) unlink(outp);
  g_free(outp);
  return res;
}

static guint64 total_size(GPtrArray *files) {
  guint64 t = 0;
  GPtrArray *items = g_ptr_array_new_with_free_func((GDestroyNotify)item_free);
  for (guint i = 0; i < files->len; i++) {
    char *p = g_file_get_path(files->pdata[i]);
    if (p) scan(items, p, "x", &t, NULL);
    g_free(p);
  }
  g_ptr_array_unref(items);
  return t;
}

static int tool_compress(Cp *c) {
  GCancellable *can = xp_prog_cancellable(c->prog);
  char *tool;
  if (c->fmt == F_RAR) tool = xp_archive_rar_path();
  else { const char *s[] = {"7z", "7zz", "7za", NULL}; tool = find_tool(s); }
  if (!tool) {
    c->err = g_strdup(c->fmt == F_RAR ? "RAR is not installed." : "A password here needs 7-Zip (package 7zip).");
    return XR_ERROR;
  }
  GFile *par = g_file_get_parent(c->files->pdata[0]);
  char *cwd = g_file_get_path(par);
  char *outp = g_file_get_path(c->out);
  int lv = CLAMP(c->level, 0, 5);
  GPtrArray *av = g_ptr_array_new_with_free_func(g_free);
  g_ptr_array_add(av, g_strdup(tool));
  g_ptr_array_add(av, g_strdup("a"));
  gboolean pw = c->password && *c->password;
  if (c->fmt == F_RAR) {
    g_ptr_array_add(av, g_strdup_printf("-m%d", lv));
    g_ptr_array_add(av, g_strdup("-r"));
    g_ptr_array_add(av, g_strdup("-y"));
    g_ptr_array_add(av, g_strdup("-idp"));
    if (pw) g_ptr_array_add(av, g_strdup_printf(c->enc_names ? "-hp%s" : "-p%s", c->password));
  } else {
    static const int L[] = {0, 1, 3, 5, 7, 9};
    g_ptr_array_add(av, g_strdup(c->fmt == F_ZIP ? "-tzip" : "-t7z"));
    g_ptr_array_add(av, g_strdup_printf("-mx=%d", L[lv]));
    g_ptr_array_add(av, g_strdup("-y"));
    g_ptr_array_add(av, g_strdup("-bsp0"));
    g_ptr_array_add(av, g_strdup("-bso0"));
    if (pw) {
      g_ptr_array_add(av, g_strdup_printf("-p%s", c->password));
      if (c->fmt == F_ZIP) g_ptr_array_add(av, g_strdup(c->zipcrypto ? "-mem=ZipCrypto" : "-mem=AES256"));
      else if (c->enc_names) g_ptr_array_add(av, g_strdup("-mhe=on"));
    }
  }
  g_ptr_array_add(av, g_strdup("--"));
  g_ptr_array_add(av, g_strdup(outp));
  for (guint i = 0; i < c->files->len; i++) g_ptr_array_add(av, g_file_get_basename(c->files->pdata[i]));
  g_ptr_array_add(av, NULL);
  char *out = NULL, *bn = g_file_get_basename(c->out);
  int rc = run_tool((const char *const *)av->pdata, cwd, total_size(c->files), bn, c->prog, can, &out);
  int res;
  if (rc < 0) res = XR_CANCEL;
  else if (rc == 0 || (c->fmt != F_RAR && rc == 1)) res = XR_OK;
  else { c->err = last_line(out); res = XR_ERROR; }
  if (res != XR_OK) unlink(outp);
  g_ptr_array_free(av, TRUE);
  g_free(out); g_free(bn); g_free(outp); g_free(cwd); g_free(tool);
  g_object_unref(par);
  return res;
}

static void cp_thread(GTask *task, gpointer so, gpointer d, GCancellable *cc) {
  Cp *c = d;
  gboolean pw = c->password && *c->password;
  if (c->fmt == F_RAR || (c->fmt == F_7Z && pw)) c->code = tool_compress(c);
  else {
    gboolean need_tool = FALSE;
    c->code = la_compress(c, &need_tool);
    if (c->code == XR_EXTERNAL) c->code = tool_compress(c);
  }
  g_task_return_boolean(task, TRUE);
}

static void cp_done(GObject *o, GAsyncResult *r, gpointer d) {
  Cp *c = d;
  XpWindow *w = live_win(c->w);
  gboolean cancelled = c->code == XR_CANCEL;
  xp_prog_free(c->prog);
  if (c->code == XR_OK) {
    GPtrArray *a = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(a, g_object_ref(c->out));
    xp_ops_created(w, a);
    g_ptr_array_unref(a);
  } else if (cancelled) { if (w) xp_toast(w, "Canceled."); }
  else if (w) {
    GtkAlertDialog *ad = gtk_alert_dialog_new("Could not create the archive");
    gtk_alert_dialog_set_detail(ad, c->err ? c->err : "unknown error");
    gtk_alert_dialog_show(ad, GTK_WINDOW(w->win));
    g_object_unref(ad);
  }
  g_ptr_array_unref(c->files);
  g_object_unref(c->out);
  if (c->password) { memset(c->password, 0, strlen(c->password)); g_free(c->password); }
  g_free(c->err);
  g_free(c);
}

static char *default_name(GList *files) {
  GFileInfo *i = g_file_query_info(files->data, "standard::type", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
  gboolean dir = i && g_file_info_get_file_type(i) == G_FILE_TYPE_DIRECTORY;
  if (i) g_object_unref(i);
  char *bn = g_file_get_basename(files->data);
  if (!dir) {
    const char *e = archive_ext(bn);
    if (!e) e = strrchr(bn, '.');
    if (e && e > bn) { char *s = g_strndup(bn, e - bn); g_free(bn); bn = s; }
  }
  return bn;
}

static void start_compress(XpWindow *w, GList *files, GFile *dest, int fmt, int level, const char *name,
                           const char *password, gboolean enc_names, gboolean zipcrypto) {
  Cp *c = g_new0(Cp, 1);
  c->w = w; c->fmt = fmt; c->level = level;
  c->password = password && *password ? g_strdup(password) : NULL;
  c->enc_names = enc_names; c->zipcrypto = zipcrypto;
  c->files = g_ptr_array_new_with_free_func(g_object_unref);
  for (GList *l = files; l; l = l->next) g_ptr_array_add(c->files, g_object_ref(l->data));
  char *full = g_strconcat(name, fmts[fmt].ext, NULL);
  char *dp = g_file_get_path(dest);
  char *nm = free_name(dp, full, FALSE);
  c->out = g_file_get_child(dest, nm);
  char *title = g_strdup_printf("Compressing to %s", nm);
  c->prog = xp_prog_new(w, title, NULL);
  GTask *t = g_task_new(NULL, NULL, cp_done, c);
  g_task_set_task_data(t, c, NULL);
  g_task_run_in_thread(t, cp_thread);
  g_object_unref(t);
  g_free(full); g_free(dp); g_free(nm); g_free(title);
}

/* --- RAR download (RARLAB's license allows passing on the unmodified package, not bundling it) */
#define RAR_VERSION "7.23"
#define RAR_URL "https://www.rarlab.com/rar/rarlinux-x64-723.tar.gz"
#define RAR_SHA256 "759b4b6aa0d9f77131882162951193f3a0e54bf60e1d8dc4255aa308accab588"

typedef void (*RarReady)(XpWindow *w, gpointer data);
typedef struct { XpWindow *w; RarReady cb; gpointer data; GDestroyNotify free; XpProg *prog; char *err; gboolean ok; } RarGet;

static void rarget_thread(GTask *task, gpointer so, gpointer d, GCancellable *cc) {
  RarGet *g = d;
  const char *url = g_getenv("XPLORA_RAR_URL") ? g_getenv("XPLORA_RAR_URL") : RAR_URL;
  const char *sum = g_getenv("XPLORA_RAR_SHA256") ? g_getenv("XPLORA_RAR_SHA256") : RAR_SHA256;
  char *dir = g_build_filename(g_get_user_data_dir(), "xplora", NULL);
  g_mkdir_with_parents(dir, 0755);
  char *tmpd = g_build_filename(dir, ".rar-download-XXXXXX", NULL);
  if (!g_mkdtemp(tmpd)) { g_task_return_boolean(task, FALSE); g_free(dir); g_free(tmpd); return; }
  char *tgz = g_build_filename(tmpd, "rarlinux.tar.gz", NULL);
  char *ua = g_strdup_printf("Xplora/%s", XP_VERSION);
  const char *argv[] = {"curl", "-fsSL", "--proto", "=https,file", "-A", ua, "-o", tgz, url, NULL};
  char *out = NULL;
  int rc = run_tool(argv, NULL, 0, "rarlinux", g->prog, xp_prog_cancellable(g->prog), &out);
  if (rc != 0) g->err = rc < 0 ? g_strdup("Canceled.") : g_strdup_printf("Download failed: %s", out && *out ? out : "curl error");
  else {
    char *data = NULL; gsize n = 0;
    if (g_file_get_contents(tgz, &data, &n, NULL)) {
      char *got = g_compute_checksum_for_data(G_CHECKSUM_SHA256, (guchar *)data, n);
      if (g_ascii_strcasecmp(got, sum)) g->err = g_strdup_printf("The download does not match the expected checksum (%s).", got);
      g_free(got); g_free(data);
    } else g->err = g_strdup("Download failed.");
  }
  if (!g->err) {
    char *ex = g_build_filename(tmpd, "x", NULL);
    g_mkdir(ex, 0755);
    One o = {tgz, ex, NULL, g->prog, xp_prog_cancellable(g->prog), NULL};
    if (la_extract(&o) != XR_OK) {
      /* no libarchive: system tar */
      const char *tv[] = {"tar", "-xzf", tgz, "-C", ex, NULL};
      char *o2 = NULL;
      if (run_tool(tv, NULL, 0, NULL, NULL, NULL, &o2) != 0) g->err = g_strdup_printf("Could not unpack: %s", o.err ? o.err : o2);
      g_free(o2);
    }
    g_free(o.err);
    char *src = g_build_filename(ex, "rar", NULL), *bin = g_build_filename(src, "rar", NULL);
    char *home = rar_home();
    if (!g->err && !g_file_test(bin, G_FILE_TEST_IS_EXECUTABLE)) g->err = g_strdup("The package has no rar program.");
    if (!g->err) {
      rm_rf(home);
      if (g_rename(src, home) != 0) g->err = g_strdup(g_strerror(errno));
    }
    g_free(src); g_free(bin); g_free(home); g_free(ex);
  }
  rm_rf(tmpd);
  g->ok = g->err == NULL;
  g_task_return_boolean(task, g->ok);
  g_free(out); g_free(ua); g_free(tgz); g_free(tmpd); g_free(dir);
}

static void rarget_done(GObject *o, GAsyncResult *r, gpointer d) {
  RarGet *g = d;
  xp_prog_free(g->prog);
  XpWindow *w = live_win(g->w);
  if (g->ok) {
    if (w) xp_toast(w, "RAR %s for Linux is installed. Free 40 day trial, see rarlab.com for a license.", RAR_VERSION);
    if (g->cb) g->cb(w, g->data);
  } else if (w) {
    GtkAlertDialog *ad = gtk_alert_dialog_new("RAR could not be installed");
    gtk_alert_dialog_set_detail(ad, g->err);
    gtk_alert_dialog_show(ad, GTK_WINDOW(w->win));
    g_object_unref(ad);
  }
  if (g->free && g->data) g->free(g->data);
  g_free(g->err); g_free(g);
}

typedef struct { RarGet *g; GtkWidget *dlg; gboolean answered; } RarAsk;

static void rarask_yes(GtkWidget *b, RarAsk *a) {
  a->answered = TRUE;
  RarGet *g = a->g;
  gtk_window_destroy(GTK_WINDOW(a->dlg));
  g->prog = xp_prog_new(g->w, "Downloading RAR for Linux from rarlab.com", NULL);
  GTask *t = g_task_new(NULL, NULL, rarget_done, g);
  g_task_set_task_data(t, g, NULL);
  g_task_run_in_thread(t, rarget_thread);
  g_object_unref(t);
}

static void rarask_site(GtkWidget *b, RarAsk *a) {
  GtkUriLauncher *l = gtk_uri_launcher_new("https://www.rarlab.com/license.htm");
  gtk_uri_launcher_launch(l, GTK_WINDOW(a->dlg), NULL, NULL, NULL);
  g_object_unref(l);
}

static void rarask_no(GtkWidget *b, RarAsk *a) { gtk_window_close(GTK_WINDOW(a->dlg)); }

static void rarask_destroy(GtkWidget *w, RarAsk *a) {
  if (!a->answered) {
    if (a->g->free && a->g->data) a->g->free(a->g->data);
    g_free(a->g);
  }
  g_free(a);
}

void xp_archive_get_rar(XpWindow *w, RarReady cb, gpointer data, GDestroyNotify free_data) {
  RarGet *g = g_new0(RarGet, 1);
  g->w = w; g->cb = cb; g->data = data; g->free = free_data;
  RarAsk *a = g_new0(RarAsk, 1);
  a->g = g;
  a->dlg = xp_dialog_new(w, "Get RAR support", 480);
  GtkWidget *body = xp_dialog_body(a->dlg);
  xp_dialog_label(body, "Making RAR files needs RAR for Linux", "xp-big");
  xp_dialog_label(body, "RAR is not open source, so no Linux distribution ships it and Xplora may not include it. "
                        "Xplora can download the official, unmodified package from rarlab.com (about 750 KB) and keep it in "
                        "~/.local/share/xplora/rar.", NULL);
  xp_dialog_label(body, "RARLAB gives it as a free 40 day trial. After that its license asks you to buy a RAR or WinRAR "
                        "license. Opening and extracting RAR files is free and does not need this.", "dim-label");
  xp_dialog_button(a->dlg, "License", FALSE, G_CALLBACK(rarask_site), a);
  xp_dialog_button(a->dlg, "Cancel", FALSE, G_CALLBACK(rarask_no), a);
  xp_dialog_button(a->dlg, "Download", TRUE, G_CALLBACK(rarask_yes), a);
  g_signal_connect(a->dlg, "destroy", G_CALLBACK(rarask_destroy), a);
  gtk_window_present(GTK_WINDOW(a->dlg));
}

/* --- compress entry points */
typedef struct { GList *files; GFile *dest; int fmt, level; char *name, *password; gboolean enc_names, zipcrypto; } Pending;

static void pending_free(Pending *p) {
  g_list_free_full(p->files, g_object_unref);
  g_object_unref(p->dest);
  g_free(p->name);
  if (p->password) { memset(p->password, 0, strlen(p->password)); g_free(p->password); }
  g_free(p);
}

static void pending_go(XpWindow *w, gpointer d) {
  Pending *p = d;
  start_compress(w, p->files, p->dest, p->fmt, p->level, p->name, p->password, p->enc_names, p->zipcrypto);
}

static void compress_or_get_rar(XpWindow *w, GList *files, GFile *dest, int fmt, int level, const char *name,
                                const char *pw, gboolean enc_names, gboolean zipcrypto) {
  char *rar = fmt == F_RAR ? xp_archive_rar_path() : NULL;
  if (fmt == F_RAR && !rar) {
    Pending *p = g_new0(Pending, 1);
    for (GList *l = files; l; l = l->next) p->files = g_list_append(p->files, g_object_ref(l->data));
    p->dest = g_object_ref(dest); p->fmt = fmt; p->level = level; p->name = g_strdup(name);
    p->password = pw && *pw ? g_strdup(pw) : NULL; p->enc_names = enc_names; p->zipcrypto = zipcrypto;
    xp_archive_get_rar(w, pending_go, p, (GDestroyNotify)pending_free);
    return;
  }
  g_free(rar);
  start_compress(w, files, dest, fmt, level, name, pw, enc_names, zipcrypto);
}

void xp_archive_compress(XpWindow *w, GList *files, GFile *dest, const char *fmt_id) {
  if (!files || !dest) return;
  int fmt = fmt_index(fmt_id ? fmt_id : xp_set->archive_fmt);
  char *name = default_name(files);
  compress_or_get_rar(w, files, dest, fmt, fmt_id ? 3 : xp_set->archive_level, name, NULL, FALSE, FALSE);
  g_free(name);
}

/* --- "Additional options" */
typedef struct {
  XpWindow *w; GList *files; GFile *dest;
  GtkWidget *dlg, *name, *ext, *fmt, *level, *pw1, *pw2, *show, *encn, *zipm, *zipm_row, *warn, *pwbox, *ok;
} Opts;

static void opts_free(Opts *o) { g_list_free_full(o->files, g_object_unref); g_object_unref(o->dest); g_free(o); }

static void opts_sync(GtkWidget *x, GParamSpec *ps, Opts *o) {
  guint f = gtk_drop_down_get_selected(GTK_DROP_DOWN(o->fmt));
  if (f >= F_N) f = F_ZIP;
  gtk_label_set_text(GTK_LABEL(o->ext), fmts[f].ext);
  gboolean can_pw = f == F_ZIP || f == F_7Z || f == F_RAR;
  gtk_widget_set_sensitive(o->pwbox, can_pw);
  gtk_widget_set_visible(o->zipm_row, f == F_ZIP);
  gtk_widget_set_visible(o->encn, f == F_7Z || f == F_RAR);
  gboolean vis = gtk_check_button_get_active(GTK_CHECK_BUTTON(o->show));
  gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(o->pw1), vis);
  GtkWidget *t1 = gtk_widget_get_first_child(o->pw1);
  if (GTK_IS_TEXT(t1)) gtk_text_set_visibility(GTK_TEXT(t1), vis);
  gtk_widget_set_visible(o->pw2, !vis);
  const char *a = gtk_editable_get_text(GTK_EDITABLE(o->pw1)), *b = gtk_editable_get_text(GTK_EDITABLE(o->pw2));
  gboolean mismatch = can_pw && *a && !vis && strcmp(a, b);
  const char *msg = NULL;
  if (mismatch) msg = "The passwords do not match.";
  else if (f == F_RAR) {
    char *r = xp_archive_rar_path();
    if (!r) msg = "RAR for Linux is not installed yet. Xplora will offer to download it from rarlab.com.";
    g_free(r);
  } else if (f == F_7Z && *a) {
    const char *s[] = {"7z", "7zz", "7za", NULL};
    char *t = find_tool(s);
    if (!t) msg = "A password on 7z files needs 7-Zip (package 7zip).";
    g_free(t);
  }
  gtk_label_set_text(GTK_LABEL(o->warn), msg ? msg : "");
  gtk_widget_set_visible(o->warn, msg != NULL);
  gtk_widget_set_sensitive(o->ok, !mismatch && *gtk_editable_get_text(GTK_EDITABLE(o->name)));
}

static void opts_ok(GtkWidget *b, Opts *o) {
  guint f = gtk_drop_down_get_selected(GTK_DROP_DOWN(o->fmt));
  guint lv = gtk_drop_down_get_selected(GTK_DROP_DOWN(o->level));
  if (f >= F_N) f = F_ZIP;
  if (lv > 5) lv = 3;
  g_free(xp_set->archive_fmt);
  xp_set->archive_fmt = g_strdup(fmts[f].id);
  xp_set->archive_level = lv;
  xp_settings_save();
  gboolean can_pw = f == F_ZIP || f == F_7Z || f == F_RAR;
  const char *pw = can_pw ? gtk_editable_get_text(GTK_EDITABLE(o->pw1)) : NULL;
  char *name = g_strdup(gtk_editable_get_text(GTK_EDITABLE(o->name)));
  g_strdelimit(name, "/", '_');
  compress_or_get_rar(o->w, o->files, o->dest, f, lv, name, pw, gtk_check_button_get_active(GTK_CHECK_BUTTON(o->encn)),
                      gtk_drop_down_get_selected(GTK_DROP_DOWN(o->zipm)) == 1);
  g_free(name);
  gtk_window_destroy(GTK_WINDOW(o->dlg));
}

static void opts_cancel(GtkWidget *b, Opts *o) { gtk_window_destroy(GTK_WINDOW(o->dlg)); }

static GtkWidget *grid_label(const char *t) {
  GtkWidget *l = gtk_label_new_with_mnemonic(t);
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  return l;
}

void xp_archive_compress_dialog(XpWindow *w, GList *files, GFile *dest) {
  if (!files || !dest) return;
  Opts *o = g_new0(Opts, 1);
  o->w = w; o->dest = g_object_ref(dest);
  for (GList *l = files; l; l = l->next) o->files = g_list_append(o->files, g_object_ref(l->data));
  o->dlg = xp_dialog_new(w, "Compress", 480);
  g_object_set_data_full(G_OBJECT(o->dlg), "xp-opts", o, (GDestroyNotify)opts_free);
  GtkWidget *body = xp_dialog_body(o->dlg);
  GtkWidget *g = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(g), 8);
  gtk_grid_set_column_spacing(GTK_GRID(g), 12);
  int r = 0;
  gtk_grid_attach(GTK_GRID(g), grid_label("Archive _name"), 0, r, 1, 1);
  GtkWidget *nr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  o->name = gtk_entry_new();
  gtk_widget_set_hexpand(o->name, TRUE);
  g_object_set(o->name, "activates-default", TRUE, NULL);
  char *dn = default_name(files);
  gtk_editable_set_text(GTK_EDITABLE(o->name), dn);
  g_free(dn);
  o->ext = gtk_label_new(".zip");
  gtk_widget_add_css_class(o->ext, "dim-label");
  gtk_box_append(GTK_BOX(nr), o->name);
  gtk_box_append(GTK_BOX(nr), o->ext);
  gtk_grid_attach(GTK_GRID(g), nr, 1, r++, 1, 1);
  const char *fl[F_N + 1];
  for (int i = 0; i < F_N; i++) fl[i] = fmts[i].label;
  fl[F_N] = NULL;
  gtk_grid_attach(GTK_GRID(g), grid_label("_Format"), 0, r, 1, 1);
  o->fmt = gtk_drop_down_new_from_strings(fl);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(o->fmt), fmt_index(xp_set->archive_fmt));
  gtk_grid_attach(GTK_GRID(g), o->fmt, 1, r++, 1, 1);
  gtk_grid_attach(GTK_GRID(g), grid_label("Compression _level"), 0, r, 1, 1);
  o->level = gtk_drop_down_new_from_strings(level_names);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(o->level), CLAMP(xp_set->archive_level, 0, 5));
  gtk_grid_attach(GTK_GRID(g), o->level, 1, r++, 1, 1);
  gtk_box_append(GTK_BOX(body), g);

  o->pwbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  GtkWidget *eh = gtk_label_new("Encryption");
  gtk_label_set_xalign(GTK_LABEL(eh), 0);
  gtk_widget_add_css_class(eh, "heading");
  gtk_widget_set_margin_top(eh, 8);
  gtk_box_append(GTK_BOX(o->pwbox), eh);
  o->pw1 = gtk_password_entry_new();
  g_object_set(o->pw1, "placeholder-text", "Password (leave empty for none)", "activates-default", TRUE, NULL);
  o->pw2 = gtk_password_entry_new();
  g_object_set(o->pw2, "placeholder-text", "Enter the password again", "activates-default", TRUE, NULL);
  o->show = gtk_check_button_new_with_label("Show password");
  o->encn = gtk_check_button_new_with_label("Encrypt file names too");
  gtk_check_button_set_active(GTK_CHECK_BUTTON(o->encn), TRUE);
  o->zipm_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  gtk_box_append(GTK_BOX(o->zipm_row), grid_label("ZIP method"));
  const char *zm[] = {"AES-256 (7-Zip, WinRAR, most apps)", "ZipCrypto (weak, opens in Windows Explorer)", NULL};
  o->zipm = gtk_drop_down_new_from_strings(zm);
  gtk_widget_set_hexpand(o->zipm, TRUE);
  gtk_box_append(GTK_BOX(o->zipm_row), o->zipm);
  gtk_box_append(GTK_BOX(o->pwbox), o->pw1);
  gtk_box_append(GTK_BOX(o->pwbox), o->pw2);
  gtk_box_append(GTK_BOX(o->pwbox), o->show);
  gtk_box_append(GTK_BOX(o->pwbox), o->encn);
  gtk_box_append(GTK_BOX(o->pwbox), o->zipm_row);
  gtk_box_append(GTK_BOX(body), o->pwbox);
  o->warn = xp_dialog_label(body, "", "error");
  xp_dialog_button(o->dlg, "Cancel", FALSE, G_CALLBACK(opts_cancel), o);
  o->ok = xp_dialog_button(o->dlg, "Create", TRUE, G_CALLBACK(opts_ok), o);
  g_signal_connect(o->fmt, "notify::selected", G_CALLBACK(opts_sync), o);
  g_signal_connect(o->show, "notify::active", G_CALLBACK(opts_sync), o);
  g_signal_connect(o->pw1, "notify::text", G_CALLBACK(opts_sync), o);
  g_signal_connect(o->pw2, "notify::text", G_CALLBACK(opts_sync), o);
  g_signal_connect(o->name, "notify::text", G_CALLBACK(opts_sync), o);
  opts_sync(NULL, NULL, o);
  gtk_window_present(GTK_WINDOW(o->dlg));
  gtk_widget_grab_focus(o->name);
}
