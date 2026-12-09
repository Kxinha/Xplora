/* Search, as strong as KFind: multithreaded walk with openat/fstatat,
 * name (substring, wildcards, regex), content, kind, size, date, owner,
 * permissions, depth. Windows style tokens in the search box:
 *   ext:pdf kind:image size:>10MB modified:week content:"foo bar"
 *   regex:^IMG_\d+ owner:root perm:suid depth:2 hidden:no empty:yes */
#define _GNU_SOURCE
#include "xplora.h"
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/vfs.h>

typedef enum { K_ANY, K_FOLDER, K_FILE, K_IMAGE, K_VIDEO, K_AUDIO, K_DOC, K_TEXT, K_ARCHIVE,
               K_EXEC, K_LINK, K_BROKEN, K_SPECIAL } Kind;

typedef struct {
  char **names;          /* casefolded (or not) substrings, all must match */
  GPatternSpec **globs;  /* for terms with * or ? */
  int n_names;
  GRegex *name_re;
  GRegex *content_re;
  char **exts; int n_exts;
  Kind kind;
  gint64 size_min, size_max;  /* -1 = no limit */
  gint64 mtime_min, mtime_max;
  gint64 uid;                 /* -1 any */
  guint32 perm_mask, perm_val; gboolean perm_any;
  int depth;                  /* -1 unlimited */
  int hidden;                 /* -1 default setting, 0 no, 1 yes */
  int empty;                  /* -1 any, 1 empty files/folders only */
  gboolean match_case, pseudo, skip_binary, bad_re, content_raw;
  gint64 max_bytes;
} Query;

struct _XpSearch {
  gint ref;
  XpTab *tab;
  char *root;
  Query q;
  GCancellable *cancel;
  GAsyncQueue *dirs;           /* DirJob* */
  gint pending;                /* queued + in progress dirs */
  gint workers;
  GMutex lock;
  GPtrArray *found;            /* GFileInfo* waiting for the main loop */
  guint64 n_dirs, n_files, n_matches, n_denied;
  gboolean running, stopped, limit;
  gint64 t0, t1;
  guint timer;
  GListStore *store;
  char status[160];
  dev_t root_dev;
};

typedef struct { char *path; int depth; dev_t dev; } DirJob;

#define MAX_RESULTS 300000

static void search_unref(XpSearch *s);

/* ------------------------------------------------------------ query parse */
static gint64 parse_size(const char *v) {
  char *end = NULL;
  double n = g_ascii_strtod(v, &end);
  if (end == v) return -1;
  while (*end == ' ') end++;
  gint64 m = 1;
  switch (g_ascii_tolower(*end)) {
  case 'k': m = 1024; break;
  case 'm': m = 1024 * 1024; break;
  case 'g': m = 1024LL * 1024 * 1024; break;
  case 't': m = 1024LL * 1024 * 1024 * 1024; break;
  }
  return (gint64)(n * m);
}

static gint64 parse_date(const char *v) {
  int y, mo, d;
  if (sscanf(v, "%d-%d-%d", &y, &mo, &d) == 3 || sscanf(v, "%d/%d/%d", &d, &mo, &y) == 3) {
    GDateTime *dt = g_date_time_new_local(y, mo, d, 0, 0, 0);
    if (!dt) return -1;
    gint64 r = g_date_time_to_unix(dt);
    g_date_time_unref(dt);
    return r;
  }
  return -1;
}

static gint64 day_start(int days_ago) {
  GDateTime *now = g_date_time_new_now_local();
  GDateTime *d0 = g_date_time_new_local(g_date_time_get_year(now), g_date_time_get_month(now), g_date_time_get_day_of_month(now), 0, 0, 0);
  GDateTime *d1 = g_date_time_add_days(d0, -days_ago);
  gint64 r = g_date_time_to_unix(d1);
  g_date_time_unref(now); g_date_time_unref(d0); g_date_time_unref(d1);
  return r;
}

static void parse_range(const char *v, gint64 *lo, gint64 *hi, gint64 (*conv)(const char *)) {
  const char *dots = strstr(v, "..");
  if (dots) {
    char *a = g_strndup(v, dots - v);
    if (*a) *lo = conv(a);
    if (dots[2]) *hi = conv(dots + 2);
    g_free(a);
  } else if (v[0] == '>') *lo = conv(v + (v[1] == '=' ? 2 : 1));
  else if (v[0] == '<') *hi = conv(v + (v[1] == '=' ? 2 : 1));
  else if (v[0] == '=') { *lo = conv(v + 1); *hi = *lo; }
  else { *lo = conv(v); *hi = *lo; }
}

static void parse_when(Query *q, const char *v) {
  gint64 now = g_get_real_time() / G_USEC_PER_SEC;
  if (!g_ascii_strcasecmp(v, "today")) q->mtime_min = day_start(0);
  else if (!g_ascii_strcasecmp(v, "yesterday")) { q->mtime_min = day_start(1); q->mtime_max = day_start(0) - 1; }
  else if (!g_ascii_strcasecmp(v, "week") || !g_ascii_strcasecmp(v, "thisweek")) q->mtime_min = day_start(7);
  else if (!g_ascii_strcasecmp(v, "month") || !g_ascii_strcasecmp(v, "thismonth")) q->mtime_min = day_start(31);
  else if (!g_ascii_strcasecmp(v, "year") || !g_ascii_strcasecmp(v, "thisyear")) q->mtime_min = day_start(365);
  else if (g_ascii_isdigit(v[0]) && (g_str_has_suffix(v, "d") || g_str_has_suffix(v, "h")) && !strchr(v, '-')) {
    gint64 n = g_ascii_strtoll(v, NULL, 10);
    q->mtime_min = now - n * (g_str_has_suffix(v, "h") ? 3600 : 86400);
  } else {
    gint64 lo = -1, hi = -1;
    parse_range(v, &lo, &hi, parse_date);
    if (lo >= 0) q->mtime_min = lo;
    if (hi >= 0) q->mtime_max = hi + (strchr(v, '<') ? 0 : 86399);
  }
}

static void parse_size_word(Query *q, const char *v) {
  /* Windows Explorer size names */
  struct { const char *n; gint64 lo, hi; } w[] = {
    {"empty", 0, 0}, {"tiny", 1, 16 * 1024}, {"small", 16 * 1024, 1024 * 1024},
    {"medium", 1024 * 1024, 128LL * 1024 * 1024}, {"large", 128LL * 1024 * 1024, 1024LL * 1024 * 1024},
    {"huge", 1024LL * 1024 * 1024, 4096LL * 1024 * 1024}, {"gigantic", 4096LL * 1024 * 1024, -1}};
  for (guint i = 0; i < G_N_ELEMENTS(w); i++)
    if (!g_ascii_strcasecmp(v, w[i].n)) { q->size_min = w[i].lo; q->size_max = w[i].hi; return; }
  parse_range(v, &q->size_min, &q->size_max, parse_size);
}

static Kind parse_kind(const char *v) {
  struct { const char *n; Kind k; } m[] = {
    {"folder", K_FOLDER}, {"folders", K_FOLDER}, {"dir", K_FOLDER}, {"directory", K_FOLDER}, {"pasta", K_FOLDER},
    {"file", K_FILE}, {"files", K_FILE}, {"arquivo", K_FILE},
    {"image", K_IMAGE}, {"images", K_IMAGE}, {"picture", K_IMAGE}, {"pictures", K_IMAGE}, {"photo", K_IMAGE}, {"imagem", K_IMAGE},
    {"video", K_VIDEO}, {"videos", K_VIDEO}, {"movie", K_VIDEO},
    {"audio", K_AUDIO}, {"music", K_AUDIO}, {"musica", K_AUDIO}, {"song", K_AUDIO},
    {"document", K_DOC}, {"documents", K_DOC}, {"doc", K_DOC}, {"documento", K_DOC},
    {"text", K_TEXT}, {"txt", K_TEXT}, {"code", K_TEXT},
    {"archive", K_ARCHIVE}, {"zip", K_ARCHIVE}, {"compressed", K_ARCHIVE},
    {"program", K_EXEC}, {"exec", K_EXEC}, {"executable", K_EXEC}, {"app", K_EXEC},
    {"link", K_LINK}, {"symlink", K_LINK}, {"shortcut", K_LINK}, {"broken", K_BROKEN},
    {"special", K_SPECIAL}, {"device", K_SPECIAL}, {"socket", K_SPECIAL}, {"fifo", K_SPECIAL}};
  for (guint i = 0; i < G_N_ELEMENTS(m); i++) if (!g_ascii_strcasecmp(v, m[i].n)) return m[i].k;
  return K_ANY;
}

static void parse_perm(Query *q, const char *v) {
  q->perm_any = TRUE;
  if (!g_ascii_strcasecmp(v, "suid")) { q->perm_mask = q->perm_val = S_ISUID; }
  else if (!g_ascii_strcasecmp(v, "sgid")) { q->perm_mask = q->perm_val = S_ISGID; }
  else if (!g_ascii_strcasecmp(v, "sticky")) { q->perm_mask = q->perm_val = S_ISVTX; }
  else if (!g_ascii_strcasecmp(v, "exec") || !g_ascii_strcasecmp(v, "executable")) { q->perm_mask = q->perm_val = S_IXUSR; }
  else if (!g_ascii_strcasecmp(v, "world-writable") || !g_ascii_strcasecmp(v, "o+w")) { q->perm_mask = q->perm_val = S_IWOTH; }
  else if (!g_ascii_strcasecmp(v, "world-readable") || !g_ascii_strcasecmp(v, "o+r")) { q->perm_mask = q->perm_val = S_IROTH; }
  else if (!g_ascii_strcasecmp(v, "private")) { q->perm_mask = 077; q->perm_val = 0; }
  else { q->perm_mask = 07777; q->perm_val = strtoul(v, NULL, 8); }
}

static GRegex *make_re(const char *pat, gboolean literal, gboolean match_case, gboolean raw) {
  char *p = literal ? g_regex_escape_string(pat, -1) : g_strdup(pat);
  gboolean ascii = TRUE;
  for (const char *c = pat; *c; c++) if ((guchar)*c >= 0x80) ascii = FALSE;
  GRegexCompileFlags f = G_REGEX_OPTIMIZE | G_REGEX_MULTILINE | (match_case ? 0 : G_REGEX_CASELESS);
  if (raw && ascii) f |= G_REGEX_RAW;   /* anything else gets its text made valid first */
  GRegex *r = g_regex_new(p, f, 0, NULL);
  g_free(p);
  return r;
}

static gboolean has_wild(const char *s) { return strpbrk(s, "*?[") != NULL; }

static void query_parse(Query *q, const char *text) {
  memset(q, 0, sizeof *q);
  q->size_min = q->size_max = q->mtime_min = q->mtime_max = q->uid = -1;
  q->depth = -1; q->hidden = xp_set->search_hidden ? 1 : 0; q->empty = -1;
  q->match_case = xp_set->search_case;
  q->pseudo = xp_set->search_pseudo;
  q->skip_binary = xp_set->search_skip_binary;
  q->max_bytes = (gint64)MAX(1, xp_set->search_max_mb) * 1024 * 1024;
  char **argv = NULL;
  if (!g_shell_parse_argv(text, NULL, &argv, NULL)) argv = g_strsplit_set(text, " \t", -1);
  GPtrArray *names = g_ptr_array_new(), *exts = g_ptr_array_new();
  char *content = NULL, *regex = NULL;
  for (int i = 0; argv[i]; i++) {
    char *a = argv[i];
    if (!*a) continue;
    char *colon = strchr(a, ':');
    if (colon && colon > a && colon[1] && !strchr(a, '/')) {
      char *key = g_ascii_strdown(a, colon - a);
      const char *v = colon + 1;
      gboolean used = TRUE;
      if (!strcmp(key, "ext") || !strcmp(key, "extension") || !strcmp(key, "fileext")) {
        char **e = g_strsplit_set(v, ",;|", -1);
        for (int k = 0; e[k]; k++) if (*e[k]) g_ptr_array_add(exts, g_ascii_strdown(e[k][0] == '.' ? e[k] + 1 : e[k], -1));
        g_strfreev(e);
      } else if (!strcmp(key, "kind") || !strcmp(key, "type") || !strcmp(key, "tipo")) q->kind = parse_kind(v);
      else if (!strcmp(key, "size") || !strcmp(key, "tamanho")) parse_size_word(q, v);
      else if (!strcmp(key, "modified") || !strcmp(key, "date") || !strcmp(key, "datemodified") || !strcmp(key, "data")) parse_when(q, v);
      else if (!strcmp(key, "content") || !strcmp(key, "contains") || !strcmp(key, "conteudo")) { g_free(content); content = g_strdup(v); }
      else if (!strcmp(key, "regex") || !strcmp(key, "re")) { g_free(regex); regex = g_strdup(v); }
      else if (!strcmp(key, "owner") || !strcmp(key, "dono")) {
        if (!strcmp(v, "me")) q->uid = getuid();
        else if (g_ascii_isdigit(v[0])) q->uid = g_ascii_strtoll(v, NULL, 10);
        else { struct passwd *pw = getpwnam(v); q->uid = pw ? (gint64)pw->pw_uid : G_MAXINT32; }
      } else if (!strcmp(key, "perm") || !strcmp(key, "perms") || !strcmp(key, "mode")) parse_perm(q, v);
      else if (!strcmp(key, "depth")) q->depth = atoi(v);
      else if (!strcmp(key, "hidden")) q->hidden = (!g_ascii_strcasecmp(v, "no") || !strcmp(v, "0") || !g_ascii_strcasecmp(v, "false")) ? 0 : 1;
      else if (!strcmp(key, "empty")) q->empty = (!g_ascii_strcasecmp(v, "no") || !strcmp(v, "0") || !g_ascii_strcasecmp(v, "false")) ? 0 : 1;
      else if (!strcmp(key, "case")) q->match_case = !g_ascii_strcasecmp(v, "yes") || !strcmp(v, "1") || !g_ascii_strcasecmp(v, "on");
      else if (!strcmp(key, "system")) q->pseudo = !g_ascii_strcasecmp(v, "yes") || !strcmp(v, "1");
      else if (!strcmp(key, "binary")) q->skip_binary = !(!g_ascii_strcasecmp(v, "yes") || !strcmp(v, "1"));
      else if (!strcmp(key, "name")) g_ptr_array_add(names, g_strdup(v));
      else used = FALSE;
      g_free(key);
      if (used) continue;
    }
    if (a[0] == '*' && a[1] == '.' && !strpbrk(a + 2, "*?[")) {   /* *.pdf = ext:pdf */
      g_ptr_array_add(exts, g_ascii_strdown(a + 2, -1));
      continue;
    }
    g_ptr_array_add(names, g_strdup(a));
  }
  q->n_names = names->len;
  q->names = g_new0(char *, names->len + 1);
  q->globs = g_new0(GPatternSpec *, names->len + 1);
  for (guint i = 0; i < names->len; i++) {
    char *n = names->pdata[i];
    char *f = q->match_case ? g_utf8_normalize(n, -1, G_NORMALIZE_DEFAULT) : g_utf8_casefold(n, -1);
    if (has_wild(f)) q->globs[i] = g_pattern_spec_new(f);
    q->names[i] = f;
    g_free(n);
  }
  g_ptr_array_free(names, TRUE);
  q->n_exts = exts->len;
  g_ptr_array_add(exts, NULL);
  q->exts = (char **)g_ptr_array_free(exts, FALSE);
  if (regex) { q->name_re = make_re(regex, FALSE, q->match_case, FALSE); q->bad_re = !q->name_re; }
  if (content) {
    q->content_raw = TRUE;
    for (const char *c = content; *c; c++) if ((guchar)*c >= 0x80) q->content_raw = FALSE;
  }
  if (content) q->content_re = make_re(content, TRUE, q->match_case, TRUE);
  g_free(content); g_free(regex);
  g_strfreev(argv);
}

static void query_clear(Query *q) {
  for (int i = 0; i < q->n_names; i++) { g_free(q->names[i]); if (q->globs[i]) g_pattern_spec_free(q->globs[i]); }
  g_free(q->names); g_free(q->globs);
  g_strfreev(q->exts);
  if (q->name_re) g_regex_unref(q->name_re);
  if (q->content_re) g_regex_unref(q->content_re);
}

/* ------------------------------------------------------------ matching */
static gboolean name_matches(Query *q, const char *name) {
  if (!q->n_names && !q->name_re && !q->n_exts) return TRUE;
  if (q->n_exts) {
    const char *dot = strrchr(name, '.');
    if (!dot) return FALSE;
    gboolean ok = FALSE;
    for (int i = 0; i < q->n_exts && !ok; i++) ok = !g_ascii_strcasecmp(dot + 1, q->exts[i]);
    if (!ok) return FALSE;
  }
  if (q->name_re) {
    char *v = g_utf8_validate(name, -1, NULL) ? NULL : g_utf8_make_valid(name, -1);
    gboolean m = g_regex_match(q->name_re, v ? v : name, 0, NULL);
    g_free(v);
    if (!m) return FALSE;
  }
  if (!q->n_names) return TRUE;
  char *valid = g_utf8_make_valid(name, -1);
  char *n = q->match_case ? g_utf8_normalize(valid, -1, G_NORMALIZE_DEFAULT) : g_utf8_casefold(valid, -1);
  gboolean ok = TRUE;
  for (int i = 0; i < q->n_names && ok; i++) {
    if (q->globs[i]) ok = g_pattern_spec_match_string(q->globs[i], n);
    else ok = strstr(n, q->names[i]) != NULL;
  }
  g_free(n); g_free(valid);
  return ok;
}

static gboolean is_archive_ct(const char *ct) {
  static const char *a[] = {"application/zip", "application/x-tar", "application/x-7z-compressed", "application/vnd.rar",
    "application/x-rar", "application/gzip", "application/x-bzip", "application/x-xz", "application/zstd",
    "application/x-compressed-tar", "application/x-bzip-compressed-tar", "application/x-xz-compressed-tar",
    "application/x-zstd-compressed-tar", "application/x-cd-image", "application/x-iso9660-image", "application/vnd.debian.binary-package",
    "application/x-rpm", "application/x-java-archive", NULL};
  for (int i = 0; a[i]; i++) if (!strcmp(ct, a[i])) return TRUE;
  return FALSE;
}

static gboolean is_doc_ct(const char *ct) {
  return g_str_has_prefix(ct, "application/pdf") || g_str_has_prefix(ct, "application/vnd.oasis.opendocument") ||
         g_str_has_prefix(ct, "application/vnd.openxmlformats") || g_str_has_prefix(ct, "application/msword") ||
         g_str_has_prefix(ct, "application/vnd.ms-") || g_str_has_prefix(ct, "application/rtf") ||
         g_str_has_prefix(ct, "application/epub") || g_str_has_prefix(ct, "text/markdown") ||
         g_str_has_prefix(ct, "application/x-mobipocket") || !strcmp(ct, "text/plain");
}

static gboolean kind_matches(Query *q, const struct stat *st, const char *ct, gboolean broken) {
  switch (q->kind) {
  case K_ANY: return TRUE;
  case K_FOLDER: return S_ISDIR(st->st_mode);
  case K_FILE: return S_ISREG(st->st_mode);
  case K_IMAGE: return S_ISREG(st->st_mode) && g_str_has_prefix(ct, "image/");
  case K_VIDEO: return S_ISREG(st->st_mode) && g_str_has_prefix(ct, "video/");
  case K_AUDIO: return S_ISREG(st->st_mode) && g_str_has_prefix(ct, "audio/");
  case K_DOC: return S_ISREG(st->st_mode) && is_doc_ct(ct);
  case K_TEXT: return S_ISREG(st->st_mode) && xp_is_text_type(ct);
  case K_ARCHIVE: return S_ISREG(st->st_mode) && is_archive_ct(ct);
  case K_EXEC: return S_ISREG(st->st_mode) && (st->st_mode & 0111);
  case K_LINK: return S_ISLNK(st->st_mode);
  case K_BROKEN: return broken;
  case K_SPECIAL: return S_ISCHR(st->st_mode) || S_ISBLK(st->st_mode) || S_ISFIFO(st->st_mode) || S_ISSOCK(st->st_mode);
  }
  return TRUE;
}

static gboolean content_matches(XpSearch *s, int dfd, const char *name, const struct stat *st) {
  if (!S_ISREG(st->st_mode) || st->st_size == 0 || st->st_size > s->q.max_bytes) return FALSE;
  int fd = openat(dfd, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
  if (fd < 0) return FALSE;
  /* read in pieces, not mmap: a file cut short while it is being searched would
   * take the whole program down. The pieces overlap, so a match on the seam counts. */
  enum { PIECE = 1 << 18, OVER = 4096 };
  gboolean ok = FALSE, raw = s->q.content_raw, first = TRUE;
  char *buf = g_malloc(PIECE);
  gsize have = 0;
  while (!ok && !g_cancellable_is_cancelled(s->cancel)) {
    ssize_t r = read(fd, buf + have, PIECE - have);
    if (r < 0 && errno == EINTR) continue;
    if (r <= 0) break;
    have += r;
    /* fill the piece before matching, short reads would rescan it over and over */
    while (have < PIECE && (r = read(fd, buf + have, PIECE - have)) > 0) have += r;
    if (first && s->q.skip_binary && memchr(buf, 0, MIN(have, 8192))) break;
    first = FALSE;
    if (raw) ok = g_regex_match_full(s->q.content_re, buf, have, 0, 0, NULL, NULL);
    else {
      char *v = g_utf8_make_valid(buf, have);
      ok = g_regex_match(s->q.content_re, v, 0, NULL);
      g_free(v);
    }
    if (have < PIECE) break;
    memmove(buf, buf + have - OVER, OVER);
    have = OVER;
  }
  g_free(buf);
  close(fd);
  return ok;
}

/* pseudo file systems are skipped unless system:yes */
static gboolean pseudo_fs(int fd) {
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

static GFileInfo *make_info(const char *path, const char *name, const struct stat *st, const char *ct, int dfd) {
  GFileInfo *i = g_file_info_new();
  GFile *f = g_file_new_for_path(path);
  g_file_info_set_attribute_object(i, "standard::file", G_OBJECT(f));
  g_object_unref(f);
  g_file_info_set_name(i, name);
  char *dn = g_filename_display_name(name);
  g_file_info_set_display_name(i, dn);
  g_free(dn);
  GFileType ft = S_ISDIR(st->st_mode) ? G_FILE_TYPE_DIRECTORY : S_ISREG(st->st_mode) ? G_FILE_TYPE_REGULAR :
                 S_ISLNK(st->st_mode) ? G_FILE_TYPE_SYMBOLIC_LINK : G_FILE_TYPE_SPECIAL;
  g_file_info_set_file_type(i, ft);
  g_file_info_set_size(i, st->st_size);
  g_file_info_set_is_hidden(i, name[0] == '.');
  g_file_info_set_attribute_boolean(i, "standard::is-backup", g_str_has_suffix(name, "~"));
  g_file_info_set_attribute_uint64(i, "time::modified", st->st_mtim.tv_sec);
  g_file_info_set_attribute_uint32(i, "unix::mode", st->st_mode);
  g_file_info_set_attribute_uint32(i, "unix::uid", st->st_uid);
  g_file_info_set_attribute_uint32(i, "unix::gid", st->st_gid);
  struct statx sx;
  if (statx(dfd, name, AT_SYMLINK_NOFOLLOW | AT_STATX_DONT_SYNC, STATX_BTIME, &sx) == 0 && (sx.stx_mask & STATX_BTIME))
    g_file_info_set_attribute_uint64(i, "time::created", sx.stx_btime.tv_sec);
  if (S_ISLNK(st->st_mode)) {
    char buf[4096];
    ssize_t n = readlinkat(dfd, name, buf, sizeof buf - 1);
    if (n >= 0) { buf[n] = 0; g_file_info_set_symlink_target(i, buf); }
    g_file_info_set_is_symlink(i, TRUE);
  }
  g_file_info_set_is_symlink(i, S_ISLNK(st->st_mode));
  g_file_info_set_content_type(i, ct);   /* the icon is looked up when a row shows it */
  return i;
}

static const char *guess_ct(const char *name, const struct stat *st) {
  if (S_ISDIR(st->st_mode)) return "inode/directory";
  if (S_ISLNK(st->st_mode)) return "inode/symlink";
  if (S_ISCHR(st->st_mode)) return "inode/chardevice";
  if (S_ISBLK(st->st_mode)) return "inode/blockdevice";
  if (S_ISFIFO(st->st_mode)) return "inode/fifo";
  if (S_ISSOCK(st->st_mode)) return "inode/socket";
  if (st->st_size == 0) return "application/x-zerosize";
  return NULL;
}

static void add_result(XpSearch *s, GFileInfo *i) {
  g_mutex_lock(&s->lock);
  if (s->n_matches < MAX_RESULTS) { g_ptr_array_add(s->found, i); s->n_matches++; }
  else { g_object_unref(i); s->limit = TRUE; g_cancellable_cancel(s->cancel); }
  g_mutex_unlock(&s->lock);
}

static void process_dir(XpSearch *s, DirJob *job) {
  int fd = open(job->path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) { if (errno == EACCES) __atomic_add_fetch(&s->n_denied, 1, __ATOMIC_RELAXED); return; }
  struct stat dst;
  if (fstat(fd, &dst) == 0 && dst.st_dev != job->dev && !s->q.pseudo && pseudo_fs(fd)) { close(fd); return; }
  DIR *d = fdopendir(fd);
  if (!d) { close(fd); return; }
  __atomic_add_fetch(&s->n_dirs, 1, __ATOMIC_RELAXED);
  gboolean want_hidden = s->q.hidden == 1;
  struct dirent *e;
  guint64 nf = 0;
  while ((e = readdir(d))) {
    if ((nf & 255) == 0 && g_cancellable_is_cancelled(s->cancel)) break;
    const char *n = e->d_name;
    if (n[0] == '.' && (!n[1] || (n[1] == '.' && !n[2]))) continue;
    nf++;
    gboolean hidden = n[0] == '.';
    if (hidden && !want_hidden) continue;
    gboolean nm = name_matches(&s->q, n);
    gboolean is_dir_hint = e->d_type == DT_DIR;
    /* skip the stat when nothing could match and it isn't a folder to descend */
    if (!nm && e->d_type != DT_UNKNOWN && !is_dir_hint) continue;
    struct stat st;
    if (fstatat(fd, n, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
    char *path = g_build_filename(job->path, n, NULL);
    if (S_ISDIR(st.st_mode)) {
      gboolean pseudo_path = !s->q.pseudo && (!strcmp(path, "/proc") || !strcmp(path, "/sys") || !strcmp(path, "/dev") ||
                                             !strcmp(path, "/run") || !strcmp(path, "/tmp/.X11-unix"));
      if (!pseudo_path && (s->q.depth < 0 || job->depth < s->q.depth)) {
        DirJob *c = g_new0(DirJob, 1);
        c->path = g_strdup(path); c->depth = job->depth + 1; c->dev = dst.st_dev;
        g_atomic_int_inc(&s->pending);
        g_async_queue_push(s->dirs, c);
      }
    }
    if (nm) {
      gboolean ok = TRUE;
      if (ok && s->q.size_min >= 0) ok = !S_ISDIR(st.st_mode) && st.st_size >= s->q.size_min;
      if (ok && s->q.size_max >= 0) ok = !S_ISDIR(st.st_mode) && st.st_size <= s->q.size_max;
      if (ok && s->q.mtime_min >= 0) ok = st.st_mtim.tv_sec >= s->q.mtime_min;
      if (ok && s->q.mtime_max >= 0) ok = st.st_mtim.tv_sec <= s->q.mtime_max;
      if (ok && s->q.uid >= 0) ok = st.st_uid == (uid_t)s->q.uid;
      if (ok && s->q.perm_any) ok = (st.st_mode & s->q.perm_mask) == s->q.perm_val && !S_ISLNK(st.st_mode);
      if (ok && s->q.empty == 1) {
        if (S_ISDIR(st.st_mode)) {
          int cfd = openat(fd, n, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
          DIR *cd = cfd >= 0 ? fdopendir(cfd) : NULL;
          int cnt = 0; struct dirent *ce;
          if (cd) { while ((ce = readdir(cd))) if (strcmp(ce->d_name, ".") && strcmp(ce->d_name, "..")) { cnt++; break; } closedir(cd); }
          else if (cfd >= 0) close(cfd);
          ok = cd && cnt == 0;
        } else ok = S_ISREG(st.st_mode) && st.st_size == 0;
      }
      else if (ok && s->q.empty == 0) ok = !(S_ISREG(st.st_mode) && st.st_size == 0);
      const char *ct = NULL;
      char *ctg = NULL;
      if (ok) {
        ct = guess_ct(n, &st);
        if (!ct) ct = ctg = g_content_type_guess(n, NULL, 0, NULL);
        gboolean broken = FALSE;
        if (S_ISLNK(st.st_mode) && s->q.kind == K_BROKEN) { struct stat t; broken = fstatat(fd, n, &t, 0) != 0; }
        ok = kind_matches(&s->q, &st, ct, broken);
      }
      if (ok && s->q.content_re) ok = content_matches(s, fd, n, &st);
      if (ok) add_result(s, make_info(path, n, &st, ct, fd));
      g_free(ctg);
    }
    g_free(path);
  }
  __atomic_add_fetch(&s->n_files, nf, __ATOMIC_RELAXED);
  closedir(d);
}

/* the list in there belongs to the main thread */
static gboolean unref_idle(gpointer s) { search_unref(s); return G_SOURCE_REMOVE; }

static gpointer worker(gpointer data) {
  XpSearch *s = data;
  for (;;) {
    DirJob *j = g_async_queue_timeout_pop(s->dirs, 50000);
    if (!j) {
      if (g_atomic_int_get(&s->pending) == 0) break;
      continue;
    }
    if (!j->path) { g_free(j); break; }   /* told to go home */
    if (!g_cancellable_is_cancelled(s->cancel)) process_dir(s, j);
    g_free(j->path); g_free(j);
    if (g_atomic_int_dec_and_test(&s->pending)) {
      for (guint i = g_get_num_processors(); i > 0; i--) g_async_queue_push(s->dirs, g_new0(DirJob, 1));   /* wake the others */
      break;
    }
  }
  (void)g_atomic_int_dec_and_test(&s->workers);
  g_idle_add(unref_idle, s);
  return NULL;
}

/* ------------------------------------------------------------ main side */
static void format_status(XpSearch *s) {
  char *dirs = g_strdup_printf("%'" G_GUINT64_FORMAT, s->n_dirs);
  double secs = ((s->running ? g_get_monotonic_time() : s->t1) - s->t0) / 1e6;
  if (s->running) g_snprintf(s->status, sizeof s->status, "Searching... %s folders", dirs);
  else if (s->limit) g_snprintf(s->status, sizeof s->status, "Stopped at %d results (limit). Narrow the search.", MAX_RESULTS);
  else if (s->stopped) g_snprintf(s->status, sizeof s->status, "Stopped after %s folders", dirs);
  else g_snprintf(s->status, sizeof s->status, "Searched %s folders in %.1f s%s", dirs, secs,
                  s->n_denied ? ", some folders were not readable" : "");
  g_free(dirs);
}

static void drain(XpSearch *s) {
  g_mutex_lock(&s->lock);
  GPtrArray *a = s->found;
  s->found = g_ptr_array_new();
  g_mutex_unlock(&s->lock);
  if (a->len) {
    g_list_store_splice(s->store, g_list_model_get_n_items(G_LIST_MODEL(s->store)), 0, a->pdata, a->len);
    for (guint i = 0; i < a->len; i++) g_object_unref(a->pdata[i]);
  }
  g_ptr_array_free(a, TRUE);
}

static gboolean tick(gpointer d) {
  XpSearch *s = d;
  drain(s);
  gboolean finished = g_atomic_int_get(&s->workers) == 0;
  if (finished) {
    drain(s);
    s->running = FALSE;
    s->t1 = g_get_monotonic_time();
    s->timer = 0;
    if (g_cancellable_is_cancelled(s->cancel) && !s->limit) s->stopped = TRUE;
  }
  format_status(s);
  if (s->tab) {
    if (finished) { s->tab->loading = FALSE; xp_tab_update_empty(s->tab); }
    if (s->tab->win->cur == s->tab) xp_window_update_status(s->tab->win);
  }
  return finished ? G_SOURCE_REMOVE : G_SOURCE_CONTINUE;
}

static void search_unref(XpSearch *s) {
  if (!g_atomic_int_dec_and_test(&s->ref)) return;
  query_clear(&s->q);
  g_free(s->root);
  g_object_unref(s->cancel);
  DirJob *j;
  while ((j = g_async_queue_try_pop(s->dirs))) { g_free(j->path); g_free(j); }
  g_async_queue_unref(s->dirs);
  for (guint i = 0; i < s->found->len; i++) g_object_unref(s->found->pdata[i]);
  g_ptr_array_free(s->found, TRUE);
  g_mutex_clear(&s->lock);
  g_object_unref(s->store);
  g_free(s);
}

void xp_search_free(XpSearch *s) {
  if (!s) return;
  g_cancellable_cancel(s->cancel);
  if (s->timer) { g_source_remove(s->timer); s->timer = 0; }
  s->tab = NULL;
  search_unref(s);
}

void xp_search_stop(XpTab *t) {
  if (!t->search || !t->search->running) return;
  g_cancellable_cancel(t->search->cancel);
}

const char *xp_search_status(XpSearch *s, gboolean *running) {
  if (running) *running = s && s->running;
  return s ? s->status : NULL;
}

void xp_search_start(XpTab *t, const char *root_uri, const char *query) {
  GFile *rf = g_file_new_for_uri(root_uri);
  char *root = g_file_get_path(rf);
  g_object_unref(rf);
  if (!root) { xp_toast(t->win, "Search works on local folders and mounted drives."); return; }
  /* location and history */
  char *er = g_uri_escape_string(root_uri, NULL, FALSE), *eq = g_uri_escape_string(query, NULL, FALSE);
  char *loc = g_strdup_printf(LOC_SEARCH "?root=%s&q=%s", er, eq);
  g_free(er); g_free(eq);
  if (t->loc && strcmp(t->loc, loc)) {
    g_ptr_array_add(t->back, g_strdup(t->loc));
    g_ptr_array_set_size(t->fwd, 0);
  }
  g_free(t->loc); t->loc = loc;
  if (t->search) { xp_search_free(t->search); t->search = NULL; }

  XpSearch *s = g_new0(XpSearch, 1);
  s->ref = 1;
  s->tab = t;
  s->root = root;
  query_parse(&s->q, query);
  s->cancel = g_cancellable_new();
  if (s->q.bad_re) {
    xp_toast(t->win, "That regular expression isn't valid.");
    g_cancellable_cancel(s->cancel);
  }
  s->dirs = g_async_queue_new();
  s->found = g_ptr_array_new();
  g_mutex_init(&s->lock);
  s->store = g_list_store_new(G_TYPE_FILE_INFO);
  s->running = TRUE;
  s->t0 = g_get_monotonic_time();
  t->search = s;

  struct stat st;
  DirJob *j = g_new0(DirJob, 1);
  j->path = g_strdup(root);
  j->dev = stat(root, &st) == 0 ? st.st_dev : 0;
  s->pending = 1;
  g_async_queue_push(s->dirs, j);
  int n = CLAMP((int)g_get_num_processors(), 2, 8);
  s->workers = n;
  for (int i = 0; i < n; i++) {
    g_atomic_int_inc(&s->ref);
    GThread *th = g_thread_new("xp-search", worker, s);
    g_thread_unref(th);
  }
  s->timer = g_timeout_add(120, tick, s);
  format_status(s);
  xp_tab_show_store(t, s->store, TRUE, FALSE);
  t->loading = TRUE;
  xp_tab_update_empty(t);
  xp_window_tab_changed(t->win, t);
}

/* ------------------------------------------------------------ options popover */
typedef struct {
  XpWindow *w;
  GtkWidget *pop, *content, *kind, *size, *date, *ext, *regex, *owner, *depth;
} Opts;

static void opt_toggle(GtkCheckButton *b, gboolean *field) {
  *field = gtk_check_button_get_active(b);
  xp_settings_save();
}
static void opt_spin(GtkSpinButton *b, gpointer d) {
  xp_set->search_max_mb = gtk_spin_button_get_value_as_int(b);
  xp_settings_save();
}

static GtkWidget *check(const char *label, gboolean *field) {
  GtkWidget *c = gtk_check_button_new_with_label(label);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(c), *field);
  g_signal_connect(c, "toggled", G_CALLBACK(opt_toggle), field);
  return c;
}

static const char *kinds[] = {"Any kind", "Folder", "File", "Image", "Video", "Audio", "Document", "Text or code",
                              "Archive", "Program", "Link", "Broken link", "Special (device, socket, pipe)", NULL};
static const char *kind_tok[] = {NULL, "folder", "file", "image", "video", "audio", "document", "text", "archive",
                                 "program", "link", "broken", "special"};
static const char *sizes[] = {"Any size", "Empty (0 KB)", "Tiny (0 to 16 KB)", "Small (16 KB to 1 MB)", "Medium (1 to 128 MB)",
                              "Large (128 MB to 1 GB)", "Huge (1 to 4 GB)", "Gigantic (over 4 GB)", NULL};
static const char *size_tok[] = {NULL, "empty", "tiny", "small", "medium", "large", "huge", "gigantic"};
static const char *dates[] = {"Any time", "Today", "Yesterday", "Last 7 days", "Last 31 days", "Last year", NULL};
static const char *date_tok[] = {NULL, "today", "yesterday", "week", "month", "year"};

static void add_tok(GString *q, const char *key, const char *val) {
  if (!val || !*val) return;
  if (q->len) g_string_append_c(q, ' ');
  gboolean quote = strpbrk(val, " \t\"'") != NULL;
  if (quote) {
    char *qv = g_shell_quote(val);
    g_string_append_printf(q, "%s:%s", key, qv);
    g_free(qv);
  } else g_string_append_printf(q, "%s:%s", key, val);
}

static void opts_search(GtkButton *b, Opts *o) {
  const char *cur = gtk_editable_get_text(GTK_EDITABLE(o->w->search_entry));
  GString *q = g_string_new(cur);
  guint k = gtk_drop_down_get_selected(GTK_DROP_DOWN(o->kind));
  if (k && k < G_N_ELEMENTS(kind_tok)) add_tok(q, "kind", kind_tok[k]);
  guint sz = gtk_drop_down_get_selected(GTK_DROP_DOWN(o->size));
  if (sz && sz < G_N_ELEMENTS(size_tok)) add_tok(q, "size", size_tok[sz]);
  guint dt = gtk_drop_down_get_selected(GTK_DROP_DOWN(o->date));
  if (dt && dt < G_N_ELEMENTS(date_tok)) add_tok(q, "modified", date_tok[dt]);
  add_tok(q, "ext", gtk_editable_get_text(GTK_EDITABLE(o->ext)));
  add_tok(q, "content", gtk_editable_get_text(GTK_EDITABLE(o->content)));
  add_tok(q, "regex", gtk_editable_get_text(GTK_EDITABLE(o->regex)));
  add_tok(q, "owner", gtk_editable_get_text(GTK_EDITABLE(o->owner)));
  int depth = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(o->depth));
  if (depth > 0) { char *d = g_strdup_printf("%d", depth); add_tok(q, "depth", d); g_free(d); }
  if (!q->len) g_string_append(q, "*");
  gtk_editable_set_text(GTK_EDITABLE(o->w->search_entry), q->str);
  gtk_popover_popdown(GTK_POPOVER(o->pop));
  g_signal_emit_by_name(o->w->search_entry, "activate");
  g_string_free(q, TRUE);
}

static gboolean unparent_idle(gpointer p) { if (gtk_widget_get_parent(p)) gtk_widget_unparent(p); g_object_unref(p); return G_SOURCE_REMOVE; }
static void pop_closed(GtkPopover *p, gpointer d) { g_idle_add(unparent_idle, g_object_ref(p)); }

static GtkWidget *row(GtkWidget *grid, int r, const char *label, GtkWidget *w) {
  GtkWidget *l = gtk_label_new(label);
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_grid_attach(GTK_GRID(grid), l, 0, r, 1, 1);
  gtk_widget_set_hexpand(w, TRUE);
  gtk_grid_attach(GTK_GRID(grid), w, 1, r, 1, 1);
  return w;
}

static GtkWidget *entry(const char *ph) {
  GtkWidget *e = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(e), ph);
  return e;
}

GtkWidget *xp_search_options_popover(XpWindow *w) {
  Opts *o = g_new0(Opts, 1);
  o->w = w;
  o->pop = gtk_popover_new();
  gtk_widget_add_css_class(o->pop, "xp-search-pop");
  g_object_set_data_full(G_OBJECT(o->pop), "opts", o, g_free);
  g_signal_connect(o->pop, "closed", G_CALLBACK(pop_closed), NULL);
  GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_margin_start(v, 8); gtk_widget_set_margin_end(v, 8);
  gtk_widget_set_margin_top(v, 8); gtk_widget_set_margin_bottom(v, 8);
  GtkWidget *t = gtk_label_new("Advanced search");
  gtk_widget_add_css_class(t, "xp-big");
  gtk_label_set_xalign(GTK_LABEL(t), 0);
  gtk_box_append(GTK_BOX(v), t);

  GtkWidget *g = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(g), 6);
  gtk_grid_set_column_spacing(GTK_GRID(g), 12);
  int r = 0;
  o->content = row(g, r++, "Containing text", entry("words inside files"));
  o->kind = row(g, r++, "Kind", gtk_drop_down_new_from_strings(kinds));
  o->size = row(g, r++, "Size", gtk_drop_down_new_from_strings(sizes));
  o->date = row(g, r++, "Date modified", gtk_drop_down_new_from_strings(dates));
  o->ext = row(g, r++, "Extensions", entry("pdf,docx,odt"));
  o->regex = row(g, r++, "Name regex", entry("^IMG_\\d+\\.jpe?g$"));
  o->owner = row(g, r++, "Owner", entry("me, root or a user name"));
  o->depth = row(g, r++, "Max depth (0 = all)", gtk_spin_button_new_with_range(0, 64, 1));
  gtk_box_append(GTK_BOX(v), g);

  gtk_box_append(GTK_BOX(v), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
  gtk_box_append(GTK_BOX(v), check("Include hidden files and folders", &xp_set->search_hidden));
  gtk_box_append(GTK_BOX(v), check("Match case", &xp_set->search_case));
  gtk_box_append(GTK_BOX(v), check("Skip binary files when searching text", &xp_set->search_skip_binary));
  gtk_box_append(GTK_BOX(v), check("Also search /proc, /sys, /dev and /run", &xp_set->search_pseudo));
  GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_box_append(GTK_BOX(h), gtk_label_new("Read files up to (MB)"));
  GtkWidget *sp = gtk_spin_button_new_with_range(1, 4096, 1);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(sp), xp_set->search_max_mb);
  g_signal_connect(sp, "value-changed", G_CALLBACK(opt_spin), NULL);
  gtk_box_append(GTK_BOX(h), sp);
  gtk_box_append(GTK_BOX(v), h);

  GtkWidget *help = gtk_label_new(
    "  *.pdf   kind:image   size:>100MB   modified:week\n"
    "  content:\"some text\"   regex:^IMG   owner:root\n"
    "  perm:suid   perm:world-writable   empty:yes   depth:2\n"
    "  modified:2026-01-01..2026-06-30   size:10MB..1GB");
  gtk_widget_add_css_class(help, "dim-label");
  gtk_widget_add_css_class(help, "xp-mono");
  gtk_label_set_xalign(GTK_LABEL(help), 0);
  gtk_label_set_selectable(GTK_LABEL(help), TRUE);
  gtk_widget_set_focusable(help, FALSE);
  /* folded by default so the popover fits small windows */
  GtkWidget *exp = gtk_expander_new("Type these in the search box too");
  gtk_expander_set_child(GTK_EXPANDER(exp), help);
  gtk_box_append(GTK_BOX(v), exp);

  GtkWidget *go = gtk_button_new_with_label("Search");
  gtk_widget_add_css_class(go, "xp-accent");
  gtk_widget_set_halign(go, GTK_ALIGN_END);
  g_signal_connect(go, "clicked", G_CALLBACK(opts_search), o);
  gtk_box_append(GTK_BOX(v), go);
  gtk_popover_set_child(GTK_POPOVER(o->pop), v);
  gtk_popover_set_default_widget(GTK_POPOVER(o->pop), go);
  return o->pop;
}
