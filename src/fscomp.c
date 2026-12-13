/* How much space files really take when the file system compresses them.
 *
 * btrfs (zstd, lzo, zlib): the kernel reports the uncompressed size in st_blocks,
 * like du shows, and gives the compressed size only to root. The small
 * xplora-fscomp program (fscomp-helper.c) reads it through pkexec with the
 * user's own file rights; the polkit rule shipped with the packages lets the
 * person at the PC run it without a password. Without that rule (home
 * install) Xplora asks first, since polkit will want a password. The AppImage
 * has no helper: root cannot read its FUSE mount.
 *
 * ZFS, bcachefs and NTFS already count compression in st_blocks, so "Size on
 * disk" is right there; Xplora only names the method. F2FS keeps compressed
 * space reserved unless it is released, and tells per file how much
 * compression saved (F2FS_IOC_GET_COMPRESS_BLOCKS, no root needed). */
#define _GNU_SOURCE
#include "xplora.h"
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <sys/xattr.h>
#include <linux/fs.h>

#define MAGIC_BTRFS 0x9123683EUL
#define MAGIC_ZFS 0x2FC12FC1UL
#define MAGIC_F2FS 0xF2F52010UL
#define MAGIC_BCACHEFS 0xCA451A4EUL
#define MAGIC_NTFS3 0x5346544EUL
#define MAGIC_FUSE 0x65735546UL
#define F2FS_IOC_GET_COMPRESS_BLOCKS _IOR(0xf5, 17, __u64)

int xp_fscomp_kind(const char *path) {
  struct statfs sf;
  if (!path || statfs(path, &sf) != 0) return XP_FSC_NONE;
  switch ((unsigned long)sf.f_type) {
  case MAGIC_BTRFS: return XP_FSC_BTRFS;
  case MAGIC_ZFS: return XP_FSC_ZFS;
  case MAGIC_F2FS: return XP_FSC_F2FS;
  case MAGIC_BCACHEFS: return XP_FSC_BCACHEFS;
  case MAGIC_NTFS3: return XP_FSC_NTFS;
  case MAGIC_FUSE: {
    /* ntfs-3g mounted as fuse.ntfs-3g (plain fuseblk does not say what is inside) */
    int k = XP_FSC_NONE;
    char *type = NULL;
    if (xp_fscomp_mount_of(path, NULL, &type, NULL) && type && strstr(type, "ntfs")) k = XP_FSC_NTFS;
    g_free(type);
    return k;
  }
  }
  return XP_FSC_NONE;
}

static const char *kind_name[] = {"", "btrfs", "ZFS", "F2FS", "bcachefs", "NTFS"};
const char *xp_fscomp_kind_name(int k) { return k > 0 && k < (int)G_N_ELEMENTS(kind_name) ? kind_name[k] : ""; }

/* the mount holding path, from /proc/self/mountinfo: source, type, super options */
gboolean xp_fscomp_mount_of(const char *path, char **source, char **type, char **opts) {
  char *real = realpath(path, NULL), *txt = NULL;
  if (!real || !g_file_get_contents("/proc/self/mountinfo", &txt, NULL, NULL)) { free(real); return FALSE; }
  size_t best = 0;
  gboolean found = FALSE;
  for (char *line = strtok(txt, "\n"); line; line = strtok(NULL, "\n")) {
    char **f = g_strsplit(line, " ", -1);
    guint n = g_strv_length(f), dash = 0;
    for (guint i = 6; i < n; i++) if (!strcmp(f[i], "-")) { dash = i; break; }
    if (n > 4 && dash && dash + 3 < n) {
      /* mount points escape spaces as \040 */
      GString *mp = g_string_new(NULL);
      for (const char *q = f[4]; *q; q++) {
        if (q[0] == '\\' && g_ascii_isdigit(q[1]) && g_ascii_isdigit(q[2]) && g_ascii_isdigit(q[3])) {
          g_string_append_c(mp, (char)((q[1] - '0') * 64 + (q[2] - '0') * 8 + (q[3] - '0'))); q += 3;
        } else g_string_append_c(mp, *q);
      }
      size_t l = mp->len;
      gboolean under = !strcmp(mp->str, "/") || (!strncmp(real, mp->str, l) && (real[l] == '/' || !real[l]));
      if (under && l >= best) {
        best = l; found = TRUE;
        if (source) { g_free(*source); *source = g_strdup(f[dash + 2]); }
        if (type) { g_free(*type); *type = g_strdup(f[dash + 1]); }
        if (opts) { g_free(*opts); *opts = g_strdup(f[dash + 3]); }
      }
      g_string_free(mp, TRUE);
    }
    g_strfreev(f);
  }
  g_free(txt); free(real);
  return found;
}

static char *opt_value(const char *opts, const char *key) {
  if (!opts) return NULL;
  char **v = g_strsplit(opts, ",", -1);
  char *r = NULL;
  size_t kl = strlen(key);
  for (int i = 0; v[i] && !r; i++) if (!strncmp(v[i], key, kl) && v[i][kl] == '=') r = g_strdup(v[i] + kl + 1);
  g_strfreev(v);
  return r;
}

/* "zstd:3" -> "zstd level 3" */
static char *nice_method(const char *m, gboolean forced) {
  if (!m || !*m || !strcmp(m, "no") || !strcmp(m, "none")) return NULL;
  const char *c = strchr(m, ':');
  char *base = c ? g_strndup(m, c - m) : g_strdup(m);
  char *r = c ? g_strdup_printf("%s level %s%s", base, c + 1, forced ? ", forced" : "")
              : g_strdup_printf("%s%s", base, forced ? ", forced" : "");
  g_free(base);
  return r;
}

/* the method the file system uses for new data here, as the user can read it */
char *xp_fscomp_method(const char *path, int kind) {
  char *src = NULL, *type = NULL, *opts = NULL, *r = NULL;
  xp_fscomp_mount_of(path, &src, &type, &opts);
  if (kind == XP_FSC_BTRFS) {
    char prop[64];
    ssize_t n = getxattr(path, "btrfs.compression", prop, sizeof prop - 1);   /* chattr/btrfs property per folder */
    if (n > 0) { prop[n] = 0; r = nice_method(prop, FALSE); }
    if (!r) { char *v = opt_value(opts, "compress-force"); if (v) r = nice_method(v, TRUE); g_free(v); }
    if (!r) { char *v = opt_value(opts, "compress"); if (v) r = nice_method(v, FALSE); g_free(v); }
  } else if (kind == XP_FSC_ZFS && src) {
    char *zfs = g_find_program_in_path("zfs");
    if (zfs) {
      const char *argv[] = {zfs, "get", "-H", "-o", "value", "compression,compressratio", src, NULL};
      char *out = NULL;
      if (g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &out, NULL, NULL, NULL) && out) {
        char **l = g_strsplit(g_strstrip(out), "\n", 2);
        if (l[0] && strcmp(l[0], "off")) r = l[1] ? g_strdup_printf("%s (ZFS says %s for %s)", l[0], g_strstrip(l[1]), src)
                                                  : g_strdup(l[0]);
        g_strfreev(l);
      }
      g_free(out); g_free(zfs);
    }
  } else if (kind == XP_FSC_F2FS) {
    char *v = opt_value(opts, "compress_algorithm");
    r = v ? nice_method(v, FALSE) : NULL;
    g_free(v);
  } else if (kind == XP_FSC_BCACHEFS) {
    char *v = opt_value(opts, "compression"), *b = opt_value(opts, "background_compression");
    if (v || b) r = b ? g_strdup_printf("%s%s%s in the background", v ? v : "", v ? ", " : "", b) : g_strdup(v);
    g_free(v); g_free(b);
  } else if (kind == XP_FSC_NTFS) {
    r = g_strdup("NTFS compression on files marked compressed");
  }
  g_free(src); g_free(type); g_free(opts);
  return r;
}

/* ------------------------------------------------------------ the btrfs helper */
static const char *helper_policy = "/usr/share/polkit-1/actions/io.github.kxinha.Xplora.policy";

char *xp_fscomp_helper_path(void) {
  const char *e = g_getenv("XPLORA_FSCOMP_HELPER");
  if (e && *e) return g_strdup(e);
  /* not from inside an AppImage: root cannot open the user's FUSE mount, and a
   * program the user can swap is not one to run as root */
  char *p = g_build_filename(XP_LIBEXECDIR, "xplora-fscomp", NULL);
  if (g_file_test(p, G_FILE_TEST_IS_EXECUTABLE)) return p;
  g_free(p);
  return NULL;
}

/* runs without asking: Xplora runs as root, or the polkit rule for the
 * installed helper is there (allow_active=yes) */
gboolean xp_fscomp_helper_auto(void) {
  const char *r = g_getenv("XPLORA_FSCOMP_RUNNER");
  char *h = xp_fscomp_helper_path();
  gboolean ok = h && (geteuid() == 0 || r != NULL ||
                      (!strcmp(h, XP_LIBEXECDIR "/xplora-fscomp") && g_file_test(helper_policy, G_FILE_TEST_EXISTS)));
  g_free(h);
  return ok;
}

/* argv for the helper: pkexec helper args..., or the helper alone as root.
 * XPLORA_FSCOMP_RUNNER replaces pkexec for tests ("sudo -n", or "" for none). */
GPtrArray *xp_fscomp_argv(void) {
  char *h = xp_fscomp_helper_path();
  if (!h) return NULL;
  GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
  const char *r = g_getenv("XPLORA_FSCOMP_RUNNER");
  if (r) { char **v = g_strsplit(r, " ", -1); for (int i = 0; v[i]; i++) if (*v[i]) g_ptr_array_add(a, g_strdup(v[i])); g_strfreev(v); }
  else if (geteuid() != 0) {
    char *pk = g_find_program_in_path("pkexec");
    if (!pk) { g_ptr_array_unref(a); g_free(h); return NULL; }
    g_ptr_array_add(a, pk);
  }
  g_ptr_array_add(a, h);
  return a;
}

/* ------------------------------------------------------------ measuring */
static void add_algo(XpFsComp *c, const char *name, guint64 disk, guint64 uncomp, guint64 refd) {
  c->disk += disk;
  c->uncomp += uncomp;
  if (strcmp(name, "none")) {
    c->comp_disk += disk; c->comp_uncomp += uncomp;
    if (c->algos->len) g_string_append(c->algos, ", ");
    g_string_append(c->algos, name);
  }
  (void)refd;
}

static void btrfs_measure(XpFsComp *c, GPtrArray *paths, gboolean allow_prompt, GCancellable *can) {
  GPtrArray *av = xp_fscomp_argv();
  if (!av) { c->err = g_strdup(xp_appdir ? "The real size needs the Xplora package (pacman, deb, rpm), the AppImage cannot read it."
                                         : "The xplora-fscomp helper is not installed."); return; }
  if (!allow_prompt && !xp_fscomp_helper_auto()) { c->need_ask = TRUE; g_ptr_array_unref(av); return; }
  g_ptr_array_add(av, g_strdup("sum"));
  for (guint i = 0; i < paths->len; i++) g_ptr_array_add(av, g_strdup(paths->pdata[i]));
  g_ptr_array_add(av, NULL);
  GError *e = NULL;
  GSubprocess *sp = g_subprocess_newv((const char *const *)av->pdata, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE, &e);
  g_ptr_array_unref(av);
  if (!sp) { c->err = g_strdup(e->message); g_error_free(e); return; }
  char *out = NULL, *err = NULL;
  gboolean ok = g_subprocess_communicate_utf8(sp, NULL, can, &out, &err, &e);
  if (!ok) { c->err = g_strdup(e ? e->message : "canceled"); g_clear_error(&e); g_subprocess_force_exit(sp); }
  else if (!g_subprocess_get_if_exited(sp) || g_subprocess_get_exit_status(sp) != 0 || !out || !strstr(out, "\nok")) {
    int st = g_subprocess_get_if_exited(sp) ? g_subprocess_get_exit_status(sp) : -1;
    /* pkexec: 126 = not allowed or dialog closed, 127 = no agent to ask */
    c->err = st == 126 || st == 127 ? g_strdup("Not allowed (the administrator password was not given).")
                                    : g_strdup(err && *err ? g_strstrip(err) : "the helper failed");
  } else {
    char **lines = g_strsplit(out, "\n", -1);
    for (int i = 0; lines[i]; i++) {
      char name[16];
      unsigned long long a, b, d;
      if (sscanf(lines[i], "algo %15s %llu %llu %llu", name, &a, &b, &d) == 4) add_algo(c, name, a, b, d);
      else if (sscanf(lines[i], "files %llu %llu", &a, &b) == 2) { c->files = a; c->comp_files = b; }
      else if (sscanf(lines[i], "denied %llu", &a) == 1) c->denied = a;
    }
    g_strfreev(lines);
    c->exact = TRUE;
  }
  g_free(out); g_free(err);
  g_object_unref(sp);
}


/* ------------------------------------------------------------ SFTP servers
 * A folder opened over SFTP is a gvfs FUSE path (or an sftp:// uri) here, so
 * the local kernel knows nothing about the server's drive. Xplora asks the
 * server itself over ssh with the user's keys (BatchMode, never a password
 * prompt), runs `stat -f` there and, on btrfs, the server's xplora-fscomp or
 * compsize: directly when the SSH user is root, through `sudo -n` only when the
 * person clicks "Show the real size on disk". */
typedef struct { char *host, *user, *port, *path; } Remote;

static void remote_clear(Remote *r) { g_free(r->host); g_free(r->user); g_free(r->port); g_free(r->path); memset(r, 0, sizeof *r); }

static gboolean remote_parse(const char *p, Remote *r) {
  memset(r, 0, sizeof *r);
  if (!p) return FALSE;
  if (g_str_has_prefix(p, "sftp://") || g_str_has_prefix(p, "ssh://")) {
    GUri *u = g_uri_parse(p, G_URI_FLAGS_NONE, NULL);
    if (!u || !g_uri_get_host(u)) { if (u) g_uri_unref(u); return FALSE; }
    r->host = g_strdup(g_uri_get_host(u));
    if (g_uri_get_user(u)) r->user = g_strdup(g_uri_get_user(u));
    if (g_uri_get_port(u) > 0) r->port = g_strdup_printf("%d", g_uri_get_port(u));
    r->path = g_strdup(*g_uri_get_path(u) ? g_uri_get_path(u) : "/");
    g_uri_unref(u);
    return TRUE;
  }
  /* <runtime>/gvfs/sftp:host=H,user=U,port=P/rest */
  const char *g = strstr(p, "/gvfs/sftp:");
  if (!g) return FALSE;
  const char *spec = g + 11, *slash = strchr(spec, '/');
  char *sp = slash ? g_strndup(spec, slash - spec) : g_strdup(spec);
  char **kv = g_strsplit(sp, ",", -1);
  for (int i = 0; kv[i]; i++) {
    char *eq = strchr(kv[i], '=');
    if (!eq) continue;
    *eq = 0;
    char *v = g_uri_unescape_string(eq + 1, NULL);
    if (!v) v = g_strdup(eq + 1);
    if (!strcmp(kv[i], "host")) { g_free(r->host); r->host = v; }
    else if (!strcmp(kv[i], "user")) { g_free(r->user); r->user = v; }
    else if (!strcmp(kv[i], "port")) { g_free(r->port); r->port = v; }
    else g_free(v);
  }
  g_strfreev(kv); g_free(sp);
  r->path = g_strdup(slash ? slash : "/");
  if (!r->host) { remote_clear(r); return FALSE; }
  return TRUE;
}

gboolean xp_fscomp_is_remote(const char *p) {
  Remote r;
  if (!remote_parse(p, &r)) return FALSE;
  remote_clear(&r);
  return TRUE;
}

/* runs on the server with sh; $1 is "auto" or "sudo", then the paths.
 * No backslashes or double quotes inside: it travels through the remote shell. */
static const char remote_script[] =
  "m=$1; hs=$2; shift 2; "
  "t=$(stat -f -c %T -- \"$1\" 2>/dev/null); echo \"fstype $t\"; "
  "[ \"$t\" = btrfs ] || exit 0; "
  "o=$(findmnt -n -o OPTIONS -T \"$1\" 2>/dev/null); [ -n \"$o\" ] && echo \"opts $o\"; "
  "h=; for c in $hs; do "
  "[ -x $c ] && h=$c && break; done; "
  "cs=$(command -v compsize 2>/dev/null); "
  "if [ $(id -u) = 0 ]; then "
  "if [ -n \"$h\" ]; then echo via helper; exec $h sum \"$@\"; fi; "
  "if [ -n \"$cs\" ]; then echo via compsize; exec $cs -b \"$@\"; fi; "
  "echo noprog; exit 0; fi; "
  "[ $m = sudo ] || { echo needroot; exit 0; }; "
  "if [ -n \"$h\" ] && sudo -n $h sum \"$@\" 2>/dev/null </dev/null >/tmp/.xpfsc.$$; then echo via helper; cat /tmp/.xpfsc.$$; rm -f /tmp/.xpfsc.$$; exit 0; fi; "
  "rm -f /tmp/.xpfsc.$$; "
  "if [ -n \"$cs\" ] && sudo -n $cs -b \"$@\" 2>/dev/null </dev/null >/tmp/.xpfsc.$$; then echo via compsize; cat /tmp/.xpfsc.$$; rm -f /tmp/.xpfsc.$$; exit 0; fi; "
  "rm -f /tmp/.xpfsc.$$; "
  "if [ -z \"$h$cs\" ]; then echo noprog; else echo nosudo; fi";

/* helper lines (algo/files/denied/ok) or compsize -b's table */
static void parse_sum(XpFsComp *c, char **lines, gboolean compsize) {
  for (int i = 0; lines[i]; i++) {
    char name[16];
    unsigned long long a, b, d;
    if (!compsize) {
      if (sscanf(lines[i], "algo %15s %llu %llu %llu", name, &a, &b, &d) == 4) add_algo(c, name, a, b, d);
      else if (sscanf(lines[i], "files %llu %llu", &a, &b) == 2) { c->files = a; c->comp_files = b; }
      else if (sscanf(lines[i], "denied %llu", &a) == 1) c->denied = a;
    } else {
      int pct;
      if (sscanf(lines[i], "Processed %llu file", &a) == 1) c->files = a;
      else if (sscanf(lines[i], "%15s %d%% %llu %llu %llu", name, &pct, &a, &b, &d) == 5 && strcmp(name, "TOTAL"))
        add_algo(c, name, a, b, d);
    }
  }
  if (compsize) c->files_unknown = TRUE;
}

static void remote_measure(XpFsComp *c, GPtrArray *paths, gboolean allow_prompt, GCancellable *can) {
  Remote r;
  if (!paths->len || !remote_parse(paths->pdata[0], &r)) return;
  char *ssh = g_find_program_in_path("ssh");
  c->server = g_strdup(r.host);
  if (!ssh) { c->err = g_strdup("The real size on an SFTP server needs the ssh program (openssh) on this PC."); remote_clear(&r); return; }
  GString *cmd = g_string_new("sh -c ");
  char *q = g_shell_quote(remote_script);
  g_string_append(cmd, q); g_free(q);
  /* where the packages put the helper; tests point it elsewhere */
  const char *hs = g_getenv("XPLORA_TEST_REMOTE_HELPERS");
  q = g_shell_quote(hs ? hs : "/usr/libexec/xplora-fscomp /usr/lib/xplora/xplora-fscomp /usr/local/libexec/xplora-fscomp");
  g_string_append_printf(cmd, " xp %s %s", allow_prompt ? "sudo" : "auto", q);
  g_free(q);
  for (guint i = 0; i < paths->len; i++) {
    Remote ri;
    if (!remote_parse(paths->pdata[i], &ri)) continue;
    if (!strcmp(ri.host, r.host)) { q = g_shell_quote(ri.path); g_string_append_printf(cmd, " %s", q); g_free(q); }
    remote_clear(&ri);
  }
  const char *test_ssh = g_getenv("XPLORA_TEST_SSH");   /* tests: a fake ssh */
  GPtrArray *av = g_ptr_array_new_with_free_func(g_free);
  g_ptr_array_add(av, g_strdup(test_ssh && *test_ssh ? test_ssh : ssh));
  const char *opts[] = {"-o", "BatchMode=yes", "-o", "ConnectTimeout=8", "-o", "ServerAliveInterval=5", "-T", NULL};
  for (int i = 0; opts[i]; i++) g_ptr_array_add(av, g_strdup(opts[i]));
  if (r.port) { g_ptr_array_add(av, g_strdup("-p")); g_ptr_array_add(av, g_strdup(r.port)); }
  if (r.user) { g_ptr_array_add(av, g_strdup("-l")); g_ptr_array_add(av, g_strdup(r.user)); }
  g_ptr_array_add(av, g_strdup("--"));
  g_ptr_array_add(av, g_strdup(r.host));
  g_ptr_array_add(av, g_string_free(cmd, FALSE));
  g_ptr_array_add(av, NULL);
  g_free(ssh);
  GError *e = NULL;
  GSubprocess *sp = g_subprocess_newv((const char *const *)av->pdata,
                                      G_SUBPROCESS_FLAGS_STDIN_INHERIT | G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE, &e);
  g_ptr_array_unref(av);
  if (!sp) { c->err = g_strdup(e->message); g_error_free(e); remote_clear(&r); return; }
  char *out = NULL, *err = NULL;
  gboolean ok = g_subprocess_communicate_utf8(sp, NULL, can, &out, &err, &e);
  int st = ok && g_subprocess_get_if_exited(sp) ? g_subprocess_get_exit_status(sp) : -1;
  if (!ok) { c->err = g_strdup(e ? e->message : "canceled"); g_clear_error(&e); g_subprocess_force_exit(sp); }
  else if (!out || !strstr(out, "fstype")) {
    c->err = st == 255 ? g_strdup_printf("Could not ask %s over SSH without a password. Xplora uses your SSH keys, like "
                                         "ssh -o BatchMode=yes; ssh-copy-id adds yours to the server.", r.host)
                       : g_strdup_printf("%s did not answer: %s", r.host, err && *err ? g_strstrip(err) : "no reply");
  } else {
    char **lines = g_strsplit(out, "\n", -1);
    gboolean btrfs = FALSE, helper = FALSE, compsize = FALSE;
    for (int i = 0; lines[i]; i++) {
      if (g_str_has_prefix(lines[i], "fstype ")) {
        const char *t = lines[i] + 7;
        btrfs = !strcmp(t, "btrfs");
        if (!btrfs) c->remote_fs = g_strdup(*t ? t : "unknown");
      } else if (g_str_has_prefix(lines[i], "opts ")) {
        char *v = opt_value(lines[i] + 5, "compress-force");
        if (v) c->method = nice_method(v, TRUE);
        else if ((v = opt_value(lines[i] + 5, "compress"))) c->method = nice_method(v, FALSE);
        g_free(v);
      } else if (!strcmp(lines[i], "via helper")) helper = TRUE;
      else if (!strcmp(lines[i], "via compsize")) compsize = TRUE;
      else if (!strcmp(lines[i], "needroot")) c->need_ask = TRUE;
      else if (!strcmp(lines[i], "nosudo"))
        c->err = g_strdup_printf("btrfs tells compressed sizes to root only. Log in to %s as root, or let your user run "
                                 "xplora-fscomp or compsize with sudo without a password.", r.host);
      else if (!strcmp(lines[i], "noprog"))
        c->err = g_strdup_printf("%s has neither Xplora's xplora-fscomp nor compsize installed.", r.host);
    }
    if (btrfs) c->kind = XP_FSC_BTRFS;
    if (helper || compsize) {
      parse_sum(c, lines, compsize);
      c->exact = helper ? strstr(out, "\nok") != NULL : c->files > 0 || c->algos->len > 0 || strstr(out, "Processed") != NULL;
      if (!c->exact && !c->err) c->err = g_strdup(err && *err ? g_strstrip(err) : "the server's helper failed");
    }
    g_strfreev(lines);
  }
  g_free(out); g_free(err);
  g_object_unref(sp);
  remote_clear(&r);
}

/* F2FS, NTFS, ZFS, bcachefs: what st_blocks and F2FS's own count say.
 * A file with several hard links counts once, like du. */
static gboolean first_link(GHashTable *hl, const struct stat *st) {
  if (st->st_nlink < 2) return TRUE;
  guint64 *k = g_new(guint64, 1);
  *k = ((guint64)st->st_dev << 40) ^ st->st_ino;
  return g_hash_table_add(hl, k);
}

static void walk_plain(XpFsComp *c, int dfd, int kind, GCancellable *can, GHashTable *hl) {
  DIR *d = fdopendir(dfd);
  if (!d) { close(dfd); return; }
  struct dirent *e;
  while ((e = readdir(d)) && !g_cancellable_is_cancelled(can)) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    struct stat st;
    if (fstatat(dfd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      int cfd = openat(dfd, e->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
      if (cfd >= 0) walk_plain(c, cfd, kind, can, hl); else c->denied++;
      continue;
    }
    if (!S_ISREG(st.st_mode) || !first_link(hl, &st)) continue;
    c->files++;
    c->uncomp += st.st_size;
    c->disk += (guint64)st.st_blocks * 512;
    if (kind == XP_FSC_F2FS || kind == XP_FSC_NTFS) {
      int fd = openat(dfd, e->d_name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
      if (fd >= 0) {
        int fl = 0;
        if (ioctl(fd, FS_IOC_GETFLAGS, &fl) == 0 && (fl & FS_COMPR_FL)) {
          c->comp_files++;
          c->comp_uncomp += st.st_size;
          __u64 saved = 0;
          if (kind == XP_FSC_F2FS && ioctl(fd, F2FS_IOC_GET_COMPRESS_BLOCKS, &saved) == 0)
            c->saved += saved * (guint64)st.st_blksize;
          else c->comp_disk += (guint64)st.st_blocks * 512;
        }
        close(fd);
      }
    }
  }
  closedir(d);
}

static void plain_measure(XpFsComp *c, GPtrArray *paths, GCancellable *can) {
  GHashTable *hl = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
  for (guint i = 0; i < paths->len && !g_cancellable_is_cancelled(can); i++) {
    const char *p = paths->pdata[i];
    struct stat st;
    if (lstat(p, &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      int fd = open(p, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
      if (fd >= 0) walk_plain(c, fd, c->kind, can, hl);
    } else if (S_ISREG(st.st_mode) && first_link(hl, &st)) {
      char *dn = g_path_get_dirname(p), *bn = g_path_get_basename(p);
      int dfd = open(dn, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
      if (dfd >= 0) {
        /* reuse the walker for one file: a tiny fake folder is not worth it */
        c->files++;
        c->uncomp += st.st_size;
        c->disk += (guint64)st.st_blocks * 512;
        int fd = openat(dfd, bn, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        if (fd >= 0) {
          int fl = 0;
          if ((c->kind == XP_FSC_F2FS || c->kind == XP_FSC_NTFS) && ioctl(fd, FS_IOC_GETFLAGS, &fl) == 0 && (fl & FS_COMPR_FL)) {
            c->comp_files++;
            c->comp_uncomp += st.st_size;
            __u64 saved = 0;
            if (c->kind == XP_FSC_F2FS && ioctl(fd, F2FS_IOC_GET_COMPRESS_BLOCKS, &saved) == 0) c->saved += saved * (guint64)st.st_blksize;
            else c->comp_disk += (guint64)st.st_blocks * 512;
          }
          close(fd);
        }
        close(dfd);
      }
      g_free(dn); g_free(bn);
    }
  }
  g_hash_table_destroy(hl);
}

void xp_fscomp_free(XpFsComp *c) {
  if (!c) return;
  g_free(c->method); g_free(c->err); g_free(c->server); g_free(c->remote_fs);
  g_string_free(c->algos, TRUE);
  g_free(c);
}

typedef struct { GPtrArray *paths; gboolean prompt; } MArgs;

static void m_args_free(MArgs *m) { g_ptr_array_unref(m->paths); g_free(m); }

static void measure_thread(GTask *t, gpointer so, gpointer d, GCancellable *can) {
  MArgs *m = d;
  XpFsComp *c = g_new0(XpFsComp, 1);
  c->algos = g_string_new(NULL);
  const char *first = m->paths->len ? m->paths->pdata[0] : NULL;
  if (first && xp_fscomp_is_remote(first)) remote_measure(c, m->paths, m->prompt, can);
  else {
    c->kind = first ? xp_fscomp_kind(first) : XP_FSC_NONE;
    if (c->kind) c->method = xp_fscomp_method(first, c->kind);
    if (c->kind == XP_FSC_BTRFS) btrfs_measure(c, m->paths, m->prompt, can);
    else if (c->kind) plain_measure(c, m->paths, can);
  }
  g_task_return_pointer(t, c, (GDestroyNotify)xp_fscomp_free);
}

void xp_fscomp_measure_async(GPtrArray *paths, gboolean allow_prompt, GCancellable *can, GAsyncReadyCallback cb, gpointer data) {
  MArgs *m = g_new0(MArgs, 1);
  m->paths = g_ptr_array_ref(paths);
  m->prompt = allow_prompt;
  GTask *t = g_task_new(NULL, can, cb, data);
  g_task_set_task_data(t, m, (GDestroyNotify)m_args_free);
  g_task_run_in_thread(t, measure_thread);
  g_object_unref(t);
}

XpFsComp *xp_fscomp_measure_finish(GAsyncResult *r) { return g_task_propagate_pointer(G_TASK(r), NULL); }

/* one line for Properties */
char *xp_fscomp_describe(const XpFsComp *c) {
  if (c && c->server && !c->kind) {
    if (c->remote_fs) return g_strdup_printf("None (%s on %s)", c->remote_fs, c->server);
    return c->err ? g_strdup_printf("Could not check %s", c->server) : NULL;
  }
  if (c && c->server && c->kind == XP_FSC_BTRFS && !c->exact)
    return c->method ? g_strdup_printf("%s on btrfs on %s (new data). The exact size on disk needs root there.", c->method, c->server)
                     : g_strdup_printf("btrfs on %s. The exact size on disk needs root there.", c->server);
  if (!c || !c->kind) return NULL;
  const char *fs = xp_fscomp_kind_name(c->kind);
  if (c->kind == XP_FSC_BTRFS) {
    if (!c->exact) {
      return c->method ? g_strdup_printf("%s on btrfs (new data). The exact size on disk needs the helper.", c->method)
                       : g_strdup("btrfs. The exact size on disk needs the helper.");
    }
    if (!c->comp_uncomp)
      return g_strdup_printf("None, these files are stored as they are%s%s%s", c->method ? " (btrfs compresses new data with " : "",
                             c->method ? c->method : "", c->method ? ")" : "");
    char *u = xp_format_size(c->comp_uncomp), *k = xp_format_size(c->comp_disk);
    int pct = c->comp_uncomp ? (int)(100.0 - 100.0 * c->comp_disk / c->comp_uncomp + 0.5) : 0;
    char *files = c->files > 1 && c->files_unknown ? g_strdup_printf(", %'" G_GUINT64_FORMAT " files", c->files)
                : c->files > 1 ? g_strdup_printf(", %'" G_GUINT64_FORMAT " of %'" G_GUINT64_FORMAT " files", c->comp_files, c->files)
                               : g_strdup("");
    char *where = c->server ? g_strdup_printf(" on %s", c->server) : g_strdup("");
    char *r = g_strdup_printf("%s on btrfs%s: %s of data takes %s, saves %d%%%s", c->algos->str, where, u, k, pct, files);
    g_free(where);
    g_free(u); g_free(k); g_free(files);
    return r;
  }
  if (c->kind == XP_FSC_F2FS) {
    if (!c->comp_files) return c->method ? g_strdup_printf("F2FS with %s, none of these files are compressed", c->method)
                                         : g_strdup("None (F2FS)");
    char *s = xp_format_size(c->saved);
    char *r = g_strdup_printf("%s on F2FS: %'" G_GUINT64_FORMAT " compressed file%s, %s saved (F2FS keeps that space reserved "
                              "unless it is released)", c->method ? c->method : "F2FS", c->comp_files, c->comp_files == 1 ? "" : "s", s);
    g_free(s);
    return r;
  }
  /* ZFS, bcachefs, NTFS: st_blocks already shows it */
  char *m = c->method ? g_strdup(c->method) : g_strdup_printf("%s", fs);
  char *r;
  if (c->uncomp > c->disk && c->uncomp - c->disk > 4096) {
    char *s = xp_format_size(c->uncomp - c->disk);
    r = g_strdup_printf("%s, %s smaller on disk (Size on disk already counts it)", m, s);
    g_free(s);
  } else r = g_strdup_printf("%s, nothing saved here", m);
  g_free(m);
  return r;
}
