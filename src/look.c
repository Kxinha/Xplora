/* The "Windows 11" look: Xplora's own colourful icon set and the Selawik font
 * (Microsoft's open, Segoe UI compatible font, SIL OFL 1.1). Both live inside
 * the binary and are written at start to $XDG_RUNTIME_DIR/xplora (memory, gone at
 * logout, never in the user's files or searches), so any install method
 * (package, AppImage, ~/.local) works without extra files. */
#include "xplora.h"
#include <string.h>
#include <fontconfig/fontconfig.h>

#define WICONS "/io/github/kxinha/Xplora/wicons"
#define WFONTS "/io/github/kxinha/Xplora/fonts"

static char *cache_root(void) { return g_build_filename(g_get_user_runtime_dir(), "xplora", NULL); }

/* checksum of every file under a resource folder, so the cache is rewritten
 * only after an update changed something */
static char *res_sum(const char *res) {
  char **names = g_resources_enumerate_children(res, 0, NULL);
  if (!names) return NULL;
  GChecksum *c = g_checksum_new(G_CHECKSUM_SHA256);
  for (char **n = names; *n; n++) {
    char *p = g_build_path("/", res, *n, NULL);
    GBytes *b = g_resources_lookup_data(p, 0, NULL);
    if (b) {
      gsize len; const guchar *d = g_bytes_get_data(b, &len);
      g_checksum_update(c, (const guchar *)*n, -1);
      g_checksum_update(c, d, len);
      g_bytes_unref(b);
    }
    g_free(p);
  }
  g_strfreev(names);
  char *r = g_strdup(g_checksum_get_string(c));
  g_checksum_free(c);
  return r;
}

/* writes the resource folder into dir unless dir/.stamp already says it is current */
static gboolean extract(const char *res, const char *dir, const char *extra_stamp) {
  char *sum = res_sum(res);
  if (!sum) return FALSE;
  char *want = g_strconcat(sum, extra_stamp ? extra_stamp : "", NULL);
  char *stamp = g_build_filename(dir, ".stamp", NULL), *have = NULL;
  gboolean ok = g_file_get_contents(stamp, &have, NULL, NULL) && !strcmp(have, want);
  if (!ok && g_mkdir_with_parents(dir, 0700) == 0) {
    ok = TRUE;
    char **names = g_resources_enumerate_children(res, 0, NULL);
    for (char **n = names; n && *n; n++) {
      char *p = g_build_path("/", res, *n, NULL);
      GBytes *b = g_resources_lookup_data(p, 0, NULL);
      char *out = g_build_filename(dir, *n, NULL);
      gsize len;
      if (!b || !g_file_set_contents(out, g_bytes_get_data(b, &len), g_bytes_get_size(b), NULL)) ok = FALSE;
      if (b) g_bytes_unref(b);
      g_free(out); g_free(p);
    }
    g_strfreev(names);
    if (ok) g_file_set_contents(stamp, want, -1, NULL);
  }
  g_free(have); g_free(stamp); g_free(want); g_free(sum);
  return ok;
}

/* Icon theme "Xplora-Windows-<base>": our icons first, then the desktop's own
 * theme for everything we do not draw (toolbar symbols, app icons...).
 * Returns the theme name to use, or NULL when it could not be written. */
const char *xp_look_icon_theme(const char *base) {
  static GHashTable *done;
  if (!done) done = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  if (!base || !*base) base = "hicolor";
  const char *have = g_hash_table_lookup(done, base);
  if (have) return have;
  char *root = cache_root();
  char *icons = g_build_filename(root, "icons", NULL);
  char *name = g_strdup_printf("Xplora-Windows-%s", base);
  for (char *c = name; *c; c++) if (*c == '/' || *c == ',') *c = '_';
  char *tdir = g_build_filename(icons, name, NULL);
  char *sdir = g_build_filename(tdir, "scalable", NULL);
  char *index = g_strdup_printf(
    "[Icon Theme]\nName=Xplora Windows\nComment=Xplora's Windows 11 style icons over %s\n"
    "Inherits=%s,hicolor\nDirectories=scalable\n\n"
    "[scalable]\nSize=32\nMinSize=8\nMaxSize=512\nType=Scalable\n", base, base);
  gboolean ok = extract(WICONS, sdir, base);
  if (ok) {
    char *ip = g_build_filename(tdir, "index.theme", NULL), *old = NULL;
    if (!g_file_get_contents(ip, &old, NULL, NULL) || strcmp(old, index)) ok = g_file_set_contents(ip, index, -1, NULL);
    g_free(old); g_free(ip);
  }
  static gboolean path_added;
  if (ok && !path_added) {
    gtk_icon_theme_add_search_path(gtk_icon_theme_get_for_display(gdk_display_get_default()), icons);
    path_added = TRUE;
  }
  if (ok) g_hash_table_insert(done, g_strdup(base), g_strdup(name));
  g_free(index); g_free(sdir); g_free(tdir); g_free(name); g_free(icons); g_free(root);
  return ok ? g_hash_table_lookup(done, base) : NULL;
}

/* Selawik, registered for this process only (nothing is installed system wide).
 * Must run before the first text is laid out. */
void xp_look_register_fonts(void) {
  char *root = cache_root();
  char *dir = g_build_filename(root, "fonts", NULL);
  if (extract(WFONTS, dir, NULL)) FcConfigAppFontAddDir(NULL, (const FcChar8 *)dir);
  g_free(dir); g_free(root);
}
