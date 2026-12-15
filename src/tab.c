#include "xplora.h"
#include <string.h>
#include <gio/gdesktopappinfo.h>

/* Only what the list needs for every file. Icons, the real content type (which opens
 * files that have no extension) and thumbnails are looked up for the rows on screen
 * only: asking for them here cost megabytes and thousands of reads in a big folder. */
#define ATTRS "standard::name,standard::display-name,standard::type,standard::size," \
              "standard::fast-content-type,standard::is-hidden,standard::is-backup,standard::is-symlink," \
              "standard::symlink-target,time::modified,time::created,unix::mode,unix::uid,standard::target-uri"

static void load(XpTab *t);
static void setup_grid_factory(XpTab *t);
static void check_pending_select(XpTab *t);

/* ------------------------------------------------------- per folder view */
static GKeyFile *views_kf;
static char *views_path(void) { return g_build_filename(g_get_user_state_dir(), "xplora", "views.ini", NULL); }
static int view_for(const char *loc) {
  if (!views_kf) {
    views_kf = g_key_file_new();
    char *p = views_path();
    g_key_file_load_from_file(views_kf, p, 0, NULL);
    g_free(p);
  }
  if (loc && g_key_file_has_key(views_kf, "views", loc, NULL)) {
    int v = g_key_file_get_integer(views_kf, "views", loc, NULL);
    if (v >= XP_VIEW_XLARGE && v <= XP_VIEW_CONTENT) return v;
  }
  return xp_set->default_view;
}
static void view_remember(const char *loc, int mode) {
  if (!loc || g_str_has_prefix(loc, LOC_SEARCH)) return;
  view_for(NULL);
  if (mode == xp_set->default_view) g_key_file_remove_key(views_kf, "views", loc, NULL);
  else g_key_file_set_integer(views_kf, "views", loc, mode);
  char *p = views_path(), *d = g_path_get_dirname(p);
  g_mkdir_with_parents(d, 0700);
  g_key_file_save_to_file(views_kf, p, NULL);
  g_free(p); g_free(d);
}

/* ------------------------------------------------------- filter and sort */
static gboolean filter_func(gpointer item, gpointer data) {
  XpTab *t = data;
  GFileInfo *i = item;
  if (!t->is_search && !t->is_trash && !xp_set->show_hidden && xp_info_is_hidden(i))
    return FALSE;
  /* the portal's file filters read the content type from the info itself */
  if (t->win->picker_filter && !xp_info_is_dir(i)) xp_info_content_type(i);
  if (t->win->picker_filter && !xp_info_is_dir(i) &&
      !gtk_filter_match(GTK_FILTER(t->win->picker_filter), i)) return FALSE;
  if (t->filter_text && *t->filter_text) {
    char *n = g_utf8_casefold(g_file_info_get_display_name(i), -1);
    gboolean ok = strstr(n, t->filter_text) != NULL;
    g_free(n);
    if (!ok) return FALSE;
  }
  return TRUE;
}

static char *parent_path(GFileInfo *i) {
  GFile *f = xp_info_file(i);
  GFile *p = f ? g_file_get_parent(f) : NULL;
  char *s = p ? xp_file_display_path(p) : g_strdup("");
  if (p) g_object_unref(p);
  return s;
}

/* the size shown in the Size column; the folder's time comes from the listing, no stat per comparison */
static gint64 sort_size(GFileInfo *i) {
  if (!xp_set->folder_sizes || !xp_info_is_dir(i)) return g_file_info_get_size(i);
  GFile *f = xp_info_file(i);
  const char *p = f ? g_file_peek_path(f) : NULL;
  return p ? xp_foldersize_peek_fast(p, (gint64)g_file_info_get_attribute_uint64(i, "time::modified"), TRUE) : -1;
}

#define CMPV(a, b) ((a) < (b) ? -1 : (a) > (b) ? 1 : 0)
static int cmp_func(gconstpointer a, gconstpointer b, gpointer data) {
  XpTab *t = data;
  GFileInfo *x = (GFileInfo *)a, *y = (GFileInfo *)b;
  if (xp_set->folders_first) {
    gboolean dx = xp_info_is_dir(x), dy = xp_info_is_dir(y);
    if (dx != dy) return dx ? -1 : 1;
  }
  int r = 0;
  switch (t->sort_col) {
  case XP_COL_DATE:
    r = CMPV(g_file_info_get_attribute_uint64(x, "time::modified"), g_file_info_get_attribute_uint64(y, "time::modified"));
    break;
  case XP_COL_CREATED:
    r = CMPV(g_file_info_get_attribute_uint64(x, "time::created"), g_file_info_get_attribute_uint64(y, "time::created"));
    break;
  case XP_COL_SIZE: {
    gint64 sx = sort_size(x), sy = sort_size(y);
    r = CMPV(sx, sy);
    break;
  }
  case XP_COL_TYPE: r = g_utf8_collate(xp_type_desc(x), xp_type_desc(y)); break;
  case XP_COL_PERMS:
    r = CMPV(g_file_info_get_attribute_uint32(x, "unix::mode") & 07777, g_file_info_get_attribute_uint32(y, "unix::mode") & 07777);
    break;
  case XP_COL_OWNER: r = CMPV(g_file_info_get_attribute_uint32(x, "unix::uid"), g_file_info_get_attribute_uint32(y, "unix::uid")); break;
  case XP_COL_LOCATION: {
    char *px = parent_path(x), *py = parent_path(y);
    r = g_utf8_collate(px, py);
    g_free(px); g_free(py);
    break;
  }
  case XP_COL_DELETED: case XP_COL_ORIGIN: {
    const char *k = t->sort_col == XP_COL_DELETED ? "trash::deletion-date" : "trash::orig-path";
    const char *sx = g_file_info_get_attribute_string(x, k), *sy = g_file_info_get_attribute_string(y, k);
    r = g_strcmp0(sx, sy);
    break;
  }
  default: break;
  }
  if (!r) r = strcmp(xp_sort_key(x), xp_sort_key(y));
  return t->sort_desc ? -r : r;
}

void xp_tab_refilter(XpTab *t) {
  if (t->filter) gtk_filter_changed(GTK_FILTER(t->filter), GTK_FILTER_CHANGE_DIFFERENT);
}
void xp_tab_resort(XpTab *t) {
  if (t->sorter) gtk_sorter_changed(GTK_SORTER(t->sorter), GTK_SORTER_CHANGE_DIFFERENT);
}

void xp_tab_set_filter_text(XpTab *t, const char *s) {
  g_free(t->filter_text);
  t->filter_text = s && *s ? g_utf8_casefold(s, -1) : NULL;
  xp_tab_refilter(t);
}

/* ------------------------------------------------------------- helpers */
guint xp_tab_n_items(XpTab *t) { return g_list_model_get_n_items(G_LIST_MODEL(t->sel)); }

static gboolean on_files_page(XpTab *t) {
  const char *n = gtk_stack_get_visible_child_name(GTK_STACK(t->stack));
  return n && !strcmp(n, "files");
}

GList *xp_tab_selected_infos(XpTab *t) {
  if (!on_files_page(t)) return NULL;
  GtkBitset *bs = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(t->sel));
  GList *l = NULL;
  GtkBitsetIter it; guint pos;
  if (gtk_bitset_iter_init_first(&it, bs, &pos)) {
    do { l = g_list_prepend(l, g_list_model_get_item(G_LIST_MODEL(t->sel), pos)); }
    while (gtk_bitset_iter_next(&it, &pos));
  }
  gtk_bitset_unref(bs);
  return g_list_reverse(l);
}

GList *xp_tab_selected_files(XpTab *t) {
  GList *infos = xp_tab_selected_infos(t), *r = NULL;
  for (GList *l = infos; l; l = l->next) {
    GFile *f = xp_info_file(l->data);
    if (f) r = g_list_prepend(r, g_object_ref(f));
  }
  g_list_free_full(infos, g_object_unref);
  return g_list_reverse(r);
}

/* the preview pane and Quick Look also show files picked in Home > Recent files */
static gboolean on_home_page(XpTab *t) {
  const char *n = gtk_stack_get_visible_child_name(GTK_STACK(t->stack));
  return n && !strcmp(n, "home") && t->home_page;
}

GList *xp_tab_preview_infos(XpTab *t) {
  if (on_home_page(t)) return xp_home_selected_infos(t->home_page);
  return xp_tab_selected_infos(t);
}

void xp_tab_preview_step(XpTab *t, int dir) {
  if (on_home_page(t)) xp_home_select_step(t->home_page, dir);
  else xp_tab_select_step(t, dir);
}

GFile *xp_tab_dir(XpTab *t) {
  if (!t->loc || xp_loc_is_special(t->loc)) return NULL;
  return g_file_new_for_uri(t->loc);
}

static void scroll_to(XpTab *t, guint pos, gboolean select) {
  GtkListScrollFlags fl = GTK_LIST_SCROLL_FOCUS | (select ? GTK_LIST_SCROLL_SELECT : 0);
  if (t->mode == XP_VIEW_DETAILS) gtk_column_view_scroll_to(GTK_COLUMN_VIEW(t->colview), pos, NULL, fl, NULL);
  else gtk_grid_view_scroll_to(GTK_GRID_VIEW(t->gridview), pos, fl, NULL);
}

static int find_name(XpTab *t, const char *name) {
  guint n = xp_tab_n_items(t);
  int deeper = -1;   /* a match inside an opened folder counts only when the folder itself has none */
  for (guint i = 0; i < n; i++) {
    GFileInfo *inf = g_list_model_get_item(G_LIST_MODEL(t->sel), i);
    gboolean m = !g_strcmp0(g_file_info_get_name(inf), name);
    g_object_unref(inf);
    if (!m) continue;
    if (!t->tree_on) return i;
    GtkTreeListRow *r = gtk_tree_list_model_get_row(t->tree, i);
    guint d = r ? gtk_tree_list_row_get_depth(r) : 0;
    if (r) g_object_unref(r);
    if (!d) return i;
    if (deeper < 0) deeper = i;
  }
  return deeper;
}

/* Quick Look arrows: select the next (or previous) item alone */
void xp_tab_select_step(XpTab *t, int dir) {
  guint n = xp_tab_n_items(t);
  if (!n) return;
  GtkBitset *bs = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(t->sel));
  gint64 cur = gtk_bitset_is_empty(bs) ? -1 : (gint64)gtk_bitset_get_minimum(bs);
  gtk_bitset_unref(bs);
  gint64 pos = cur < 0 ? 0 : cur + dir;
  if (pos < 0) pos = n - 1;
  if (pos >= (gint64)n) pos = 0;
  gtk_selection_model_select_item(GTK_SELECTION_MODEL(t->sel), (guint)pos, TRUE);
  scroll_to(t, (guint)pos, FALSE);
}

void xp_tab_select_names(XpTab *t, const char *names) {
  char **v = g_strsplit(names, "|", -1);
  gtk_selection_model_unselect_all(GTK_SELECTION_MODEL(t->sel));
  int first = -1;
  for (int i = 0; v[i]; i++) {
    if (!*v[i]) continue;
    int p = find_name(t, v[i]);
    if (p >= 0) {
      gtk_selection_model_select_item(GTK_SELECTION_MODEL(t->sel), p, FALSE);
      if (first < 0) first = p;
    }
  }
  if (first >= 0) scroll_to(t, first, FALSE);
  g_strfreev(v);
}

void xp_tab_select_all(XpTab *t) { gtk_selection_model_select_all(GTK_SELECTION_MODEL(t->sel)); }
void xp_tab_select_none(XpTab *t) { gtk_selection_model_unselect_all(GTK_SELECTION_MODEL(t->sel)); }
void xp_tab_invert_selection(XpTab *t) {
  guint n = xp_tab_n_items(t);
  GtkBitset *cur = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(t->sel));
  GtkBitset *mask = gtk_bitset_new_range(0, n);
  GtkBitset *nw = gtk_bitset_new_range(0, n);
  gtk_bitset_subtract(nw, cur);
  gtk_selection_model_set_selection(GTK_SELECTION_MODEL(t->sel), nw, mask);
  gtk_bitset_unref(cur); gtk_bitset_unref(mask); gtk_bitset_unref(nw);
}

void xp_tab_focus(XpTab *t) {
  if (!on_files_page(t)) { gtk_widget_grab_focus(t->stack); return; }
  gtk_widget_grab_focus(t->mode == XP_VIEW_DETAILS ? t->colview : t->gridview);
}

/* ------------------------------------------------------------ cell widgets */
/* GTK4 does not draw GEmblemedIcon, so links get a real overlay like Windows shortcuts */
static GtkWidget *wrap_emblem(GtkWidget *img, int sz) {
  GtkWidget *ov = gtk_overlay_new();
  gtk_overlay_set_child(GTK_OVERLAY(ov), img);
  GtkWidget *emb = gtk_image_new_from_icon_name("xp-link-emblem");
  gtk_image_set_pixel_size(GTK_IMAGE(emb), MAX(9, sz / 3));
  gtk_widget_set_halign(emb, GTK_ALIGN_START);
  gtk_widget_set_valign(emb, GTK_ALIGN_END);
  gtk_widget_set_can_target(emb, FALSE);
  gtk_widget_set_visible(emb, FALSE);
  gtk_overlay_add_overlay(GTK_OVERLAY(ov), emb);
  g_object_set_data(G_OBJECT(img), "xp-emb", emb);
  gtk_widget_set_halign(ov, GTK_ALIGN_CENTER);
  gtk_widget_set_valign(ov, GTK_ALIGN_CENTER);
  return ov;
}

static void set_icon(GtkWidget *img, GFileInfo *i) {
  GIcon *ic = xp_info_icon(i);
  gtk_image_set_from_gicon(GTK_IMAGE(img), ic);
  g_object_unref(ic);
  GtkWidget *emb = g_object_get_data(G_OBJECT(img), "xp-emb");
  if (emb) gtk_widget_set_visible(emb, xp_info_is_symlink(i));
}

static void apply_item_classes(GtkWidget *w, GFileInfo *i) {
  gboolean hid = xp_set->dim_hidden && xp_info_is_hidden(i);
  if (hid) gtk_widget_add_css_class(w, "hidden-item"); else gtk_widget_remove_css_class(w, "hidden-item");
  GFile *f = xp_info_file(i);
  gboolean cut = FALSE;
  if (f) { char *u = g_file_get_uri(f); cut = xp_clip_is_cut(u); g_free(u); }
  if (cut) gtk_widget_add_css_class(w, "cut-item"); else gtk_widget_remove_css_class(w, "cut-item");
}

void xp_tab_refresh_items(XpTab *t) {
  /* re-apply hidden/cut state and names to visible rows */
  GHashTableIter it; gpointer k;
  g_hash_table_iter_init(&it, t->bound);
  while (g_hash_table_iter_next(&it, &k, NULL)) {
    GtkWidget *w = k;
    GtkListItem *li = g_object_get_data(G_OBJECT(w), "xp-li");
    GFileInfo *i = li ? gtk_list_item_get_item(li) : NULL;
    if (!i) continue;
    apply_item_classes(w, i);
    GtkWidget *lab = g_object_get_data(G_OBJECT(w), "xp-label");
    if (lab) { char *n = xp_info_display_name(i); gtk_label_set_text(GTK_LABEL(lab), n); g_free(n); }
    GtkWidget *tw = g_object_get_data(G_OBJECT(w), "xp-twisty");
    if (tw) gtk_widget_queue_draw(tw);
  }
}

static void bound_track(XpTab *t, GtkWidget *w, gboolean add) {
  if (add) g_hash_table_add(t->bound, w); else g_hash_table_remove(t->bound, w);
}

/* --- expandable folders (Details) ---
 * Like Dolphin and Directory Opus: an arrow before a folder opens it in place,
 * its items show indented under it, without leaving the folder. The tree wraps
 * the sorted list in passthrough mode, so every item is still a GFileInfo and
 * the rest of Xplora (selection, copy, delete, drag) works on them unchanged;
 * each opened folder gets its own monitored directory list, filtered and sorted
 * by the same filter and sorter as the folder itself. */
#define XP_TREE_INDENT 16
#define XP_TREE_MAX 50000     /* Expand all stops once this many items show */

static gboolean tree_wanted(XpTab *t) {
  return xp_set->tree && t->mode == XP_VIEW_DETAILS && !t->is_search && !t->is_trash && !t->store;
}

static GListModel *tree_children(gpointer item, gpointer data) {
  XpTab *t = data;
  GFileInfo *i = item;
  if (!t->tree_on || !xp_info_is_dir(i)) return NULL;
  if ((t->exp_all || t->exp_roots->len) && g_file_info_get_is_symlink(i)) return NULL;   /* links can loop */
  GFile *f = xp_info_file(i);
  if (!f) return NULL;
  GtkDirectoryList *dl = gtk_directory_list_new(ATTRS, f);
  gtk_directory_list_set_monitored(dl, TRUE);
  gtk_directory_list_set_io_priority(dl, G_PRIORITY_DEFAULT_IDLE);
  GtkFilterListModel *fm = gtk_filter_list_model_new(G_LIST_MODEL(dl), GTK_FILTER(g_object_ref(t->filter)));
  return G_LIST_MODEL(gtk_sort_list_model_new(G_LIST_MODEL(fm), GTK_SORTER(g_object_ref(t->sorter))));
}

static GtkTreeListRow *row_at(XpTab *t, guint pos) {
  return t->tree_on ? gtk_tree_list_model_get_row(t->tree, pos) : NULL;
}

static void exp_stop(XpTab *t) {
  t->exp_all = FALSE;
  g_ptr_array_set_size(t->exp_roots, 0);
  g_ptr_array_set_size(t->exp_queue, 0);
  if (t->exp_src) { g_source_remove(t->exp_src); t->exp_src = 0; }
  if (t->exp_quiet) { g_source_remove(t->exp_quiet); t->exp_quiet = 0; }
}

/* the row is under one of the folders the * key opened */
static gboolean exp_under_root(XpTab *t, GtkTreeListRow *row) {
  if (t->exp_all) return TRUE;
  GtkTreeListRow *r = g_object_ref(row);
  gboolean hit = FALSE;
  while (r && !hit) {
    gpointer it = gtk_tree_list_row_get_item(r);
    for (guint k = 0; k < t->exp_roots->len && !hit; k++) if (it == t->exp_roots->pdata[k]) hit = TRUE;
    if (it) g_object_unref(it);
    GtkTreeListRow *p = gtk_tree_list_row_get_parent(r);
    g_object_unref(r);
    r = p;
  }
  if (r) g_object_unref(r);
  return hit;
}

/* Nothing new showed up for a while: Expand all is over. Folders made or renamed
 * later stay closed, and links can be opened by hand again. */
static gboolean exp_quiet(gpointer d) {
  XpTab *t = d;
  t->exp_quiet = 0;
  t->exp_all = FALSE;
  g_ptr_array_set_size(t->exp_roots, 0);
  return G_SOURCE_REMOVE;
}

static gboolean exp_idle(gpointer d) {
  XpTab *t = d;
  t->exp_src = 0;
  if (t->exp_quiet) g_source_remove(t->exp_quiet);
  t->exp_quiet = g_timeout_add_seconds(4, exp_quiet, t);
  GPtrArray *q = t->exp_queue;
  t->exp_queue = g_ptr_array_new_with_free_func(g_object_unref);
  for (guint k = 0; k < q->len && t->tree_on && (t->exp_all || t->exp_roots->len); k++) {
    if (g_list_model_get_n_items(G_LIST_MODEL(t->tree)) > XP_TREE_MAX) {
      exp_stop(t);
      xp_toast(t->win, "Stopped opening folders: more than %d items are showing", XP_TREE_MAX);
      break;
    }
    GtkTreeListRow *row = q->pdata[k];
    GFileInfo *i = gtk_tree_list_row_get_item(row);
    if (!i) continue;   /* gone meanwhile */
    if (xp_info_is_dir(i) && !g_file_info_get_is_symlink(i) && !gtk_tree_list_row_get_expanded(row) && exp_under_root(t, row))
      gtk_tree_list_row_set_expanded(row, TRUE);
    g_object_unref(i);
  }
  g_ptr_array_unref(q);
  return G_SOURCE_REMOVE;
}

/* rows that show up while Expand all (or *) is on open too, on idle: expanding
 * from inside items-changed would reenter the model */
static void tree_items_changed(GListModel *m, guint pos, guint rem, guint add, XpTab *t) {
  if (!add || !t->tree_on || !(t->exp_all || t->exp_roots->len)) return;
  for (guint i = pos; i < pos + add; i++) {
    GtkTreeListRow *row = gtk_tree_list_model_get_row(t->tree, i);
    if (row) g_ptr_array_add(t->exp_queue, row);
  }
  if (!t->exp_src) t->exp_src = g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, exp_idle, t, NULL);
}

static void exp_queue_all(XpTab *t) {
  guint n = g_list_model_get_n_items(G_LIST_MODEL(t->tree));
  tree_items_changed(G_LIST_MODEL(t->tree), 0, 0, n, t);
}

/* show the tree in Details, the plain list elsewhere; the selection stays */
void xp_tab_tree_sync(XpTab *t) {
  gboolean want = tree_wanted(t);
  if (want == t->tree_on) return;
  GList *sel = xp_tab_selected_infos(t);
  t->tree_on = want;
  if (want) {
    /* the tree model keeps one node per file, so it exists only while it shows */
    t->tree = gtk_tree_list_model_new(G_LIST_MODEL(g_object_ref(t->sorted)), TRUE, FALSE, tree_children, t, NULL);
    g_signal_connect(t->tree, "items-changed", G_CALLBACK(tree_items_changed), t);
    gtk_multi_selection_set_model(t->sel, G_LIST_MODEL(t->tree));
  } else {
    exp_stop(t);
    g_signal_handlers_disconnect_by_data(t->tree, t);
    gtk_multi_selection_set_model(t->sel, G_LIST_MODEL(t->sorted));
    g_clear_object(&t->tree);   /* and with it every opened folder's list and watch */
  }
  if (sel) {
    GHashTable *h = g_hash_table_new(g_direct_hash, g_direct_equal);
    for (GList *l = sel; l; l = l->next) g_hash_table_add(h, l->data);
    guint n = xp_tab_n_items(t);
    for (guint i = 0; i < n && g_hash_table_size(h); i++) {
      GFileInfo *inf = g_list_model_get_item(G_LIST_MODEL(t->sel), i);
      if (g_hash_table_remove(h, inf)) gtk_selection_model_select_item(GTK_SELECTION_MODEL(t->sel), i, FALSE);
      g_object_unref(inf);
    }
    g_hash_table_destroy(h);
  }
  g_list_free_full(sel, g_object_unref);
}

gboolean xp_tab_expand_all(XpTab *t) {
  if (!tree_wanted(t) && t->mode != XP_VIEW_DETAILS) xp_tab_set_mode(t, XP_VIEW_DETAILS);
  if (!xp_set->tree || t->is_search || t->is_trash || t->store) return FALSE;
  xp_tab_tree_sync(t);
  if (!t->tree_on) return FALSE;
  t->exp_all = TRUE;
  exp_queue_all(t);
  return TRUE;
}

void xp_tab_collapse_all(XpTab *t) {
  exp_stop(t);
  if (!t->tree_on) return;
  guint n = g_list_model_get_n_items(G_LIST_MODEL(t->sorted));
  for (guint i = 0; i < n; i++) {
    GtkTreeListRow *r = gtk_tree_list_model_get_child_row(t->tree, i);
    if (r) { gtk_tree_list_row_set_expanded(r, FALSE); g_object_unref(r); }
  }
}

void xp_tab_expand_selection(XpTab *t) {
  if (!t->tree_on) return;
  GtkBitset *bs = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(t->sel));
  GtkBitsetIter it; guint pos;
  if (gtk_bitset_iter_init_first(&it, bs, &pos)) {
    do {
      GtkTreeListRow *row = row_at(t, pos);
      if (!row) continue;
      GFileInfo *i = gtk_tree_list_row_get_item(row);
      if (i && xp_info_is_dir(i)) {
        g_ptr_array_add(t->exp_roots, g_object_ref(i));
        if (gtk_tree_list_row_get_expanded(row)) {
          /* already open: queue what shows under it */
          GListModel *ch = gtk_tree_list_row_get_children(row);
          guint n = ch ? g_list_model_get_n_items(ch) : 0;
          for (guint k = 0; k < n; k++) {
            GtkTreeListRow *cr = gtk_tree_list_row_get_child_row(row, k);
            if (cr) g_ptr_array_add(t->exp_queue, cr);
          }
          if (!t->exp_src) t->exp_src = g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, exp_idle, t, NULL);
        } else gtk_tree_list_row_set_expanded(row, TRUE);
      }
      if (i) g_object_unref(i);
      g_object_unref(row);
    } while (gtk_bitset_iter_next(&it, &pos));
  }
  gtk_bitset_unref(bs);
}

int xp_tab_tree_state(XpTab *t, int *expanded, int *maxdepth) {
  int n = xp_tab_n_items(t), e = 0, md = 0;
  for (int i = 0; i < n && t->tree_on; i++) {
    GtkTreeListRow *r = gtk_tree_list_model_get_row(t->tree, i);
    if (!r) continue;
    if (gtk_tree_list_row_get_expanded(r)) e++;
    md = MAX(md, (int)gtk_tree_list_row_get_depth(r));
    g_object_unref(r);
  }
  if (expanded) *expanded = e;
  if (maxdepth) *maxdepth = md;
  return n;
}

/* the last of its folder: classic lines stop there */
static gboolean row_is_last(XpTab *t, GtkTreeListRow *row) {
  GtkTreeListRow *par = gtk_tree_list_row_get_parent(row);
  GListModel *sib = par ? gtk_tree_list_row_get_children(par) : G_LIST_MODEL(t->sorted);
  gboolean last = TRUE;
  guint n = sib ? g_list_model_get_n_items(sib) : 0;
  if (n) {
    gpointer li = g_list_model_get_item(sib, n - 1), me = gtk_tree_list_row_get_item(row);
    last = li == me;
    if (li) g_object_unref(li);
    if (me) g_object_unref(me);
  }
  if (par) g_object_unref(par);
  return last;
}

static void twisty_draw(GtkDrawingArea *da, cairo_t *cr, int w, int h, gpointer data) {
  XpTab *t = data;
  GtkTreeListRow *row = g_object_get_data(G_OBJECT(da), "xp-row");
  if (!row) return;
  GFileInfo *i = gtk_tree_list_row_get_item(row);
  if (!i) return;
  gboolean dir = xp_info_is_dir(i);
  g_object_unref(i);
  int depth = gtk_tree_list_row_get_depth(row);
  gboolean open = gtk_tree_list_row_get_expanded(row);
  GdkRGBA fg;
  gtk_widget_get_color(GTK_WIDGET(da), &fg);
  double cy = floor(h / 2.0) + 0.5;
  if (xp_set->tree_style == 1) {
    /* classic: dotted lines joining a folder to what is inside, +/- boxes */
    cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, 0.45);
    cairo_set_line_width(cr, 1);
    double dash[] = {1, 1};
    cairo_set_dash(cr, dash, 2, 0);
    GtkTreeListRow *a = gtk_tree_list_row_get_parent(row);
    for (int k = depth - 1; k >= 0 && a; k--) {
      if (!row_is_last(t, a)) {
        double x = k * XP_TREE_INDENT + 8.5;
        cairo_move_to(cr, x, 0); cairo_line_to(cr, x, h);
      }
      GtkTreeListRow *p = gtk_tree_list_row_get_parent(a);
      g_object_unref(a);
      a = p;
    }
    if (a) g_object_unref(a);
    double x = depth * XP_TREE_INDENT + 8.5;
    cairo_move_to(cr, x, 0); cairo_line_to(cr, x, row_is_last(t, row) ? cy : h);
    cairo_move_to(cr, x, cy); cairo_line_to(cr, x + 8, cy);
    cairo_stroke(cr);
    cairo_set_dash(cr, NULL, 0, 0);
    if (dir) {
      double bx = x - 4.5, by = cy - 4.5;
      GdkRGBA bg = {1, 1, 1, 1};
      if (fg.red + fg.green + fg.blue > 1.5) bg = (GdkRGBA){0.12, 0.12, 0.12, 1};   /* dark theme */
      gdk_cairo_set_source_rgba(cr, &bg);
      cairo_rectangle(cr, bx, by, 9, 9); cairo_fill(cr);
      cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, 0.6);
      cairo_rectangle(cr, bx, by, 9, 9); cairo_stroke(cr);
      cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, 0.9);
      cairo_move_to(cr, x - 2, cy); cairo_line_to(cr, x + 2, cy);
      if (!open) { cairo_move_to(cr, x, cy - 2); cairo_line_to(cr, x, cy + 2); }
      cairo_stroke(cr);
    }
    return;
  }
  if (!dir) return;
  /* modern: a thin chevron, like Windows 11 and Dolphin */
  double cx = depth * XP_TREE_INDENT + 8;
  cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, open ? 0.85 : 0.65);
  cairo_set_line_width(cr, 1.4);
  cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
  if (open) { cairo_move_to(cr, cx - 3.5, cy - 1.8); cairo_line_to(cr, cx, cy + 1.8); cairo_line_to(cr, cx + 3.5, cy - 1.8); }
  else { cairo_move_to(cr, cx - 1.8, cy - 3.5); cairo_line_to(cr, cx + 1.8, cy); cairo_line_to(cr, cx - 1.8, cy + 3.5); }
  cairo_stroke(cr);
}

static void twisty_pressed(GtkGestureClick *g, int n, double x, double y, XpTab *t) {
  GtkWidget *da = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
  GtkTreeListRow *row = g_object_get_data(G_OBJECT(da), "xp-row");
  GFileInfo *i = row ? gtk_tree_list_row_get_item(row) : NULL;
  int depth = row ? (int)gtk_tree_list_row_get_depth(row) : 0;
  gboolean hit = i && xp_info_is_dir(i) && x >= depth * XP_TREE_INDENT - 2 && x < (depth + 1) * XP_TREE_INDENT + 2;
  if (i) g_object_unref(i);
  if (!hit) { gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_DENIED); return; }
  gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
  gtk_tree_list_row_set_expanded(row, !gtk_tree_list_row_get_expanded(row));
}

static void twisty_row_changed(GtkTreeListRow *row, GParamSpec *ps, GtkWidget *da) { gtk_widget_queue_draw(da); }

static void twisty_bind(XpTab *t, GtkWidget *da, guint pos) {
  GtkTreeListRow *row = row_at(t, pos);
  gtk_widget_set_visible(da, row != NULL);
  if (!row) return;
  g_object_set_data_full(G_OBJECT(da), "xp-row", row, g_object_unref);
  gulong id = g_signal_connect_object(row, "notify::expanded", G_CALLBACK(twisty_row_changed), da, 0);
  g_object_set_data(G_OBJECT(da), "xp-row-id", GSIZE_TO_POINTER(id));
  gtk_widget_set_size_request(da, (gtk_tree_list_row_get_depth(row) + 1) * XP_TREE_INDENT + 2, -1);
  gtk_widget_queue_draw(da);
}

static void twisty_unbind(GtkWidget *da) {
  GtkTreeListRow *row = g_object_get_data(G_OBJECT(da), "xp-row");
  gulong id = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(da), "xp-row-id"));
  if (row && id) g_signal_handler_disconnect(row, id);
  g_object_set_data(G_OBJECT(da), "xp-row-id", NULL);
  g_object_set_data(G_OBJECT(da), "xp-row", NULL);
}

/* Right opens a folder (or steps into it), Left closes it (or goes to its folder),
 * * opens everything inside, like the Windows tree */
static gboolean tree_key(GtkEventControllerKey *k, guint kv, guint code, GdkModifierType m, XpTab *t) {
  if (!t->tree_on || (m & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK))) return FALSE;
  if (kv == GDK_KEY_asterisk || kv == GDK_KEY_KP_Multiply) { xp_tab_expand_selection(t); return TRUE; }
  if (kv != GDK_KEY_Right && kv != GDK_KEY_Left && kv != GDK_KEY_KP_Right && kv != GDK_KEY_KP_Left) return FALSE;
  if (m & GDK_SHIFT_MASK) return FALSE;
  GtkBitset *bs = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(t->sel));
  gboolean one = gtk_bitset_get_size(bs) == 1;
  guint pos = one ? gtk_bitset_get_minimum(bs) : 0;
  gtk_bitset_unref(bs);
  if (!one) return FALSE;
  GtkTreeListRow *row = row_at(t, pos);
  if (!row) return FALSE;
  GFileInfo *i = gtk_tree_list_row_get_item(row);
  gboolean dir = i && xp_info_is_dir(i), done = FALSE;
  if (i) g_object_unref(i);
  if (kv == GDK_KEY_Right || kv == GDK_KEY_KP_Right) {
    if (dir && !gtk_tree_list_row_get_expanded(row)) { gtk_tree_list_row_set_expanded(row, TRUE); done = TRUE; }
    else if (dir) {
      GtkTreeListRow *nx = row_at(t, pos + 1);
      if (nx && gtk_tree_list_row_get_depth(nx) > gtk_tree_list_row_get_depth(row)) { scroll_to(t, pos + 1, TRUE); }
      if (nx) g_object_unref(nx);
      done = TRUE;
    }
  } else {
    if (dir && gtk_tree_list_row_get_expanded(row)) { gtk_tree_list_row_set_expanded(row, FALSE); done = TRUE; }
    else {
      GtkTreeListRow *par = gtk_tree_list_row_get_parent(row);
      if (par) { scroll_to(t, gtk_tree_list_row_get_position(par), TRUE); g_object_unref(par); done = TRUE; }
    }
  }
  g_object_unref(row);
  return done;
}

/* --- details view --- */
/* Details shows thumbnails once its icons are 32 px or bigger (Ctrl+wheel). At
 * the default 18 px it shows type icons like Windows: a picture that small says
 * little, and a folder of photos opens as light as before. */
#define XP_DETAILS_THUMB_MIN 32
static gboolean details_thumbs(void) { return xp_set->thumbnails && xp_set->details_icon >= XP_DETAILS_THUMB_MIN; }

static void details_icon_size(GtkWidget *img, int sz) {
  if (gtk_image_get_pixel_size(GTK_IMAGE(img)) == sz) return;
  gtk_image_set_pixel_size(GTK_IMAGE(img), sz);
  GtkWidget *emb = g_object_get_data(G_OBJECT(img), "xp-emb");
  if (emb) gtk_image_set_pixel_size(GTK_IMAGE(emb), MAX(9, sz / 3));
}

static void col_setup(GtkSignalListItemFactory *f, GtkListItem *li, XpTab *t) {
  XpColumn c = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(f), "col"));
  GtkWidget *w;
  if (c == XP_COL_NAME) {
    /* Only the icon and the name are the item, like Windows and Dolphin: a drag
     * that starts there moves the file, one that starts on the rest of the row
     * draws a selection box (Ctrl adds to the selection). */
    w = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *tw = gtk_drawing_area_new();
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(tw), twisty_draw, t, NULL);
    gtk_widget_set_visible(tw, FALSE);
    gtk_widget_add_css_class(tw, "xp-twisty");
    GtkGesture *tg = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(tg), GDK_BUTTON_PRIMARY);
    g_signal_connect(tg, "pressed", G_CALLBACK(twisty_pressed), t);
    gtk_widget_add_controller(tw, GTK_EVENT_CONTROLLER(tg));
    gtk_box_append(GTK_BOX(w), tw);
    g_object_set_data(G_OBJECT(w), "xp-twisty", tw);
    GtkWidget *hit = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(hit, GTK_ALIGN_START);
    int sz = xp_set->details_icon;
    GtkWidget *img = gtk_image_new();
    gtk_image_set_pixel_size(GTK_IMAGE(img), sz);
    GtkWidget *l = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
    gtk_box_append(GTK_BOX(hit), wrap_emblem(img, sz));
    gtk_box_append(GTK_BOX(hit), l);
    gtk_box_append(GTK_BOX(w), hit);
    g_object_set_data(G_OBJECT(w), "xp-img", img);
    g_object_set_data(G_OBJECT(w), "xp-label", l);
    g_object_set_data(G_OBJECT(w), "xp-hit", hit);
    g_object_set_data(G_OBJECT(hit), "xp-li", li);
  } else {
    w = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(w), c == XP_COL_SIZE ? 1 : 0);
    gtk_label_set_ellipsize(GTK_LABEL(w), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(w, "dim-label");
    if (c == XP_COL_PERMS) gtk_widget_add_css_class(w, "xp-mono");
  }
  g_object_set_data(G_OBJECT(w), "xp-li", li);
  gtk_list_item_set_child(li, w);
}

static void col_bind(GtkSignalListItemFactory *f, GtkListItem *li, XpTab *t) {
  XpColumn c = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(f), "col"));
  GFileInfo *i = gtk_list_item_get_item(li);
  GtkWidget *w = gtk_list_item_get_child(li);
  char *s = NULL;
  switch (c) {
  case XP_COL_NAME: {
    GtkWidget *img = g_object_get_data(G_OBJECT(w), "xp-img");
    details_icon_size(img, xp_set->details_icon);
    set_icon(img, i);
    if (details_thumbs()) xp_thumb_request(img, i, xp_set->details_icon);
    char *n = xp_info_display_name(i);
    gtk_label_set_text(GTK_LABEL(g_object_get_data(G_OBJECT(w), "xp-label")), n);
    g_free(n);
    twisty_bind(t, g_object_get_data(G_OBJECT(w), "xp-twisty"), gtk_list_item_get_position(li));
    apply_item_classes(w, i);
    const char *lt = g_file_info_get_attribute_byte_string(i, G_FILE_ATTRIBUTE_STANDARD_SYMLINK_TARGET);
    if (xp_info_is_symlink(i) && lt) {
      char *tip = g_strdup_printf("%s\n→ %s", g_file_info_get_display_name(i), lt);
      gtk_widget_set_tooltip_text(w, tip); g_free(tip);
    } else gtk_widget_set_tooltip_text(w, NULL);
    bound_track(t, w, TRUE);
    return;
  }
  case XP_COL_DATE: s = xp_format_time(g_file_info_get_attribute_uint64(i, "time::modified")); break;
  case XP_COL_CREATED: s = xp_format_time(g_file_info_get_attribute_uint64(i, "time::created")); break;
  case XP_COL_TYPE: s = g_strdup(xp_type_desc(i)); break;
  case XP_COL_SIZE:
    if (xp_info_is_dir(i)) {
      GFile *df = xp_info_file(i);
      if (xp_set->folder_sizes && df && g_file_is_native(df) && !t->is_trash) { xp_foldersize_bind(w, df, -1); return; }
      xp_foldersize_unbind(w);
      s = g_strdup("");
    } else { xp_foldersize_unbind(w); s = xp_format_size(g_file_info_get_size(i)); }
    break;
  case XP_COL_LOCATION: s = parent_path(i); break;
  case XP_COL_ORIGIN: s = g_strdup(g_file_info_get_attribute_string(i, "trash::orig-path")); break;
  case XP_COL_DELETED: {
    const char *d = g_file_info_get_attribute_string(i, "trash::deletion-date");
    GTimeZone *tz = d ? g_time_zone_new_local() : NULL;
    GDateTime *dt = d ? g_date_time_new_from_iso8601(d, tz) : NULL;
    if (tz) g_time_zone_unref(tz);
    s = dt ? g_date_time_format(dt, "%x %H:%M") : g_strdup(d ? d : "");
    if (dt) g_date_time_unref(dt);
    break;
  }
  case XP_COL_PERMS: {
    guint32 m = g_file_info_get_attribute_uint32(i, "unix::mode");
    s = m ? xp_perm_string(m) : g_strdup("");
    break;
  }
  case XP_COL_OWNER:
    s = g_file_info_has_attribute(i, "unix::uid") ? xp_owner_name(g_file_info_get_attribute_uint32(i, "unix::uid"), FALSE) : g_strdup("");
    break;
  default: break;
  }
  gtk_label_set_text(GTK_LABEL(w), s ? s : "");
  g_free(s);
}

static void col_unbind(GtkSignalListItemFactory *f, GtkListItem *li, XpTab *t) {
  XpColumn c = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(f), "col"));
  GtkWidget *w = gtk_list_item_get_child(li);
  if (c == XP_COL_SIZE && w) xp_foldersize_unbind(w);
  if (c != XP_COL_NAME) return;
  xp_thumb_cancel(g_object_get_data(G_OBJECT(w), "xp-img"));
  twisty_unbind(g_object_get_data(G_OBJECT(w), "xp-twisty"));
  bound_track(t, w, FALSE);
}

/* --- drag source on every item --- */
static GdkContentProvider *drag_prepare(GtkDragSource *src, double x, double y, XpTab *t) {
  GtkWidget *w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(src));
  GtkListItem *li = g_object_get_data(G_OBJECT(w), "xp-li");
  if (!li || !gtk_list_item_get_item(li)) return NULL;
  guint pos = gtk_list_item_get_position(li);
  if (!gtk_selection_model_is_selected(GTK_SELECTION_MODEL(t->sel), pos))
    gtk_selection_model_select_item(GTK_SELECTION_MODEL(t->sel), pos, TRUE);
  GList *files = xp_tab_selected_files(t);
  if (!files) return NULL;
  GSList *sl = NULL;
  for (GList *l = files; l; l = l->next) sl = g_slist_prepend(sl, l->data);
  sl = g_slist_reverse(sl);
  GdkFileList *fl = gdk_file_list_new_from_list(sl);
  GdkContentProvider *p = gdk_content_provider_new_typed(GDK_TYPE_FILE_LIST, fl);
  GFileInfo *inf = gtk_list_item_get_item(li);
  GIcon *ic = xp_info_icon(inf);
  GtkIconPaintable *ip = gtk_icon_theme_lookup_by_gicon(gtk_icon_theme_get_for_display(gtk_widget_get_display(w)), ic, 48, 1,
                                                        GTK_TEXT_DIR_NONE, 0);
  gtk_drag_source_set_icon(src, GDK_PAINTABLE(ip), 0, 0);
  g_object_unref(ip); g_object_unref(ic);
  g_boxed_free(GDK_TYPE_FILE_LIST, fl);
  g_slist_free(sl);
  g_list_free_full(files, g_object_unref);
  return p;
}

static void add_drag(XpTab *t, GtkWidget *w) {
  GtkDragSource *ds = gtk_drag_source_new();
  gtk_drag_source_set_actions(ds, GDK_ACTION_COPY | GDK_ACTION_MOVE | GDK_ACTION_LINK);
  g_signal_connect(ds, "prepare", G_CALLBACK(drag_prepare), t);
  gtk_widget_add_controller(w, GTK_EVENT_CONTROLLER(ds));
  g_object_set_data(G_OBJECT(w), "xp-drag", ds);
}

/* GTK lets an item drag start only 100 ms after the press, while the view's
 * selection box starts as soon as the mouse moves a few pixels, so a normal quick
 * drag on a file drew a selection box and only a long press dragged the file.
 * Like Windows, a press on an item (anything with a drag source) turns the box off
 * for that press and a press on empty space turns it back on. The box is checked
 * in the capture phase, before the view's own gesture sees the press. */
static gboolean drag_or_box(GtkEventControllerLegacy *c, GdkEvent *ev, XpTab *t) {
  if (gdk_event_get_event_type(ev) != GDK_BUTTON_PRESS || gdk_button_event_get_button(ev) != GDK_BUTTON_PRIMARY) return FALSE;
  GtkWidget *view = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(c));
  gboolean on_item = FALSE;
  double x, y;
  if (!xp_set->drag_hold && gdk_event_get_position(ev, &x, &y)) {
    graphene_point_t p;
    GtkNative *n = gtk_widget_get_native(view);
    if (!n) return FALSE;
    double nx, ny;
    gtk_native_get_surface_transform(n, &nx, &ny);
    if (gtk_widget_compute_point(GTK_WIDGET(n), view, &GRAPHENE_POINT_INIT(x - nx, y - ny), &p))
      for (GtkWidget *w = gtk_widget_pick(view, p.x, p.y, GTK_PICK_DEFAULT); w && w != view; w = gtk_widget_get_parent(w))
        if (g_object_get_data(G_OBJECT(w), "xp-drag")) { on_item = TRUE; break; }
  }
  if (GTK_IS_COLUMN_VIEW(view)) {
    if (gtk_column_view_get_enable_rubberband(GTK_COLUMN_VIEW(view)) == on_item)
      gtk_column_view_set_enable_rubberband(GTK_COLUMN_VIEW(view), !on_item);
  } else if (gtk_grid_view_get_enable_rubberband(GTK_GRID_VIEW(view)) == on_item)
    gtk_grid_view_set_enable_rubberband(GTK_GRID_VIEW(view), !on_item);
  return FALSE;
}

static void col_setup_name(GtkSignalListItemFactory *f, GtkListItem *li, XpTab *t) {
  col_setup(f, li, t);
  add_drag(t, g_object_get_data(G_OBJECT(gtk_list_item_get_child(li)), "xp-hit"));
}

/* Name (and Folder, Original location) stretch to fill the view, but GTK gives a
 * stretching column back whatever another column gives up, so dragging a border
 * seemed to do nothing or pushed the other columns around. The first time a
 * border is dragged every column keeps the width it has on screen and stops
 * stretching, like Windows: from then on each drag changes only that column. */
static gboolean freezing;
static void col_width_changed(GtkColumnViewColumn *c, GParamSpec *ps, XpTab *t) {
  if (freezing || xp_cols_syncing() || !t->colview || t->closing) return;
  if (!t->cols_sized) {
    freezing = TRUE;
    t->cols_sized = TRUE;
    GListModel *cols = gtk_column_view_get_columns(GTK_COLUMN_VIEW(t->colview));
    GtkWidget *header = gtk_widget_get_first_child(t->colview);
    while (header && g_strcmp0(gtk_widget_get_css_name(header), "header")) header = gtk_widget_get_next_sibling(header);
    /* the header has one title per column, in column order */
    GtkWidget *title = header ? gtk_widget_get_first_child(header) : NULL;
    guint n = g_list_model_get_n_items(cols);
    /* a title is narrower than its column (padding): learn by how much from a
     * column whose width is known, or Name lost ~20 px on the first drag */
    int pad = 0;
    GtkWidget *t2 = title;
    for (guint i = 0; i < n && t2; i++, t2 = gtk_widget_get_next_sibling(t2)) {
      GtkColumnViewColumn *col = g_list_model_get_item(cols, i);
      int fw = gtk_column_view_column_get_fixed_width(col), tw = gtk_widget_get_width(t2);
      gboolean known = col != c && !gtk_column_view_column_get_expand(col) && gtk_column_view_column_get_visible(col) && fw > 0 && tw > 0;
      g_object_unref(col);
      if (known) { pad = MAX(fw - tw, 0); break; }
    }
    for (guint i = 0; i < n; i++, title = title ? gtk_widget_get_next_sibling(title) : NULL) {
      GtkColumnViewColumn *col = g_list_model_get_item(cols, i);
      if (col != c && gtk_column_view_column_get_expand(col) && gtk_column_view_column_get_visible(col) && title) {
        int w = gtk_widget_get_width(title);
        if (w > 0) w += pad;
        if (w > 0) {
          gtk_column_view_column_set_fixed_width(col, w);
          xp_cols_note_width(g_object_get_data(G_OBJECT(col), "xp-col-id"), w);
        }
      }
      gtk_column_view_column_set_expand(col, FALSE);
      g_object_unref(col);
    }
    freezing = FALSE;
  }
  const char *id = g_object_get_data(G_OBJECT(c), "xp-col-id");
  int w = gtk_column_view_column_get_fixed_width(c);
  /* never narrower than a title needs (titles spilled over each other), never wider
   * than the list: past the window edge GTK keeps scrolling and the column grew without end */
  GtkWidget *sw = gtk_widget_get_parent(t->colview);
  const char *tt = gtk_column_view_column_get_title(c);
  gboolean blank = !tt || !*tt || !strcmp(tt, " ");   /* empty gutter columns may be thin */
  int sww = sw ? gtk_widget_get_width(sw) : 0;
  int minw = blank ? 8 : g_strcmp0(id, "name") ? 60 : 80, maxw = sww > 0 ? MAX(sww, 200) : G_MAXINT;
  if (w < minw || w > maxw) {
    w = CLAMP(w, minw, maxw);
    freezing = TRUE;
    gtk_column_view_column_set_fixed_width(c, w);
    freezing = FALSE;
  }
  if (id) xp_cols_note_width(id, w);
  xp_colview_ellipsize_titles(t->colview);
}

static void cols_order_changed(GListModel *m, guint pos, guint rem, guint add, XpTab *t) {
  if (!t->closing && !freezing && !xp_cols_syncing()) xp_cols_note_order(t);
}

/* default width and stretch of each column, also used by Reset column widths */
static const struct { const char *title; int width; gboolean expand; } col_def[XP_COL_COUNT] = {
  [XP_COL_NAME] = {"Name", 230, TRUE}, [XP_COL_LOCATION] = {"Folder", 200, TRUE},
  [XP_COL_ORIGIN] = {"Original location", 200, TRUE}, [XP_COL_DELETED] = {"Date deleted", 140, FALSE},
  [XP_COL_DATE] = {"Date modified", 140, FALSE}, [XP_COL_TYPE] = {"Type", 150, FALSE},
  [XP_COL_SIZE] = {"Size", 84, FALSE}, [XP_COL_CREATED] = {"Date created", 140, FALSE},
  [XP_COL_PERMS] = {"Permissions", 110, FALSE}, [XP_COL_OWNER] = {"Owner", 90, FALSE},
};

void xp_tab_reset_columns(XpTab *t) {
  freezing = TRUE;
  for (int c = 0; c < XP_COL_COUNT; c++) {
    if (!t->cols[c]) continue;
    gtk_column_view_column_set_fixed_width(t->cols[c], col_def[c].width);
    gtk_column_view_column_set_expand(t->cols[c], col_def[c].expand);
  }
  t->cols_sized = FALSE;
  freezing = FALSE;
}

static GtkColumnViewColumn *add_col(XpTab *t, XpColumn c, const char *title, int width, gboolean expand) {
  GtkListItemFactory *f = gtk_signal_list_item_factory_new();
  g_object_set_data(G_OBJECT(f), "col", GINT_TO_POINTER(c));
  g_signal_connect(f, "setup", G_CALLBACK(c == XP_COL_NAME ? col_setup_name : col_setup), t);
  g_signal_connect(f, "bind", G_CALLBACK(col_bind), t);
  g_signal_connect(f, "unbind", G_CALLBACK(col_unbind), t);
  GtkColumnViewColumn *col = gtk_column_view_column_new(title, f);
  gtk_column_view_column_set_resizable(col, TRUE);
  gtk_column_view_column_set_expand(col, expand);
  if (width > 0) gtk_column_view_column_set_fixed_width(col, width);
  /* a do-nothing sorter makes the header clickable; the real sort is ours */
  GtkSorter *dummy = GTK_SORTER(gtk_custom_sorter_new(NULL, NULL, NULL));
  gtk_column_view_column_set_sorter(col, dummy);
  g_object_unref(dummy);
  g_object_set_data(G_OBJECT(col), "col", GINT_TO_POINTER(c));
  gtk_column_view_append_column(GTK_COLUMN_VIEW(t->colview), col);
  g_signal_connect(col, "notify::fixed-width", G_CALLBACK(col_width_changed), t);
  t->cols[c] = col;
  g_object_unref(col);
  return col;
}

static gboolean syncing_sort;
static void colview_sort_changed(GtkSorter *s, GtkSorterChange ch, XpTab *t) {
  if (syncing_sort) return;
  GtkColumnViewColumn *c = gtk_column_view_sorter_get_primary_sort_column(GTK_COLUMN_VIEW_SORTER(s));
  if (!c) return;
  XpColumn col = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(c), "col"));
  gboolean desc = gtk_column_view_sorter_get_primary_sort_order(GTK_COLUMN_VIEW_SORTER(s)) == GTK_SORT_DESCENDING;
  t->sort_col = col; t->sort_desc = desc;
  xp_tab_resort(t);
  if (t->win->cur == t) {
    GAction *a = g_action_map_lookup_action(G_ACTION_MAP(t->win->win), "sort-desc");
    g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(desc));
  }
}

static void sync_header(XpTab *t) {
  syncing_sort = TRUE;
  if (t->cols[t->sort_col])
    gtk_column_view_sort_by_column(GTK_COLUMN_VIEW(t->colview), t->cols[t->sort_col],
                                   t->sort_desc ? GTK_SORT_DESCENDING : GTK_SORT_ASCENDING);
  syncing_sort = FALSE;
}

void xp_tab_set_sort(XpTab *t, XpColumn c, gboolean desc) {
  t->sort_col = c; t->sort_desc = desc;
  sync_header(t);
  xp_tab_resort(t);
}

void xp_tab_apply_columns(XpTab *t) {
  xp_tab_tree_sync(t);
  gtk_column_view_column_set_visible(t->cols[XP_COL_LOCATION], t->is_search);
  gtk_column_view_column_set_visible(t->cols[XP_COL_ORIGIN], t->is_trash);
  gtk_column_view_column_set_visible(t->cols[XP_COL_DELETED], t->is_trash);
  gtk_column_view_column_set_visible(t->cols[XP_COL_PERMS], xp_set->show_perms_col);
  gtk_column_view_column_set_visible(t->cols[XP_COL_OWNER], xp_set->show_owner_col);
  gtk_column_view_column_set_visible(t->cols[XP_COL_CREATED], xp_set->show_created_col);
  gtk_column_view_column_set_visible(t->cols[XP_COL_DATE], xp_set->show_date_col);
  gtk_column_view_column_set_visible(t->cols[XP_COL_TYPE], xp_set->show_type_col);
  gtk_column_view_column_set_visible(t->cols[XP_COL_SIZE], xp_set->show_size_col);
  xp_cols_sync_tab(t, G_CALLBACK(col_width_changed));
}

/* right click on the column titles: pick the columns, like Windows */
static void header_menu(XpTab *t, GtkWidget *view, double x, double y);
void xp_tab_header_menu(XpTab *t, double x, double y) { header_menu(t, t->colview, x, y); }
static void header_menu(XpTab *t, GtkWidget *view, double x, double y) {
  GMenu *m = g_menu_new(), *s1 = g_menu_new(), *sx = g_menu_new(), *s2 = g_menu_new();
  static const char *items[][2] = {{"Date modified", "win.col-date"}, {"Type", "win.col-type"}, {"Size", "win.col-size"},
                                   {"Date created", "win.col-created"}, {"Permissions", "win.col-perms"}, {"Owner", "win.col-owner"}};
  for (guint i = 0; i < G_N_ELEMENTS(items); i++) g_menu_append(s1, items[i][0], items[i][1]);
  xp_cols_menu_append(sx);
  g_menu_append(s2, "Add empty column", "win.col-add-blank");
  g_menu_append(s2, "Manage columns…", "win.cols-manage");
  g_menu_append(s2, "Reset column widths", "win.cols-reset");
  g_menu_append_section(m, NULL, G_MENU_MODEL(s1));
  if (g_menu_model_get_n_items(G_MENU_MODEL(sx))) g_menu_append_section(m, NULL, G_MENU_MODEL(sx));
  g_menu_append_section(m, NULL, G_MENU_MODEL(s2));
  GtkWidget *pop = gtk_popover_menu_new_from_model(G_MENU_MODEL(m));
  /* parented to the overlay like the other menus: the column view does not
     re-allocate popover children, so its menu came out cut at the bottom */
  graphene_point_t pt = GRAPHENE_POINT_INIT((float)x, (float)y);
  if (!gtk_widget_compute_point(view, t->overlay, &GRAPHENE_POINT_INIT((float)x, (float)y), &pt)) pt = GRAPHENE_POINT_INIT((float)x, (float)y);
  gtk_widget_set_parent(pop, t->overlay);
  gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
  gtk_widget_set_halign(pop, GTK_ALIGN_START);
  gtk_popover_set_pointing_to(GTK_POPOVER(pop), &(GdkRectangle){(int)pt.x, (int)pt.y, 1, 1});
  gtk_widget_add_css_class(pop, "xp-header-menu");
  xp_popover_drop_on_close(pop);
  gtk_popover_popup(GTK_POPOVER(pop));
  g_object_unref(s1); g_object_unref(sx); g_object_unref(s2); g_object_unref(m);
}

static gboolean on_header(GtkWidget *view, double x, double y) {
  for (GtkWidget *p = gtk_widget_pick(view, x, y, GTK_PICK_DEFAULT); p && p != view; p = gtk_widget_get_parent(p))
    if (!g_strcmp0(gtk_widget_get_css_name(p), "header")) return TRUE;
  return FALSE;
}

static void header_click(GtkGestureClick *g, int n, double x, double y, XpTab *t) {
  GtkWidget *view = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
  if (!on_header(view, x, y)) { gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_DENIED); return; }
  gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
  header_menu(t, view, x, y);
}

/* --- grid views (icons, list, tiles, content) --- */
static int mode_icon_size(XpViewMode m) {
  switch (m) {
  case XP_VIEW_XLARGE: return 256;
  case XP_VIEW_LARGE: return 96;
  case XP_VIEW_MEDIUM: return 48;
  case XP_VIEW_TILES: case XP_VIEW_CONTENT: return 48;
  default: return 18;
  }
}

static void grid_setup(GtkSignalListItemFactory *f, GtkListItem *li, XpTab *t) {
  XpViewMode m = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(f), "mode"));
  int sz = mode_icon_size(m);
  GtkWidget *img = gtk_image_new();
  gtk_image_set_pixel_size(GTK_IMAGE(img), sz);
  GtkWidget *name = gtk_label_new(NULL);
  GtkWidget *root;
  if (m == XP_VIEW_XLARGE || m == XP_VIEW_LARGE || m == XP_VIEW_MEDIUM) {
    root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    int wch = m == XP_VIEW_XLARGE ? 30 : m == XP_VIEW_LARGE ? 14 : 11;
    gtk_label_set_wrap(GTK_LABEL(name), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(name), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_lines(GTK_LABEL(name), 2);
    gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
    gtk_label_set_justify(GTK_LABEL(name), GTK_JUSTIFY_CENTER);
    gtk_label_set_width_chars(GTK_LABEL(name), wch);
    gtk_label_set_max_width_chars(GTK_LABEL(name), wch);
    gtk_widget_set_size_request(img, sz, sz);
    gtk_box_append(GTK_BOX(root), wrap_emblem(img, sz));
    gtk_box_append(GTK_BOX(root), name);
  } else if (m == XP_VIEW_SMALL || m == XP_VIEW_LIST) {
    root = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_label_set_xalign(GTK_LABEL(name), 0);
    gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
    if (m == XP_VIEW_SMALL) { gtk_label_set_width_chars(GTK_LABEL(name), 24); gtk_label_set_max_width_chars(GTK_LABEL(name), 24); }
    else gtk_widget_set_hexpand(name, TRUE);
    gtk_box_append(GTK_BOX(root), wrap_emblem(img, sz));
    gtk_box_append(GTK_BOX(root), name);
  } else {
    root = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_valign(v, GTK_ALIGN_CENTER);
    gtk_label_set_xalign(GTK_LABEL(name), 0);
    gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
    GtkWidget *l2 = gtk_label_new(NULL), *l3 = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(l2), 0); gtk_label_set_xalign(GTK_LABEL(l3), 0);
    gtk_label_set_ellipsize(GTK_LABEL(l2), PANGO_ELLIPSIZE_END);
    gtk_label_set_ellipsize(GTK_LABEL(l3), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(l2, "dim-label"); gtk_widget_add_css_class(l3, "dim-label");
    gtk_box_append(GTK_BOX(v), name);
    gtk_box_append(GTK_BOX(v), l2);
    gtk_box_append(GTK_BOX(v), l3);
    gtk_box_append(GTK_BOX(root), wrap_emblem(img, sz));
    gtk_box_append(GTK_BOX(root), v);
    if (m == XP_VIEW_TILES) {
      gtk_label_set_width_chars(GTK_LABEL(name), 26); gtk_label_set_max_width_chars(GTK_LABEL(name), 26);
      gtk_label_set_max_width_chars(GTK_LABEL(l2), 26); gtk_label_set_max_width_chars(GTK_LABEL(l3), 26);
    } else {
      gtk_widget_set_hexpand(v, TRUE);
      GtkWidget *r = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
      GtkWidget *d = gtk_label_new(NULL), *s = gtk_label_new(NULL);
      gtk_label_set_xalign(GTK_LABEL(d), 1); gtk_label_set_xalign(GTK_LABEL(s), 1);
      gtk_widget_add_css_class(d, "dim-label"); gtk_widget_add_css_class(s, "dim-label");
      gtk_box_append(GTK_BOX(r), d); gtk_box_append(GTK_BOX(r), s);
      gtk_widget_set_valign(r, GTK_ALIGN_CENTER);
      gtk_box_append(GTK_BOX(root), r);
      g_object_set_data(G_OBJECT(root), "xp-l4", d);
      g_object_set_data(G_OBJECT(root), "xp-l5", s);
    }
    g_object_set_data(G_OBJECT(root), "xp-l2", l2);
    g_object_set_data(G_OBJECT(root), "xp-l3", l3);
  }
  g_object_set_data(G_OBJECT(root), "xp-img", img);
  g_object_set_data(G_OBJECT(root), "xp-label", name);
  g_object_set_data(G_OBJECT(root), "xp-li", li);
  g_object_set_data(G_OBJECT(root), "xp-size", GINT_TO_POINTER(sz));
  add_drag(t, root);
  gtk_list_item_set_child(li, root);
}

static void grid_bind(GtkSignalListItemFactory *f, GtkListItem *li, XpTab *t) {
  XpViewMode m = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(f), "mode"));
  GFileInfo *i = gtk_list_item_get_item(li);
  GtkWidget *root = gtk_list_item_get_child(li);
  GtkWidget *img = g_object_get_data(G_OBJECT(root), "xp-img");
  int sz = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(root), "xp-size"));
  set_icon(img, i);
  if (sz >= 48 && xp_set->thumbnails) xp_thumb_request(img, i, sz);
  char *n = xp_info_display_name(i);
  gtk_label_set_text(GTK_LABEL(g_object_get_data(G_OBJECT(root), "xp-label")), n);
  gtk_widget_set_tooltip_text(root, g_file_info_get_display_name(i));
  g_free(n);
  GtkWidget *l2 = g_object_get_data(G_OBJECT(root), "xp-l2");
  if (l2) {
    GtkWidget *l3 = g_object_get_data(G_OBJECT(root), "xp-l3");
    gtk_label_set_text(GTK_LABEL(l2), xp_type_desc(i));
    char *s3 = NULL;
    if (m == XP_VIEW_CONTENT) s3 = t->is_search ? parent_path(i) : NULL;
    else if (!xp_info_is_dir(i)) s3 = xp_format_size(g_file_info_get_size(i));
    gtk_label_set_text(GTK_LABEL(l3), s3 ? s3 : "");
    g_free(s3);
    GtkWidget *l4 = g_object_get_data(G_OBJECT(root), "xp-l4");
    if (l4) {
      char *d = xp_format_time(g_file_info_get_attribute_uint64(i, "time::modified"));
      char *dd = g_strdup_printf("Date modified: %s", d);
      gtk_label_set_text(GTK_LABEL(l4), dd);
      char *s5 = xp_info_is_dir(i) ? g_strdup("") : xp_format_size(g_file_info_get_size(i));
      char *ss = *s5 ? g_strdup_printf("Size: %s", s5) : g_strdup("");
      gtk_label_set_text(GTK_LABEL(g_object_get_data(G_OBJECT(root), "xp-l5")), ss);
      g_free(d); g_free(dd); g_free(s5); g_free(ss);
    }
  }
  apply_item_classes(root, i);
  bound_track(t, root, TRUE);
}

static void grid_unbind(GtkSignalListItemFactory *f, GtkListItem *li, XpTab *t) {
  GtkWidget *root = gtk_list_item_get_child(li);
  GtkWidget *img = g_object_get_data(G_OBJECT(root), "xp-img");
  if (img) xp_thumb_cancel(img);
  bound_track(t, root, FALSE);
}

static void setup_grid_factory(XpTab *t) {
  GtkListItemFactory *f = gtk_signal_list_item_factory_new();
  g_object_set_data(G_OBJECT(f), "mode", GINT_TO_POINTER(t->mode));
  g_signal_connect(f, "setup", G_CALLBACK(grid_setup), t);
  g_signal_connect(f, "bind", G_CALLBACK(grid_bind), t);
  g_signal_connect(f, "unbind", G_CALLBACK(grid_unbind), t);
  gboolean one = t->mode == XP_VIEW_LIST || t->mode == XP_VIEW_CONTENT;
  gtk_grid_view_set_max_columns(GTK_GRID_VIEW(t->gridview), one ? 1 : 64);
  gtk_grid_view_set_min_columns(GTK_GRID_VIEW(t->gridview), 1);
  gtk_grid_view_set_factory(GTK_GRID_VIEW(t->gridview), f);
  g_object_unref(f);
}

/* Only the view on screen gets the files: a hidden one kept its rows alive and went
 * on making thumbnails and counting folder sizes nobody saw. */
static void views_attach(XpTab *t) {
  GtkSelectionModel *sm = GTK_SELECTION_MODEL(t->sel);
  gboolean det = t->mode == XP_VIEW_DETAILS;
  GtkColumnView *cv = GTK_COLUMN_VIEW(t->colview);
  GtkGridView *gv = GTK_GRID_VIEW(t->gridview);
  if (gtk_column_view_get_model(cv) != (det ? sm : NULL)) gtk_column_view_set_model(cv, det ? sm : NULL);
  if (gtk_grid_view_get_model(gv) != (det ? NULL : sm)) gtk_grid_view_set_model(gv, det ? NULL : sm);
}

static void set_mode(XpTab *t, XpViewMode m, gboolean remember);
void xp_tab_set_mode(XpTab *t, XpViewMode m) { set_mode(t, m, TRUE); }

static void set_mode(XpTab *t, XpViewMode m, gboolean remember) {
  if (m < XP_VIEW_XLARGE || m > XP_VIEW_CONTENT) return;
  gboolean changed = t->mode != m;
  XpViewMode old = t->mode;
  t->mode = m;
  if (m == XP_VIEW_DETAILS) gtk_stack_set_visible_child_name(GTK_STACK(t->files_stack), "details");
  else {
    if (changed || old == XP_VIEW_DETAILS || !gtk_grid_view_get_factory(GTK_GRID_VIEW(t->gridview))) setup_grid_factory(t);
    gtk_stack_set_visible_child_name(GTK_STACK(t->files_stack), "grid");
  }
  if (changed && remember) view_remember(t->loc, m);
  xp_tab_tree_sync(t);
  gboolean had_focus = changed && gtk_widget_has_focus(old == XP_VIEW_DETAILS ? t->colview : t->gridview);
  if (changed && !had_focus) {
    GtkWidget *fw = gtk_window_get_focus(GTK_WINDOW(t->win->win));
    had_focus = fw && gtk_widget_is_ancestor(fw, old == XP_VIEW_DETAILS ? t->colview : t->gridview);
  }
  views_attach(t);
  if (t->win->cur == t) {
    GAction *a = g_action_map_lookup_action(G_ACTION_MAP(t->win->win), "view-mode");
    g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_int32(m));
    xp_window_update_status(t->win);
  }
  if (had_focus) xp_tab_focus(t);
}

/* Details icon size for every open folder (Ctrl+wheel in Details) */
void xp_tab_set_details_icon(int sz) {
  xp_set->details_icon = sz;
  xp_settings_save_soon();
  GPtrArray *all = xp_all_tabs();
  for (guint k = 0; k < all->len; k++) {
    XpTab *t = all->pdata[k];
    GHashTableIter it; gpointer w;
    g_hash_table_iter_init(&it, t->bound);
    while (g_hash_table_iter_next(&it, &w, NULL)) {
      if (!g_object_get_data(G_OBJECT(w), "xp-hit")) continue;   /* icon views keep their size */
      GtkWidget *img = g_object_get_data(G_OBJECT(w), "xp-img");
      GtkListItem *li = g_object_get_data(G_OBJECT(w), "xp-li");
      GFileInfo *i = li ? gtk_list_item_get_item(li) : NULL;
      details_icon_size(img, sz);
      if (!i) continue;
      if (details_thumbs()) xp_thumb_request(img, i, sz);
      else { xp_thumb_cancel(img); set_icon(img, i); }
    }
  }
  g_ptr_array_free(all, TRUE);
}

void xp_tab_zoom(XpTab *t, int dir) {
  /* In Details the icons grow first (thumbnails get bigger, like Dolphin);
   * past the biggest size the next view comes, in the Windows order. */
  static const int dsz[] = {18, 24, 32, 48, 64};
  if (t->mode == XP_VIEW_DETAILS) {
    int nd = G_N_ELEMENTS(dsz), k = 0;
    for (int j = 0; j < nd; j++) if (dsz[j] <= xp_set->details_icon) k = j;
    if (dir < 0 && dsz[k] < xp_set->details_icon) { xp_tab_set_details_icon(dsz[k]); return; }
    if ((dir < 0 && k > 0) || (dir > 0 && k < nd - 1)) { xp_tab_set_details_icon(dsz[k + (dir > 0 ? 1 : -1)]); return; }
    if (dir < 0) return;
  }
  static const XpViewMode order[] = {XP_VIEW_DETAILS, XP_VIEW_LIST, XP_VIEW_SMALL, XP_VIEW_TILES, XP_VIEW_MEDIUM, XP_VIEW_LARGE, XP_VIEW_XLARGE};
  int n = G_N_ELEMENTS(order), i = 0;
  for (int k = 0; k < n; k++) if (order[k] == t->mode) i = k;
  i = CLAMP(i + dir, 0, n - 1);
  xp_tab_set_mode(t, order[i]);
}

/* ------------------------------------------------------------- opening */
typedef struct { XpWindow *w; GFile *f; } RunAsk;
static void run_ask_done(GObject *o, GAsyncResult *res, gpointer d) {
  RunAsk *ra = d;
  int r = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(o), res, NULL);
  if (!g_list_find(xp_windows(), ra->w)) r = 2;   /* the window closed meanwhile */
  char *p = g_file_get_path(ra->f);
  GFile *dir = g_file_get_parent(ra->f);
  if (r == 0 && p && dir) {
    char *dp = g_file_get_path(dir);
    GError *e = NULL;
    char *q = g_shell_quote(p);
    if (g_str_has_suffix(p, ".desktop")) {
      GDesktopAppInfo *ai = g_desktop_app_info_new_from_filename(p);
      if (ai) {
        GAppLaunchContext *c = xp_launch_context(GTK_WIDGET(ra->w->win));
        g_app_info_launch(G_APP_INFO(ai), NULL, c, &e);
        g_object_unref(c); g_object_unref(ai);
      }
    } else xp_spawn_in(q, dp, &e);
    if (e) { xp_toast(ra->w, "%s", e->message); g_error_free(e); }
    g_free(q); g_free(dp);
  } else if (r == 1) {
    char *u = g_file_get_uri(ra->f);
    GAppLaunchContext *c = xp_launch_context(GTK_WIDGET(ra->w->win));
    g_app_info_launch_default_for_uri(u, c, NULL);
    g_object_unref(c);
    g_free(u);
  }
  g_free(p); g_clear_object(&dir);
  g_object_unref(ra->f); g_free(ra);
}

static void launch_done(GObject *o, GAsyncResult *res, gpointer d) {
  XpWindow *w = d;
  GError *e = NULL;
  if (!g_app_info_launch_default_for_uri_finish(res, &e)) {
    if (g_list_find(xp_windows(), w)) xp_toast(w, "No app is set to open this file: %s", e->message);
    g_error_free(e);
  }
}

void xp_open_file(XpWindow *w, GFile *f, GFileInfo *info) {
  GFileInfo *own = NULL;
  if (!info) info = own = g_file_query_info(f, "standard::type,standard::content-type,access::can-execute,standard::name,standard::target-uri", 0, NULL, NULL);
  /* Network browsing: computers and shares are links to smb://, sftp://... folders */
  GFileType ft = info ? g_file_info_get_file_type(info) : G_FILE_TYPE_UNKNOWN;
  if (ft == G_FILE_TYPE_MOUNTABLE || ft == G_FILE_TYPE_SHORTCUT) {
    const char *tu = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_STANDARD_TARGET_URI);
    char *u = tu ? g_strdup(tu) : g_file_get_uri(f);
    if (w->cur) xp_tab_go(w->cur, u, TRUE);
    g_free(u);
    if (own) g_object_unref(own);
    return;
  }
  if (info && g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY) {
    char *u = g_file_get_uri(f);
    if (w->cur) xp_tab_go(w->cur, u, TRUE);
    g_free(u);
    if (own) g_object_unref(own);
    return;
  }
  if (xp_portal_file_activated(w, f)) {
    g_clear_object(&own);
    return;
  }
  const char *ct = info ? xp_info_content_type(info) : NULL;
  gboolean exec = FALSE;
  if (g_file_is_native(f)) {
    char *p = g_file_get_path(f);
    exec = p && g_file_test(p, G_FILE_TEST_IS_EXECUTABLE) &&
           (!ct || g_content_type_can_be_executable(ct) || g_str_has_suffix(p, ".AppImage") ||
            g_str_has_suffix(p, ".appimage")) && !xp_is_text_type(ct) ? TRUE : FALSE;
    if (p && g_str_has_suffix(p, ".desktop")) exec = TRUE;
    if (ct && (g_content_type_is_a(ct, "application/x-shellscript") || g_content_type_is_a(ct, "text/x-python")) &&
        p && g_file_test(p, G_FILE_TEST_IS_EXECUTABLE)) exec = TRUE;
    g_free(p);
  }
  if (exec) {
    /* like Windows SmartScreen asking, but for any program */
    char *bn = g_file_get_basename(f);
    GtkAlertDialog *ad = gtk_alert_dialog_new("Run \"%s\"?", bn);
    gtk_alert_dialog_set_detail(ad, "This is a program or script. Run it only if you trust where it came from.");
    const char *btn[] = {"Run", "Open as file", "Cancel", NULL};
    gtk_alert_dialog_set_buttons(ad, btn);
    gtk_alert_dialog_set_cancel_button(ad, 2);
    gtk_alert_dialog_set_default_button(ad, 2);
    RunAsk *ra = g_new0(RunAsk, 1); ra->w = w; ra->f = g_object_ref(f);
    gtk_alert_dialog_choose(ad, GTK_WINDOW(w->win), NULL, run_ask_done, ra);
    g_object_unref(ad); g_free(bn);
    if (own) g_object_unref(own);
    return;
  }
  if (g_file_is_native(f) && !xp_openwith_has_default(f)) {
    /* like Windows "How do you want to open this file?" */
    GList *l = g_list_append(NULL, g_object_ref(f));
    xp_openwith_dialog(w, l);
    g_list_free_full(l, g_object_unref);
    if (own) g_object_unref(own);
    return;
  }
  char *u = g_file_get_uri(f);
  GAppLaunchContext *ctx = xp_launch_context(GTK_WIDGET(w->win));
  g_app_info_launch_default_for_uri_async(u, ctx, NULL, launch_done, w);
  if (xp_set->track_recent) gtk_recent_manager_add_item(gtk_recent_manager_get_default(), u);
  g_object_unref(ctx);
  g_free(u);
  if (own) g_object_unref(own);
}

static void open_info(XpTab *t, GFileInfo *i, int where) {
  GFile *f = xp_info_file(i);
  if (!f) return;
  if (where == 0 && !xp_info_is_dir(i) && xp_portal_file_activated(t->win, f)) return;
  if (t->is_trash) { GList *l = g_list_append(NULL, f); xp_properties_show(t->win, l); g_list_free(l); return; }
  GFileType ft = g_file_info_get_file_type(i);
  if (ft == G_FILE_TYPE_MOUNTABLE || ft == G_FILE_TYPE_SHORTCUT) {
    const char *tu = g_file_info_get_attribute_string(i, G_FILE_ATTRIBUTE_STANDARD_TARGET_URI);
    char *u = tu ? g_strdup(tu) : g_file_get_uri(f);
    if (where == 1) xp_window_add_tab(t->win, u, FALSE);
    else if (where == 2) { const char *l[] = {u, NULL}; xp_window_new(gtk_window_get_application(GTK_WINDOW(t->win->win)), l); }
    else xp_tab_go(t, u, TRUE);
    g_free(u);
    return;
  }
  if (xp_info_is_dir(i)) {
    char *u = g_file_get_uri(f);
    if (where == 1) xp_window_add_tab(t->win, u, FALSE);
    else if (where == 2) { const char *l[] = {u, NULL}; xp_window_new(gtk_window_get_application(GTK_WINDOW(t->win->win)), l); }
    else xp_tab_go(t, u, TRUE);
    g_free(u);
  } else if (xp_set->open_archives && where != 2 && xp_archive_opens_inside(i) && g_file_is_native(f)) {
    /* like Windows: a ZIP (7z, RAR, TAR...) opens as a folder */
    XpTab *dst = where == 1 ? xp_window_add_tab(t->win, LOC_HOME, FALSE) : t;
    xp_archive_browse(dst, f);
  } else xp_open_file(t->win, f, i);
}

void xp_tab_open_selection(XpTab *t, int where) {
  GList *l = xp_tab_selected_infos(t);
  guint n = g_list_length(l);
  /* several folders open in tabs, like Windows Ctrl+Enter */
  if (n > 1 && where == 0) where = -1;
  for (GList *x = l; x; x = x->next) open_info(t, x->data, where < 0 ? (xp_info_is_dir(x->data) ? 1 : 0) : where);
  g_list_free_full(l, g_object_unref);
}

static void on_activate(GtkWidget *view, guint pos, XpTab *t) {
  if (gtk_selection_model_is_selected(GTK_SELECTION_MODEL(t->sel), pos)) {
    GtkBitset *bs = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(t->sel));
    gboolean many = gtk_bitset_get_size(bs) > 1;
    gtk_bitset_unref(bs);
    if (many) { xp_tab_open_selection(t, 0); return; }
  }
  GFileInfo *i = g_list_model_get_item(G_LIST_MODEL(t->sel), pos);
  if (i) { open_info(t, i, 0); g_object_unref(i); }
}

/* ------------------------------------------------------- context menus */
static GtkListItem *pick_item(GtkWidget *view, double x, double y) {
  GtkWidget *p = gtk_widget_pick(view, x, y, GTK_PICK_DEFAULT);
  for (; p && p != view; p = gtk_widget_get_parent(p)) {
    GtkListItem *li = g_object_get_data(G_OBJECT(p), "xp-li");
    if (li && gtk_list_item_get_item(li)) return li;
  }
  return NULL;
}

static GMenuItem *icon_item(const char *label, const char *action, const char *icon) {
  GMenuItem *it = g_menu_item_new(label, action);
  GIcon *ic = g_themed_icon_new(icon);
  GVariant *v = g_icon_serialize(ic);
  g_menu_item_set_attribute_value(it, "verb-icon", v);
  if (v) g_variant_unref(v);
  g_object_unref(ic);
  return it;
}

static void mi(GMenu *m, const char *label, const char *action, const char *accel) {
  GMenuItem *it = g_menu_item_new(label, action);
  if (accel) g_menu_item_set_attribute(it, "accel", "s", accel);
  g_menu_append_item(m, it);
  g_object_unref(it);
}

void xp_tab_context_menu(XpTab *t, GtkWidget *wd, double x, double y, gboolean on_item) {
  GList *sel = xp_tab_selected_infos(t);
  if (!sel) on_item = FALSE;
  GMenu *m = g_menu_new();
  if (on_item) {
    guint n = g_list_length(sel);
    GFileInfo *first = sel->data;
    gboolean all_dirs = TRUE;
    for (GList *l = sel; l; l = l->next) if (!xp_info_is_dir(l->data)) all_dirs = FALSE;
    /* Windows 11 icon row */
    GMenu *top = g_menu_new();
    GMenuItem *it;
    it = icon_item("Cut", "win.cut", "edit-cut-symbolic"); g_menu_append_item(top, it); g_object_unref(it);
    it = icon_item("Copy", "win.copy", "edit-copy-symbolic"); g_menu_append_item(top, it); g_object_unref(it);
    if (!t->is_trash) { it = icon_item("Rename", "win.rename", "edit-rename-symbolic"); g_menu_append_item(top, it); g_object_unref(it); }
    it = icon_item("Delete", "win.delete", "user-trash-symbolic"); g_menu_append_item(top, it); g_object_unref(it);
    GMenuItem *sec = g_menu_item_new_section(NULL, G_MENU_MODEL(top));
    g_menu_item_set_attribute(sec, "display-hint", "s", "horizontal-buttons");
    g_menu_append_item(m, sec);
    g_object_unref(sec); g_object_unref(top);

    GMenu *s1 = g_menu_new();
    if (t->is_trash) {
      mi(s1, "Restore", "win.restore", NULL);
      mi(s1, "Delete permanently", "win.delete-permanent", "<Shift>Delete");
    } else {
      mi(s1, "Open", "win.open", "Return");
      if (all_dirs) {
        mi(s1, "Open in new tab", "win.open-new-tab", NULL);
        mi(s1, "Open in new window", "win.open-new-window", NULL);
        if (t->tree_on) mi(s1, "Expand everything inside", "win.tree-expand-selection", "asterisk");
      }
      if (n == 1 && !all_dirs) {
        const char *ct = xp_info_content_type(first);
        GList *apps = ct ? g_app_info_get_all_for_type(ct) : NULL;
        {
          GMenu *ow = g_menu_new();
          int c = 0;
          for (GList *a = apps; a && c < 15; a = a->next, c++) {
            const char *id = g_app_info_get_id(a->data);
            if (!id) continue;
            GMenuItem *ai = g_menu_item_new(g_app_info_get_display_name(a->data), NULL);
            g_menu_item_set_action_and_target_value(ai, "win.open-with-app", g_variant_new_string(id));
            GIcon *aic = g_app_info_get_icon(a->data);
            if (aic) g_menu_item_set_icon(ai, aic);
            g_menu_append_item(ow, ai); g_object_unref(ai);
          }
          GMenu *ow2 = g_menu_new();
          mi(ow2, "Choose another app", "win.open-with-other", NULL);
          g_menu_append_section(ow, NULL, G_MENU_MODEL(ow2));
          g_object_unref(ow2);
          g_menu_append_submenu(s1, "Open with", G_MENU_MODEL(ow));
          g_object_unref(ow);
          g_list_free_full(apps, g_object_unref);
        }
      }
      if (n == 1 && !all_dirs) mi(s1, "Quick Look", "win.quick-look", "space");
      if (n == 1 && !t->is_trash && xp_img_is_image(first)) {
        if (xp_wall_can_set(xp_info_file(first))) xp_wall_menu(s1, wd ? wd : t->files_stack);   /* no widget from the Menu key */   /* borrowed GFile */
      }
    }
    g_menu_append_section(m, NULL, G_MENU_MODEL(s1));
    g_object_unref(s1);
    if (!t->is_trash) {
      GMenu *s2 = g_menu_new();
      guint narch = 0;
      for (GList *l = sel; l; l = l->next) if (xp_archive_is_archive(l->data)) narch++;
      if (narch) {
        mi(s2, "Extract all...", "win.extract-all", "<Control><Alt>e");
        mi(s2, "Extract here", "win.extract-here", "<Control><Alt><Shift>x");
        if (narch == 1) {
          char *st = g_strdup(g_file_info_get_display_name(first));
          const char *dot = strstr(st, ".tar.");
          if (!dot) dot = strrchr(st, '.');
          if (dot && dot > st) st[dot - st] = 0;
          char *lab = g_strdup_printf("Extract to \"%s\\\"", st);
          mi(s2, lab, "win.extract", "<Control><Alt>x");
          g_free(lab); g_free(st);
        } else mi(s2, "Extract each to its own folder", "win.extract", "<Control><Alt>x");
      }
      GMenu *cz = g_menu_new();
      const char *cf[][2] = {{"ZIP File", "zip"}, {"7z File", "7z"}, {"TAR.GZ File", "tgz"}, {"TAR.XZ File", "txz"},
                             {"TAR.ZST File", "tzst"}, {"RAR File", "rar"}};
      for (guint k = 0; k < G_N_ELEMENTS(cf); k++) {
        GMenuItem *ci = g_menu_item_new(cf[k][0], NULL);
        g_menu_item_set_action_and_target_value(ci, "win.compress-to", g_variant_new_string(cf[k][1]));
        if (k == 0) g_menu_item_set_attribute(ci, "accel", "s", "<Control><Alt>z");
        g_menu_append_item(cz, ci); g_object_unref(ci);
      }
      /* the rest; one file alone can also be just compressed, without a tar around it */
      GMenu *cmore = g_menu_new(), *cmore1 = g_menu_new(), *cmore2 = g_menu_new();
      const char *mf[][2] = {{"TAR.BZ2 File", "tbz2"}, {"TAR.LZ4 File", "tlz4"}, {"TAR.LZ File", "tlz"},
                             {"TAR.LZMA File", "tlzma"}, {"TAR File", "tar"}, {"ISO Disc Image", "iso"},
                             {"CPIO File", "cpio"}, {"WIM Image", "wim"}};
      const char *sf[][2] = {{"GZ File", "gz"}, {"BZ2 File", "bz2"}, {"XZ File", "xz"}, {"ZST File", "zst"},
                             {"LZ4 File", "lz4"}, {"LZ File", "lz"}};
      for (guint k = 0; k < G_N_ELEMENTS(mf); k++) {
        GMenuItem *ci = g_menu_item_new(mf[k][0], NULL);
        g_menu_item_set_action_and_target_value(ci, "win.compress-to", g_variant_new_string(mf[k][1]));
        g_menu_append_item(cmore1, ci); g_object_unref(ci);
      }
      g_menu_append_section(cmore, NULL, G_MENU_MODEL(cmore1));
      if (n == 1 && g_file_info_get_file_type(first) == G_FILE_TYPE_REGULAR) {
        for (guint k = 0; k < G_N_ELEMENTS(sf); k++) {
          GMenuItem *ci = g_menu_item_new(sf[k][0], NULL);
          g_menu_item_set_action_and_target_value(ci, "win.compress-to", g_variant_new_string(sf[k][1]));
          g_menu_append_item(cmore2, ci); g_object_unref(ci);
        }
        g_menu_append_section(cmore, "This file alone", G_MENU_MODEL(cmore2));
      }
      GMenu *cz2 = g_menu_new();
      g_menu_append_submenu(cz2, "Other formats", G_MENU_MODEL(cmore));
      mi(cz2, "Additional options...", "win.compress-dialog", "<Control><Alt><Shift>z");
      g_menu_append_section(cz, NULL, G_MENU_MODEL(cz2));
      g_menu_append_submenu(s2, "Compress to", G_MENU_MODEL(cz));
      g_object_unref(cz); g_object_unref(cz2); g_object_unref(cmore); g_object_unref(cmore1); g_object_unref(cmore2);
      guint nimg = 0;
      for (GList *l = sel; l; l = l->next) if (xp_img_is_image(l->data)) nimg++;
      if (nimg && nimg == n) {
        GMenu *im = g_menu_new(), *im1 = g_menu_new(), *im2 = g_menu_new(), *im3 = g_menu_new();
        const char *ops[][2] = {{"Resize to Small (854 x 480)", "resize-small"}, {"Resize to Medium (1366 x 768)", "resize-medium"},
                                {"Resize to Large (1920 x 1080)", "resize-large"}, {"Resize to Phone (320 x 568)", "resize-phone"},
                                {"Rotate right", "rotate-right"}, {"Rotate left", "rotate-left"},
                                {"Convert to JPG", "to-jpg"}, {"Convert to PNG", "to-png"}, {"Convert to WebP", "to-webp"}};
        for (guint k = 0; k < G_N_ELEMENTS(ops); k++) {
          GMenuItem *ii = g_menu_item_new(ops[k][0], NULL);
          g_menu_item_set_action_and_target_value(ii, "win.image", g_variant_new_string(ops[k][1]));
          g_menu_append_item(k < 4 ? im1 : k < 6 ? im2 : im3, ii); g_object_unref(ii);
        }
        g_menu_append_section(im, NULL, G_MENU_MODEL(im1));
        g_menu_append_section(im, NULL, G_MENU_MODEL(im2));
        g_menu_append_section(im, NULL, G_MENU_MODEL(im3));
        g_menu_append_submenu(s2, "Image", G_MENU_MODEL(im));
        g_object_unref(im); g_object_unref(im1); g_object_unref(im2); g_object_unref(im3);
      }
      if (n > 1) mi(s2, "Bulk rename...", "win.bulk-rename", "F2");
      mi(s2, "Copy as path", "win.copy-path", "<Control><Shift>c");
      mi(s2, "Create shortcut (link)", "win.create-link", NULL);
      if (all_dirs) {
        mi(s2, "Pin to Quick access", "win.pin-selection", NULL);
        if (n == 1) {
          GFile *f = xp_info_file(first);
          char *u = f ? g_file_get_uri(f) : NULL;
          if (u) {
            GMenuItem *x1 = g_menu_item_new("Open in Terminal", NULL);
            g_menu_item_set_action_and_target_value(x1, "win.terminal-at", g_variant_new_string(u));
            g_menu_append_item(s2, x1); g_object_unref(x1);
            GMenuItem *x2 = g_menu_item_new("Analyze disk usage", NULL);
            g_menu_item_set_action_and_target_value(x2, "win.du-at", g_variant_new_string(u));
            g_menu_append_item(s2, x2); g_object_unref(x2);
            mi(s2, "Find duplicate files", "win.find-dupes", NULL);
            GMenuItem *x3 = g_menu_item_new("Always open Xplora here", NULL);
            g_menu_item_set_action_and_target_value(x3, "win.set-start", g_variant_new_string(u));
            g_menu_append_item(s2, x3); g_object_unref(x3);
          }
          g_free(u);
        }
      }
      g_menu_append_section(m, NULL, G_MENU_MODEL(s2));
      g_object_unref(s2);
    }
    GMenu *s3 = g_menu_new();
    if (!t->is_trash) mi(s3, "What's using this?", "win.locksmith", NULL);
    if (!t->is_trash) {
      guint nreg = 0;
      for (GList *l = sel; l; l = l->next) {
        GFile *f = xp_info_file(l->data);
        if (!xp_info_is_dir(l->data) && f && g_file_is_native(f)) nreg++;
      }
      if (nreg) {
        GMenu *mm = g_menu_new();
        if (n == 1 && nreg == 1) mi(mm, "View and edit all metadata…", "win.metadata-edit", NULL);
        mi(mm, nreg == 1 ? "Remove all metadata…" : "Remove all metadata from selected files…", "win.metadata-remove", NULL);
        g_menu_append_submenu(s3, "Metadata", G_MENU_MODEL(mm));
        g_object_unref(mm);
      }
    }
    mi(s3, "Properties", "win.properties", "<Alt>Return");
    g_menu_append_section(m, NULL, G_MENU_MODEL(s3));
    g_object_unref(s3);
  } else {
    GMenu *s1 = g_menu_new(), *s2 = g_menu_new(), *s3 = g_menu_new(), *s4 = g_menu_new();
    GMenu *view = g_menu_new(), *sort = g_menu_new(), *nw = g_menu_new();
    const char *names[] = {"Extra large icons", "Large icons", "Medium icons", "Small icons", "List", "Details", "Tiles", "Content"};
    for (int i = 0; i < 8; i++) {
      GMenuItem *it = g_menu_item_new(names[i], NULL);
      g_menu_item_set_action_and_target_value(it, "win.view-mode", g_variant_new_int32(i + 1));
      g_menu_append_item(view, it); g_object_unref(it);
    }
    const char *sn[][2] = {{"Name", "name"}, {"Date modified", "date"}, {"Type", "type"}, {"Size", "size"}};
    for (int i = 0; i < 4; i++) {
      GMenuItem *it = g_menu_item_new(sn[i][0], NULL);
      g_menu_item_set_action_and_target_value(it, "win.sort-by", g_variant_new_string(sn[i][1]));
      g_menu_append_item(sort, it); g_object_unref(it);
    }
    g_menu_append_submenu(s1, "View", G_MENU_MODEL(view));
    g_menu_append_submenu(s1, "Sort by", G_MENU_MODEL(sort));
    mi(s1, "Refresh", "win.refresh", "F5");
    if (!t->is_trash && !t->is_search) {
      mi(s2, "Paste", "win.paste", "<Control>v");
      mi(s2, "Undo", "win.undo", "<Control>z");
      mi(nw, "Folder", "win.new-folder", "<Control><Shift>n");
      mi(nw, "Text Document", "win.new-text", NULL);
      mi(nw, "Empty File", "win.new-file", NULL);
      g_menu_append_submenu(s2, "New", G_MENU_MODEL(nw));
      mi(s3, "Open in Terminal", "win.open-terminal", NULL);
      mi(s3, "Analyze disk usage", "win.disk-usage", NULL);
      mi(s3, "Find duplicate files", "win.find-dupes", NULL);
      mi(s3, "Pin to Quick access", "win.pin-selection", NULL);
    }
    if (t->is_trash) { mi(s2, "Empty Recycle Bin", "win.empty-trash", NULL); mi(s2, "Restore all items", "win.restore-all", NULL); }
    mi(s3, "Select all", "win.select-all", "<Control>a");
    mi(s4, "Properties", "win.properties", "<Alt>Return");
    g_menu_append_section(m, NULL, G_MENU_MODEL(s1));
    g_menu_append_section(m, NULL, G_MENU_MODEL(s2));
    g_menu_append_section(m, NULL, G_MENU_MODEL(s3));
    g_menu_append_section(m, NULL, G_MENU_MODEL(s4));
    g_object_unref(s1); g_object_unref(s2); g_object_unref(s3); g_object_unref(s4);
    g_object_unref(view); g_object_unref(sort); g_object_unref(nw);
  }
  GtkWidget *pop = gtk_popover_menu_new_from_model(G_MENU_MODEL(m));
  gtk_widget_set_parent(pop, t->overlay);
  gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
  gtk_widget_set_halign(pop, GTK_ALIGN_START);
  graphene_point_t pt = GRAPHENE_POINT_INIT((float)x, (float)y);
  if (wd && x >= 0 && gtk_widget_compute_point(wd, t->overlay, &GRAPHENE_POINT_INIT((float)x, (float)y), &pt)) {}
  else if (x < 0) { pt.x = 80; pt.y = 60; }
  gtk_popover_set_pointing_to(GTK_POPOVER(pop), &(GdkRectangle){(int)pt.x, (int)pt.y, 1, 1});
  xp_popover_drop_on_close(pop);
  gtk_popover_popup(GTK_POPOVER(pop));
  g_object_unref(m);
  g_list_free_full(sel, g_object_unref);
}

static void view_click(GtkGestureClick *g, int n, double x, double y, XpTab *t) {
  GtkWidget *view = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
  guint b = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g));
  GtkListItem *li = pick_item(view, x, y);
  if (b == GDK_BUTTON_SECONDARY) {
    gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
    if (li) {
      guint pos = gtk_list_item_get_position(li);
      if (!gtk_selection_model_is_selected(GTK_SELECTION_MODEL(t->sel), pos))
        gtk_selection_model_select_item(GTK_SELECTION_MODEL(t->sel), pos, TRUE);
    } else gtk_selection_model_unselect_all(GTK_SELECTION_MODEL(t->sel));
    xp_tab_context_menu(t, view, x, y, li != NULL);
  } else if (b == GDK_BUTTON_MIDDLE && li) {
    GFileInfo *i = gtk_list_item_get_item(li);
    if (xp_info_is_dir(i)) open_info(t, i, 1);
  } else if (b == GDK_BUTTON_PRIMARY && !li) {
    GdkModifierType m = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(g));
    /* clicking empty space clears the selection, unless on the header */
    GtkWidget *p = gtk_widget_pick(view, x, y, GTK_PICK_DEFAULT);
    gboolean header = FALSE;
    for (; p && p != view; p = gtk_widget_get_parent(p))
      if (!g_strcmp0(gtk_widget_get_css_name(p), "header") || GTK_IS_SCROLLBAR(p)) header = TRUE;
    if (!header && !(m & (GDK_CONTROL_MASK | GDK_SHIFT_MASK))) gtk_selection_model_unselect_all(GTK_SELECTION_MODEL(t->sel));
  }
}

/* ------------------------------------------------------------ rename */
typedef struct { XpTab *t; GtkWidget *pop, *entry; GFile *file; gboolean done; } Ren;

static void ren_apply(Ren *r) {
  if (r->done) return;
  r->done = TRUE;
  const char *nn = gtk_editable_get_text(GTK_EDITABLE(r->entry));
  char *old = g_file_get_basename(r->file);
  if (*nn && strcmp(nn, old)) xp_ops_rename(r->t->win, r->file, nn);
  g_free(old);
  gtk_popover_popdown(GTK_POPOVER(r->pop));
}
static void ren_activate(GtkEntry *e, Ren *r) { ren_apply(r); xp_tab_focus(r->t); }
static gboolean ren_key(GtkEventControllerKey *k, guint kv, guint c, GdkModifierType m, Ren *r) {
  if (kv == GDK_KEY_Escape) { r->done = TRUE; gtk_popover_popdown(GTK_POPOVER(r->pop)); xp_tab_focus(r->t); return TRUE; }
  return FALSE;
}
static void ren_closed(GtkPopover *p, Ren *r) {
  ren_apply(r);
  if (g_object_get_data(G_OBJECT(r->t->overlay), "xp-ren") == (gpointer)p)
    g_object_set_data(G_OBJECT(r->t->overlay), "xp-ren", NULL);
  gtk_widget_unparent(GTK_WIDGET(p));
  g_object_unref(r->file);
  g_free(r);
}

static gboolean rename_retry(gpointer d);

static gboolean start_rename_at(XpTab *t, guint pos) {
  GtkWidget *target = NULL;
  GHashTableIter it; gpointer k;
  g_hash_table_iter_init(&it, t->bound);
  while (g_hash_table_iter_next(&it, &k, NULL)) {
    GtkListItem *li = g_object_get_data(G_OBJECT(k), "xp-li");
    if (li && gtk_list_item_get_item(li) && gtk_list_item_get_position(li) == pos && gtk_widget_get_mapped(k)) {
      if (t->mode == XP_VIEW_DETAILS && !g_object_get_data(G_OBJECT(k), "xp-img")) continue;
      target = k; break;
    }
  }
  if (!target) return FALSE;
  /* one rename at a time: a pending one is committed first, like Windows */
  GtkWidget *open_ren = g_object_get_data(G_OBJECT(t->overlay), "xp-ren");
  if (open_ren) gtk_popover_popdown(GTK_POPOVER(open_ren));
  GFileInfo *i = g_list_model_get_item(G_LIST_MODEL(t->sel), pos);
  if (!i) return FALSE;
  GFile *f = xp_info_file(i);
  if (!f) { g_object_unref(i); return FALSE; }
  graphene_rect_t b;
  if (!gtk_widget_compute_bounds(target, t->overlay, &b)) { g_object_unref(i); return FALSE; }
  Ren *r = g_new0(Ren, 1);
  r->t = t; r->file = g_object_ref(f);
  r->pop = gtk_popover_new();
  gtk_popover_set_has_arrow(GTK_POPOVER(r->pop), FALSE);
  gtk_popover_set_position(GTK_POPOVER(r->pop), GTK_POS_BOTTOM);
  r->entry = gtk_entry_new();
  const char *name = g_file_info_get_name(i);
  char *disp = g_filename_display_name(name);
  gtk_editable_set_text(GTK_EDITABLE(r->entry), disp);
  gtk_editable_set_width_chars(GTK_EDITABLE(r->entry), CLAMP((int)g_utf8_strlen(disp, -1) + 4, 20, 60));
  gtk_popover_set_child(GTK_POPOVER(r->pop), r->entry);
  gtk_widget_set_parent(r->pop, t->overlay);
  gtk_popover_set_pointing_to(GTK_POPOVER(r->pop), &(GdkRectangle){(int)b.origin.x, (int)(b.origin.y), (int)b.size.width, (int)b.size.height});
  g_signal_connect(r->entry, "activate", G_CALLBACK(ren_activate), r);
  GtkEventController *kc = gtk_event_controller_key_new();
  g_signal_connect(kc, "key-pressed", G_CALLBACK(ren_key), r);
  gtk_widget_add_controller(r->entry, kc);
  g_signal_connect(r->pop, "closed", G_CALLBACK(ren_closed), r);
  g_object_set_data(G_OBJECT(t->overlay), "xp-ren", r->pop);
  g_object_set_data(G_OBJECT(r->pop), "xp-ren-data", r);
  gtk_popover_popup(GTK_POPOVER(r->pop));
  gtk_widget_grab_focus(r->entry);
  /* select the name without the extension, like Windows */
  const char *dot = strrchr(disp, '.');
  int end = (!xp_info_is_dir(i) && dot && dot != disp) ? (int)g_utf8_pointer_to_offset(disp, dot) : -1;
  gtk_editable_select_region(GTK_EDITABLE(r->entry), 0, end);
  g_free(disp);
  g_object_unref(i);
  return TRUE;
}

typedef struct { XpTab *t; guint pos; int tries; } RenRetry;
static gboolean rename_retry(gpointer d) {
  RenRetry *rr = d;
  if (start_rename_at(rr->t, rr->pos) || ++rr->tries > 20) { rr->t->rename_src = 0; return G_SOURCE_REMOVE; }
  return G_SOURCE_CONTINUE;
}

static void rename_stop(XpTab *t) {
  if (t->rename_src) { g_source_remove(t->rename_src); t->rename_src = 0; }
}

void xp_tab_start_rename(XpTab *t) {
  if (t->is_trash || !on_files_page(t)) return;
  GtkBitset *bs = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(t->sel));
  if (gtk_bitset_is_empty(bs)) { gtk_bitset_unref(bs); return; }
  guint pos = gtk_bitset_get_minimum(bs);
  gtk_bitset_unref(bs);
  scroll_to(t, pos, FALSE);
  if (!start_rename_at(t, pos)) {
    RenRetry *rr = g_new0(RenRetry, 1); rr->t = t; rr->pos = pos;
    rename_stop(t);
    t->rename_src = g_timeout_add_full(G_PRIORITY_DEFAULT, 50, rename_retry, rr, g_free);
  }
}

/* ------------------------------------------------- pending select (new) */
static void check_pending_select(XpTab *t) {
  if (!t->select_name) return;
  int p = find_name(t, t->select_name);
  if (p < 0) return;
  gtk_selection_model_select_item(GTK_SELECTION_MODEL(t->sel), p, TRUE);
  scroll_to(t, p, TRUE);
  g_clear_pointer(&t->select_name, g_free);
  if (t->rename_after) { t->rename_after = FALSE; xp_tab_start_rename(t); }
}

/* ------------------------------------------------------------ keyboard */
static gboolean view_key(GtkEventControllerKey *k, guint kv, guint code, GdkModifierType m, XpTab *t) {
  if (m & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK)) return FALSE;
  gunichar c = gdk_keyval_to_unicode(kv);
  if (!c || !g_unichar_isprint(c) || (c == ' ' && !t->typeahead->len)) return FALSE;
  gint64 now = g_get_monotonic_time();
  if (now - t->typeahead_t > 1000000) g_string_truncate(t->typeahead, 0);
  t->typeahead_t = now;
  char buf[8]; int len = g_unichar_to_utf8(g_unichar_tolower(c), buf); buf[len] = 0;
  g_string_append(t->typeahead, buf);
  guint n = xp_tab_n_items(t);
  if (!n) return TRUE;
  /* same letter again cycles through items starting with it */
  gboolean cycle = TRUE;
  for (gsize i = 1; i < t->typeahead->len; i++) if (t->typeahead->str[i] != t->typeahead->str[0]) cycle = FALSE;
  const char *needle = cycle ? buf : t->typeahead->str;
  GtkBitset *bs = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(t->sel));
  guint start = gtk_bitset_is_empty(bs) ? 0 : gtk_bitset_get_minimum(bs) + (cycle ? 1 : 0);
  gtk_bitset_unref(bs);
  for (guint k2 = 0; k2 < n; k2++) {
    guint pos = (start + k2) % n;
    GFileInfo *i = g_list_model_get_item(G_LIST_MODEL(t->sel), pos);
    char *nm = g_utf8_casefold(g_file_info_get_display_name(i), -1);
    gboolean hit = g_str_has_prefix(nm, needle);
    g_free(nm); g_object_unref(i);
    if (hit) { scroll_to(t, pos, TRUE); break; }
  }
  return TRUE;
}

static gboolean space_key(GtkEventControllerKey *k, guint kv, guint code, GdkModifierType m, XpTab *t) {
  if (kv != GDK_KEY_space || (m & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK | GDK_SHIFT_MASK))) return FALSE;
  if (t->typeahead->len && g_get_monotonic_time() - t->typeahead_t <= 1000000) return FALSE;  /* typing a name with a space */
  if (t->is_trash) return FALSE;
  gtk_widget_activate_action(t->files_stack, "win.quick-look", NULL);
  return TRUE;
}

static gboolean view_scroll(GtkEventControllerScroll *s, double dx, double dy, XpTab *t) {
  GdkModifierType m = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(s));
  if (!(m & GDK_CONTROL_MASK)) {
    /* At the top or bottom already: stop the wheel here. GTK would answer each
     * notch with its edge glow animation (overshoot), a radial gradient redrawn
     * over the list frame by frame: about 4 ms of CPU per notch measured, most of
     * the cost of the wheel. Shift+wheel scrolls sideways and is left to GTK. */
    if (m & GDK_SHIFT_MASK || dy == 0) return FALSE;
    GtkScrolledWindow *sw = GTK_SCROLLED_WINDOW(t->mode == XP_VIEW_DETAILS ? t->col_scroll : t->grid_scroll);
    GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(sw);
    double val = gtk_adjustment_get_value(v);
    if (dy > 0) return val >= gtk_adjustment_get_upper(v) - gtk_adjustment_get_page_size(v) - 0.5;
    return val <= gtk_adjustment_get_lower(v) + 0.5;
  }
  xp_tab_zoom(t, dy < 0 ? 1 : -1);
  return TRUE;
}

/* ------------------------------------------------------------ drop */
static gboolean view_drop(GtkDropTarget *dt, const GValue *v, double x, double y, XpTab *t) {
  if (!G_VALUE_HOLDS(v, GDK_TYPE_FILE_LIST) || t->is_search || t->is_trash) return FALSE;
  GtkWidget *view = t->mode == XP_VIEW_DETAILS ? t->colview : t->gridview;
  graphene_point_t p;
  GFile *dest = NULL;
  if (gtk_widget_compute_point(t->files_stack, view, &GRAPHENE_POINT_INIT((float)x, (float)y), &p)) {
    GtkListItem *li = pick_item(view, p.x, p.y);
    if (li) {
      GFileInfo *i = gtk_list_item_get_item(li);
      if (xp_info_is_dir(i) && xp_info_file(i)) dest = g_object_ref(xp_info_file(i));
    }
  }
  if (!dest) dest = xp_tab_dir(t);
  if (!dest) return FALSE;
  GdkModifierType m = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(dt));
  GdkDragAction act = m & GDK_CONTROL_MASK ? GDK_ACTION_COPY : m & GDK_SHIFT_MASK ? GDK_ACTION_MOVE :
                      (m & GDK_ALT_MASK) ? GDK_ACTION_LINK : 0;
  xp_drop_files(t->win, g_value_get_boxed(v), dest, act);
  g_object_unref(dest);
  return TRUE;
}

/* ------------------------------------------------------- model signals */
static void update_empty(XpTab *t) {
  guint n = xp_tab_n_items(t);
  const GError *err = t->dirlist && !t->store ? gtk_directory_list_get_error(t->dirlist) : NULL;
  if (err && (t->net_busy || (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_NOT_MOUNTED) && xp_net_mount_tab(t)))) {
    /* a network place (or a phone) that is not connected yet: connect, the folder reloads after */
    char *title = xp_loc_title(t->loc), *m = g_strdup_printf("Connecting to %s…", title);
    gtk_label_set_text(GTK_LABEL(t->empty_label), m);
    gtk_widget_set_visible(t->empty_box, TRUE);
    g_free(title); g_free(m);
  } else if (err && (t->net_msg || xp_net_is_remote(t->loc))) {
    char *m = t->net_msg ? g_strdup(t->net_msg) : xp_net_error_text(err, t->loc);
    gtk_label_set_text(GTK_LABEL(t->empty_label), m);
    gtk_widget_set_visible(t->empty_box, TRUE);
    g_free(m);
  } else if (err) {
    const char *msg = g_error_matches(err, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED) ?
      "You don't currently have permission to access this folder." :
      g_error_matches(err, G_IO_ERROR, G_IO_ERROR_NOT_FOUND) ? "This location is not available. It may have been moved or deleted." :
      err->message;
    gtk_label_set_text(GTK_LABEL(t->empty_label), msg);
    gtk_widget_set_visible(t->empty_box, TRUE);
  } else if (n == 0 && !t->loading) {
    gtk_label_set_text(GTK_LABEL(t->empty_label), t->is_search ? "No items match your search." :
                       t->is_trash ? "The Recycle Bin is empty." : "This folder is empty.");
    gtk_widget_set_visible(t->empty_box, TRUE);
  } else gtk_widget_set_visible(t->empty_box, FALSE);
}

void xp_tab_update_empty(XpTab *t) { update_empty(t); }

/* selecting from inside items-changed reenters the selection model while it is
 * still propagating the change, so do it on idle */
static gboolean pending_select_idle(gpointer d) {
  XpTab *t = d;
  t->pending_idle = 0;
  gboolean final = t->select_final;
  t->select_final = FALSE;
  check_pending_select(t);
  /* the folder finished loading without that name: drop the stale request */
  if (final && t->select_name && !t->loading) {
    g_clear_pointer(&t->select_name, g_free);
    t->rename_after = FALSE;
  }
  return G_SOURCE_REMOVE;
}

static void items_changed(GListModel *m, guint pos, guint rem, guint add, XpTab *t) {
  update_empty(t);
  if (add && t->select_name && !t->pending_idle) t->pending_idle = g_idle_add(pending_select_idle, t);
  if (t->win->cur == t) xp_window_update_status(t->win);
}

static void sel_changed(GtkSelectionModel *m, guint pos, guint n, XpTab *t) {
  if (t->win->cur == t) { xp_window_update_status(t->win); xp_window_update_preview(t->win); }
}

static void loading_changed(GObject *o, GParamSpec *p, XpTab *t) {
  t->loading = gtk_directory_list_is_loading(t->dirlist);
  if (!t->loading) xp_trim_memory();   /* give memory from the previous big folder back */
  /* listed fine: if the server goes away later, do not pop up a password dialog by itself */
  if (!t->loading && t->loc && !gtk_directory_list_get_error(t->dirlist) && xp_net_is_remote(t->loc)) {
    g_free(t->net_tried); t->net_tried = g_strdup(t->loc);
  }
  update_empty(t);
  if (!t->loading && t->select_name) {
    t->select_final = TRUE;
    if (!t->pending_idle) t->pending_idle = g_idle_add(pending_select_idle, t);
  }
  if (t->win->cur == t) xp_window_update_status(t->win);
}

static void error_changed(GObject *o, GParamSpec *p, XpTab *t) { update_empty(t); }

/* ------------------------------------------------------------- shortcuts */
static void add_sc(GtkEventController *c, const char *trigger, const char *action) {
  gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(c),
    gtk_shortcut_new(gtk_shortcut_trigger_parse_string(trigger), gtk_named_action_new(action)));
}

static gboolean menu_key(GtkWidget *w, GVariant *args, gpointer d) {
  XpTab *t = d;
  gboolean any = FALSE;
  if (on_files_page(t)) {
    GtkBitset *bs = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(t->sel));
    any = !gtk_bitset_is_empty(bs);
    gtk_bitset_unref(bs);
  }
  xp_tab_context_menu(t, NULL, -1, -1, any);
  return TRUE;
}

/* ------------------------------------------------------------- build */
XpTab *xp_tab_new(XpWindow *w) {
  XpTab *t = g_new0(XpTab, 1);
  t->win = w;
  t->back = g_ptr_array_new_with_free_func(g_free);
  t->fwd = g_ptr_array_new_with_free_func(g_free);
  t->bound = g_hash_table_new(g_direct_hash, g_direct_equal);
  t->typeahead = g_string_new(NULL);
  t->mode = xp_set->default_view;
  t->sort_col = XP_COL_NAME;
  t->dirlist = gtk_directory_list_new(ATTRS, NULL);
  gtk_directory_list_set_monitored(t->dirlist, TRUE);
  gtk_directory_list_set_io_priority(t->dirlist, G_PRIORITY_DEFAULT_IDLE);
  t->dir_load_id = g_signal_connect(t->dirlist, "notify::loading", G_CALLBACK(loading_changed), t);
  t->dir_err_id = g_signal_connect(t->dirlist, "notify::error", G_CALLBACK(error_changed), t);
  t->filter = gtk_custom_filter_new(filter_func, t, NULL);
  t->filtered = gtk_filter_list_model_new(G_LIST_MODEL(g_object_ref(t->dirlist)), GTK_FILTER(g_object_ref(t->filter)));
  t->sorter = gtk_custom_sorter_new(cmp_func, t, NULL);
  t->sorted = gtk_sort_list_model_new(G_LIST_MODEL(g_object_ref(t->filtered)), GTK_SORTER(g_object_ref(t->sorter)));
  t->exp_roots = g_ptr_array_new_with_free_func(g_object_unref);
  t->exp_queue = g_ptr_array_new_with_free_func(g_object_unref);
  t->sel = gtk_multi_selection_new(G_LIST_MODEL(g_object_ref(t->sorted)));
  g_signal_connect(t->sel, "items-changed", G_CALLBACK(items_changed), t);
  g_signal_connect(t->sel, "selection-changed", G_CALLBACK(sel_changed), t);

  t->stack = gtk_stack_new();
  gtk_widget_set_focusable(t->stack, TRUE);
  t->page = t->stack;

  /* details */
  t->colview = gtk_column_view_new(NULL);
  g_object_ref_sink(t->colview);   /* xp_tab_free uses it, even after the window dropped its widgets */
  gtk_column_view_set_enable_rubberband(GTK_COLUMN_VIEW(t->colview), TRUE);
  gtk_column_view_set_reorderable(GTK_COLUMN_VIEW(t->colview), TRUE);
  gtk_column_view_set_single_click_activate(GTK_COLUMN_VIEW(t->colview), xp_set->single_click);
  gtk_column_view_set_tab_behavior(GTK_COLUMN_VIEW(t->colview), GTK_LIST_TAB_ITEM);
  static const XpColumn col_order[] = {XP_COL_NAME, XP_COL_LOCATION, XP_COL_ORIGIN, XP_COL_DELETED, XP_COL_DATE,
                                       XP_COL_TYPE, XP_COL_SIZE, XP_COL_CREATED, XP_COL_PERMS, XP_COL_OWNER};
  for (guint i = 0; i < G_N_ELEMENTS(col_order); i++) {
    XpColumn c = col_order[i];
    add_col(t, c, col_def[c].title, col_def[c].width, col_def[c].expand);
  }
  g_signal_connect(gtk_column_view_get_columns(GTK_COLUMN_VIEW(t->colview)), "items-changed", G_CALLBACK(cols_order_changed), t);
  GtkGesture *hg = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(hg), GDK_BUTTON_SECONDARY);
  gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(hg), GTK_PHASE_CAPTURE);
  g_signal_connect(hg, "pressed", G_CALLBACK(header_click), t);
  gtk_widget_add_controller(t->colview, GTK_EVENT_CONTROLLER(hg));
  g_signal_connect(gtk_column_view_get_sorter(GTK_COLUMN_VIEW(t->colview)), "changed", G_CALLBACK(colview_sort_changed), t);
  g_signal_connect(t->colview, "activate", G_CALLBACK(on_activate), t);
  GtkEventController *tk = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(tk, GTK_PHASE_CAPTURE);
  g_signal_connect(tk, "key-pressed", G_CALLBACK(tree_key), t);
  gtk_widget_add_controller(t->colview, tk);
  t->col_scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(t->col_scroll), t->colview);
  g_signal_connect(t->colview, "map", G_CALLBACK(xp_colview_ellipsize_titles), NULL);

  /* icons / list / tiles */
  t->gridview = gtk_grid_view_new(NULL, NULL);
  g_object_ref_sink(t->gridview);
  gtk_grid_view_set_enable_rubberband(GTK_GRID_VIEW(t->gridview), TRUE);
  gtk_grid_view_set_single_click_activate(GTK_GRID_VIEW(t->gridview), xp_set->single_click);
  gtk_grid_view_set_max_columns(GTK_GRID_VIEW(t->gridview), 64);
  g_signal_connect(t->gridview, "activate", G_CALLBACK(on_activate), t);
  t->grid_scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(t->grid_scroll), t->gridview);

  GtkWidget *views[] = {t->colview, t->gridview};
  for (int i = 0; i < 2; i++) {
    GtkGesture *g = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(g), 0);
    g_signal_connect(g, "pressed", G_CALLBACK(view_click), t);
    gtk_widget_add_controller(views[i], GTK_EVENT_CONTROLLER(g));
    GtkEventController *lg = gtk_event_controller_legacy_new();
    gtk_event_controller_set_propagation_phase(lg, GTK_PHASE_CAPTURE);
    g_signal_connect(lg, "event", G_CALLBACK(drag_or_box), t);
    gtk_widget_add_controller(views[i], lg);
  }

  t->files_stack = gtk_stack_new();
  gtk_widget_add_css_class(t->files_stack, "xp-files");
  gtk_stack_add_named(GTK_STACK(t->files_stack), t->col_scroll, "details");
  gtk_stack_add_named(GTK_STACK(t->files_stack), t->grid_scroll, "grid");
  t->overlay = g_object_ref_sink(gtk_overlay_new());   /* outlives the window: xp_tab_free looks at it */
  gtk_overlay_set_child(GTK_OVERLAY(t->overlay), t->files_stack);
  t->empty_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_add_css_class(t->empty_box, "xp-empty");
  gtk_widget_set_halign(t->empty_box, GTK_ALIGN_CENTER);
  gtk_widget_set_valign(t->empty_box, GTK_ALIGN_START);
  gtk_widget_set_margin_top(t->empty_box, 60);
  gtk_widget_set_can_target(t->empty_box, FALSE);
  t->empty_label = gtk_label_new("");
  gtk_label_set_wrap(GTK_LABEL(t->empty_label), TRUE);
  gtk_box_append(GTK_BOX(t->empty_box), t->empty_label);
  gtk_widget_set_visible(t->empty_box, FALSE);
  gtk_overlay_add_overlay(GTK_OVERLAY(t->overlay), t->empty_box);
  gtk_stack_add_named(GTK_STACK(t->stack), t->overlay, "files");

  GtkDropTarget *dt = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY | GDK_ACTION_MOVE | GDK_ACTION_LINK);
  g_signal_connect(dt, "drop", G_CALLBACK(view_drop), t);
  gtk_widget_add_controller(t->files_stack, GTK_EVENT_CONTROLLER(dt));

  GtkEventController *sc = gtk_shortcut_controller_new();
  add_sc(sc, "<Control>c", "win.copy");
  add_sc(sc, "<Control>Insert", "win.copy");
  add_sc(sc, "<Control>x", "win.cut");
  add_sc(sc, "<Shift>Delete", "win.delete-permanent");
  add_sc(sc, "<Control>v", "win.paste");
  add_sc(sc, "<Shift>Insert", "win.paste");
  add_sc(sc, "Delete", "win.delete");
  add_sc(sc, "KP_Delete", "win.delete");
  add_sc(sc, "<Control>d", "win.delete");
  add_sc(sc, "F2", "win.rename");
  add_sc(sc, "<Control>a", "win.select-all");
  add_sc(sc, "<Control>z", "win.undo");
  add_sc(sc, "<Control>y", "win.redo");
  add_sc(sc, "<Control><Shift>z", "win.redo");
  add_sc(sc, "BackSpace", "win.back");
  add_sc(sc, "<Control><Shift>c", "win.copy-path");
  add_sc(sc, "<Control>Return", "win.open-new-tab");
  add_sc(sc, "<Shift>Return", "win.open-new-window");
  add_sc(sc, "<Control><Shift>Right", "win.tree-expand-all");
  add_sc(sc, "<Control><Shift>KP_Right", "win.tree-expand-all");
  add_sc(sc, "<Control><Shift>Left", "win.tree-collapse-all");
  add_sc(sc, "<Control><Shift>KP_Left", "win.tree-collapse-all");
  gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(sc),
    gtk_shortcut_new(gtk_alternative_trigger_new(gtk_shortcut_trigger_parse_string("Menu"),
                                                 gtk_shortcut_trigger_parse_string("<Shift>F10")),
                     gtk_callback_action_new(menu_key, t, NULL)));
  gtk_widget_add_controller(t->stack, sc);
  GtkEventController *kc = gtk_event_controller_key_new();
  g_signal_connect(kc, "key-pressed", G_CALLBACK(view_key), t);
  gtk_widget_add_controller(t->files_stack, kc);
  GtkEventController *qc = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(qc, GTK_PHASE_CAPTURE);
  g_signal_connect(qc, "key-pressed", G_CALLBACK(space_key), t);
  gtk_widget_add_controller(t->files_stack, qc);
  GtkEventController *zc = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
  gtk_event_controller_set_propagation_phase(zc, GTK_PHASE_CAPTURE);
  g_signal_connect(zc, "scroll", G_CALLBACK(view_scroll), t);
  gtk_widget_add_controller(t->files_stack, zc);

  if (t->mode != XP_VIEW_DETAILS) {
    setup_grid_factory(t);
    gtk_stack_set_visible_child_name(GTK_STACK(t->files_stack), "grid");
  }
  xp_tab_apply_columns(t);
  views_attach(t);
  sync_header(t);
  return t;
}

void xp_tab_free(XpTab *t) {
  t->closing = TRUE;
  rename_stop(t);
  /* a rename box still open goes away without renaming */
  GtkWidget *pop = g_object_get_data(G_OBJECT(t->overlay), "xp-ren");
  Ren *ren = pop ? g_object_get_data(G_OBJECT(pop), "xp-ren-data") : NULL;
  if (ren) {
    ren->done = TRUE;
    g_signal_handlers_disconnect_by_data(pop, ren);
    g_object_set_data(G_OBJECT(t->overlay), "xp-ren", NULL);
    gtk_widget_unparent(pop);
    g_object_unref(ren->file); g_free(ren);
  }
  if (t->pending_idle) { g_source_remove(t->pending_idle); t->pending_idle = 0; }
  if (t->search) { xp_search_free(t->search); t->search = NULL; }
  if (t->du) { xp_du_free(t->du); t->du = NULL; }
  g_signal_handler_disconnect(t->dirlist, t->dir_load_id);
  g_signal_handler_disconnect(t->dirlist, t->dir_err_id);
  g_signal_handlers_disconnect_by_data(t->sel, t);
  exp_stop(t);
  if (t->tree) g_signal_handlers_disconnect_by_data(t->tree, t);
  g_signal_handlers_disconnect_by_data(gtk_column_view_get_sorter(GTK_COLUMN_VIEW(t->colview)), t);
  g_signal_handlers_disconnect_by_data(gtk_column_view_get_columns(GTK_COLUMN_VIEW(t->colview)), t);
  GListModel *cols = gtk_column_view_get_columns(GTK_COLUMN_VIEW(t->colview));
  for (guint i = 0; i < g_list_model_get_n_items(cols); i++) {
    GtkColumnViewColumn *col = g_list_model_get_item(cols, i);
    g_signal_handlers_disconnect_by_data(col, t);
    g_object_unref(col);
  }
  /* the rows go while the tab they point to is still there */
  gtk_column_view_set_model(GTK_COLUMN_VIEW(t->colview), NULL);
  gtk_grid_view_set_model(GTK_GRID_VIEW(t->gridview), NULL);
  if (t->extra_cols) { g_hash_table_unref(t->extra_cols); t->extra_cols = NULL; }
  gtk_directory_list_set_file(t->dirlist, NULL);
  g_hash_table_remove_all(t->bound);
  /* widgets are destroyed with the stack page; models after */
  g_object_unref(t->sel); g_clear_object(&t->tree); g_object_unref(t->sorted); g_object_unref(t->sorter);
  g_ptr_array_unref(t->exp_roots); g_ptr_array_unref(t->exp_queue);
  g_object_unref(t->filtered); g_object_unref(t->filter); g_object_unref(t->dirlist);
  g_clear_object(&t->store);
  g_ptr_array_free(t->back, TRUE); g_ptr_array_free(t->fwd, TRUE);
  g_hash_table_destroy(t->bound);
  g_string_free(t->typeahead, TRUE);
  xp_net_cancel_tab(t);
  g_free(t->loc); g_free(t->filter_text); g_free(t->select_name); g_free(t->net_tried); g_free(t->net_msg);
  g_object_unref(t->colview); g_object_unref(t->gridview); g_object_unref(t->overlay);
  g_free(t);
  xp_trim_memory();
}

/* ------------------------------------------------------------ navigation */
void xp_tab_show_store(XpTab *t, GListStore *store, gboolean search, gboolean trash) {
  if (t->store != store) {
    g_clear_object(&t->store);
    t->store = store ? g_object_ref(store) : NULL;
  }
  t->is_search = search; t->is_trash = trash;
  gtk_directory_list_set_file(t->dirlist, NULL);
  gtk_filter_list_model_set_model(t->filtered, G_LIST_MODEL(t->store));
  t->loading = FALSE;
  xp_tab_apply_columns(t);
  gtk_stack_set_visible_child_name(GTK_STACK(t->stack), "files");
  update_empty(t);
}

static void load(XpTab *t) {
  const char *loc = t->loc;
  exp_stop(t);
  gboolean was_search = t->is_search;
  t->is_search = g_str_has_prefix(loc, LOC_SEARCH);
  t->is_trash = !strcmp(loc, LOC_TRASH);
  xp_net_cancel_tab(t);
  g_clear_pointer(&t->net_tried, g_free);
  g_clear_pointer(&t->net_msg, g_free);
  rename_stop(t);
  /* results of a search we left can be hundreds of megabytes: Back searches again */
  if (was_search && !t->is_search && t->search) { xp_search_free(t->search); t->search = NULL; }
  if (t->store && !t->is_search && !t->is_trash) {
    gtk_filter_list_model_set_model(t->filtered, NULL);
    g_clear_object(&t->store);
    xp_trim_memory();
  }
  g_clear_pointer(&t->filter_text, g_free);
  if (t->du && !g_str_has_prefix(loc, LOC_DU)) xp_du_left(t);
  if (!strcmp(loc, LOC_HOME)) {
    gtk_directory_list_set_file(t->dirlist, NULL);
    if (!t->home_page) { t->home_page = xp_home_page_new(t); gtk_stack_add_named(GTK_STACK(t->stack), t->home_page, "home"); }
    else xp_home_page_refresh(t->home_page);
    gtk_stack_set_visible_child_name(GTK_STACK(t->stack), "home");
  } else if (!strcmp(loc, LOC_THISPC)) {
    gtk_directory_list_set_file(t->dirlist, NULL);
    if (!t->pc_page) { t->pc_page = xp_pc_page_new(t); gtk_stack_add_named(GTK_STACK(t->stack), t->pc_page, "pc"); }
    else xp_pc_page_refresh(t->pc_page);
    gtk_stack_set_visible_child_name(GTK_STACK(t->stack), "pc");
  } else if (g_str_has_prefix(loc, LOC_DU)) {
    gtk_directory_list_set_file(t->dirlist, NULL);
    if (!t->du_page) { t->du_page = xp_du_page_new(t); gtk_stack_add_named(GTK_STACK(t->stack), t->du_page, "du"); }
    gtk_stack_set_visible_child_name(GTK_STACK(t->stack), "du");
    const char *u = strchr(loc, '?');
    GFile *f = g_file_new_for_uri(u ? u + 1 : "file:///");
    xp_du_scan(t, f);
    g_object_unref(f);
  } else if (t->is_search) {
    /* re-run a search from history */
    const char *r = strstr(loc, "root="), *q = strstr(loc, "q=");
    char *root = r ? g_uri_unescape_segment(r + 5, strchr(r + 5, '&'), NULL) : g_strdup("file:///");
    char *qq = q ? g_uri_unescape_segment(q + 2, strchr(q + 2, '&'), NULL) : g_strdup("");
    set_mode(t, view_for(loc), FALSE);
    xp_search_start(t, root ? root : "file:///", qq ? qq : "");
    g_free(root); g_free(qq);
    return;
  } else if (t->is_trash) {
    GListStore *s = xp_trash_list();
    xp_tab_show_store(t, s, FALSE, TRUE);
    g_object_unref(s);
    set_mode(t, view_for(loc) == xp_set->default_view ? XP_VIEW_DETAILS : view_for(loc), FALSE);
  } else {
    g_clear_object(&t->store);
    GFile *f = g_file_new_for_uri(loc);
    gtk_filter_list_model_set_model(t->filtered, G_LIST_MODEL(t->dirlist));
    gtk_directory_list_set_file(t->dirlist, NULL);
    gtk_directory_list_set_file(t->dirlist, f);
    t->loading = gtk_directory_list_is_loading(t->dirlist);
    xp_tab_apply_columns(t);
    set_mode(t, view_for(loc), FALSE);
    gtk_stack_set_visible_child_name(GTK_STACK(t->stack), "files");
    update_empty(t);
    GFile *arc = xp_archive_view_source(f, NULL);
    if (arc) g_object_unref(arc);
    else xp_history_visit(loc);
    g_object_unref(f);
  }
  xp_window_tab_changed(t->win, t);
}

void xp_tab_go(XpTab *t, const char *loc_in, gboolean push) {
  if (!loc_in) return;
  /* a drive that is not mounted: ask to mount it, the folder stays */
  if (g_str_has_prefix(loc_in, LOC_MOUNT)) { xp_mount_dialog(t->win, loc_in + strlen(LOC_MOUNT)); return; }
  if (!strcmp(loc_in, LOC_CONNECT)) { xp_net_connect_dialog(t->win, NULL); return; }
  char *loc = g_strdup(loc_in);
  char *sel = strstr(loc, "#select=");
  if (sel) {
    *sel = 0;
    g_free(t->select_name);
    t->select_name = g_uri_unescape_string(sel + 8, NULL);
    if (!t->select_name) t->select_name = g_strdup(sel + 8);
  }
  if (push && t->loc && strcmp(t->loc, loc)) {
    g_ptr_array_add(t->back, g_strdup(t->loc));
    g_ptr_array_set_size(t->fwd, 0);
  }
  if (t->loc && !strcmp(t->loc, loc) && !g_str_has_prefix(loc, LOC_SEARCH)) {
    /* same place: just refresh */
    g_free(loc);
    xp_tab_reload(t);
    return;
  }
  g_free(t->loc);
  t->loc = loc;
  gtk_selection_model_unselect_all(GTK_SELECTION_MODEL(t->sel));
  load(t);
}

void xp_tab_back(XpTab *t) {
  if (!t->back->len) return;
  char *prev = g_strdup(t->back->pdata[t->back->len - 1]);
  g_ptr_array_remove_index(t->back, t->back->len - 1);
  char *cur = t->loc; t->loc = NULL;
  if (cur) g_ptr_array_add(t->fwd, cur);
  /* select the folder we came from, like Windows */
  if (cur && !xp_loc_is_special(cur)) {
    GFile *c = g_file_new_for_uri(cur), *p = g_file_new_for_uri(prev);
    if (g_file_has_parent(c, p)) { g_free(t->select_name); t->select_name = g_file_get_basename(c); }
    g_object_unref(c); g_object_unref(p);
  }
  xp_tab_go(t, prev, FALSE);
  g_free(prev);
}

void xp_tab_forward(XpTab *t) {
  if (!t->fwd->len) return;
  char *next = g_strdup(t->fwd->pdata[t->fwd->len - 1]);
  g_ptr_array_remove_index(t->fwd, t->fwd->len - 1);
  if (t->loc) g_ptr_array_add(t->back, g_strdup(t->loc));
  g_free(t->loc); t->loc = NULL;
  xp_tab_go(t, next, FALSE);
  g_free(next);
}

void xp_tab_up(XpTab *t) {
  if (!t->loc) return;
  if (t->is_search || t->is_trash || g_str_has_prefix(t->loc, LOC_DU)) { xp_tab_back(t); return; }
  if (!strcmp(t->loc, LOC_THISPC)) { xp_tab_go(t, LOC_HOME, TRUE); return; }
  GFile *f = xp_loc_file(t->loc);
  if (!f) return;
  char *inner = NULL;
  GFile *arc = xp_archive_view_source(f, &inner);
  if (arc && inner && !*inner) {   /* top of an open archive: up goes next to the archive */
    g_object_unref(f);
    f = arc; arc = NULL;
  }
  if (arc) g_object_unref(arc);
  g_free(inner);
  GFile *p = g_file_get_parent(f);
  if (p) {
    char *u = g_file_get_uri(p);
    g_free(t->select_name);
    t->select_name = g_file_get_basename(f);
    xp_tab_go(t, u, TRUE);
    g_free(u); g_object_unref(p);
  } else xp_tab_go(t, LOC_THISPC, TRUE);
  g_object_unref(f);
}

void xp_tab_reload(XpTab *t) {
  if (!t->loc) return;
  if (t->is_trash) {
    GListStore *s = xp_trash_list();
    xp_tab_show_store(t, s, FALSE, TRUE);
    g_object_unref(s);
  } else if (t->is_search || xp_loc_is_special(t->loc)) {
    load(t);
  } else {
    exp_stop(t);
    xp_foldersize_forget();
    xp_net_cancel_tab(t);
    g_clear_pointer(&t->net_tried, g_free);
    g_clear_pointer(&t->net_msg, g_free);
    GFile *f = g_file_new_for_uri(t->loc);
    gtk_directory_list_set_file(t->dirlist, NULL);
    gtk_directory_list_set_file(t->dirlist, f);
    t->loading = TRUE;
    g_object_unref(f);
    update_empty(t);
  }
  xp_window_tab_changed(t->win, t);
}
