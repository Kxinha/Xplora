#include "xplora.h"
#include <sys/stat.h>
#include <pwd.h>
#include <grp.h>
#include <time.h>
#include <malloc.h>
#include <string.h>
#include <stdarg.h>

char *xp_format_size(guint64 b) {
  if (b < 1024) return g_strdup_printf("%" G_GUINT64_FORMAT " byte%s", b, b == 1 ? "" : "s");
  const char *u[] = {"KB", "MB", "GB", "TB", "PB"};
  double v = b / 1024.0; int i = 0;
  while (v >= 1024.0 && i < 4) { v /= 1024.0; i++; }
  return g_strdup_printf(v < 10 ? "%.2f %s" : v < 100 ? "%.1f %s" : "%.0f %s", v, u[i]);
}

char *xp_format_bytes_exact(guint64 b) {
  char *h = xp_format_size(b);
  /* digit grouping like Windows "1.2 MB (1,234,567 bytes)" */
  char raw[32]; g_snprintf(raw, sizeof raw, "%" G_GUINT64_FORMAT, b);
  GString *g = g_string_new(NULL);
  int n = strlen(raw);
  for (int i = 0; i < n; i++) {
    g_string_append_c(g, raw[i]);
    if ((n - i - 1) % 3 == 0 && i != n - 1) g_string_append_c(g, ',');
  }
  char *r = b < 1024 ? g_strdup_printf("%s byte%s", g->str, b == 1 ? "" : "s") : g_strdup_printf("%s (%s bytes)", h, g->str);
  g_free(h); g_string_free(g, TRUE);
  return r;
}

char *xp_format_time(gint64 t) {
  if (t <= 0) return g_strdup("");
  time_t tt = (time_t)t;
  struct tm tm;
  if (!localtime_r(&tt, &tm)) return g_strdup("");
  char buf[64];
  size_t n = strftime(buf, sizeof buf, "%x %H:%M", &tm);
  if (!n) return g_strdup("");
  if (g_utf8_validate(buf, (gssize)n, NULL)) return g_strndup(buf, n);
  return g_locale_to_utf8(buf, (gssize)n, NULL, NULL, NULL);
}

GFile *xp_info_file(GFileInfo *info) {
  return G_FILE(g_file_info_get_attribute_object(info, "standard::file"));
}

gboolean xp_info_is_dir(GFileInfo *info) {
  GFileType t = g_file_info_get_file_type(info);
  if (t == G_FILE_TYPE_DIRECTORY || t == G_FILE_TYPE_MOUNTABLE) return TRUE;
  if (t == G_FILE_TYPE_SYMBOLIC_LINK || xp_info_is_symlink(info)) {
    /* symlink to dir: GIO follows symlinks by default, type is the target type */
    return FALSE;
  }
  return FALSE;
}

gboolean xp_info_is_symlink(GFileInfo *info) {
  return g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_IS_SYMLINK) &&
         g_file_info_get_is_symlink(info);
}

gboolean xp_info_is_hidden(GFileInfo *info) {
  if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_IS_HIDDEN)) {
    if (g_file_info_get_is_hidden(info)) return TRUE;
  } else {
    const char *n = g_file_info_get_name(info);
    if (n && n[0] == '.') return TRUE;
  }
  if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_IS_BACKUP) &&
      g_file_info_get_is_backup(info))
    return TRUE;
  return FALSE;
}

char *xp_info_display_name(GFileInfo *info) {
  const char *n = g_file_info_get_display_name(info);
  if (!n) n = g_file_info_get_name(info);
  if (!n) n = "";
  if (xp_set->show_ext || xp_info_is_dir(info) || n[0] == '.') return g_strdup(n);
  const char *dot = strrchr(n, '.');
  if (!dot || dot == n) return g_strdup(n);
  return g_strndup(n, dot - n);
}

static GQuark q_key;
const char *xp_sort_key(GFileInfo *info) {
  if (!q_key) q_key = g_quark_from_static_string("xp-sortkey");
  const char *k = g_object_get_qdata(G_OBJECT(info), q_key);
  if (k) return k;
  const char *n = g_file_info_get_display_name(info);
  if (!n) n = g_file_info_get_name(info);
  char *key = g_utf8_collate_key_for_filename(n ? n : "", -1);
  g_object_set_qdata_full(G_OBJECT(info), q_key, key, g_free);
  return key;
}

const char *xp_info_content_type(GFileInfo *info) {
  if (!info) return NULL;
  const char *ct = g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE) ? g_file_info_get_content_type(info) : NULL;
  if (ct) return ct;
  ct = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_STANDARD_FAST_CONTENT_TYPE);
  if (ct && !strcmp(ct, "application/octet-stream") &&
      g_file_info_get_file_type(info) == G_FILE_TYPE_REGULAR) {
    /* the name says nothing (README, scripts): look inside, once */
    GFile *f = xp_info_file(info);
    GFileInfo *i = f && g_file_is_native(f) ? g_file_query_info(f, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE, 0, NULL, NULL) : NULL;
    const char *real = i ? g_file_info_get_content_type(i) : NULL;
    g_file_info_set_content_type(info, real ? real : ct);
    g_clear_object(&i);
    return g_file_info_get_content_type(info);
  }
  return ct;
}

static const char *special_icon(const char *path);

GIcon *xp_info_icon(GFileInfo *info) {
  if (!info) return g_themed_icon_new("text-x-generic");
  GIcon *ic = g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_ICON) ? g_file_info_get_icon(info) : NULL;
  if (ic) return g_object_ref(ic);
  static GHashTable *ic_cache;
  if (!ic_cache) ic_cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
  GFileType ft = g_file_info_get_file_type(info);
  if (ft == G_FILE_TYPE_DIRECTORY) {
    GFile *f = xp_info_file(info);
    const char *p = f ? g_file_peek_path(f) : NULL;
    const char *sp = p ? special_icon(p) : NULL;
    const char *name = sp ? sp : "folder";
    GIcon *c = g_hash_table_lookup(ic_cache, name);
    if (!c) { c = g_themed_icon_new(name); g_hash_table_insert(ic_cache, g_strdup(name), c); }
    return g_object_ref(c);
  }
  const char *ct = xp_info_content_type(info);
  const char *key = ct && *ct ? ct : "application/octet-stream";
  GIcon *c = g_hash_table_lookup(ic_cache, key);
  if (!c) {
    c = ct && *ct ? g_content_type_get_icon(ct) : g_themed_icon_new("text-x-generic");
    if (!c) c = g_themed_icon_new("text-x-generic");
    if (g_hash_table_size(ic_cache) > 512) g_hash_table_remove_all(ic_cache);
    g_hash_table_insert(ic_cache, g_strdup(key), c);
  }
  return g_object_ref(c);
}

static char *utf8_capitalize_first(const char *s) {
  if (!s || !*s) return g_strdup("");
  gunichar c = g_utf8_get_char(s);
  gunichar up = g_unichar_toupper(c);
  if (up == c) return g_strdup(s);
  char buf[8];
  int n = g_unichar_to_utf8(up, buf);
  const char *rest = g_utf8_next_char(s);
  GString *g = g_string_sized_new(n + strlen(rest) + 1);
  g_string_append_len(g, buf, n);
  g_string_append(g, rest);
  return g_string_free(g, FALSE);
}

static GHashTable *desc_cache;
const char *xp_type_desc(GFileInfo *info) {
  if (!desc_cache) desc_cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  GFileType ft = g_file_info_get_file_type(info);
  gboolean link = xp_info_is_symlink(info);
  guint32 mode = g_file_info_get_attribute_uint32(info, "unix::mode");
  if (ft == G_FILE_TYPE_DIRECTORY) return link ? "Folder link" : "File folder";
  if (ft == G_FILE_TYPE_SYMBOLIC_LINK) return "Broken link";
  if (ft == G_FILE_TYPE_SPECIAL || (mode && !S_ISREG(mode) && !S_ISDIR(mode) && !S_ISLNK(mode))) {
    if (S_ISSOCK(mode)) return "Socket";
    if (S_ISFIFO(mode)) return "Named pipe (FIFO)";
    if (S_ISBLK(mode)) return "Block device";
    if (S_ISCHR(mode)) return "Character device";
    return "Special file";
  }
  if (ft == G_FILE_TYPE_MOUNTABLE) return "Drive";
  if (ft == G_FILE_TYPE_SHORTCUT) return "Shortcut";
  const char *ct = xp_info_content_type(info);
  if (!ct) return "File";
  char kbuf[256];
  char *heap_k = NULL;
  const char *key;
  if (strlen(ct) + 2 < sizeof kbuf) {
    kbuf[0] = link ? 'L' : 'F';
    memcpy(kbuf + 1, ct, strlen(ct) + 1);
    key = kbuf;
  } else {
    heap_k = g_strdup_printf("%c%s", link ? 'L' : 'F', ct);
    key = heap_k;
  }
  const char *d = g_hash_table_lookup(desc_cache, key);
  if (!d) {
    char *desc = g_content_type_get_description(ct);
    char *cap = utf8_capitalize_first(desc ? desc : ct);
    char *v = link ? g_strdup_printf("%s (link)", cap) : cap;
    if (link) g_free(cap);
    g_free(desc);
    if (g_hash_table_size(desc_cache) > 512) g_hash_table_remove_all(desc_cache);
    g_hash_table_insert(desc_cache, heap_k ? heap_k : g_strdup(key), v);
    return v;
  }
  g_free(heap_k);
  return d;
}

char *xp_perm_string(guint32 m) {
  char s[11];
  s[0] = S_ISDIR(m) ? 'd' : S_ISLNK(m) ? 'l' : S_ISSOCK(m) ? 's' : S_ISFIFO(m) ? 'p' :
         S_ISBLK(m) ? 'b' : S_ISCHR(m) ? 'c' : '-';
  const char *rwx = "rwxrwxrwx";
  for (int i = 0; i < 9; i++) s[i + 1] = (m & (1 << (8 - i))) ? rwx[i] : '-';
  if (m & S_ISUID) s[3] = (m & S_IXUSR) ? 's' : 'S';
  if (m & S_ISGID) s[6] = (m & S_IXGRP) ? 's' : 'S';
  if (m & S_ISVTX) s[9] = (m & S_IXOTH) ? 't' : 'T';
  s[10] = 0;
  return g_strdup(s);
}

char *xp_owner_name(guint32 id, gboolean group) {
  static GHashTable *cu, *cg;
  GHashTable **c = group ? &cg : &cu;
  if (!*c) *c = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
  const char *v = g_hash_table_lookup(*c, GUINT_TO_POINTER(id + 1));
  if (v) return g_strdup(v);
  char *n = NULL;
  if (group) { struct group *g = getgrgid(id); if (g) n = g_strdup(g->gr_name); }
  else { struct passwd *p = getpwuid(id); if (p) n = g_strdup(p->pw_name); }
  if (!n) n = g_strdup_printf("%u", id);
  g_hash_table_insert(*c, GUINT_TO_POINTER(id + 1), g_strdup(n));
  return n;
}

const char *xp_user_dir(GUserDirectory d) {
  const char *p = g_get_user_special_dir(d);
  return p ? p : g_get_home_dir();
}

gboolean xp_loc_is_special(const char *loc) {
  return loc && g_str_has_prefix(loc, "xplora:");
}

GFile *xp_loc_file(const char *loc) {
  if (!loc || xp_loc_is_special(loc)) return NULL;
  return g_file_new_for_uri(loc);
}

char *xp_loc_for_file(GFile *f) { return g_file_get_uri(f); }

char *xp_file_display_path(GFile *f) {
  /* network places show their address, not the gvfs-fuse path under /run/user */
  if (!g_file_is_native(f) && !g_file_has_uri_scheme(f, "file")) return g_file_get_parse_name(f);
  char *p = g_file_get_path(f);
  return p ? p : g_file_get_parse_name(f);
}

char *xp_loc_title(const char *loc) {
  if (!loc) return g_strdup("");
  if (!strcmp(loc, LOC_HOME)) return g_strdup("Home");
  if (!strcmp(loc, LOC_THISPC)) return g_strdup("This PC");
  if (!strcmp(loc, LOC_TRASH)) return g_strdup("Recycle Bin");
  if (g_str_has_prefix(loc, LOC_SEARCH)) return g_strdup("Search results");
  if (g_str_has_prefix(loc, LOC_DU)) return g_strdup("Disk usage");
  if (!strcmp(loc, LOC_CONNECT)) return g_strdup("Connect to server");
  if (xp_net_is_remote(loc)) return xp_net_title(loc);   /* no network round trip */
  GFile *f = g_file_new_for_uri(loc);
  char *path = g_file_get_path(f);
  char *r = NULL, *inner = NULL;
  GFile *arc = xp_archive_view_source(f, &inner);
  if (arc && inner && !*inner) r = g_file_get_basename(arc);
  if (arc) g_object_unref(arc);
  g_free(inner);
  if (path && !r) {
    if (!strcmp(path, "/")) r = g_strdup("File System (/)");
    else if (!strcmp(path, g_get_home_dir())) r = g_strdup(g_get_user_name());
    else r = g_filename_display_basename(path);
  }
  if (!r) {
    GFileInfo *i = g_file_query_info(f, "standard::display-name", 0, NULL, NULL);
    if (i) { r = g_strdup(g_file_info_get_display_name(i)); g_object_unref(i); }
    else r = g_file_get_basename(f);
  }
  g_free(path); g_object_unref(f);
  return r ? r : g_strdup(loc);
}

static const char *special_icon(const char *path) {
  struct { GUserDirectory d; const char *icon; } map[] = {
    {G_USER_DIRECTORY_DESKTOP, "user-desktop"}, {G_USER_DIRECTORY_DOCUMENTS, "folder-documents"},
    {G_USER_DIRECTORY_DOWNLOAD, "folder-download"}, {G_USER_DIRECTORY_MUSIC, "folder-music"},
    {G_USER_DIRECTORY_PICTURES, "folder-pictures"}, {G_USER_DIRECTORY_VIDEOS, "folder-videos"},
    {G_USER_DIRECTORY_TEMPLATES, "folder-templates"}, {G_USER_DIRECTORY_PUBLIC_SHARE, "folder-publicshare"},
  };
  for (guint i = 0; i < G_N_ELEMENTS(map); i++) {
    const char *p = g_get_user_special_dir(map[i].d);
    if (p && !strcmp(p, path) && strcmp(p, g_get_home_dir())) return map[i].icon;
  }
  if (!strcmp(path, g_get_home_dir())) return "user-home";
  if (!strcmp(path, "/")) return "drive-harddisk";
  return NULL;
}

GIcon *xp_loc_icon(const char *loc) {
  if (!loc) return g_themed_icon_new("folder");
  if (!strcmp(loc, LOC_HOME)) return g_themed_icon_new("go-home");
  if (!strcmp(loc, LOC_THISPC)) return g_themed_icon_new("computer");
  if (!strcmp(loc, LOC_TRASH)) return g_themed_icon_new("user-trash");
  if (g_str_has_prefix(loc, LOC_SEARCH)) return g_themed_icon_new("system-search");
  if (g_str_has_prefix(loc, LOC_DU)) return g_themed_icon_new("drive-harddisk");
  if (g_str_has_prefix(loc, "network:")) return g_themed_icon_new("network-workgroup");
  if (xp_net_is_remote(loc)) {
    GUri *u = g_uri_parse(loc, G_URI_FLAGS_NONE, NULL);
    const char *path = u ? g_uri_get_path(u) : "";
    gboolean root = !*path || !strcmp(path, "/");
    if (u) g_uri_unref(u);
    return g_themed_icon_new(root ? "folder-remote" : "folder");
  }
  GFile *f = g_file_new_for_uri(loc);
  char *p = g_file_get_path(f);
  g_object_unref(f);
  const char *ic = p ? special_icon(p) : NULL;
  g_free(p);
  return g_themed_icon_new(ic ? ic : "folder");
}

gboolean xp_is_text_type(const char *ct) {
  if (!ct) return FALSE;
  if (g_content_type_is_a(ct, "text/plain")) return TRUE;
  static const char *extra[] = {"application/json", "application/xml", "application/x-shellscript",
    "application/javascript", "application/x-desktop", "application/toml", "application/x-yaml",
    "application/sql", "application/x-perl", "application/x-ruby", "application/x-php", NULL};
  for (int i = 0; extra[i]; i++) if (g_content_type_is_a(ct, extra[i])) return TRUE;
  return g_str_has_prefix(ct, "text/");
}

/* ---- name helpers ---- */
char *xp_unique_name(GFile *dir, const char *name) {
  GFile *c = g_file_get_child(dir, name);
  gboolean ex = g_file_query_exists(c, NULL);
  g_object_unref(c);
  if (!ex) return g_strdup(name);
  const char *dot = strrchr(name, '.');
  if (!dot || dot == name) dot = name + strlen(name);
  /* keep multi extensions like .tar.gz */
  if (dot > name) {
    const char *d2 = g_strrstr_len(name, dot - name, ".");
    if (d2 && d2 != name && (g_str_has_prefix(d2, ".tar"))) dot = d2;
  }
  char *base = g_strndup(name, dot - name);
  for (int i = 2; i < 100000; i++) {
    char *n = g_strdup_printf("%s (%d)%s", base, i, dot);
    GFile *cc = g_file_get_child(dir, n);
    gboolean e = g_file_query_exists(cc, NULL);
    g_object_unref(cc);
    if (!e) { g_free(base); return n; }
    g_free(n);
  }
  g_free(base);
  return g_strdup(name);
}

/* ---- Windows style input aliases ---- */
static char *xdg(GUserDirectory d) { return g_strdup(xp_user_dir(d)); }

static char *find_exe(const char *const *names) {
  for (int i = 0; names[i]; i++) {
    char *p = g_find_program_in_path(names[i]);
    if (p) { g_free(p); return g_strdup(names[i]); }
  }
  return NULL;
}

static char *expand_percent(const char *in) {
  /* %VAR% and $VAR / ${VAR} expansion with Windows names mapped */
  GString *o = g_string_new(NULL);
  const char *home = g_get_home_dir();
  for (const char *p = in; *p; ) {
    if (*p == '%') {
      const char *e = strchr(p + 1, '%');
      if (e && e > p + 1) {
        char *var = g_ascii_strup(p + 1, e - p - 1);
        const char *val = NULL; char *tmp = NULL;
        if (!strcmp(var, "USERPROFILE") || !strcmp(var, "HOMEPATH") || !strcmp(var, "HOME")) val = home;
        else if (!strcmp(var, "HOMEDRIVE") || !strcmp(var, "SYSTEMDRIVE")) val = "";
        else if (!strcmp(var, "APPDATA")) val = g_get_user_config_dir();
        else if (!strcmp(var, "LOCALAPPDATA")) val = g_get_user_data_dir();
        else if (!strcmp(var, "TEMP") || !strcmp(var, "TMP")) val = g_get_tmp_dir();
        else if (!strcmp(var, "PROGRAMFILES") || !strcmp(var, "PROGRAMFILES(X86)") || !strcmp(var, "PROGRAMW6432")) val = "/usr";
        else if (!strcmp(var, "PROGRAMDATA") || !strcmp(var, "ALLUSERSPROFILE")) val = "/var/lib";
        else if (!strcmp(var, "WINDIR") || !strcmp(var, "SYSTEMROOT")) val = "/usr";
        else if (!strcmp(var, "PUBLIC")) val = xp_user_dir(G_USER_DIRECTORY_PUBLIC_SHARE);
        else if (!strcmp(var, "USERNAME")) val = g_get_user_name();
        else if (!strcmp(var, "COMPUTERNAME")) val = g_get_host_name();
        else { tmp = g_strndup(p + 1, e - p - 1); val = g_getenv(tmp); }
        g_free(tmp);
        g_free(var);
        if (val) { g_string_append(o, val); p = e + 1; continue; }
      }
    } else if (*p == '$' && (g_ascii_isalpha(p[1]) || p[1] == '_' || p[1] == '{')) {
      const char *s = p + 1; gboolean br = *s == '{'; if (br) s++;
      const char *e = s; while (g_ascii_isalnum(*e) || *e == '_') e++;
      char *name = g_strndup(s, e - s);
      const char *val = g_getenv(name);
      g_free(name);
      if (br && *e == '}') e++;
      if (val) { g_string_append(o, val); p = e; continue; }
    }
    g_string_append_c(o, *p++);
  }
  return g_string_free(o, FALSE);
}

static char *loc_from_path(const char *path) {
  GFile *f = g_file_new_for_path(path);
  char *u = g_file_get_uri(f);
  g_object_unref(f);
  return u;
}

/* Turns what the user typed in the address bar into a location (uri or
 * xplora:) or a command to run in the current folder. */
char *xp_resolve_input(const char *text, const char *cwd_loc, char **command) {
  *command = NULL;
  char *t = g_strstrip(g_strdup(text ? text : ""));
  if (!*t) { g_free(t); return NULL; }
  char *low = g_utf8_casefold(t, -1);
  char *res = NULL;
  struct { const char *k; const char *loc; } names[] = {
    {"this pc", LOC_THISPC}, {"computer", LOC_THISPC}, {"my computer", LOC_THISPC}, {"este computador", LOC_THISPC},
    {"recycle bin", LOC_TRASH}, {"trash", LOC_TRASH}, {"lixeira", LOC_TRASH}, {"shell:recyclebinfolder", LOC_TRASH},
    {"home", LOC_HOME}, {"início", LOC_HOME}, {"inicio", LOC_HOME}, {"quick access", LOC_HOME}, {"acesso rápido", LOC_HOME},
    {"shell:mycomputerfolder", LOC_THISPC}, {"shell:recent", LOC_HOME}, {"shell:home", LOC_HOME},
    {"::{20d04fe0-3aea-1069-a2d8-08002b30309d}", LOC_THISPC}, {"::{645ff040-5081-101b-9f08-00aa002f954e}", LOC_TRASH},
  };
  for (guint i = 0; i < G_N_ELEMENTS(names); i++)
    if (!strcmp(low, names[i].k)) { res = g_strdup(names[i].loc); goto out; }

  /* URIs (smb://, sftp://, file://, trash:// ...) */
  if (strstr(t, "://") || g_str_has_prefix(t, "file:")) {
    if (g_str_has_prefix(low, "trash:")) { res = g_strdup(LOC_TRASH); goto out; }
    GFile *f = g_file_new_for_uri(t); res = g_file_get_uri(f); g_object_unref(f); goto out;
  }
  /* UNC \\server\share */
  if (g_str_has_prefix(t, "\\\\")) {
    char *s = g_strdup(t + 2); g_strdelimit(s, "\\", '/');
    char *u = g_strdup_printf("smb://%s", s); g_free(s);
    GFile *f = g_file_new_for_uri(u); res = g_file_get_uri(f); g_object_unref(f); g_free(u); goto out;
  }
  /* shell: folders */
  if (g_str_has_prefix(low, "shell:")) {
    const char *k = low + 6;
    char *p = NULL;
    if (!strcmp(k, "desktop")) p = xdg(G_USER_DIRECTORY_DESKTOP);
    else if (!strcmp(k, "downloads")) p = xdg(G_USER_DIRECTORY_DOWNLOAD);
    else if (!strcmp(k, "personal") || !strcmp(k, "documents") || !strcmp(k, "mydocuments")) p = xdg(G_USER_DIRECTORY_DOCUMENTS);
    else if (!strcmp(k, "my pictures") || !strcmp(k, "pictures")) p = xdg(G_USER_DIRECTORY_PICTURES);
    else if (!strcmp(k, "my music") || !strcmp(k, "music")) p = xdg(G_USER_DIRECTORY_MUSIC);
    else if (!strcmp(k, "my video") || !strcmp(k, "videos")) p = xdg(G_USER_DIRECTORY_VIDEOS);
    else if (!strcmp(k, "templates")) p = xdg(G_USER_DIRECTORY_TEMPLATES);
    else if (!strcmp(k, "public")) p = xdg(G_USER_DIRECTORY_PUBLIC_SHARE);
    else if (!strcmp(k, "profile") || !strcmp(k, "userprofiles")) p = g_strdup(g_get_home_dir());
    else if (!strcmp(k, "startup") || !strcmp(k, "common startup")) p = g_build_filename(g_get_user_config_dir(), "autostart", NULL);
    else if (!strcmp(k, "appdata")) p = g_strdup(g_get_user_config_dir());
    else if (!strcmp(k, "local appdata") || !strcmp(k, "localappdata")) p = g_strdup(g_get_user_data_dir());
    else if (!strcmp(k, "cache") || !strcmp(k, "internetcache")) p = g_strdup(g_get_user_cache_dir());
    else if (!strcmp(k, "appsfolder") || !strcmp(k, "programs") || !strcmp(k, "start menu")) p = g_strdup("/usr/share/applications");
    else if (!strcmp(k, "fonts")) p = g_strdup("/usr/share/fonts");
    else if (!strcmp(k, "programfiles") || !strcmp(k, "windows")) p = g_strdup("/usr");
    else if (!strcmp(k, "system") || !strcmp(k, "systemx86")) p = g_strdup("/usr/lib");
    else if (!strcmp(k, "sendto")) p = g_build_filename(g_get_user_data_dir(), "applications", NULL);
    else if (!strcmp(k, "temp")) p = g_strdup(g_get_tmp_dir());
    if (p) { res = loc_from_path(p); g_free(p); goto out; }
  }
  {
    /* Windows commands typed in the address bar */
    struct { const char *k; const char *const progs[8]; } cmds[] = {
      {"cmd", {"@terminal", NULL}}, {"powershell", {"@terminal", NULL}}, {"pwsh", {"@terminal", NULL}},
      {"wt", {"@terminal", NULL}}, {"terminal", {"@terminal", NULL}}, {"bash", {"@terminal", NULL}},
      {"notepad", {"kate", "kwrite", "gnome-text-editor", "gedit", "mousepad", "xed", NULL}},
      {"taskmgr", {"procforge", "plasma-systemmonitor", "gnome-system-monitor", "ksysguard", NULL}},
      {"control", {"systemsettings", "gnome-control-center", "xfce4-settings-manager", NULL}},
      {"control panel", {"systemsettings", "gnome-control-center", NULL}},
      {"calc", {"kcalc", "gnome-calculator", "galculator", "qalculate-gtk", NULL}},
      {"mspaint", {"kolourpaint", "pinta", "drawing", "gimp", NULL}},
      {"explorer", {"@xplora", NULL}}, {"devmgmt.msc", {"kinfocenter", "hardinfo", NULL}},
      {"diskmgmt.msc", {"partitionmanager", "gnome-disks", "gparted", NULL}},
      {"msinfo32", {"kinfocenter", "hardinfo2", NULL}},
    };
    for (guint i = 0; i < G_N_ELEMENTS(cmds); i++) {
      if (strcmp(low, cmds[i].k)) continue;
      if (!strcmp(cmds[i].progs[0], "@terminal")) { *command = g_strdup("@terminal"); goto out; }
      if (!strcmp(cmds[i].progs[0], "@xplora")) { *command = g_strdup("@xplora"); goto out; }
      char *e = find_exe(cmds[i].progs);
      if (e) { *command = e; goto out; }
    }
  }
  {
    /* path forms */
    char *p = expand_percent(t);
    char *w = NULL;
    /* Windows drive paths: C:\Users\x -> /home/x, C:\ -> / */
    if (g_ascii_isalpha(p[0]) && p[1] == ':' && (p[2] == 0 || p[2] == '\\' || p[2] == '/')) {
      char *rest = g_strdup(p + 2); g_strdelimit(rest, "\\", '/');
      if (g_ascii_strncasecmp(rest, "/users", 6) == 0 && (rest[6] == 0 || rest[6] == '/'))
        w = g_strconcat("/home", rest + 6, NULL);
      else if (g_ascii_strncasecmp(rest, "/program files", 14) == 0)
        w = g_strdup("/usr");
      else if (g_ascii_strncasecmp(rest, "/windows", 8) == 0)
        w = g_strdup("/usr");
      else w = g_strdup(*rest ? rest : "/");
      g_free(rest);
    } else if (strchr(p, '\\') && !strchr(p, '/')) {
      w = g_strdup(p); g_strdelimit(w, "\\", '/');
    } else w = g_strdup(p);
    g_free(p);
    if (w[0] == '~' && (w[1] == 0 || w[1] == '/')) {
      char *x = g_strconcat(g_get_home_dir(), w + 1, NULL); g_free(w); w = x;
    }
    char *abs = NULL;
    if (g_path_is_absolute(w)) abs = g_canonicalize_filename(w, NULL);
    else {
      GFile *cwd = xp_loc_file(cwd_loc);
      char *cp = cwd ? g_file_get_path(cwd) : NULL;
      if (cwd) g_object_unref(cwd);
      if (cp) {
        abs = g_canonicalize_filename(w, cp);
        if (!g_file_test(abs, G_FILE_TEST_EXISTS)) { g_free(abs); abs = NULL; }
      }
      g_free(cp);
      if (!abs) {
        /* known folder names, english and portuguese */
        struct { const char *k; GUserDirectory d; } kn[] = {
          {"desktop", G_USER_DIRECTORY_DESKTOP}, {"área de trabalho", G_USER_DIRECTORY_DESKTOP},
          {"downloads", G_USER_DIRECTORY_DOWNLOAD}, {"documents", G_USER_DIRECTORY_DOCUMENTS},
          {"documentos", G_USER_DIRECTORY_DOCUMENTS}, {"pictures", G_USER_DIRECTORY_PICTURES},
          {"imagens", G_USER_DIRECTORY_PICTURES}, {"music", G_USER_DIRECTORY_MUSIC},
          {"músicas", G_USER_DIRECTORY_MUSIC}, {"musicas", G_USER_DIRECTORY_MUSIC},
          {"videos", G_USER_DIRECTORY_VIDEOS}, {"vídeos", G_USER_DIRECTORY_VIDEOS},
        };
        for (guint i = 0; i < G_N_ELEMENTS(kn); i++)
          if (!strcmp(low, kn[i].k)) { abs = g_strdup(xp_user_dir(kn[i].d)); break; }
      }
      if (!abs) {
        /* a program in PATH runs like in the Windows address bar */
        char *first = g_strdup(w); char *sp = strchr(first, ' '); if (sp) *sp = 0;
        char *exe = g_find_program_in_path(first);
        if (exe) { *command = g_strdup(w); g_free(exe); g_free(first); g_free(w); goto out; }
        g_free(first);
      }
    }
    if (abs && !g_file_test(abs, G_FILE_TEST_EXISTS)) {
      /* a path inside an archive that is open as a folder: a.zip/docs */
      char *v = xp_archive_map_virtual(abs);
      if (v) { res = v; g_free(abs); abs = NULL; }
    }
    if (abs) res = loc_from_path(abs);
    g_free(abs); g_free(w);
  }
out:
  g_free(low); g_free(t);
  return res;
}

/* ---- launching ---- */
/* Programs started from Xplora must not inherit what Xplora set only for itself
 * (the cairo renderer, the AppImage's private library settings). */
/* variables Xplora changed for itself, given back as they were to programs it starts */
static struct { const char *name; char *orig; } own_env[4];
static int n_own_env;
void xp_env_override(const char *name, const char *value) {
  if (n_own_env >= (int)G_N_ELEMENTS(own_env)) return;
  own_env[n_own_env].name = name;
  own_env[n_own_env++].orig = g_strdup(g_getenv(name));
  g_setenv(name, value, TRUE);
}
char *xp_saved_gtk_theme;

/* Variables the AppImage sets only for its own GStreamer and GTK media module.
 * They stay set in Xplora (GStreamer starts the first time a video plays) and
 * are taken out for every program Xplora opens. */
static const char *const appimage_only[] = {"GST_PLUGIN_SYSTEM_PATH_1_0", "GST_PLUGIN_SCANNER_1_0",
                                            "GST_REGISTRY_1_0", "GTK_EXE_PREFIX", NULL};

/* A helper program (7z, pdftocairo, ffmpeg...): the system's own first, then the
 * copy bundled in the AppImage. */
char *xp_find_program(const char *name) {
  char *p = g_find_program_in_path(name);
  if (p || !xp_appdir) return p;
  p = g_build_filename(xp_appdir, "usr", "lib", "xplora", "bin", name, NULL);
  if (g_file_test(p, G_FILE_TEST_IS_EXECUTABLE)) return p;
  g_free(p);
  return NULL;
}

char **xp_child_environ(void) {
  char **e = g_get_environ();
  if (xp_appdir) for (int i = 0; appimage_only[i]; i++) e = g_environ_unsetenv(e, appimage_only[i]);
  for (int i = 0; i < n_own_env; i++)
    e = own_env[i].orig ? g_environ_setenv(e, own_env[i].name, own_env[i].orig, TRUE) : g_environ_unsetenv(e, own_env[i].name);
  if (xp_saved_gtk_theme) e = g_environ_setenv(e, "GTK_THEME", xp_saved_gtk_theme, TRUE);
  return e;
}

GAppLaunchContext *xp_launch_context(GtkWidget *w) {
  GdkDisplay *d = w ? gtk_widget_get_display(w) : gdk_display_get_default();
  GAppLaunchContext *c = G_APP_LAUNCH_CONTEXT(gdk_display_get_app_launch_context(d));
  for (int i = 0; i < n_own_env; i++) {
    if (own_env[i].orig) g_app_launch_context_setenv(c, own_env[i].name, own_env[i].orig);
    else g_app_launch_context_unsetenv(c, own_env[i].name);
  }
  if (xp_appdir) for (int i = 0; appimage_only[i]; i++) g_app_launch_context_unsetenv(c, appimage_only[i]);
  if (xp_saved_gtk_theme) g_app_launch_context_setenv(c, "GTK_THEME", xp_saved_gtk_theme);
  return c;
}

gboolean xp_spawn_in(const char *cmdline, const char *dir, GError **err) {
  int argc; char **argv;
  if (!g_shell_parse_argv(cmdline, &argc, &argv, err)) return FALSE;
  char **env = xp_child_environ();
  gboolean ok = g_spawn_async(dir, argv, env, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL |
                              G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, NULL, err);
  g_strfreev(argv); g_strfreev(env);
  return ok;
}

static char *kde_terminal(void) {
  GKeyFile *k = g_key_file_new();
  char *p = g_build_filename(g_get_user_config_dir(), "kdeglobals", NULL);
  char *t = NULL;
  if (g_key_file_load_from_file(k, p, 0, NULL))
    t = g_key_file_get_string(k, "General", "TerminalApplication", NULL);
  g_free(p); g_key_file_free(k);
  return t;
}

gboolean xp_open_terminal(const char *dir, GError **err) {
  char *cmd = NULL;
  if (xp_set->terminal && *xp_set->terminal) cmd = g_strdup(xp_set->terminal);
  if (!cmd) cmd = kde_terminal();
  if (!cmd && g_getenv("TERMINAL")) cmd = g_strdup(g_getenv("TERMINAL"));
  if (!cmd) {
    const char *const terms[] = {"xdg-terminal-exec", "konsole", "gnome-terminal", "kgx", "kitty", "alacritty",
                                 "foot", "wezterm", "xfce4-terminal", "tilix", "xterm", NULL};
    cmd = find_exe(terms);
  }
  if (!cmd) { g_set_error(err, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "No terminal emulator found"); return FALSE; }
  gboolean ok = xp_spawn_in(cmd, dir, err);
  g_free(cmd);
  return ok;
}

GdkTexture *xp_texture_from_pixbuf(GdkPixbuf *pb) {
  if (!pb) return NULL;
  int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
  if (w <= 0 || h <= 0) return NULL;
  gboolean a = gdk_pixbuf_get_has_alpha(pb);
  GBytes *b = g_bytes_new_with_free_func(gdk_pixbuf_read_pixels(pb),
                (gsize)gdk_pixbuf_get_rowstride(pb) * (gsize)(h - 1) + (gsize)w * (gsize)gdk_pixbuf_get_n_channels(pb),
                g_object_unref, g_object_ref(pb));
  GdkTexture *t = gdk_memory_texture_new(w, h, a ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8, b,
                                         gdk_pixbuf_get_rowstride(pb));
  g_bytes_unref(b);
  return t;
}

static guint trim_src;
static gboolean trim_now(gpointer d) { trim_src = 0; malloc_trim(0); return G_SOURCE_REMOVE; }
void xp_trim_memory(void) {
  if (trim_src) g_source_remove(trim_src);
  trim_src = g_timeout_add_full(G_PRIORITY_LOW, 1200, trim_now, NULL, NULL);
}

GVolumeMonitor *xp_volume_monitor(void) {
  static GVolumeMonitor *vm;
  if (!vm) vm = g_volume_monitor_get();
  return vm;
}

/* Context menus are built per click and dropped when they close. GTK closes the
 * menu before it runs the clicked item's action, and that action is looked up
 * through the menu's place in the window: removing the menu right away left
 * items like Properties doing nothing. So it goes once GTK is done. */
static gboolean unparent_now(gpointer p) {
  if (gtk_widget_get_parent(p)) gtk_widget_unparent(p);
  g_object_unref(p);
  return G_SOURCE_REMOVE;
}
static void popover_closed(GtkPopover *p, gpointer u) { g_idle_add(unparent_now, g_object_ref(p)); }
void xp_popover_drop_on_close(GtkWidget *pop) { g_signal_connect(pop, "closed", G_CALLBACK(popover_closed), NULL); }

/* GTK clips a column title hard ("Date mo"); give the title labels an ellipsis */
static void ellipsize_labels(GtkWidget *w) {
  for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
    if (GTK_IS_LABEL(c)) {
      if (gtk_label_get_ellipsize(GTK_LABEL(c)) != PANGO_ELLIPSIZE_END) gtk_label_set_ellipsize(GTK_LABEL(c), PANGO_ELLIPSIZE_END);
    } else ellipsize_labels(c);
  }
}

void xp_colview_ellipsize_titles(GtkWidget *colview) {
  for (GtkWidget *h = colview ? gtk_widget_get_first_child(colview) : NULL; h; h = gtk_widget_get_next_sibling(h))
    if (!g_strcmp0(gtk_widget_get_css_name(h), "header")) { ellipsize_labels(h); break; }
}
