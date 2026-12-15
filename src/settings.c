#include "xplora.h"
#include <string.h>

static XpSettings S;
XpSettings *xp_set = &S;

static char *cfg_path(void) {
  return g_build_filename(g_get_user_config_dir(), "xplora", "settings.ini", NULL);
}
static char *hist_path(void) {
  return g_build_filename(g_get_user_state_dir(), "xplora", "frequent", NULL);
}

#define GETB(grp, key, def) do { GError *_e = NULL; gboolean _v = g_key_file_get_boolean(k, grp, #key, &_e); S.key = _e ? (g_error_free(_e), (def)) : _v; } while (0)
#define GETI(grp, key, def) do { GError *_e = NULL; int _v = g_key_file_get_integer(k, grp, #key, &_e); S.key = _e ? (g_error_free(_e), (def)) : _v; } while (0)
#define GETS(grp, key, def) do { g_free(S.key); S.key = g_key_file_get_string(k, grp, #key, NULL); if (!S.key) S.key = g_strdup(def); } while (0)

void xp_settings_load(void) {
  GKeyFile *k = g_key_file_new();
  char *p = cfg_path();
  g_key_file_load_from_file(k, p, G_KEY_FILE_NONE, NULL);
  g_free(p);
  GETS("general", start_loc, LOC_HOME);
  GETS("general", last_loc, "");
  GETB("general", restore_tabs, FALSE);
  GETB("general", single_click, FALSE);
  GETB("general", drag_hold, FALSE);
  GETB("general", track_recent, TRUE);
  GETB("general", confirm_trash, FALSE);
  GETS("general", terminal, "");
  GETB("general", check_updates, TRUE);
  GETS("general", skip_version, "");
  GETB("general", open_archives, TRUE);
  GETS("general", archive_fmt, "zip");
  GETI("general", archive_level, 3);
  GETS("general", archive_zip_method, "deflate");
  GETS("general", archive_7z_method, "lzma2");
  S.archive_level = CLAMP(S.archive_level, 0, 5);
  GETB("view", folder_sizes, TRUE);
  GETI("view", du_view, 0);
  S.du_view = CLAMP(S.du_view, 0, 3);
  GETI("view", du_style, 0);
  S.du_style = CLAMP(S.du_style, 0, 1);
  GETB("view", du_btrfs_real, TRUE);
  GETI("view", du_depth, 0);
  S.du_depth = CLAMP(S.du_depth, 0, 9);
  GETB("view", du_free, TRUE);
  GETS("view", du_cols, "");
  GETB("view", show_hidden, FALSE);
  GETB("view", show_ext, TRUE);
  GETB("view", dim_hidden, TRUE);
  GETB("view", folders_first, TRUE);
  GETB("view", compact, FALSE);
  GETB("view", preview_pane, FALSE);
  GETB("view", show_sys_mounts, FALSE);
  GETB("view", show_unmounted, TRUE);
  GETB("view", thumbnails, TRUE);
  GETB("view", show_perms_col, FALSE);
  GETB("view", show_owner_col, FALSE);
  GETB("view", show_created_col, FALSE);
  GETB("view", show_date_col, TRUE);
  GETB("view", show_type_col, TRUE);
  GETB("view", show_size_col, TRUE);
  GETB("view", tree, TRUE);
  GETI("view", tree_style, 0);
  S.tree_style = CLAMP(S.tree_style, 0, 1);
  GETI("view", ui_size, 0);
  S.ui_size = CLAMP(S.ui_size, 0, 2);
  GETI("view", details_icon, 18);
  S.details_icon = CLAMP(S.details_icon, 16, 64);
  GETI("view", media_volume, 100);
  S.media_volume = CLAMP(S.media_volume, 0, 100);
  GETI("view", default_view, XP_VIEW_DETAILS);
  if (S.default_view < XP_VIEW_XLARGE || S.default_view > XP_VIEW_CONTENT) S.default_view = XP_VIEW_DETAILS;
  GETI("theme", theme, 0);
  S.theme = CLAMP(S.theme, 0, 3);
  GETI("theme", look, 0);
  S.look = CLAMP(S.look, 0, 1);
  GETS("theme", accent, "");
  GETB("search", search_hidden, TRUE);
  GETB("search", search_case, FALSE);
  GETB("search", search_pseudo, FALSE);
  GETB("search", search_skip_binary, TRUE);
  GETI("search", search_max_mb, 64);
  S.search_max_mb = CLAMP(S.search_max_mb, 1, 4096);
  GETI("window", win_w, 1180);
  S.win_w = CLAMP(S.win_w, 480, 7680);
  GETI("window", win_h, 720);
  S.win_h = CLAMP(S.win_h, 360, 4320);
  GETB("window", maximized, FALSE);
  GETI("window", side_w, 230);
  S.side_w = CLAMP(S.side_w, 120, 800);
  GETI("window", preview_w, 320);
  S.preview_w = CLAMP(S.preview_w, 160, 1200);
  g_strfreev(S.pins);
  S.pins = g_key_file_get_string_list(k, "general", "pins", NULL, NULL);
  if (!S.pins) {
    /* default quick access like Windows */
    GUserDirectory d[] = {G_USER_DIRECTORY_DESKTOP, G_USER_DIRECTORY_DOWNLOAD, G_USER_DIRECTORY_DOCUMENTS,
                          G_USER_DIRECTORY_PICTURES, G_USER_DIRECTORY_MUSIC, G_USER_DIRECTORY_VIDEOS};
    GPtrArray *a = g_ptr_array_new();
    for (guint i = 0; i < G_N_ELEMENTS(d); i++) {
      const char *pp = g_get_user_special_dir(d[i]);
      if (!pp || !strcmp(pp, g_get_home_dir())) continue;
      GFile *f = g_file_new_for_path(pp);
      g_ptr_array_add(a, g_file_get_uri(f));
      g_object_unref(f);
    }
    g_ptr_array_add(a, NULL);
    S.pins = (char **)g_ptr_array_free(a, FALSE);
  }
  g_strfreev(S.collapsed);
  S.collapsed = g_key_file_get_string_list(k, "view", "collapsed", NULL, NULL);
  g_strfreev(S.col_order);
  S.col_order = g_key_file_get_string_list(k, "view", "col_order", NULL, NULL);
  g_strfreev(S.col_widths);
  S.col_widths = g_key_file_get_string_list(k, "view", "col_widths", NULL, NULL);
  g_strfreev(S.extra_cols);
  S.extra_cols = g_key_file_get_string_list(k, "view", "extra_cols", NULL, NULL);
  g_strfreev(S.session);
  S.session = g_key_file_get_string_list(k, "general", "session", NULL, NULL);
  g_strfreev(S.servers);
  S.servers = g_key_file_get_string_list(k, "network", "servers", NULL, NULL);
  g_key_file_free(k);
}

static guint save_src, hist_save_src;

void xp_settings_save(void) {
  if (save_src) { g_source_remove(save_src); save_src = 0; }
  GKeyFile *k = g_key_file_new();
#define PB(grp, key) g_key_file_set_boolean(k, grp, #key, S.key)
#define PI(grp, key) g_key_file_set_integer(k, grp, #key, S.key)
#define PS(grp, key) g_key_file_set_string(k, grp, #key, S.key ? S.key : "")
  PB("general", open_archives); PS("general", archive_fmt); PI("general", archive_level); PS("general", archive_zip_method); PS("general", archive_7z_method); PB("view", folder_sizes); PI("view", du_view); PI("view", du_style); PB("view", du_btrfs_real); PI("view", du_depth); PB("view", du_free); PS("view", du_cols);
  PS("general", start_loc); PS("general", last_loc); PB("general", restore_tabs);
  PB("general", single_click); PB("general", drag_hold); PB("general", track_recent); PB("general", confirm_trash);
  PS("general", terminal); PB("general", check_updates); PS("general", skip_version);
  if (S.pins) g_key_file_set_string_list(k, "general", "pins", (const char *const *)S.pins, g_strv_length(S.pins));
  if (S.session) g_key_file_set_string_list(k, "general", "session", (const char *const *)S.session, g_strv_length(S.session));
  if (S.servers && S.servers[0]) g_key_file_set_string_list(k, "network", "servers", (const char *const *)S.servers, g_strv_length(S.servers));
  PB("view", show_hidden); PB("view", show_ext); PB("view", dim_hidden); PB("view", folders_first);
  PB("view", compact); PB("view", preview_pane); PB("view", show_sys_mounts); PB("view", show_unmounted); PB("view", thumbnails);
  PB("view", show_perms_col); PB("view", show_owner_col); PB("view", show_created_col); PI("view", default_view);
  PB("view", show_date_col); PB("view", show_type_col); PB("view", show_size_col);
  PI("view", details_icon); PI("view", ui_size); PI("view", media_volume); PB("view", tree); PI("view", tree_style);
  g_key_file_set_string_list(k, "view", "collapsed", (const char *const *)(S.collapsed ? S.collapsed : (char *[]){NULL}),
                             S.collapsed ? g_strv_length(S.collapsed) : 0);
  if (S.col_order && S.col_order[0])
    g_key_file_set_string_list(k, "view", "col_order", (const char *const *)S.col_order, g_strv_length(S.col_order));
  if (S.col_widths && S.col_widths[0])
    g_key_file_set_string_list(k, "view", "col_widths", (const char *const *)S.col_widths, g_strv_length(S.col_widths));
  if (S.extra_cols && S.extra_cols[0])
    g_key_file_set_string_list(k, "view", "extra_cols", (const char *const *)S.extra_cols, g_strv_length(S.extra_cols));
  PI("theme", theme); PI("theme", look); PS("theme", accent);
  PB("search", search_hidden); PB("search", search_case); PB("search", search_pseudo);
  PB("search", search_skip_binary); PI("search", search_max_mb);
  PI("window", win_w); PI("window", win_h); PB("window", maximized); PI("window", side_w); PI("window", preview_w);
  char *p = cfg_path();
  char *dir = g_path_get_dirname(p);
  g_mkdir_with_parents(dir, 0700);
  gsize len = 0;
  char *data = g_key_file_to_data(k, &len, NULL);
  GError *e = NULL;
  if (data && !g_file_set_contents_full(p, data, len, G_FILE_SET_CONTENTS_NONE, 0600, &e)) {
    g_warning("save settings: %s", e->message); g_clear_error(&e);
  }
  g_free(data); g_free(dir); g_free(p);
  g_key_file_free(k);
}

static gboolean save_soon_cb(gpointer u) { save_src = 0; xp_settings_save(); return G_SOURCE_REMOVE; }
void xp_settings_save_soon(void) {
  if (save_src) g_source_remove(save_src);
  save_src = g_timeout_add(200, save_soon_cb, NULL);
}

/* ---- frequent folders (Windows "Frequent folders" on Home) ---- */
typedef struct { char *uri; int count; gint64 last; } Hist;
static GPtrArray *hist;

static void hist_free(Hist *h) { g_free(h->uri); g_free(h); }

static void hist_load(void) {
  if (hist) return;
  hist = g_ptr_array_new_with_free_func((GDestroyNotify)hist_free);
  char *p = hist_path(), *data = NULL;
  if (g_file_get_contents(p, &data, NULL, NULL)) {
    char **lines = g_strsplit(data, "\n", -1);
    for (int i = 0; lines[i]; i++) {
      char **f = g_strsplit(lines[i], "\t", 3);
      if (g_strv_length(f) == 3) {
        Hist *h = g_new0(Hist, 1);
        h->count = atoi(f[0]); h->last = g_ascii_strtoll(f[1], NULL, 10); h->uri = g_strdup(f[2]);
        g_ptr_array_add(hist, h);
      }
      g_strfreev(f);
    }
    g_strfreev(lines);
  }
  g_free(data); g_free(p);
}

static void hist_save_now(void) {
  if (hist_save_src) { g_source_remove(hist_save_src); hist_save_src = 0; }
  if (!hist) return;
  GString *s = g_string_new(NULL);
  for (guint i = 0; i < hist->len && i < 200; i++) {
    Hist *h = hist->pdata[i];
    g_string_append_printf(s, "%d\t%" G_GINT64_FORMAT "\t%s\n", h->count, h->last, h->uri);
  }
  char *p = hist_path(), *d = g_path_get_dirname(p);
  g_mkdir_with_parents(d, 0700);
  g_file_set_contents_full(p, s->str, s->len, G_FILE_SET_CONTENTS_NONE, 0600, NULL);
  g_free(d); g_free(p); g_string_free(s, TRUE);
}
static gboolean hist_save_cb(gpointer u) { hist_save_src = 0; hist_save_now(); return G_SOURCE_REMOVE; }
static void hist_save_soon(void) {
  if (!hist_save_src) hist_save_src = g_timeout_add_seconds(3, hist_save_cb, NULL);
}

void xp_settings_flush(void) {
  if (save_src) xp_settings_save();
  if (hist_save_src) hist_save_now();
}

static int hist_cmp(gconstpointer a, gconstpointer b, gpointer data) {
  const Hist *x = *(Hist **)a, *y = *(Hist **)b;
  gint64 now = *(const gint64 *)data;
  /* frecency: count weighted by recency (days), clamped against clock jumps */
  double ax = MAX(0.0, (double)(now - x->last)) / (86400.0 * 7.0);
  double ay = MAX(0.0, (double)(now - y->last)) / (86400.0 * 7.0);
  double sx = x->count / (1.0 + ax);
  double sy = y->count / (1.0 + ay);
  return sx < sy ? 1 : sx > sy ? -1 : 0;
}

void xp_history_visit(const char *loc) {
  if (!xp_set->track_recent || !loc || xp_loc_is_special(loc)) return;
  hist_load();
  gint64 now = g_get_real_time() / G_USEC_PER_SEC;
  for (guint i = 0; i < hist->len; i++) {
    Hist *h = hist->pdata[i];
    if (!strcmp(h->uri, loc)) { h->count++; h->last = now; goto done; }
  }
  Hist *h = g_new0(Hist, 1);
  h->uri = g_strdup(loc); h->count = 1; h->last = now;
  g_ptr_array_add(hist, h);
done:
  g_ptr_array_sort_with_data(hist, hist_cmp, &now);
  if (hist->len > 200) g_ptr_array_set_size(hist, 200);
  hist_save_soon();
}

GPtrArray *xp_history_frequent(int max) {
  hist_load();
  GPtrArray *r = g_ptr_array_new_with_free_func(g_free);
  for (guint i = 0; i < hist->len && (int)r->len < max; i++) {
    Hist *h = hist->pdata[i];
    GFile *f = g_file_new_for_uri(h->uri);
    if (!g_file_is_native(f) || g_file_query_exists(f, NULL)) g_ptr_array_add(r, g_strdup(h->uri));
    g_object_unref(f);
  }
  return r;
}

void xp_history_clear(void) {
  hist_load();
  g_ptr_array_set_size(hist, 0);
  hist_save_now();
  gtk_recent_manager_purge_items(gtk_recent_manager_get_default(), NULL);
}

gboolean xp_pin_has(const char *uri) {
  return S.pins && g_strv_contains((const char *const *)S.pins, uri);
}

void xp_pin_add(const char *uri) {
  if (xp_pin_has(uri)) return;
  guint n = S.pins ? g_strv_length(S.pins) : 0;
  S.pins = g_renew(char *, S.pins, n + 2);
  S.pins[n] = g_strdup(uri); S.pins[n + 1] = NULL;
  xp_settings_save();
}

void xp_pin_remove(const char *uri) {
  if (!S.pins) return;
  GPtrArray *a = g_ptr_array_new();
  for (int i = 0; S.pins[i]; i++)
    if (strcmp(S.pins[i], uri)) g_ptr_array_add(a, g_strdup(S.pins[i]));
  g_ptr_array_add(a, NULL);
  g_strfreev(S.pins);
  S.pins = (char **)g_ptr_array_free(a, FALSE);
  xp_settings_save();
}
