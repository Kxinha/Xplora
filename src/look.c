/* The "Windows 11" look: Xplora's own colourful icon set and the Selawik font
 * (Microsoft's open, Segoe UI compatible font, SIL OFL 1.1). Both live inside
 * the binary and are written at start to $XDG_RUNTIME_DIR/xplora (memory, gone at
 * logout, never in the user's files or searches), so any install method
 * (package, AppImage, ~/.local) works without extra files. */
#include "xplora.h"
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <glib/gstdio.h>
#include <fontconfig/fontconfig.h>

#define WICONS "/io/github/kxinha/Xplora/wicons"
#define WFONTS "/io/github/kxinha/Xplora/fonts"

/* Icon names that share identical SVG artwork: symlinked instead of duplicated
 * inside the binary GResource. */
static const struct { const char *alias, *target; } icon_aliases[] = {
  {"application-x-desktop.svg",    "application-x-executable.svg"},
  {"text-plain.svg",               "text-x-generic.svg"},
  {"network-workgroup.svg",        "folder-remote.svg"},
  {"drive-removable-media-usb.svg","drive-removable-media.svg"},
  {"media-removable.svg",          "drive-removable-media.svg"},
  {"unknown.svg",                  "application-x-generic.svg"},
  {"drive-optical.svg",            "application-x-cd-image.svg"},
  {"media-optical.svg",            "application-x-cd-image.svg"},
  {"inode-directory.svg",          "folder.svg"},
};

static char *cache_root(void) { return g_build_filename(g_get_user_runtime_dir(), "xplora", NULL); }

/* Fast stamp based on version + executable size & mtime so warm starts never
 * decompress 40+ GResources and SHA-256 hash 170 KB on every launch. */
static char *fast_stamp(const char *tag) {
  struct stat st;
  if (stat("/proc/self/exe", &st) == 0)
    return g_strdup_printf("v2:%s:%" G_GINT64_FORMAT ":%" G_GINT64_FORMAT ":%s",
                           XP_VERSION, (gint64)st.st_size, (gint64)st.st_mtime, tag ? tag : "");
  return g_strdup_printf("v2:%s:%s", XP_VERSION, tag ? tag : "");
}

/* writes the resource folder into dir unless dir/.stamp already says it is current */
static gboolean extract(const char *res, const char *dir, const char *extra_stamp, gboolean with_aliases) {
  char *want = fast_stamp(extra_stamp);
  char *stamp = g_build_filename(dir, ".stamp", NULL), *have = NULL;
  gboolean ok = g_file_get_contents(stamp, &have, NULL, NULL) && !strcmp(have, want);
  if (!ok && g_mkdir_with_parents(dir, 0700) == 0) {
    /* clean any stale files (e.g. old OFL.txt in fonts/) before extracting */
    GDir *od = g_dir_open(dir, 0, NULL);
    if (od) {
      const char *en;
      while ((en = g_dir_read_name(od))) {
        char *ep = g_build_filename(dir, en, NULL);
        g_unlink(ep);
        g_free(ep);
      }
      g_dir_close(od);
    }
    ok = TRUE;
    char **names = g_resources_enumerate_children(res, 0, NULL);
    for (char **n = names; n && *n; n++) {
      char *p = g_build_path("/", res, *n, NULL);
      GBytes *b = g_resources_lookup_data(p, 0, NULL);
      char *out = g_build_filename(dir, *n, NULL);
      gsize len = 0;
      const char *data = b ? g_bytes_get_data(b, &len) : NULL;
      if (!data || !g_file_set_contents(out, data, len, NULL)) ok = FALSE;
      if (b) g_bytes_unref(b);
      g_free(out); g_free(p);
    }
    g_strfreev(names);
    if (ok && with_aliases) {
      for (guint i = 0; i < G_N_ELEMENTS(icon_aliases); i++) {
        char *dst = g_build_filename(dir, icon_aliases[i].alias, NULL);
        g_unlink(dst);
        if (symlink(icon_aliases[i].target, dst) != 0) ok = FALSE;
        g_free(dst);
      }
    }
    if (ok) g_file_set_contents(stamp, want, -1, NULL);
  }
  g_free(have); g_free(stamp); g_free(want);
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
  gboolean ok = extract(WICONS, sdir, base, TRUE);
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
  if (extract(WFONTS, dir, "fonts", FALSE)) {
    FcConfigAppFontAddDir(NULL, (const FcChar8 *)dir);
    /* Selawik's TrueType hinting lifts the top of letters 1 px above the box
     * GTK computes for the text. Under X11 cairo hints it, so when a label
     * changed or went away that row of pixels stayed on screen (dots above
     * "All levels" in Disk usage). Unhinted, as GTK draws it on Wayland. */
    static const char rule[] =
      "<?xml version=\"1.0\"?><!DOCTYPE fontconfig SYSTEM \"urn:fontconfig:fonts.dtd\"><fontconfig>"
      "<match target=\"font\"><test name=\"family\"><string>Selawik</string></test>"
      "<edit name=\"hinting\" mode=\"assign\"><bool>false</bool></edit></match></fontconfig>";
    FcConfigParseAndLoadFromMemory(FcConfigGetCurrent(), (const FcChar8 *)rule, FcFalse);
  }
  g_free(dir); g_free(root);
}
