/* Column manager for Details view: toggle, reorder and resize built-in columns,
 * add customizable blank/spacer columns (draggable wider or narrower), Note
 * columns (user.xdg.comment) and metadata columns (any ExifTool tag). */
#include "xplora.h"
#include <string.h>
#include <stdlib.h>

typedef enum { XC_BLANK, XC_NOTE, XC_META } XColKind;

typedef struct {
  char *id;          /* "blank:1", "note", "meta:Artist" */
  XColKind kind;
  char *title;       /* header title; may be "" for a blank spacer column */
  char *tag;         /* ExifTool tag for XC_META, else "" */
  int width;
  gboolean visible;
} XCol;

typedef struct { const char *id, *title; XpColumn col; int width; gboolean expand; } BuiltinCol;
static const BuiltinCol builtins[] = {
  {"name",    "Name",          XP_COL_NAME,    230, TRUE},
  {"date",    "Date modified", XP_COL_DATE,    140, FALSE},
  {"type",    "Type",          XP_COL_TYPE,    150, FALSE},
  {"size",    "Size",          XP_COL_SIZE,     84, FALSE},
  {"created", "Date created",  XP_COL_CREATED, 140, FALSE},
  {"perms",   "Permissions",   XP_COL_PERMS,   110, FALSE},
  {"owner",   "Owner",         XP_COL_OWNER,    90, FALSE},
};

typedef struct { const char *title, *tag; int width; } MetaPreset;
static const MetaPreset meta_presets[] = {
  {"Note (extended attribute)", "__note__",          180},
  {"Dimensions",                "Composite:ImageSize", 110},
  {"Duration",                  "Duration",           90},
  {"Title",                     "Title",             160},
  {"Artist",                    "Artist",            140},
  {"Album",                     "Album",             140},
  {"Date taken",                "DateTimeOriginal",  145},
  {"Camera",                    "Model",             130},
  {"Rating",                    "Rating",             70},
  {"Tags",                      "Subject",           150},
  {"Video codec",               "CompressorID",      100},
  {"Custom ExifTool tag…",      "",                  140},
};

static GPtrArray *xcols;         /* XCol* */
static GPtrArray *order;         /* char* column ids in display order */
static GHashTable *widths;       /* char* id -> GINT_TO_POINTER(px) */
static gboolean loaded;
static guint save_src;
static GtkWidget *mgr_dlg;       /* live Column Manager dialog, if open */
static void mgr_rebuild(void);

static void xcol_free(XCol *c) { g_free(c->id); g_free(c->title); g_free(c->tag); g_free(c); }

static const BuiltinCol *find_builtin(const char *id) {
  for (guint i = 0; i < G_N_ELEMENTS(builtins); i++) if (!strcmp(builtins[i].id, id)) return &builtins[i];
  return NULL;
}
static XCol *find_xcol(const char *id) {
  if (!xcols || !id) return NULL;
  for (guint i = 0; i < xcols->len; i++) if (!strcmp(((XCol *)xcols->pdata[i])->id, id)) return xcols->pdata[i];
  return NULL;
}
static gboolean *builtin_vis_ptr(const char *id) {
  if (!strcmp(id, "date")) return &xp_set->show_date_col;
  if (!strcmp(id, "type")) return &xp_set->show_type_col;
  if (!strcmp(id, "size")) return &xp_set->show_size_col;
  if (!strcmp(id, "created")) return &xp_set->show_created_col;
  if (!strcmp(id, "perms")) return &xp_set->show_perms_col;
  if (!strcmp(id, "owner")) return &xp_set->show_owner_col;
  return NULL;
}
static const char *builtin_action(const char *id) {
  if (!strcmp(id, "date")) return "col-date";
  if (!strcmp(id, "type")) return "col-type";
  if (!strcmp(id, "size")) return "col-size";
  if (!strcmp(id, "created")) return "col-created";
  if (!strcmp(id, "perms")) return "col-perms";
  if (!strcmp(id, "owner")) return "col-owner";
  return NULL;
}

static gboolean col_visible(const char *id) {
  if (!strcmp(id, "name")) return TRUE;
  gboolean *p = builtin_vis_ptr(id);
  if (p) return *p;
  XCol *x = find_xcol(id);
  return x ? x->visible : FALSE;
}

static int col_default_width(const char *id) {
  const BuiltinCol *b = find_builtin(id);
  if (b) return b->width;
  XCol *x = find_xcol(id);
  return x ? x->width : 120;
}

static int col_effective_width(const char *id) {
  if (widths && g_hash_table_contains(widths, id))
    return GPOINTER_TO_INT(g_hash_table_lookup(widths, id));
  return col_default_width(id);
}

static gboolean order_has(const char *id) {
  for (guint i = 0; i < order->len; i++) if (!strcmp(order->pdata[i], id)) return TRUE;
  return FALSE;
}

static void ensure_loaded(void) {
  if (loaded) return;
  loaded = TRUE;
  xcols = g_ptr_array_new_with_free_func((GDestroyNotify)xcol_free);
  order = g_ptr_array_new_with_free_func(g_free);
  widths = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

  if (xp_set->extra_cols) {
    for (int i = 0; xp_set->extra_cols[i]; i++) {
      /* format: id|kind|visible|width|tag|title */
      char **p = g_strsplit(xp_set->extra_cols[i], "|", 6);
      if (g_strv_length(p) == 6 && *p[0] && !find_xcol(p[0])) {
        XCol *c = g_new0(XCol, 1);
        c->id = g_strdup(p[0]);
        c->kind = !strcmp(p[1], "note") ? XC_NOTE : !strcmp(p[1], "meta") ? XC_META : XC_BLANK;
        c->visible = atoi(p[2]) != 0;
        c->width = CLAMP(atoi(p[3]), 24, 1600);
        c->tag = g_strdup(p[4]);
        c->title = g_strdup(p[5]);
        g_ptr_array_add(xcols, c);
      }
      g_strfreev(p);
    }
  }
  if (xp_set->col_widths) {
    for (int i = 0; xp_set->col_widths[i]; i++) {
      char *eq = strrchr(xp_set->col_widths[i], '=');
      if (!eq || eq == xp_set->col_widths[i]) continue;
      int w = atoi(eq + 1);
      if (w >= 24 && w <= 2400) g_hash_table_replace(widths, g_strndup(xp_set->col_widths[i], eq - xp_set->col_widths[i]), GINT_TO_POINTER(w));
    }
  }
  if (xp_set->col_order) {
    for (int i = 0; xp_set->col_order[i]; i++) {
      const char *id = xp_set->col_order[i];
      if ((find_builtin(id) || find_xcol(id)) && !order_has(id)) g_ptr_array_add(order, g_strdup(id));
    }
  }
  for (guint i = 0; i < G_N_ELEMENTS(builtins); i++)
    if (!order_has(builtins[i].id)) g_ptr_array_add(order, g_strdup(builtins[i].id));
  for (guint i = 0; i < xcols->len; i++) {
    XCol *c = xcols->pdata[i];
    if (!order_has(c->id)) g_ptr_array_add(order, g_strdup(c->id));
  }
}

static void write_settings_now(void) {
  ensure_loaded();
  /* extra_cols */
  GPtrArray *ea = g_ptr_array_new();
  for (guint i = 0; i < xcols->len; i++) {
    XCol *c = xcols->pdata[i];
    const char *k = c->kind == XC_NOTE ? "note" : c->kind == XC_META ? "meta" : "blank";
    g_ptr_array_add(ea, g_strdup_printf("%s|%s|%d|%d|%s|%s", c->id, k, c->visible ? 1 : 0, c->width, c->tag ? c->tag : "", c->title ? c->title : ""));
  }
  g_ptr_array_add(ea, NULL);
  g_strfreev(xp_set->extra_cols);
  xp_set->extra_cols = (char **)g_ptr_array_free(ea, FALSE);

  /* col_order */
  GPtrArray *oa = g_ptr_array_new();
  for (guint i = 0; i < order->len; i++) g_ptr_array_add(oa, g_strdup(order->pdata[i]));
  g_ptr_array_add(oa, NULL);
  g_strfreev(xp_set->col_order);
  xp_set->col_order = (char **)g_ptr_array_free(oa, FALSE);

  /* col_widths */
  GPtrArray *wa = g_ptr_array_new();
  GHashTableIter it; gpointer k, v;
  g_hash_table_iter_init(&it, widths);
  while (g_hash_table_iter_next(&it, &k, &v))
    g_ptr_array_add(wa, g_strdup_printf("%s=%d", (char *)k, GPOINTER_TO_INT(v)));
  g_ptr_array_add(wa, NULL);
  g_strfreev(xp_set->col_widths);
  xp_set->col_widths = (char **)g_ptr_array_free(wa, FALSE);

  xp_settings_save();
}

static gboolean mgr_dirty;   /* a border was dragged: the manager shows the new width once it stops */
static gboolean save_later_cb(gpointer u) {
  save_src = 0;
  write_settings_now();
  if (mgr_dlg && mgr_dirty) mgr_rebuild();
  mgr_dirty = FALSE;
  return G_SOURCE_REMOVE;
}
static void schedule_save(void) {
  if (save_src) g_source_remove(save_src);
  save_src = g_timeout_add(300, save_later_cb, NULL);
}

/* a change still waiting for its timer is written before Xplora quits */
void xp_cols_flush(void) {
  if (!save_src) return;
  g_source_remove(save_src); save_src = 0;
  write_settings_now();
}

gboolean xp_cols_wants(const char *group, const char *tag, gboolean (*match)(const char *, const char *, const char *)) {
  for (guint i = 0; xcols && i < xcols->len; i++) {
    XCol *c = xcols->pdata[i];
    if (c->kind == XC_META && match(group, tag, c->tag)) return TRUE;
  }
  return FALSE;
}

static void sync_all_tabs(void) {
  GPtrArray *all = xp_all_tabs();
  for (guint i = 0; i < all->len; i++) xp_tab_apply_columns(all->pdata[i]);
  g_ptr_array_free(all, TRUE);
}

/* ------------------------------------------------------------ GtkColumnView binding */
static gboolean syncing_cols;

gboolean xp_cols_syncing(void) { return syncing_cols; }

/* An empty column is bare background, not part of the rows: a press there never
 * selects or opens the row, it clears the selection or draws a selection box (the
 * view does both, as for any empty space, since nothing here carries "xp-li"). */
static void gutter_pressed(GtkGestureClick *g, int n, double x, double y, gpointer u) {
  /* the row opens its item on the second press: take it before the row sees it */
  if (n > 1) gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
}
static void gutter_released(GtkGestureClick *g, int n, double x, double y, gpointer u) {
  /* the row selects on release; not claimed on press, or the selection box could not start */
  gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
}
static void gutter_enter(GtkEventControllerMotion *m, double x, double y, gpointer u) {
  GtkWidget *row = gtk_widget_get_parent(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(m)));
  if (row) gtk_widget_add_css_class(row, "xp-gutter-hover");
}
static void gutter_leave(GtkEventControllerMotion *m, gpointer u) {
  GtkWidget *row = gtk_widget_get_parent(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(m)));
  if (row) gtk_widget_remove_css_class(row, "xp-gutter-hover");
}

/* The cell only exists once GTK puts the child in it. */
static void gutter_parented(GtkWidget *l, GParamSpec *ps, gpointer u) {
  GtkWidget *cell = gtk_widget_get_parent(l);
  if (!cell || gtk_widget_has_css_class(cell, "xp-gutter")) return;
  gtk_widget_add_css_class(cell, "xp-gutter");
  GtkGesture *g = gtk_gesture_click_new();
  g_signal_connect(g, "pressed", G_CALLBACK(gutter_pressed), NULL);
  g_signal_connect(g, "released", G_CALLBACK(gutter_released), NULL);
  gtk_widget_add_controller(cell, GTK_EVENT_CONTROLLER(g));
  GtkEventController *m = gtk_event_controller_motion_new();
  g_signal_connect(m, "enter", G_CALLBACK(gutter_enter), NULL);
  g_signal_connect(m, "leave", G_CALLBACK(gutter_leave), NULL);
  gtk_widget_add_controller(cell, m);
}

static void xcol_setup(GtkSignalListItemFactory *f, GtkListItem *li, gpointer u) {
  GtkWidget *l = gtk_label_new(NULL);
  XCol *xc = find_xcol(g_object_get_data(G_OBJECT(f), "xp-col-id"));
  if (!xc || xc->kind == XC_BLANK) {
    g_signal_connect(l, "notify::parent", G_CALLBACK(gutter_parented), NULL);
    gtk_list_item_set_child(li, l);
    return;
  }
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
  gtk_widget_add_css_class(l, "dim-label");
  g_object_set_data(G_OBJECT(l), "xp-li", li);
  gtk_list_item_set_child(li, l);
}

static GHashTable *bound_notes;   /* GtkListItem* showing a note, so an edited one updates */

static void note_text(GtkListItem *li) {
  GtkWidget *l = gtk_list_item_get_child(li);
  GFileInfo *info = gtk_list_item_get_item(li);
  GFile *gf = info ? xp_info_file(info) : NULL;
  const char *p = gf ? g_file_peek_path(gf) : NULL;
  char *note = xp_note_get(p);
  if (note) g_strdelimit(note, "\n\r\t", ' ');
  gtk_label_set_text(GTK_LABEL(l), note ? note : "");
  gtk_widget_set_tooltip_text(l, note && strlen(note) > 40 ? note : NULL);
  g_free(note);
}

void xp_cols_refresh_notes(void) {
  GHashTableIter it; gpointer k;
  if (!bound_notes) return;
  g_hash_table_iter_init(&it, bound_notes);
  while (g_hash_table_iter_next(&it, &k, NULL)) note_text(k);
}

static void xcol_bind(GtkSignalListItemFactory *f, GtkListItem *li, gpointer u) {
  const char *id = g_object_get_data(G_OBJECT(f), "xp-col-id");
  GtkWidget *l = gtk_list_item_get_child(li);
  GFileInfo *info = gtk_list_item_get_item(li);
  XCol *xc = find_xcol(id);
  if (!xc || xc->kind == XC_BLANK) {
    gtk_label_set_text(GTK_LABEL(l), "");
    gtk_widget_set_tooltip_text(l, NULL);
    return;
  }
  if (xc->kind == XC_NOTE) {
    if (!bound_notes) bound_notes = g_hash_table_new(g_direct_hash, g_direct_equal);
    g_hash_table_add(bound_notes, li);
    note_text(li);
    return;
  }
  xp_meta_column_bind(l, info, xc->tag);
}

static void xcol_unbind(GtkSignalListItemFactory *f, GtkListItem *li, gpointer u) {
  GtkWidget *l = gtk_list_item_get_child(li);
  if (bound_notes) g_hash_table_remove(bound_notes, li);
  if (l) xp_meta_column_unbind(l);
}

static GtkColumnViewColumn *builtin_col_widget(XpTab *t, const char *id) {
  const BuiltinCol *b = find_builtin(id);
  return b ? t->cols[b->col] : NULL;
}

/* Move col to index pos in GtkColumnView if it is not already there. */
static void move_col_to(GtkColumnView *cv, GtkColumnViewColumn *col, guint pos) {
  GListModel *m = gtk_column_view_get_columns(cv);
  guint n = g_list_model_get_n_items(m);
  for (guint i = 0; i < n; i++) {
    GtkColumnViewColumn *it = g_list_model_get_item(m, i);
    g_object_unref(it);
    if (it == col) {
      if (i == pos) return;
      g_object_ref(col);
      gtk_column_view_remove_column(cv, col);
      gtk_column_view_insert_column(cv, pos, col);
      g_object_unref(col);
      return;
    }
  }
  gtk_column_view_insert_column(cv, pos, col);
}

void xp_cols_sync_tab(XpTab *t, GCallback width_cb) {
  ensure_loaded();
  if (!t->colview) return;
  if (!t->extra_cols) t->extra_cols = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
  syncing_cols = TRUE;
  GtkColumnView *cv = GTK_COLUMN_VIEW(t->colview);

  /* tag built-ins with their id */
  for (guint i = 0; i < G_N_ELEMENTS(builtins); i++) {
    GtkColumnViewColumn *c = t->cols[builtins[i].col];
    if (c && !g_object_get_data(G_OBJECT(c), "xp-col-id"))
      g_object_set_data(G_OBJECT(c), "xp-col-id", (gpointer)builtins[i].id);
  }

  /* remove deleted extra columns from this tab */
  GHashTableIter it; gpointer k, v;
  g_hash_table_iter_init(&it, t->extra_cols);
  while (g_hash_table_iter_next(&it, &k, &v)) {
    if (!find_xcol(k)) {
      gtk_column_view_remove_column(cv, GTK_COLUMN_VIEW_COLUMN(v));
      g_hash_table_iter_remove(&it);
    }
  }

  /* create or update extra columns */
  gboolean gutters = FALSE;
  for (guint i = 0; i < xcols->len; i++) {
    XCol *xc = xcols->pdata[i];
    GtkColumnViewColumn *col = g_hash_table_lookup(t->extra_cols, xc->id);
    if (!col) {
      GtkListItemFactory *f = gtk_signal_list_item_factory_new();
      g_object_set_data_full(G_OBJECT(f), "xp-col-id", g_strdup(xc->id), g_free);
      g_signal_connect(f, "setup", G_CALLBACK(xcol_setup), NULL);
      g_signal_connect(f, "bind", G_CALLBACK(xcol_bind), NULL);
      g_signal_connect(f, "unbind", G_CALLBACK(xcol_unbind), NULL);
      col = gtk_column_view_column_new(xc->title && *xc->title ? xc->title : " ", f);
      gtk_column_view_column_set_resizable(col, TRUE);
      gtk_column_view_column_set_expand(col, FALSE);
      g_object_set_data_full(G_OBJECT(col), "xp-col-id", g_strdup(xc->id), g_free);
      g_object_set_data(G_OBJECT(col), "xp-xcol", GINT_TO_POINTER(1));
      if (width_cb) g_signal_connect(col, "notify::fixed-width", width_cb, t);
      gtk_column_view_append_column(cv, col);
      g_hash_table_replace(t->extra_cols, g_strdup(xc->id), col);   /* takes ownership of initial ref */
    } else {
      const char *want = xc->title && *xc->title ? xc->title : " ";
      if (g_strcmp0(gtk_column_view_column_get_title(col), want))
        gtk_column_view_column_set_title(col, want);
    }
    gtk_column_view_column_set_visible(col, xc->visible);
    if (xc->visible && xc->kind == XC_BLANK) gutters = TRUE;
    int w = col_effective_width(xc->id);
    if (gtk_column_view_column_get_fixed_width(col) != w)
      gtk_column_view_column_set_fixed_width(col, w);
  }

  if (gutters) gtk_widget_add_css_class(t->colview, "xp-gutters");
  else gtk_widget_remove_css_class(t->colview, "xp-gutters");

  /* apply saved widths to built-in columns if any custom width was saved */
  gboolean has_saved_w = g_hash_table_size(widths) > 0;
  if (has_saved_w) t->cols_sized = TRUE;
  for (guint i = 0; i < G_N_ELEMENTS(builtins); i++) {
    GtkColumnViewColumn *col = t->cols[builtins[i].col];
    if (!col) continue;
    if (has_saved_w) {
      gtk_column_view_column_set_expand(col, FALSE);
      int w = col_effective_width(builtins[i].id);
      if (gtk_column_view_column_get_fixed_width(col) != w)
        gtk_column_view_column_set_fixed_width(col, w);
    }
  }

  /* apply display order; keep special columns (Folder, Original location, Date deleted) right after Name */
  guint pos = 0;
  for (guint i = 0; i < order->len; i++) {
    const char *id = order->pdata[i];
    GtkColumnViewColumn *col = builtin_col_widget(t, id);
    if (!col) col = g_hash_table_lookup(t->extra_cols, id);
    if (!col) continue;
    move_col_to(cv, col, pos++);
    if (!strcmp(id, "name")) {
      static const XpColumn spec[] = {XP_COL_LOCATION, XP_COL_ORIGIN, XP_COL_DELETED};
      for (guint s = 0; s < G_N_ELEMENTS(spec); s++)
        if (t->cols[spec[s]]) move_col_to(cv, t->cols[spec[s]], pos++);
    }
  }

  syncing_cols = FALSE;
  xp_colview_ellipsize_titles(t->colview);
}

void xp_cols_note_width(const char *id, int px) {
  if (syncing_cols || !id || px < 24) return;
  ensure_loaded();
  g_hash_table_replace(widths, g_strdup(id), GINT_TO_POINTER(px));
  XCol *x = find_xcol(id);
  if (x) x->width = px;
  mgr_dirty = TRUE;
  schedule_save();
}

void xp_cols_note_order(XpTab *t) {
  if (syncing_cols || !t || !t->colview) return;
  ensure_loaded();
  GListModel *m = gtk_column_view_get_columns(GTK_COLUMN_VIEW(t->colview));
  guint n = g_list_model_get_n_items(m);
  GPtrArray *next = g_ptr_array_new_with_free_func(g_free);
  for (guint i = 0; i < n; i++) {
    GtkColumnViewColumn *c = g_list_model_get_item(m, i);
    const char *id = g_object_get_data(G_OBJECT(c), "xp-col-id");
    if (id && (find_builtin(id) || find_xcol(id))) g_ptr_array_add(next, g_strdup(id));
    g_object_unref(c);
  }
  if (next->len == order->len) {
    gboolean diff = FALSE;
    for (guint i = 0; i < next->len; i++) if (strcmp(next->pdata[i], order->pdata[i])) { diff = TRUE; break; }
    if (diff) {
      g_ptr_array_unref(order);
      order = next;
      next = NULL;
      schedule_save();
      /* propagate reorder to other tabs */
      GPtrArray *all = xp_all_tabs();
      for (guint i = 0; i < all->len; i++) if (all->pdata[i] != t) xp_tab_apply_columns(all->pdata[i]);
      g_ptr_array_free(all, TRUE);
      if (mgr_dlg) mgr_rebuild();
    }
  }
  if (next) g_ptr_array_unref(next);
}

void xp_cols_reset(gboolean full) {
  ensure_loaded();
  g_hash_table_remove_all(widths);
  if (full) {
    g_ptr_array_set_size(xcols, 0);
    g_ptr_array_set_size(order, 0);
    for (guint i = 0; i < G_N_ELEMENTS(builtins); i++) g_ptr_array_add(order, g_strdup(builtins[i].id));
    xp_set->show_date_col = xp_set->show_type_col = xp_set->show_size_col = TRUE;
    xp_set->show_created_col = xp_set->show_perms_col = xp_set->show_owner_col = FALSE;
    for (GList *l = xp_windows(); l; l = l->next) {
      XpWindow *w = l->data;
      for (guint i = 0; i < G_N_ELEMENTS(builtins); i++) {
        const char *act = builtin_action(builtins[i].id);
        gboolean *vp = builtin_vis_ptr(builtins[i].id);
        if (act && vp) {
          GAction *a = g_action_map_lookup_action(G_ACTION_MAP(w->win), act);
          if (a) g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(*vp));
        }
      }
    }
  }
  write_settings_now();
  GPtrArray *all = xp_all_tabs();
  for (guint i = 0; i < all->len; i++) {
    XpTab *t = all->pdata[i];
    xp_tab_reset_columns(t);
    xp_tab_apply_columns(t);
  }
  g_ptr_array_free(all, TRUE);
  if (mgr_dlg) mgr_rebuild();
}

/* ------------------------------------------------------------ mutations */
static char *next_blank_id(void) {
  for (int i = 1; i < 1000; i++) {
    char *id = g_strdup_printf("blank:%d", i);
    if (!find_xcol(id)) return id;
    g_free(id);
  }
  return g_strdup("blank:x");
}

static XCol *add_xcol(XColKind kind, const char *title, const char *tag, int width) {
  ensure_loaded();
  char *id = NULL;
  if (kind == XC_BLANK) id = next_blank_id();
  else if (kind == XC_NOTE) id = g_strdup("note");
  else id = g_strdup_printf("meta:%s", tag && *tag ? tag : "Tag");
  g_strdelimit(id, "|=", '-');   /* the settings file separates with these */
  if (kind == XC_META) xp_meta_column_forget_all();   /* what was read before lacks this tag */
  XCol *existing = find_xcol(id);
  if (existing) {
    existing->visible = TRUE;
    if (title && *title) { g_free(existing->title); existing->title = g_strdup(title); }
    g_free(id);
    write_settings_now();
    sync_all_tabs();
    if (mgr_dlg) mgr_rebuild();
    return existing;
  }
  XCol *c = g_new0(XCol, 1);
  c->id = id;
  c->kind = kind;
  c->title = g_strdup(title ? title : "");
  c->tag = g_strdelimit(g_strdup(tag ? tag : ""), "|", '-');
  c->width = CLAMP(width > 0 ? width : 120, 24, 1600);
  c->visible = TRUE;
  g_ptr_array_add(xcols, c);
  /* place a blank column right after Name by default so it's immediately visible & easy to drag */
  if (kind == XC_BLANK && order->len >= 1) g_ptr_array_insert(order, 1, g_strdup(c->id));
  else g_ptr_array_add(order, g_strdup(c->id));
  write_settings_now();
  sync_all_tabs();
  if (mgr_dlg) mgr_rebuild();
  return c;
}

void xp_cols_add_blank(XpWindow *w, const char *title, int width) {
  XCol *c = add_xcol(XC_BLANK, title ? title : "", "", width > 0 ? width : 120);
  if (w && c) xp_toast(w, "Empty column added. Drag its header border to resize it, or drag its header to move it.");
}

void xp_cols_toggle_extra(const char *id) {
  ensure_loaded();
  XCol *c = find_xcol(id);
  if (!c) return;
  c->visible = !c->visible;
  write_settings_now();
  sync_all_tabs();
  if (mgr_dlg) mgr_rebuild();
}

static void toggle_any(const char *id, gboolean v) {
  ensure_loaded();
  if (!strcmp(id, "name")) return;
  gboolean *bp = builtin_vis_ptr(id);
  if (bp) {
    *bp = v;
    const char *act = builtin_action(id);
    for (GList *l = xp_windows(); l; l = l->next) {
      GAction *a = act ? g_action_map_lookup_action(G_ACTION_MAP(((XpWindow *)l->data)->win), act) : NULL;
      if (a) g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(v));
    }
  } else {
    XCol *x = find_xcol(id);
    if (x) x->visible = v;
  }
  write_settings_now();
  sync_all_tabs();
}

static void move_col(const char *id, int dir) {
  ensure_loaded();
  for (guint i = 0; i < order->len; i++) {
    if (strcmp(order->pdata[i], id)) continue;
    int j = (int)i + dir;
    if (j < 0 || j >= (int)order->len) return;
    gpointer tmp = order->pdata[i];
    order->pdata[i] = order->pdata[j];
    order->pdata[j] = tmp;
    write_settings_now();
    sync_all_tabs();
    if (mgr_dlg) mgr_rebuild();
    return;
  }
}

static void remove_xcol(const char *id) {
  ensure_loaded();
  for (guint i = 0; i < xcols->len; i++) {
    if (!strcmp(((XCol *)xcols->pdata[i])->id, id)) { g_ptr_array_remove_index(xcols, i); break; }
  }
  for (guint i = 0; i < order->len; i++) {
    if (!strcmp(order->pdata[i], id)) { g_ptr_array_remove_index(order, i); break; }
  }
  g_hash_table_remove(widths, id);
  write_settings_now();
  sync_all_tabs();
  if (mgr_dlg) mgr_rebuild();
}

static void rename_xcol(const char *id, const char *title) {
  ensure_loaded();
  XCol *x = find_xcol(id);
  if (!x) return;
  g_free(x->title);
  x->title = g_strdup(title ? title : "");
  write_settings_now();
  sync_all_tabs();
  if (mgr_dlg) mgr_rebuild();
}

static void set_width_col(const char *id, int w) {
  ensure_loaded();
  w = CLAMP(w, 24, 1600);
  /* freeze any stretching columns at their default/effective width when width is explicitly edited */
  if (g_hash_table_size(widths) == 0) {
    for (guint i = 0; i < G_N_ELEMENTS(builtins); i++)
      g_hash_table_replace(widths, g_strdup(builtins[i].id), GINT_TO_POINTER(builtins[i].width));
  }
  g_hash_table_replace(widths, g_strdup(id), GINT_TO_POINTER(w));
  XCol *x = find_xcol(id);
  if (x) x->width = w;
  write_settings_now();
  sync_all_tabs();
}

/* append extra column toggle items to the header menu */
void xp_cols_menu_append(GMenu *sec) {
  ensure_loaded();
  for (guint i = 0; i < xcols->len; i++) {
    XCol *c = xcols->pdata[i];
    char *lab = c->kind == XC_BLANK
      ? (c->title && *c->title ? g_strdup_printf("%s (empty)", c->title) : g_strdup_printf("Empty column (%s)", c->id))
      : g_strdup(c->title && *c->title ? c->title : c->id);
    GMenuItem *it = g_menu_item_new(lab, NULL);
    g_menu_item_set_action_and_target_value(it, "win.col-toggle-extra", g_variant_new_string(c->id));
    g_menu_append_item(sec, it);
    g_object_unref(it);
    g_free(lab);
  }
}

void xp_cols_dump(XpTab *t, GString *s) {
  if (!t || !t->colview) return;
  g_string_append(s, " colw=");
  GListModel *cl = gtk_column_view_get_columns(GTK_COLUMN_VIEW(t->colview));
  for (guint i = 0; i < g_list_model_get_n_items(cl); i++) {
    GtkColumnViewColumn *c = g_list_model_get_item(cl, i);
    if (gtk_column_view_column_get_visible(c)) {
      const char *id = g_object_get_data(G_OBJECT(c), "xp-col-id");
      int w = gtk_column_view_column_get_fixed_width(c);
      g_string_append_printf(s, "%s:%d|", id ? id : "?", w);
    }
    g_object_unref(c);
  }
}

/* ------------------------------------------------------------ Column Manager dialog */
static GtkWidget *mgr_list;
static gboolean mgr_updating;

static void row_vis_toggled(GtkCheckButton *cb, gpointer u) {
  if (mgr_updating) return;
  const char *id = g_object_get_data(G_OBJECT(cb), "cid");
  toggle_any(id, gtk_check_button_get_active(cb));
}
static void row_width_changed(GtkSpinButton *sp, gpointer u) {
  if (mgr_updating) return;
  const char *id = g_object_get_data(G_OBJECT(sp), "cid");
  set_width_col(id, gtk_spin_button_get_value_as_int(sp));
}
static void row_up(GtkButton *b, gpointer u) { move_col(g_object_get_data(G_OBJECT(b), "cid"), -1); }
static void row_down(GtkButton *b, gpointer u) { move_col(g_object_get_data(G_OBJECT(b), "cid"), 1); }
static void row_del(GtkButton *b, gpointer u) { remove_xcol(g_object_get_data(G_OBJECT(b), "cid")); }
static void row_title_changed(GtkEditable *e, gpointer u) {
  if (mgr_updating) return;
  const char *id = g_object_get_data(G_OBJECT(e), "cid");
  XCol *x = find_xcol(id);
  if (!x) return;
  g_free(x->title);
  x->title = g_strdup(gtk_editable_get_text(e));
  schedule_save();
  sync_all_tabs();
}

static void mgr_rebuild(void) {
  if (!mgr_list) return;
  ensure_loaded();
  mgr_updating = TRUE;
  GtkWidget *ch;
  while ((ch = gtk_widget_get_first_child(mgr_list))) gtk_list_box_remove(GTK_LIST_BOX(mgr_list), ch);
  for (guint i = 0; i < order->len; i++) {
    const char *id = order->pdata[i];
    const BuiltinCol *b = find_builtin(id);
    XCol *x = find_xcol(id);
    if (!b && !x) continue;
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_margin_start(row, 8); gtk_widget_set_margin_end(row, 8);
    gtk_widget_set_margin_top(row, 4); gtk_widget_set_margin_bottom(row, 4);

    GtkWidget *cb = gtk_check_button_new();
    gtk_check_button_set_active(GTK_CHECK_BUTTON(cb), col_visible(id));
    if (!strcmp(id, "name")) gtk_widget_set_sensitive(cb, FALSE);
    g_object_set_data_full(G_OBJECT(cb), "cid", g_strdup(id), g_free);
    g_signal_connect(cb, "toggled", G_CALLBACK(row_vis_toggled), NULL);
    gtk_box_append(GTK_BOX(row), cb);

    if (x) {
      GtkWidget *en = gtk_entry_new();
      gtk_editable_set_text(GTK_EDITABLE(en), x->title ? x->title : "");
      if (x->kind == XC_BLANK) gtk_entry_set_placeholder_text(GTK_ENTRY(en), "Empty header (optional label)");
      gtk_widget_set_hexpand(en, TRUE);
      g_object_set_data_full(G_OBJECT(en), "cid", g_strdup(id), g_free);
      g_signal_connect(en, "changed", G_CALLBACK(row_title_changed), NULL);
      gtk_box_append(GTK_BOX(row), en);
      char *badge = x->kind == XC_BLANK ? g_strdup("Empty")
                  : x->kind == XC_NOTE  ? g_strdup("Note")
                                        : g_strdup_printf("Tag: %s", x->tag);
      GtkWidget *bl = gtk_label_new(badge);
      g_free(badge);
      gtk_widget_add_css_class(bl, "dim-label");
      gtk_widget_add_css_class(bl, "xp-col-badge");
      gtk_box_append(GTK_BOX(row), bl);
    } else {
      GtkWidget *l = gtk_label_new(b->title);
      gtk_label_set_xalign(GTK_LABEL(l), 0);
      gtk_widget_set_hexpand(l, TRUE);
      gtk_box_append(GTK_BOX(row), l);
    }

    GtkWidget *sp = gtk_spin_button_new_with_range(24, 1600, 10);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(sp), col_effective_width(id));
    gtk_widget_set_tooltip_text(sp, "Column width in pixels (or drag the column border in Details)");
    g_object_set_data_full(G_OBJECT(sp), "cid", g_strdup(id), g_free);
    g_signal_connect(sp, "value-changed", G_CALLBACK(row_width_changed), NULL);
    gtk_box_append(GTK_BOX(row), sp);

    GtkWidget *up = gtk_button_new_from_icon_name("go-up-symbolic");
    gtk_widget_add_css_class(up, "flat");
    gtk_widget_set_sensitive(up, i > 0);
    gtk_widget_set_tooltip_text(up, "Move left");
    g_object_set_data_full(G_OBJECT(up), "cid", g_strdup(id), g_free);
    g_signal_connect(up, "clicked", G_CALLBACK(row_up), NULL);
    gtk_box_append(GTK_BOX(row), up);

    GtkWidget *dn = gtk_button_new_from_icon_name("go-down-symbolic");
    gtk_widget_add_css_class(dn, "flat");
    gtk_widget_set_sensitive(dn, i + 1 < order->len);
    gtk_widget_set_tooltip_text(dn, "Move right");
    g_object_set_data_full(G_OBJECT(dn), "cid", g_strdup(id), g_free);
    g_signal_connect(dn, "clicked", G_CALLBACK(row_down), NULL);
    gtk_box_append(GTK_BOX(row), dn);

    if (x) {
      GtkWidget *rm = gtk_button_new_from_icon_name("edit-delete-symbolic");
      gtk_widget_add_css_class(rm, "flat");
      gtk_widget_set_tooltip_text(rm, "Remove this custom column");
      g_object_set_data_full(G_OBJECT(rm), "cid", g_strdup(id), g_free);
      g_signal_connect(rm, "clicked", G_CALLBACK(row_del), NULL);
      gtk_box_append(GTK_BOX(row), rm);
    } else {
      GtkWidget *ph = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
      gtk_widget_set_size_request(ph, 34, -1);
      gtk_box_append(GTK_BOX(row), ph);
    }

    gtk_list_box_append(GTK_LIST_BOX(mgr_list), row);
  }
  mgr_updating = FALSE;
}

static void add_blank_go(GtkWidget *w, GtkWidget *pop) {
  GtkWidget *te = g_object_get_data(G_OBJECT(pop), "title");
  GtkWidget *ws = g_object_get_data(G_OBJECT(pop), "width");
  const char *t = gtk_editable_get_text(GTK_EDITABLE(te));
  int px = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(ws));
  add_xcol(XC_BLANK, t, "", px);
  gtk_popover_popdown(GTK_POPOVER(pop));
}

static void add_blank_clicked(GtkButton *b, gpointer u) {
  GtkWidget *pop = gtk_popover_new();
  GtkWidget *g = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(g), 6); gtk_grid_set_column_spacing(GTK_GRID(g), 8);
  gtk_widget_set_margin_start(g, 8); gtk_widget_set_margin_end(g, 8);
  gtk_widget_set_margin_top(g, 8); gtk_widget_set_margin_bottom(g, 8);
  GtkWidget *tl = gtk_label_new("Title"), *wl = gtk_label_new("Width (px)");
  gtk_label_set_xalign(GTK_LABEL(tl), 1); gtk_label_set_xalign(GTK_LABEL(wl), 1);
  GtkWidget *te = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(te), "Leave blank for an empty spacer");
  gtk_widget_set_size_request(te, 240, -1);
  GtkWidget *ws = gtk_spin_button_new_with_range(24, 1600, 10);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(ws), 120);
  GtkWidget *hint = gtk_label_new("You can drag its column border anytime to make it wider or narrower.");
  gtk_widget_add_css_class(hint, "dim-label");
  gtk_label_set_wrap(GTK_LABEL(hint), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(hint), 38);
  GtkWidget *ok = gtk_button_new_with_label("Add");
  gtk_widget_add_css_class(ok, "suggested-action");
  gtk_widget_set_halign(ok, GTK_ALIGN_END);
  gtk_grid_attach(GTK_GRID(g), tl, 0, 0, 1, 1); gtk_grid_attach(GTK_GRID(g), te, 1, 0, 1, 1);
  gtk_grid_attach(GTK_GRID(g), wl, 0, 1, 1, 1); gtk_grid_attach(GTK_GRID(g), ws, 1, 1, 1, 1);
  gtk_grid_attach(GTK_GRID(g), hint, 0, 2, 2, 1); gtk_grid_attach(GTK_GRID(g), ok, 1, 3, 1, 1);
  gtk_popover_set_child(GTK_POPOVER(pop), g);
  g_object_set_data(G_OBJECT(pop), "title", te);
  g_object_set_data(G_OBJECT(pop), "width", ws);
  g_signal_connect(ok, "clicked", G_CALLBACK(add_blank_go), pop);
  g_signal_connect(te, "activate", G_CALLBACK(add_blank_go), pop);
  gtk_widget_set_parent(pop, GTK_WIDGET(b));
  xp_popover_drop_on_close(pop);
  gtk_popover_popup(GTK_POPOVER(pop));
}

static void preset_changed(GtkDropDown *dd, GParamSpec *ps, GtkWidget *pop) {
  guint idx = gtk_drop_down_get_selected(dd);
  if (idx >= G_N_ELEMENTS(meta_presets)) return;
  GtkWidget *te = g_object_get_data(G_OBJECT(pop), "title");
  GtkWidget *ge = g_object_get_data(G_OBJECT(pop), "tag");
  if (!*meta_presets[idx].tag) {
    gtk_editable_set_text(GTK_EDITABLE(te), "");
    gtk_editable_set_text(GTK_EDITABLE(ge), "");
    gtk_widget_set_sensitive(ge, TRUE);
    gtk_widget_grab_focus(ge);
  } else if (!strcmp(meta_presets[idx].tag, "__note__")) {
    gtk_editable_set_text(GTK_EDITABLE(te), "Note");
    gtk_editable_set_text(GTK_EDITABLE(ge), "user.xdg.comment");
    gtk_widget_set_sensitive(ge, FALSE);
  } else {
    gtk_editable_set_text(GTK_EDITABLE(te), meta_presets[idx].title);
    gtk_editable_set_text(GTK_EDITABLE(ge), meta_presets[idx].tag);
    gtk_widget_set_sensitive(ge, TRUE);
  }
}

static void add_meta_go(GtkWidget *w, GtkWidget *pop) {
  GtkWidget *dd = g_object_get_data(G_OBJECT(pop), "dd");
  GtkWidget *te = g_object_get_data(G_OBJECT(pop), "title");
  GtkWidget *ge = g_object_get_data(G_OBJECT(pop), "tag");
  guint idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(dd));
  const char *title = gtk_editable_get_text(GTK_EDITABLE(te));
  const char *tag = gtk_editable_get_text(GTK_EDITABLE(ge));
  int pw = idx < G_N_ELEMENTS(meta_presets) ? meta_presets[idx].width : 140;
  if (idx < G_N_ELEMENTS(meta_presets) && !strcmp(meta_presets[idx].tag, "__note__")) {
    add_xcol(XC_NOTE, *title ? title : "Note", "", pw);
    gtk_popover_popdown(GTK_POPOVER(pop));
  } else if (tag && *tag) {
    char *t = g_strstrip(g_strdup(tag));
    if (!*t) { g_free(t); return; }
    add_xcol(XC_META, *title ? title : t, t, pw);
    g_free(t);
    gtk_popover_popdown(GTK_POPOVER(pop));
  }
}

static void add_meta_clicked(GtkButton *b, gpointer u) {
  GtkWidget *pop = gtk_popover_new();
  GtkWidget *g = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(g), 6); gtk_grid_set_column_spacing(GTK_GRID(g), 8);
  gtk_widget_set_margin_start(g, 8); gtk_widget_set_margin_end(g, 8);
  gtk_widget_set_margin_top(g, 8); gtk_widget_set_margin_bottom(g, 8);
  const char *names[G_N_ELEMENTS(meta_presets) + 1];
  for (guint i = 0; i < G_N_ELEMENTS(meta_presets); i++) names[i] = meta_presets[i].title;
  names[G_N_ELEMENTS(meta_presets)] = NULL;
  GtkWidget *pl = gtk_label_new("Field"), *tl = gtk_label_new("Title"), *gl = gtk_label_new("Tag");
  gtk_label_set_xalign(GTK_LABEL(pl), 1); gtk_label_set_xalign(GTK_LABEL(tl), 1); gtk_label_set_xalign(GTK_LABEL(gl), 1);
  GtkWidget *dd = gtk_drop_down_new_from_strings(names);
  GtkWidget *te = gtk_entry_new(), *ge = gtk_entry_new();
  gtk_widget_set_size_request(te, 240, -1);
  gtk_entry_set_placeholder_text(GTK_ENTRY(ge), "ExifTool tag, e.g. Artist, Model");
  GtkWidget *ok = gtk_button_new_with_label("Add");
  gtk_widget_add_css_class(ok, "suggested-action");
  gtk_widget_set_halign(ok, GTK_ALIGN_END);
  gtk_grid_attach(GTK_GRID(g), pl, 0, 0, 1, 1); gtk_grid_attach(GTK_GRID(g), dd, 1, 0, 1, 1);
  gtk_grid_attach(GTK_GRID(g), tl, 0, 1, 1, 1); gtk_grid_attach(GTK_GRID(g), te, 1, 1, 1, 1);
  gtk_grid_attach(GTK_GRID(g), gl, 0, 2, 1, 1); gtk_grid_attach(GTK_GRID(g), ge, 1, 2, 1, 1);
  if (!xp_meta_exiftool()) {
    GtkWidget *warn = gtk_label_new("ExifTool is not installed (Note works without it).");
    gtk_widget_add_css_class(warn, "dim-label");
    gtk_label_set_wrap(GTK_LABEL(warn), TRUE);
    gtk_grid_attach(GTK_GRID(g), warn, 0, 3, 2, 1);
  }
  gtk_grid_attach(GTK_GRID(g), ok, 1, 4, 1, 1);
  gtk_popover_set_child(GTK_POPOVER(pop), g);
  g_object_set_data(G_OBJECT(pop), "dd", dd);
  g_object_set_data(G_OBJECT(pop), "title", te);
  g_object_set_data(G_OBJECT(pop), "tag", ge);
  g_signal_connect(dd, "notify::selected", G_CALLBACK(preset_changed), pop);
  g_signal_connect(ok, "clicked", G_CALLBACK(add_meta_go), pop);
  g_signal_connect(ge, "activate", G_CALLBACK(add_meta_go), pop);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(dd), 1);   /* Dimensions by default */
  preset_changed(GTK_DROP_DOWN(dd), NULL, pop);
  gtk_widget_set_parent(pop, GTK_WIDGET(b));
  xp_popover_drop_on_close(pop);
  gtk_popover_popup(GTK_POPOVER(pop));
}

static void mgr_reset_clicked(GtkButton *b, gpointer u) { xp_cols_reset(TRUE); }
static void mgr_destroyed(GtkWidget *w, gpointer u) { mgr_dlg = NULL; mgr_list = NULL; }

void xp_cols_manage_dialog(XpWindow *w) {
  if (mgr_dlg) { gtk_window_present(GTK_WINDOW(mgr_dlg)); return; }
  ensure_loaded();
  GtkWidget *d = xp_dialog_new(w, "Manage Columns", 580);
  gtk_window_set_default_size(GTK_WINDOW(d), 580, 520);
  gtk_window_set_modal(GTK_WINDOW(d), FALSE);
  mgr_dlg = d;
  GtkWidget *body = xp_dialog_body(d);
  xp_dialog_label(body, "Choose which columns show in Details view, reorder them, set widths, or add empty spacer "
                        "and metadata columns. You can also drag column borders and headers right in the list.", "dim-label");
  GtkWidget *sc = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sc), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_widget_set_vexpand(sc, TRUE);
  mgr_list = gtk_list_box_new();
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(mgr_list), GTK_SELECTION_NONE);
  gtk_widget_add_css_class(mgr_list, "xp-cols-list");
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sc), mgr_list);
  gtk_box_append(GTK_BOX(body), sc);

  GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget *ab = gtk_button_new_with_label("Add empty column…");
  gtk_widget_add_css_class(ab, "suggested-action");
  g_signal_connect(ab, "clicked", G_CALLBACK(add_blank_clicked), NULL);
  GtkWidget *am = gtk_button_new_with_label("Add metadata column…");
  g_signal_connect(am, "clicked", G_CALLBACK(add_meta_clicked), NULL);
  GtkWidget *sp = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_hexpand(sp, TRUE);
  GtkWidget *rs = gtk_button_new_with_label("Reset defaults");
  g_signal_connect(rs, "clicked", G_CALLBACK(mgr_reset_clicked), NULL);
  gtk_box_append(GTK_BOX(bar), ab);
  gtk_box_append(GTK_BOX(bar), am);
  gtk_box_append(GTK_BOX(bar), sp);
  gtk_box_append(GTK_BOX(bar), rs);
  gtk_box_append(GTK_BOX(body), bar);

  GtkWidget *cb = xp_dialog_button(d, "_Close", FALSE, NULL, NULL);
  g_signal_connect_swapped(cb, "clicked", G_CALLBACK(gtk_window_destroy), d);
  g_signal_connect(d, "destroy", G_CALLBACK(mgr_destroyed), NULL);
  mgr_rebuild();
  gtk_window_present(GTK_WINDOW(d));
}

/* ------------------------------------------------------------ test hook */
gboolean xp_cols_test(const char *spec) {
  if (!spec) return FALSE;
  ensure_loaded();
  char **p = g_strsplit(spec, "|", 4);
  gboolean ok = FALSE;
  if (!strcmp(p[0], "add-blank")) {
    add_xcol(XC_BLANK, p[1] ? p[1] : "", "", p[1] && p[2] ? atoi(p[2]) : 120);
    ok = TRUE;
  } else if (!strcmp(p[0], "add-note")) {
    add_xcol(XC_NOTE, p[1] && *p[1] ? p[1] : "Note", "", p[1] && p[2] ? atoi(p[2]) : 160);
    ok = TRUE;
  } else if (!strcmp(p[0], "add-meta") && p[1] && p[2]) {
    add_xcol(XC_META, p[1], p[2], p[3] ? atoi(p[3]) : 140);
    ok = TRUE;
  } else if (!strcmp(p[0], "move") && p[1] && p[2]) {
    move_col(p[1], !strcmp(p[2], "up") ? -1 : 1);
    ok = TRUE;
  } else if (!strcmp(p[0], "width") && p[1] && p[2]) {
    set_width_col(p[1], atoi(p[2]));
    ok = TRUE;
  } else if (!strcmp(p[0], "rename") && p[1]) {
    rename_xcol(p[1], p[2] ? p[2] : "");
    ok = TRUE;
  } else if (!strcmp(p[0], "toggle") && p[1]) {
    toggle_any(p[1], !col_visible(p[1]));
    ok = TRUE;
  } else if (!strcmp(p[0], "remove") && p[1]) {
    remove_xcol(p[1]);
    ok = TRUE;
  } else if (!strcmp(p[0], "reset")) {
    xp_cols_reset(TRUE);
    ok = TRUE;
  }
  g_strfreev(p);
  return ok;
}
