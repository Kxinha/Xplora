/* Archives: compress to ZIP and 7z (with a choice of method), TAR with gzip, xz,
 * zstd, bzip2, lz4, lzip or lzma, plain TAR, RAR, ISO, CPIO and WIM, or a single
 * file with just the compression around it; extract here, to a folder or
 * anywhere, passwords, progress with Cancel, and browsing inside an archive
 * like a folder. Brotli and LZO files are decoded by Xplora itself.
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
  X(archive_write_open_filename) X(archive_write_data) X(archive_entry_set_size) X(archive_format) \
  X(archive_write_add_filter_bzip2) X(archive_write_add_filter_lz4) X(archive_write_add_filter_lzip) \
  X(archive_write_add_filter_lzma) X(archive_write_set_format_iso9660) X(archive_write_set_format_cpio_newc) \
  X(archive_write_set_format_raw) X(archive_read_support_format_tar)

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
#define archive_read_support_format_tar p_archive_read_support_format_tar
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
#define archive_write_add_filter_bzip2 p_archive_write_add_filter_bzip2
#define archive_write_add_filter_lz4 p_archive_write_add_filter_lz4
#define archive_write_add_filter_lzip p_archive_write_add_filter_lzip
#define archive_write_add_filter_lzma p_archive_write_add_filter_lzma
#define archive_write_set_format_iso9660 p_archive_write_set_format_iso9660
#define archive_write_set_format_cpio_newc p_archive_write_set_format_cpio_newc
#define archive_write_set_format_raw p_archive_write_set_format_raw

/* ------------------------------------------------------------ names */
static const char *multi_ext[] = {".tar.gz", ".tar.bz2", ".tar.xz", ".tar.zst", ".tar.lz4", ".tar.lzma", ".tar.lz",
  ".tar.Z", ".tar.br", ".tar.lzo", ".tgz", ".tbz", ".tbz2", ".txz", ".tzst", ".tlz", ".tlz4", ".tzo", ".zipx", ".zip", ".7z",
  ".rar", ".tar", ".iso", ".cab", ".cpio", ".xar", ".lha", ".lzh", ".arj", ".deb", ".rpm", ".ar", ".wim", ".swm", ".esd",
  ".squashfs", ".sqfs", ".dmg", ".gz", ".bz2", ".xz", ".zst", ".lz4", ".lzma", ".lz", ".br", ".lzo", ".Z", NULL};
/* one compressed file, not a bundle */
static const char *raw_ext[] = {".gz", ".bz2", ".xz", ".zst", ".lz4", ".lzma", ".lz", ".br", ".lzo", ".Z", NULL};
/* packages and disk images: a double click leaves them to the app the desktop
 * picked for them (a package installer, a disk mounter), when there is one */
static const char *pkg_ext[] = {".deb", ".rpm", ".wim", ".swm", ".esd", ".squashfs", ".sqfs", ".dmg", NULL};

static const char *archive_ext(const char *name) {
  for (int i = 0; multi_ext[i]; i++) {
    size_t n = strlen(name), e = strlen(multi_ext[i]);
    if (n > e && !g_ascii_strcasecmp(name + n - e, multi_ext[i])) return name + n - e;
  }
  return NULL;
}

gboolean xp_archive_is_archive_name(const char *name) { return name && archive_ext(name) != NULL; }

gboolean xp_archive_opens_inside(GFileInfo *i) {
  const char *name = g_file_info_get_name(i);
  const char *e = name ? archive_ext(name) : NULL;
  if (!e) return FALSE;
  for (int k = 0; pkg_ext[k]; k++)
    if (!g_ascii_strcasecmp(e, pkg_ext[k])) {
      const char *ct = xp_info_content_type(i);
      GAppInfo *a = ct ? g_app_info_get_default_for_type(ct, FALSE) : NULL;
      gboolean other_app = a && !g_str_has_prefix(g_app_info_get_id(a) ? g_app_info_get_id(a) : "", "io.github.kxinha.Xplora");
      /* an archive manager (Ark, File Roller...) is no better than Xplora at
       * this; a package installer or disk image tool is */
      if (other_app) {
        const char **st = g_app_info_get_supported_types(a);
        for (int j = 0; st && st[j] && other_app; j++) if (!strcmp(st[j], "application/zip")) other_app = FALSE;
      }
      if (a) g_object_unref(a);
      return !other_app;
    }
  return TRUE;
}

gboolean xp_archive_is_archive(GFileInfo *i) {
  if (xp_info_is_dir(i)) return FALSE;
  if (xp_archive_is_archive_name(g_file_info_get_name(i))) return TRUE;
  const char *ct = xp_info_content_type(i);
  if (!ct) return FALSE;
  static const char *types[] = {"application/zip", "application/x-tar", "application/x-compressed-tar",
    "application/x-bzip-compressed-tar", "application/x-xz-compressed-tar", "application/x-zstd-compressed-tar",
    "application/x-7z-compressed", "application/vnd.rar", "application/x-rar", "application/gzip",
    "application/x-cpio", "application/x-iso9660-image", "application/x-lzma-compressed-tar",
    "application/x-bzip2-compressed-tar", "application/x-xz", "application/zstd", "application/x-lha",
    "application/x-lzh-compressed", "application/x-xar", "application/vnd.ms-cab-compressed", "application/x-cd-image",
    "application/vnd.efi.iso", "application/x-arj", "application/x-lzip", "application/x-lzip-compressed-tar",
    "application/x-lz4", "application/x-lz4-compressed-tar", "application/x-lzop", "application/x-tzo",
    "application/x-lzma", "application/x-bzip", "application/x-bzip2", "application/x-compress",
    "application/vnd.debian.binary-package", "application/x-rpm", "application/x-archive", "application/x-ms-wim",
    "application/vnd.squashfs", "application/x-apple-diskimage", "application/x-brotli", NULL};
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
  char *bn = g_path_get_basename(o->arc);
  gboolean raw = is_raw(bn);
  /* one compressed file: only a tar inside counts as an archive. With every
   * format on, plain text (a list of numbers, a log) was taken for an mtree
   * file list and came out as empty files. */
  if (raw) { archive_read_support_format_tar(a); archive_read_support_format_raw(a); }
  else archive_read_support_format_all(a);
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
    if (raw && archive_format(a) == ARCHIVE_FORMAT_RAW) { char *s = stem_of(bn); rel = safe_rel(s); g_free(s); }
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

/* ------------------------------------------------------------ .br and .lzo
 * libarchive opens neither by itself (it can only call an lzop program), so
 * Xplora decodes them with the system's own libbrotlidec and liblzo2, opened
 * with dlopen when such a file is extracted. A .tar.br or .tzo becomes a plain
 * tar next to the work folder first, which libarchive then extracts. */
enum { PRE_NONE, PRE_BR, PRE_LZO };

static int pre_kind(const char *path, gboolean *tar) {
  char *bn = g_path_get_basename(path), *low = g_ascii_strdown(bn, -1);
  int k = PRE_NONE;
  *tar = FALSE;
  if (g_str_has_suffix(low, ".tar.br")) { k = PRE_BR; *tar = TRUE; }
  else if (g_str_has_suffix(low, ".br")) k = PRE_BR;
  else if (g_str_has_suffix(low, ".tar.lzo") || g_str_has_suffix(low, ".tzo")) { k = PRE_LZO; *tar = TRUE; }
  else if (g_str_has_suffix(low, ".lzo")) k = PRE_LZO;
  g_free(bn); g_free(low);
  return k;
}

static void *lib_sym(const char *lib, const char *sym, void **handle) {
  if (!*handle) {
    if (xp_appdir) {
      char *p = g_build_filename(xp_appdir, "usr", "lib", lib, NULL);
      *handle = dlopen(p, RTLD_NOW | RTLD_LOCAL);
      g_free(p);
    }
    if (!*handle) *handle = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
  }
  return *handle ? dlsym(*handle, sym) : NULL;
}

static void pre_progress(One *o, FILE *in, guint64 total) {
  long at = ftell(in);
  if (o->prog && at > 0) xp_prog_set(o->prog, MIN((guint64)at, total), total, NULL);
}

static int br_decode(One *o, FILE *in, FILE *out, guint64 total) {
  static void *h;
  static GMutex m;
  g_mutex_lock(&m);
  void *(*create)(void *, void *, void *) = lib_sym("libbrotlidec.so.1", "BrotliDecoderCreateInstance", &h);
  int (*stream)(void *, size_t *, const guint8 **, size_t *, guint8 **, size_t *) =
    lib_sym("libbrotlidec.so.1", "BrotliDecoderDecompressStream", &h);
  void (*destroy)(void *) = lib_sym("libbrotlidec.so.1", "BrotliDecoderDestroyInstance", &h);
  g_mutex_unlock(&m);
  if (!create || !stream || !destroy) {
    g_free(o->err); o->err = g_strdup("Brotli files need libbrotlidec (package brotli or libbrotli1).");
    return XR_ERROR;
  }
  void *st = create(NULL, NULL, NULL);
  if (!st) return XR_ERROR;
  enum { IN = 1 << 16, OUT = 1 << 17 };
  guint8 *ib = g_malloc(IN), *ob = g_malloc(OUT);
  size_t avail_in = 0;
  const guint8 *next_in = ib;
  int res = XR_ERROR, r = 2;   /* 2: needs more input */
  for (;;) {
    if (g_cancellable_is_cancelled(o->cancel)) { res = XR_CANCEL; break; }
    if (r == 2) {
      if (feof(in)) break;   /* the stream ended too early */
      avail_in = fread(ib, 1, IN, in);
      next_in = ib;
      if (!avail_in && ferror(in)) break;
      pre_progress(o, in, total);
    }
    size_t avail_out = OUT;
    guint8 *next_out = ob;
    r = stream(st, &avail_in, &next_in, &avail_out, &next_out, NULL);
    if (next_out > ob && fwrite(ob, 1, next_out - ob, out) != (size_t)(next_out - ob)) {
      g_free(o->err); o->err = g_strdup(g_strerror(errno)); res = XR_ERROR; r = 0; break;
    }
    if (r == 1) { res = XR_OK; break; }   /* success */
    if (r == 0) break;                    /* error */
  }
  if (res == XR_ERROR && !o->err) o->err = g_strdup("This Brotli file is damaged or not complete.");
  destroy(st);
  g_free(ib); g_free(ob);
  return res;
}

/* lzop's own checksums, so a damaged .lzo says so instead of giving bad files */
static guint32 adler32(guint32 a, const guint8 *p, size_t n) {
  guint32 s1 = a & 0xffff, s2 = a >> 16;
  while (n) {
    size_t k = MIN(n, 5552);
    n -= k;
    while (k--) { s1 += *p++; s2 += s1; }
    s1 %= 65521; s2 %= 65521;
  }
  return (s2 << 16) | s1;
}

static guint32 crc32_le(guint32 c, const guint8 *p, size_t n) {
  static guint32 t[256];
  static gsize once;
  if (g_once_init_enter(&once)) {
    for (guint32 i = 0; i < 256; i++) {
      guint32 v = i;
      for (int k = 0; k < 8; k++) v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1;
      t[i] = v;
    }
    g_once_init_leave(&once, 1);
  }
  c = ~c;
  while (n--) c = t[(c ^ *p++) & 0xff] ^ (c >> 8);
  return ~c;
}

static gboolean rd_be(FILE *in, int bytes, guint32 *v) {
  guint8 b[4];
  if (fread(b, 1, bytes, in) != (size_t)bytes) return FALSE;
  *v = 0;
  for (int i = 0; i < bytes; i++) *v = (*v << 8) | b[i];
  return TRUE;
}

static int lzo_decode(One *o, FILE *in, FILE *out, guint64 total) {
  static void *h;
  static GMutex m;
  g_mutex_lock(&m);
  int (*dec)(const guint8 *, unsigned long, guint8 *, unsigned long *, void *) =
    lib_sym("liblzo2.so.2", "lzo1x_decompress_safe", &h);
  g_mutex_unlock(&m);
  if (!dec) { g_free(o->err); o->err = g_strdup("LZO files need liblzo2 (package lzo or liblzo2-2)."); return XR_ERROR; }
  static const guint8 magic[9] = {0x89, 'L', 'Z', 'O', 0, 0x0d, 0x0a, 0x1a, 0x0a};
  guint8 mg[9];
  guint32 version, v, flags, method, nlen;
  const char *bad = "This is not an lzop file, or it is damaged.";
  if (fread(mg, 1, 9, in) != 9 || memcmp(mg, magic, 9)) goto fail;
  if (!rd_be(in, 2, &version) || !rd_be(in, 2, &v)) goto fail;            /* version, library version */
  if (version >= 0x0940 && !rd_be(in, 2, &v)) goto fail;                  /* version needed */
  if (!rd_be(in, 1, &method)) goto fail;
  if (version >= 0x0940 && !rd_be(in, 1, &v)) goto fail;                  /* level */
  if (!rd_be(in, 4, &flags)) goto fail;
  if (flags & 0x800) { bad = "This lzop file uses a filter Xplora does not know."; goto fail; }
  if (!rd_be(in, 4, &v) || !rd_be(in, 4, &v)) goto fail;                   /* mode, mtime */
  if (version >= 0x0940 && !rd_be(in, 4, &v)) goto fail;                  /* mtime high */
  if (!rd_be(in, 1, &nlen) || fseek(in, nlen, SEEK_CUR) || !rd_be(in, 4, &v)) goto fail;   /* name, header checksum */
  if (flags & 0x40) { guint32 xl; if (!rd_be(in, 4, &xl) || fseek(in, xl, SEEK_CUR) || !rd_be(in, 4, &v)) goto fail; }
  if (method < 1 || method > 3) { bad = "This lzop file uses a method Xplora does not know."; goto fail; }
  guint8 *src = NULL, *dst = NULL;
  size_t cap_s = 0, cap_d = 0;
  int res = XR_OK;
  for (;;) {
    if (g_cancellable_is_cancelled(o->cancel)) { res = XR_CANCEL; break; }
    guint32 dlen, slen, dad = 0, dcrc = 0, x;
    if (!rd_be(in, 4, &dlen)) { res = XR_ERROR; break; }
    if (!dlen) break;   /* end */
    if (!rd_be(in, 4, &slen) || dlen > 64u << 20 || slen > dlen) { res = XR_ERROR; break; }
    if ((flags & 0x1) && !rd_be(in, 4, &dad)) { res = XR_ERROR; break; }
    if ((flags & 0x100) && !rd_be(in, 4, &dcrc)) { res = XR_ERROR; break; }
    if (slen < dlen) {
      if ((flags & 0x2) && !rd_be(in, 4, &x)) { res = XR_ERROR; break; }
      if ((flags & 0x200) && !rd_be(in, 4, &x)) { res = XR_ERROR; break; }
    }
    if (slen > cap_s) { src = g_realloc(src, slen); cap_s = slen; }
    if (dlen > cap_d) { dst = g_realloc(dst, dlen); cap_d = dlen; }
    if (fread(src, 1, slen, in) != slen) { res = XR_ERROR; break; }
    const guint8 *data = src;
    if (slen < dlen) {
      unsigned long got = dlen;
      if (dec(src, slen, dst, &got, NULL) != 0 || got != dlen) { res = XR_ERROR; break; }
      data = dst;
    }
    if ((flags & 0x1) && adler32(1, data, dlen) != dad) { res = XR_ERROR; break; }
    if ((flags & 0x100) && crc32_le(0, data, dlen) != dcrc) { res = XR_ERROR; break; }
    if (fwrite(data, 1, dlen, out) != dlen) { g_free(o->err); o->err = g_strdup(g_strerror(errno)); res = XR_ERROR; break; }
    pre_progress(o, in, total);
  }
  g_free(src); g_free(dst);
  if (res == XR_ERROR && !o->err) o->err = g_strdup(bad);
  return res;
fail:
  g_free(o->err); o->err = g_strdup(bad);
  return XR_ERROR;
}

static int pre_extract(One *o, int kind, gboolean tar) {
  char *bn = g_path_get_basename(o->arc), *stem = stem_of(bn);
  char *dst = tar ? g_strdup_printf("%s.tar", o->out) : g_build_filename(o->out, stem, NULL);
  struct stat st;
  guint64 total = stat(o->arc, &st) == 0 ? (guint64)st.st_size : 0;
  FILE *in = fopen(o->arc, "rb"), *out = in ? fopen(dst, "wb") : NULL;
  int r;
  if (!in || !out) { g_free(o->err); o->err = g_strdup(g_strerror(errno)); r = XR_ERROR; }
  else {
    if (o->prog) xp_prog_set(o->prog, 0, total, stem);
    r = kind == PRE_BR ? br_decode(o, in, out, total) : lzo_decode(o, in, out, total);
  }
  if (in) fclose(in);
  if (out && fclose(out) != 0 && r == XR_OK) { g_free(o->err); o->err = g_strdup(g_strerror(errno)); r = XR_ERROR; }
  if (r == XR_OK && tar) {
    One t = *o;
    t.arc = dst; t.err = NULL;
    r = la_extract(&t);
    if (r == XR_EXTERNAL) { g_free(t.err); t.err = g_strdup("The file inside is not a tar archive."); r = XR_ERROR; }
    if (t.err) { g_free(o->err); o->err = t.err; }
  }
  if (tar || r != XR_OK) unlink(dst);
  g_free(dst); g_free(bn); g_free(stem);
  return r;
}

static int extract_one(One *o) {
  gboolean tar;
  int pk = pre_kind(o->arc, &tar);
  if (pk) return pre_extract(o, pk, tar);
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
  {"rar", "RAR file", ".rar"}, {"tbz2", "TAR.BZ2 file", ".tar.bz2"}, {"tlz4", "TAR.LZ4 file (fastest)", ".tar.lz4"},
  {"tlz", "TAR.LZ file (lzip)", ".tar.lz"}, {"tlzma", "TAR.LZMA file", ".tar.lzma"},
  {"iso", "ISO disc image", ".iso"}, {"cpio", "CPIO file", ".cpio"}, {"wim", "WIM image", ".wim"},
  {"gz", "GZ file (this file alone)", ".gz"}, {"bz2", "BZ2 file (this file alone)", ".bz2"},
  {"xz", "XZ file (this file alone)", ".xz"}, {"zst", "ZST file (this file alone)", ".zst"},
  {"lz4", "LZ4 file (this file alone)", ".lz4"}, {"lz", "LZ file (this file alone)", ".lz"},
};
enum { F_ZIP, F_7Z, F_TGZ, F_TXZ, F_TZST, F_TAR, F_RAR, F_TBZ2, F_TLZ4, F_TLZ, F_TLZMA, F_ISO, F_CPIO, F_WIM,
       F_GZ, F_BZ2, F_XZ, F_ZST, F_LZ4, F_LZ, F_N };
#define F_SINGLE(f) ((f) >= F_GZ)
static const char *level_names[] = {"Store (no compression)", "Fastest", "Fast", "Normal", "Maximum", "Ultra", NULL};

/* the method inside a ZIP or 7z file; id is libarchive's name */
typedef struct { const char *id, *label, *seven; } Meth;
static const Meth zip_meths[] = {
  {"deflate", "Deflate (opens everywhere, Windows too)", "Deflate"}, {"bzip2", "BZip2", "BZip2"},
  {"lzma", "LZMA", "LZMA"}, {"xz", "XZ", NULL}, {"zstd", "Zstandard (fast, opens in 7-Zip 24+ and WinRAR 7+)", NULL},
};
static const Meth sz_meths[] = {
  {"lzma2", "LZMA2 (best, the 7-Zip default)", "LZMA2"}, {"lzma1", "LZMA", "LZMA"}, {"ppmd", "PPMd (good for text)", "PPMd"},
  {"bzip2", "BZip2", "BZip2"}, {"deflate", "Deflate", "Deflate"},
  {"zstd", "Zstandard (opens in Xplora and 7-Zip ZS, not in plain 7-Zip)", NULL},
};

static int fmt_index(const char *id) {
  for (int i = 0; i < F_N; i++) if (id && !strcmp(fmts[i].id, id)) return i;
  return F_ZIP;
}

/* whether the libarchive here can write this method (zstd, xz and bzip2 in ZIP
 * came with libarchive 3.8; older ones only know store and deflate) */
static gboolean la_can_method(int fmt, const char *id) {
  if (!la_load()) return FALSE;
  struct archive *a = archive_write_new();
  if (fmt == F_ZIP) archive_write_set_format_zip(a); else archive_write_set_format_7zip(a);
  char *o = g_strdup_printf("%s:compression=%s", fmt == F_ZIP ? "zip" : "7zip", id);
  gboolean ok = archive_write_set_options(a, o) == ARCHIVE_OK;
  g_free(o);
  archive_write_free(a);
  return ok;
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
  char *method;               /* ZIP or 7z method id, NULL: the default */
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
    else {
      char *m = g_strdup_printf("zip:compression=%s", c->method ? c->method : "deflate");
      if (archive_write_set_options(a, m) != ARCHIVE_OK) {
        c->err = g_strdup_printf("The libarchive on this computer cannot write %s inside ZIP files.", c->method);
        g_free(m); archive_write_free(a);
        return XR_ERROR;
      }
      g_free(m);
      o = g_strdup_printf("zip:compression-level=%d", L[lv]); opt(a, o);
      if (c->method && (!strcmp(c->method, "xz") || !strcmp(c->method, "zstd"))) opt(a, "zip:threads=0");
    }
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
    if (lv == 0) opt(a, "7zip:compression=store");
    else {
      char *m = g_strdup_printf("7zip:compression=%s", c->method ? c->method : "lzma2");
      if (archive_write_set_options(a, m) != ARCHIVE_OK) {
        c->err = g_strdup_printf("The libarchive on this computer cannot write %s inside 7z files.", c->method);
        g_free(m); archive_write_free(a);
        return XR_ERROR;
      }
      g_free(m);
      opt(a, "7zip:threads=0");
    }
    /* bzip2 knows 1 to 9 only */
    o = g_strdup_printf("7zip:compression-level=%d", c->method && !strcmp(c->method, "bzip2") ? MAX(1, L[lv]) : L[lv]); opt(a, o);
    break;
  }
  case F_ISO: {
    archive_write_set_format_iso9660(a);
    /* Rock Ridge keeps Linux names and permissions, Joliet long names for Windows */
    opt(a, "iso9660:rockridge");
    opt(a, "iso9660:joliet=long");
    opt(a, "iso9660:iso-level=3");   /* files over 4 GB */
    char *base = g_file_get_basename(c->out), *dot = strrchr(base, '.');
    if (dot && dot > base) *dot = 0;
    GString *vid = g_string_new(NULL);   /* volume names: A to Z, 0 to 9 and _ */
    for (const char *q = base; *q && vid->len < 32; q++)
      g_string_append_c(vid, g_ascii_isalnum(*q) ? g_ascii_toupper(*q) : '_');
    o = g_strdup_printf("iso9660:volume-id=%s", vid->len ? vid->str : "XPLORA");
    opt(a, o);
    g_string_free(vid, TRUE); g_free(base);
    break;
  }
  case F_CPIO:
    archive_write_set_format_cpio_newc(a);
    break;
  default: {
    /* tar with a filter, or one file with only the filter around it */
    if (F_SINGLE(c->fmt)) archive_write_set_format_raw(a);
    else archive_write_set_format_pax_restricted(a);
    int f = c->fmt;
    const char *key = NULL;
    const int *L = NULL;
    static const int Lgz[] = {1, 1, 3, 6, 8, 9}, Lxz[] = {0, 1, 3, 6, 8, 9}, Lzst[] = {1, 1, 3, 9, 15, 19},
                     Llz4[] = {1, 1, 2, 5, 8, 9};
    if (f == F_TGZ || f == F_GZ) { archive_write_add_filter_gzip(a); key = "gzip"; L = Lgz; }
    else if (f == F_TXZ || f == F_XZ) { archive_write_add_filter_xz(a); key = "xz"; L = Lxz; opt(a, "xz:threads=0"); }
    else if (f == F_TZST || f == F_ZST) { archive_write_add_filter_zstd(a); key = "zstd"; L = Lzst; opt(a, "zstd:threads=0"); }
    else if (f == F_TBZ2 || f == F_BZ2) { archive_write_add_filter_bzip2(a); key = "bzip2"; L = Lgz; }
    else if (f == F_TLZ4 || f == F_LZ4) { archive_write_add_filter_lz4(a); key = "lz4"; L = Llz4; }
    else if (f == F_TLZ || f == F_LZ) { archive_write_add_filter_lzip(a); key = "lzip"; L = Lxz; }
    else if (f == F_TLZMA) { archive_write_add_filter_lzma(a); key = "lzma"; L = Lxz; }
    if (key) { o = g_strdup_printf("%s:compression-level=%d", key, L[lv]); opt(a, o); }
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
  if (F_SINGLE(c->fmt) && (items->len != 1 || !S_ISREG(((Item *)items->pdata[0])->st.st_mode))) {
    char *up = g_ascii_strup(fmts[c->fmt].ext + 1, -1);
    c->err = g_strdup_printf("A %s file holds one file only. Pick a single file, or use TAR.%s for folders and several files.",
                             up, up);
    g_free(up);
    res = XR_ERROR;
  }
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

static const Meth *find_meth(int fmt, const char *id) {
  const Meth *m = fmt == F_ZIP ? zip_meths : sz_meths;
  int n = fmt == F_ZIP ? G_N_ELEMENTS(zip_meths) : G_N_ELEMENTS(sz_meths);
  for (int i = 0; i < n; i++) if (id && !strcmp(m[i].id, id)) return &m[i];
  return NULL;
}

static int tool_compress(Cp *c) {
  GCancellable *can = xp_prog_cancellable(c->prog);
  char *tool = NULL;
  gboolean wimlib = FALSE;
  if (c->fmt == F_RAR) tool = xp_archive_rar_path();
  else {
    if (c->fmt == F_WIM) {
      /* wimlib compresses (LZX, LZMS); 7-Zip only stores WIM images */
      const char *w[] = {"wimcapture", "wimlib-imagex", NULL};
      tool = find_tool(w);
      wimlib = tool != NULL;
    }
    if (!tool) { const char *s[] = {"7z", "7zz", "7za", NULL}; tool = find_tool(s); }
  }
  if (!tool) {
    c->err = g_strdup(c->fmt == F_RAR ? "RAR is not installed." :
                      c->fmt == F_WIM ? "WIM images need 7-Zip (package 7zip) or wimlib." :
                      "A password here needs 7-Zip (package 7zip).");
    return XR_ERROR;
  }
  const Meth *meth = (c->fmt == F_ZIP || c->fmt == F_7Z) && c->method ? find_meth(c->fmt, c->method) : NULL;
  if (meth && !meth->seven && c->level > 0) {
    c->err = g_strdup_printf("7-Zip cannot write %s inside %s files with a password. Pick another method.",
                             meth->label, c->fmt == F_ZIP ? "ZIP" : "7z");
    g_free(tool);
    return XR_ERROR;
  }
  GFile *par = g_file_get_parent(c->files->pdata[0]);
  char *cwd = g_file_get_path(par);
  char *outp = g_file_get_path(c->out);
  int lv = CLAMP(c->level, 0, 5);
  GPtrArray *av = g_ptr_array_new_with_free_func(g_free);
  g_ptr_array_add(av, g_strdup(tool));
  gboolean pw = c->password && *c->password;
  char *wimdir = NULL;
  if (wimlib) {
    /* wimcapture takes one folder: several items go in through a folder of links */
    if (g_str_has_suffix(tool, "wimlib-imagex")) g_ptr_array_add(av, g_strdup("capture"));
    if (c->files->len == 1 && g_file_query_file_type(c->files->pdata[0], 0, NULL) == G_FILE_TYPE_DIRECTORY)
      g_ptr_array_add(av, g_file_get_path(c->files->pdata[0]));
    else {
      wimdir = g_dir_make_tmp("xplora-wim-XXXXXX", NULL);
      for (guint i = 0; wimdir && i < c->files->len; i++) {
        char *src = g_file_get_path(c->files->pdata[i]), *bn = g_file_get_basename(c->files->pdata[i]);
        char *l = g_build_filename(wimdir, bn, NULL);
        if (src && symlink(src, l) != 0) g_warning("wim: %s", g_strerror(errno));
        g_free(src); g_free(bn); g_free(l);
      }
      g_ptr_array_add(av, g_strdup(wimdir ? wimdir : "."));
    }
    g_ptr_array_add(av, g_strdup(outp));
    static const char *W[] = {"none", "XPRESS", "XPRESS", "LZX", "LZX", "LZMS"};
    g_ptr_array_add(av, g_strdup_printf("--compress=%s", W[lv]));
    if (lv == 5) g_ptr_array_add(av, g_strdup("--solid"));
    if (wimdir) g_ptr_array_add(av, g_strdup("--dereference"));
    g_ptr_array_add(av, NULL);
  } else if (c->fmt == F_RAR) {
    g_ptr_array_add(av, g_strdup("a"));
    g_ptr_array_add(av, g_strdup_printf("-m%d", lv));
    g_ptr_array_add(av, g_strdup("-r"));
    g_ptr_array_add(av, g_strdup("-y"));
    g_ptr_array_add(av, g_strdup("-idp"));
    if (pw) g_ptr_array_add(av, g_strdup_printf(c->enc_names ? "-hp%s" : "-p%s", c->password));
  } else {
    static const int L[] = {0, 1, 3, 5, 7, 9};
    g_ptr_array_add(av, g_strdup("a"));
    g_ptr_array_add(av, g_strdup(c->fmt == F_ZIP ? "-tzip" : c->fmt == F_WIM ? "-twim" : "-t7z"));
    if (c->fmt != F_WIM) g_ptr_array_add(av, g_strdup_printf("-mx=%d", L[lv]));
    if (meth && lv > 0) g_ptr_array_add(av, g_strdup_printf(c->fmt == F_ZIP ? "-mm=%s" : "-m0=%s", meth->seven));
    g_ptr_array_add(av, g_strdup("-y"));
    g_ptr_array_add(av, g_strdup("-bsp0"));
    g_ptr_array_add(av, g_strdup("-bso0"));
    if (pw) {
      g_ptr_array_add(av, g_strdup_printf("-p%s", c->password));
      if (c->fmt == F_ZIP) g_ptr_array_add(av, g_strdup(c->zipcrypto ? "-mem=ZipCrypto" : "-mem=AES256"));
      else if (c->enc_names) g_ptr_array_add(av, g_strdup("-mhe=on"));
    }
  }
  if (!wimlib) {
    g_ptr_array_add(av, g_strdup("--"));
    g_ptr_array_add(av, g_strdup(outp));
    for (guint i = 0; i < c->files->len; i++) g_ptr_array_add(av, g_file_get_basename(c->files->pdata[i]));
    g_ptr_array_add(av, NULL);
  }
  char *out = NULL, *bn = g_file_get_basename(c->out);
  int rc = run_tool((const char *const *)av->pdata, cwd, total_size(c->files), bn, c->prog, can, &out);
  int res;
  if (rc < 0) res = XR_CANCEL;
  else if (rc == 0 || (c->fmt != F_RAR && !wimlib && rc == 1)) res = XR_OK;
  else { c->err = last_line(out); res = XR_ERROR; }
  if (res != XR_OK) unlink(outp);
  if (wimdir) { rm_rf(wimdir); g_free(wimdir); }
  g_ptr_array_free(av, TRUE);
  g_free(out); g_free(bn); g_free(outp); g_free(cwd); g_free(tool);
  g_object_unref(par);
  return res;
}

static void cp_thread(GTask *task, gpointer so, gpointer d, GCancellable *cc) {
  Cp *c = d;
  gboolean pw = c->password && *c->password;
  if (c->fmt == F_RAR || c->fmt == F_WIM || (c->fmt == F_7Z && pw)) c->code = tool_compress(c);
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
  g_free(c->err); g_free(c->method);
  g_free(c);
}

/* one file compressed alone keeps its whole name, like gzip: notes.txt.gz */
static char *default_name_for(GList *files, int fmt) {
  if (F_SINGLE(fmt)) return g_file_get_basename(files->data);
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
#define default_name(files) default_name_for(files, -1)

static void start_compress(XpWindow *w, GList *files, GFile *dest, int fmt, int level, const char *method, const char *name,
                           const char *password, gboolean enc_names, gboolean zipcrypto) {
  Cp *c = g_new0(Cp, 1);
  c->w = w; c->fmt = fmt; c->level = level;
  c->method = (fmt == F_ZIP || fmt == F_7Z) && method && *method ? g_strdup(method) : NULL;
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
  start_compress(w, p->files, p->dest, p->fmt, p->level, NULL, p->name, p->password, p->enc_names, p->zipcrypto);
}

static void compress_or_get_rar(XpWindow *w, GList *files, GFile *dest, int fmt, int level, const char *method,
                                const char *name, const char *pw, gboolean enc_names, gboolean zipcrypto) {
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
  start_compress(w, files, dest, fmt, level, method, name, pw, enc_names, zipcrypto);
}

void xp_archive_compress(XpWindow *w, GList *files, GFile *dest, const char *fmt_id) {
  if (!files || !dest) return;
  int fmt = fmt_index(fmt_id ? fmt_id : xp_set->archive_fmt);
  if (F_SINGLE(fmt) && (files->next || g_file_query_file_type(files->data, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) != G_FILE_TYPE_REGULAR)) {
    /* "last used" was a one file format: folders get the tar with the same compression */
    static const int as_tar[] = {F_TGZ, F_TBZ2, F_TXZ, F_TZST, F_TLZ4, F_TLZ};
    fmt = as_tar[fmt - F_GZ];
  }
  char *name = default_name_for(files, fmt);
  /* a format from the menu gets the usual method, "last used" the one picked last */
  const char *meth = fmt_id ? NULL : fmt == F_ZIP ? xp_set->archive_zip_method : fmt == F_7Z ? xp_set->archive_7z_method : NULL;
  compress_or_get_rar(w, files, dest, fmt, fmt_id ? 3 : xp_set->archive_level, meth, name, NULL, FALSE, FALSE);
  g_free(name);
}

/* --- "Additional options" */
typedef struct {
  XpWindow *w; GList *files; GFile *dest;
  GtkWidget *dlg, *name, *ext, *fmt, *level, *pw1, *pw2, *show, *encn, *zipm, *zipm_row, *warn, *pwbox, *ok;
  GtkWidget *meth_l, *zmeth, *smeth;
  gboolean one_file;          /* the selection is a single regular file */
  char *auto_name, *auto_single;   /* names Xplora proposed: archive, one file alone */
  int zmap[G_N_ELEMENTS(zip_meths)], smap[G_N_ELEMENTS(sz_meths)];   /* dropdown row -> method */
} Opts;

static void opts_free(Opts *o) {
  g_list_free_full(o->files, g_object_unref); g_object_unref(o->dest);
  g_free(o->auto_name); g_free(o->auto_single); g_free(o);
}

static const char *opts_method(Opts *o, guint f) {
  if (f == F_ZIP) { guint k = gtk_drop_down_get_selected(GTK_DROP_DOWN(o->zmeth)); return k < G_N_ELEMENTS(zip_meths) ? zip_meths[o->zmap[k]].id : NULL; }
  if (f == F_7Z) { guint k = gtk_drop_down_get_selected(GTK_DROP_DOWN(o->smeth)); return k < G_N_ELEMENTS(sz_meths) ? sz_meths[o->smap[k]].id : NULL; }
  return NULL;
}

static void opts_sync(GtkWidget *x, GParamSpec *ps, Opts *o) {
  guint f = gtk_drop_down_get_selected(GTK_DROP_DOWN(o->fmt));
  if (f >= F_N) f = F_ZIP;
  gtk_label_set_text(GTK_LABEL(o->ext), fmts[f].ext);
  /* the proposed name follows the format, a typed one stays */
  const char *cur = gtk_editable_get_text(GTK_EDITABLE(o->name));
  const char *want = F_SINGLE(f) && o->one_file ? o->auto_single : o->auto_name;
  if (strcmp(cur, want) && (!strcmp(cur, o->auto_name) || !strcmp(cur, o->auto_single)))
    gtk_editable_set_text(GTK_EDITABLE(o->name), want);
  gboolean can_pw = f == F_ZIP || f == F_7Z || f == F_RAR;
  gtk_widget_set_sensitive(o->pwbox, can_pw);
  gtk_widget_set_visible(o->zipm_row, f == F_ZIP);
  gtk_widget_set_visible(o->encn, f == F_7Z || f == F_RAR);
  gtk_widget_set_visible(o->meth_l, f == F_ZIP || f == F_7Z);
  gtk_widget_set_visible(o->zmeth, f == F_ZIP);
  gtk_widget_set_visible(o->smeth, f == F_7Z);
  gboolean vis = gtk_check_button_get_active(GTK_CHECK_BUTTON(o->show));
  gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(o->pw1), vis);
  GtkWidget *t1 = gtk_widget_get_first_child(o->pw1);
  if (GTK_IS_TEXT(t1)) gtk_text_set_visibility(GTK_TEXT(t1), vis);
  gtk_widget_set_visible(o->pw2, !vis);
  const char *a = gtk_editable_get_text(GTK_EDITABLE(o->pw1)), *b = gtk_editable_get_text(GTK_EDITABLE(o->pw2));
  gboolean mismatch = can_pw && *a && !vis && strcmp(a, b);
  gboolean blocked = F_SINGLE(f) && !o->one_file;
  const char *msg = NULL;
  const char *m = opts_method(o, f);
  const Meth *mm = m ? find_meth(f, m) : NULL;
  if (mismatch) msg = "The passwords do not match.";
  else if (blocked) msg = "This format holds one file only. Pick a single file, or a TAR format for folders.";
  else if (f == F_RAR) {
    char *r = xp_archive_rar_path();
    if (!r) msg = "RAR for Linux is not installed yet. Xplora will offer to download it from rarlab.com.";
    g_free(r);
  } else if (f == F_7Z && *a) {
    const char *s[] = {"7z", "7zz", "7za", NULL};
    char *t = find_tool(s);
    if (!t) msg = "A password on 7z files needs 7-Zip (package 7zip).";
    else if (mm && !mm->seven) { msg = "With a password 7-Zip makes the file, and it cannot write this method."; blocked = TRUE; }
    g_free(t);
  } else if (f == F_WIM) {
    const char *w[] = {"wimcapture", "wimlib-imagex", NULL};
    char *t = find_tool(w);
    if (!t) msg = "Without wimlib (package wimlib), 7-Zip makes the WIM image and does not compress it.";
    g_free(t);
  } else if (f == F_ISO) msg = "ISO images do not compress. Linux and Windows open them as discs.";
  gtk_label_set_text(GTK_LABEL(o->warn), msg ? msg : "");
  gtk_widget_set_visible(o->warn, msg != NULL);
  gtk_widget_set_sensitive(o->level, f != F_TAR && f != F_ISO && f != F_CPIO);
  gtk_widget_set_sensitive(o->ok, !mismatch && !blocked && *gtk_editable_get_text(GTK_EDITABLE(o->name)));
}

static void opts_ok(GtkWidget *b, Opts *o) {
  guint f = gtk_drop_down_get_selected(GTK_DROP_DOWN(o->fmt));
  guint lv = gtk_drop_down_get_selected(GTK_DROP_DOWN(o->level));
  if (f >= F_N) f = F_ZIP;
  if (lv > 5) lv = 3;
  g_free(xp_set->archive_fmt);
  xp_set->archive_fmt = g_strdup(fmts[f].id);
  xp_set->archive_level = lv;
  const char *m = opts_method(o, f);
  if (f == F_ZIP && m) { g_free(xp_set->archive_zip_method); xp_set->archive_zip_method = g_strdup(m); }
  if (f == F_7Z && m) { g_free(xp_set->archive_7z_method); xp_set->archive_7z_method = g_strdup(m); }
  xp_settings_save();
  gboolean can_pw = f == F_ZIP || f == F_7Z || f == F_RAR;
  const char *pw = can_pw ? gtk_editable_get_text(GTK_EDITABLE(o->pw1)) : NULL;
  char *name = g_strdup(gtk_editable_get_text(GTK_EDITABLE(o->name)));
  g_strdelimit(name, "/", '_');
  compress_or_get_rar(o->w, o->files, o->dest, f, lv, m, name, pw, gtk_check_button_get_active(GTK_CHECK_BUTTON(o->encn)),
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
  o->one_file = !files->next && g_file_query_file_type(files->data, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) == G_FILE_TYPE_REGULAR;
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
  o->auto_name = default_name(files);
  o->auto_single = g_file_get_basename(files->data);
  gtk_editable_set_text(GTK_EDITABLE(o->name), o->auto_name);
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
  /* the methods this computer's libarchive can write */
  o->meth_l = grid_label("_Method");
  gtk_grid_attach(GTK_GRID(g), o->meth_l, 0, r, 1, 1);
  const char *zl[G_N_ELEMENTS(zip_meths) + 1], *sl[G_N_ELEMENTS(sz_meths) + 1];
  int nz = 0, ns = 0, zsel = 0, ssel = 0;
  for (guint i = 0; i < G_N_ELEMENTS(zip_meths); i++)
    if (i == 0 || la_can_method(F_ZIP, zip_meths[i].id)) {
      if (xp_set->archive_zip_method && !strcmp(zip_meths[i].id, xp_set->archive_zip_method)) zsel = nz;
      o->zmap[nz] = i; zl[nz++] = zip_meths[i].label;
    }
  for (guint i = 0; i < G_N_ELEMENTS(sz_meths); i++)
    if (i == 0 || la_can_method(F_7Z, sz_meths[i].id)) {
      if (xp_set->archive_7z_method && !strcmp(sz_meths[i].id, xp_set->archive_7z_method)) ssel = ns;
      o->smap[ns] = i; sl[ns++] = sz_meths[i].label;
    }
  zl[nz] = NULL; sl[ns] = NULL;
  GtkWidget *mb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  o->zmeth = gtk_drop_down_new_from_strings(zl);
  o->smeth = gtk_drop_down_new_from_strings(sl);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(o->zmeth), zsel);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(o->smeth), ssel);
  gtk_widget_set_hexpand(o->zmeth, TRUE);
  gtk_widget_set_hexpand(o->smeth, TRUE);
  gtk_box_append(GTK_BOX(mb), o->zmeth);
  gtk_box_append(GTK_BOX(mb), o->smeth);
  gtk_label_set_mnemonic_widget(GTK_LABEL(o->meth_l), o->zmeth);
  gtk_grid_attach(GTK_GRID(g), mb, 1, r++, 1, 1);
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
  g_signal_connect(o->zmeth, "notify::selected", G_CALLBACK(opts_sync), o);
  g_signal_connect(o->smeth, "notify::selected", G_CALLBACK(opts_sync), o);
  g_signal_connect(o->show, "notify::active", G_CALLBACK(opts_sync), o);
  g_signal_connect(o->pw1, "notify::text", G_CALLBACK(opts_sync), o);
  g_signal_connect(o->pw2, "notify::text", G_CALLBACK(opts_sync), o);
  g_signal_connect(o->name, "notify::text", G_CALLBACK(opts_sync), o);
  opts_sync(NULL, NULL, o);
  gtk_window_present(GTK_WINDOW(o->dlg));
  gtk_widget_grab_focus(o->name);
}
