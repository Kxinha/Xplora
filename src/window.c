#include "xplora.h"
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <string.h>
#include <gio/gdesktopappinfo.h>

static GList *windows;
GList *xp_windows(void) { return windows; }

static XpWindow *W(gpointer p) { return p; }

/* ------------------------------------------------------------------ toast */
typedef struct { GtkWidget *label; guint src; } Toast;
static gboolean toast_hide(gpointer d) {
  Toast *t = d; gtk_widget_set_visible(t->label, FALSE); t->src = 0; return G_SOURCE_REMOVE;
}
static void toast_free(Toast *t) { if (t->src) g_source_remove(t->src); g_free(t); }

void xp_toast(XpWindow *w, const char *fmt, ...) {
  va_list ap; va_start(ap, fmt);
  char *s = g_strdup_vprintf(fmt, ap);
  va_end(ap);
  Toast *t = g_object_get_data(G_OBJECT(w->win), "xp-toast");
  if (!t) { g_print("%s\n", s); g_free(s); return; }
  gtk_label_set_text(GTK_LABEL(t->label), s);
  gtk_widget_set_visible(t->label, TRUE);
  if (t->src) g_source_remove(t->src);
  t->src = g_timeout_add(3500, toast_hide, t);
  g_free(s);
}

/* --------------------------------------------------------------- tabs ui */
static void tab_set_active_style(XpWindow *w) {
  for (guint i = 0; i < w->tabs->len; i++) {
    XpTab *t = w->tabs->pdata[i];
    if (t == w->cur) gtk_widget_add_css_class(t->tabbtn, "active");
    else gtk_widget_remove_css_class(t->tabbtn, "active");
  }
}

static void update_nav_buttons(XpWindow *w);
static void update_address(XpWindow *w);
static void sidebar_select_current(XpWindow *w);
static void update_bars(XpWindow *w);

static void dual_mark(XpWindow *w);
static void switch_to(XpWindow *w, XpTab *t) {
  if (!t) return;
  w->cur = t;
  gtk_stack_set_visible_child(GTK_STACK(w->content), t->page);
  tab_set_active_style(w);
  dual_mark(w);
  xp_window_tab_changed(w, t);
  xp_tab_focus(t);
}

/* every tab of every window, the right pane of dual pane mode included */
GPtrArray *xp_all_tabs(void) {
  GPtrArray *a = g_ptr_array_new();
  for (GList *l = windows; l; l = l->next) {
    XpWindow *w = l->data;
    for (guint i = 0; i < w->tabs->len; i++) g_ptr_array_add(a, w->tabs->pdata[i]);
    if (w->pane2) g_ptr_array_add(a, w->pane2);
  }
  return a;
}

gboolean xp_tab_alive(XpTab *t) {
  if (!t) return FALSE;
  GPtrArray *a = xp_all_tabs();
  gboolean r = g_ptr_array_find(a, t, NULL);
  g_ptr_array_free(a, TRUE);
  return r;
}

/* ---------------------------------------------------------- dual pane */
static XpTab *stack_tab(XpWindow *w) {
  GtkWidget *v = gtk_stack_get_visible_child(GTK_STACK(w->content));
  for (guint i = 0; i < w->tabs->len; i++) if (((XpTab *)w->tabs->pdata[i])->page == v) return w->tabs->pdata[i];
  return w->tabs->len ? w->tabs->pdata[0] : NULL;
}

static void dual_mark(XpWindow *w) {
  for (guint i = 0; i < w->tabs->len; i++) {
    XpTab *t = w->tabs->pdata[i];
    if (w->pane2 && t == w->cur) gtk_widget_add_css_class(t->page, "xp-pane-active");
    else gtk_widget_remove_css_class(t->page, "xp-pane-active");
  }
  if (w->pane2) {
    if (w->cur == w->pane2) { gtk_widget_add_css_class(w->pane2->page, "xp-pane-active"); gtk_widget_add_css_class(w->pane2_head, "active"); }
    else { gtk_widget_remove_css_class(w->pane2->page, "xp-pane-active"); gtk_widget_remove_css_class(w->pane2_head, "active"); }
  }
}

static void make_cur(XpWindow *w, XpTab *t) {
  if (!t || w->cur == t) return;
  w->cur = t;
  dual_mark(w);
  xp_window_tab_changed(w, t);
}
static void pane2_enter(GtkEventController *c, XpWindow *w) { if (w->pane2) make_cur(w, w->pane2); }
static void left_enter(GtkEventController *c, XpWindow *w) { if (w->pane2) make_cur(w, stack_tab(w)); }
static void pane2_press(GtkGestureClick *g, int n, double x, double y, XpWindow *w) { pane2_enter(NULL, w); }
static void left_press(GtkGestureClick *g, int n, double x, double y, XpWindow *w) { left_enter(NULL, w); }

static void watch_pane(GtkWidget *wd, XpWindow *w, gboolean right) {
  GtkEventController *fc = gtk_event_controller_focus_new();
  g_signal_connect(fc, "enter", G_CALLBACK(right ? pane2_enter : left_enter), w);
  gtk_widget_add_controller(wd, fc);
  GtkGesture *g = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(g), 0);
  gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(g), GTK_PHASE_CAPTURE);
  g_signal_connect(g, "pressed", G_CALLBACK(right ? pane2_press : left_press), w);
  gtk_widget_add_controller(wd, GTK_EVENT_CONTROLLER(g));
}

/* F3: a second folder view on the right, F5 copies and F6 moves to it */
void xp_window_dual_toggle(XpWindow *w) {
  if (w->pane2) {
    XpTab *t = w->pane2;
    gboolean was = w->cur == t;
    w->pane2 = NULL;
    if (was) w->cur = stack_tab(w);   /* nothing may look at the one going away */
    gtk_widget_set_visible(w->pane2_box, FALSE);
    GtkWidget *page = g_object_ref(t->page);   /* xp_tab_free still needs the views */
    gtk_box_remove(GTK_BOX(w->pane2_box), page);
    xp_tab_free(t);
    g_object_unref(page);
    if (was) switch_to(w, stack_tab(w));
    dual_mark(w);
    return;
  }
  XpTab *t = xp_tab_new(w);
  t->tabicon = g_object_get_data(G_OBJECT(w->pane2_head), "icon");
  t->tablabel = g_object_get_data(G_OBJECT(w->pane2_head), "label");
  t->tabbtn = w->pane2_head;
  w->pane2 = t;
  gtk_widget_set_vexpand(t->page, TRUE);
  gtk_box_append(GTK_BOX(w->pane2_box), t->page);
  gtk_widget_set_visible(w->pane2_box, TRUE);
  int wd = gtk_widget_get_width(w->dual_paned);
  if (wd > 0) gtk_paned_set_position(GTK_PANED(w->dual_paned), wd / 2);
  xp_tab_go(t, w->cur && w->cur->loc ? w->cur->loc : LOC_HOME, FALSE);
  make_cur(w, t);
  xp_tab_focus(t);
}

static GtkWidget *build_pane2(XpWindow *w) {
  w->pane2_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class(w->pane2_box, "xp-pane2");
  gtk_widget_set_size_request(w->pane2_box, 260, -1);
  w->pane2_head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_add_css_class(w->pane2_head, "xp-pane-head");
  GtkWidget *ic = gtk_image_new_from_icon_name("folder");
  gtk_image_set_pixel_size(GTK_IMAGE(ic), 16);
  GtkWidget *lb = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(lb), 0);
  gtk_label_set_ellipsize(GTK_LABEL(lb), PANGO_ELLIPSIZE_END);
  gtk_widget_set_hexpand(lb, TRUE);
  GtkWidget *x = gtk_button_new_from_icon_name("window-close-symbolic");
  gtk_widget_add_css_class(x, "flat");
  gtk_widget_set_tooltip_text(x, "Close the second pane (F3)");
  gtk_actionable_set_action_name(GTK_ACTIONABLE(x), "win.dual-pane");
  gtk_widget_set_focus_on_click(x, FALSE);
  gtk_box_append(GTK_BOX(w->pane2_head), ic);
  gtk_box_append(GTK_BOX(w->pane2_head), lb);
  gtk_box_append(GTK_BOX(w->pane2_head), x);
  g_object_set_data(G_OBJECT(w->pane2_head), "icon", ic);
  g_object_set_data(G_OBJECT(w->pane2_head), "label", lb);
  gtk_box_append(GTK_BOX(w->pane2_box), w->pane2_head);
  gtk_widget_set_visible(w->pane2_box, FALSE);
  watch_pane(w->pane2_box, w, TRUE);
  return w->pane2_box;
}

static void tab_click(GtkGestureClick *g, int n, double x, double y, XpTab *t) {
  guint b = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g));
  if (b == GDK_BUTTON_MIDDLE) { xp_window_close_tab(t->win, t); return; }
  switch_to(t->win, t);
}

static void tab_close_clicked(GtkButton *b, XpTab *t) { xp_window_close_tab(t->win, t); }

static gboolean tab_drop(GtkDropTarget *dt, const GValue *v, double x, double y, XpTab *t) {
  if (!G_VALUE_HOLDS(v, GDK_TYPE_FILE_LIST)) return FALSE;
  GFile *dir = xp_tab_dir(t);
  if (!dir) return FALSE;
  GdkModifierType m = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(dt));
  xp_drop_files(t->win, g_value_get_boxed(v), dir, m & GDK_CONTROL_MASK ? GDK_ACTION_COPY :
                m & GDK_SHIFT_MASK ? GDK_ACTION_MOVE : 0);
  g_object_unref(dir);
  return TRUE;
}

XpTab *xp_window_add_tab(XpWindow *w, const char *loc, gboolean focus) {
  XpTab *t = xp_tab_new(w);
  GtkWidget *b = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_add_css_class(b, "xp-tab");
  t->tabicon = gtk_image_new_from_icon_name("folder");
  gtk_image_set_pixel_size(GTK_IMAGE(t->tabicon), 16);
  t->tablabel = gtk_label_new("");
  gtk_label_set_ellipsize(GTK_LABEL(t->tablabel), PANGO_ELLIPSIZE_END);
  gtk_label_set_width_chars(GTK_LABEL(t->tablabel), 12);
  gtk_label_set_max_width_chars(GTK_LABEL(t->tablabel), 22);
  gtk_label_set_xalign(GTK_LABEL(t->tablabel), 0);
  gtk_widget_set_hexpand(t->tablabel, TRUE);
  GtkWidget *x = gtk_button_new_from_icon_name("window-close-symbolic");
  gtk_widget_add_css_class(x, "xp-tab-close");
  gtk_widget_add_css_class(x, "flat");
  gtk_widget_set_valign(x, GTK_ALIGN_CENTER);
  gtk_widget_set_tooltip_text(x, "Close tab (Ctrl+W)");
  g_signal_connect(x, "clicked", G_CALLBACK(tab_close_clicked), t);
  gtk_box_append(GTK_BOX(b), t->tabicon);
  gtk_box_append(GTK_BOX(b), t->tablabel);
  gtk_box_append(GTK_BOX(b), x);
  GtkGesture *g = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(g), 0);
  g_signal_connect(g, "pressed", G_CALLBACK(tab_click), t);
  gtk_widget_add_controller(b, GTK_EVENT_CONTROLLER(g));
  GtkDropTarget *dt = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY | GDK_ACTION_MOVE);
  g_signal_connect(dt, "drop", G_CALLBACK(tab_drop), t);
  gtk_widget_add_controller(b, GTK_EVENT_CONTROLLER(dt));
  t->tabbtn = b;
  /* insert after the current tab, like browsers and Windows 11 */
  guint idx = 0;
  int pos = (w->cur && g_ptr_array_find(w->tabs, w->cur, &idx)) ? (int)idx : (int)w->tabs->len - 1;
  GtkWidget *prev = pos >= 0 ? ((XpTab *)w->tabs->pdata[pos])->tabbtn : NULL;
  g_ptr_array_insert(w->tabs, pos + 1, t);
  gtk_box_insert_child_after(GTK_BOX(w->tabstrip), b, prev);
  gtk_stack_add_child(GTK_STACK(w->content), t->page);
  xp_tab_go(t, loc ? loc : LOC_HOME, FALSE);
  if (focus || !w->cur) switch_to(w, t);
  return t;
}

void xp_window_close_tab(XpWindow *w, XpTab *t) {
  if (t == w->pane2) { xp_window_dual_toggle(w); return; }
  if (w->tabs->len <= 1) { gtk_window_close(GTK_WINDOW(w->win)); return; }
  guint idx = 0;
  if (!g_ptr_array_find(w->tabs, t, &idx)) return;
  if (t->loc) {
    g_ptr_array_add(w->closed, g_strdup(t->loc));
    if (w->closed->len > 20) g_ptr_array_remove_index(w->closed, 0);
  }
  g_ptr_array_remove_index(w->tabs, idx);
  if (w->cur == t) switch_to(w, w->tabs->pdata[MIN(idx, w->tabs->len - 1)]);   /* before the old one goes */
  GtkWidget *page = g_object_ref(t->page);
  gtk_box_remove(GTK_BOX(w->tabstrip), t->tabbtn);
  gtk_stack_remove(GTK_STACK(w->content), t->page);
  xp_tab_free(t);
  g_object_unref(page);
}

void xp_window_tab_changed(XpWindow *w, XpTab *t) {
  char *title = xp_loc_title(t->loc);
  if (t->is_search) {
    const char *q = t->loc && strstr(t->loc, "q=") ? strstr(t->loc, "q=") + 2 : "";
    char *uq = g_uri_unescape_segment(q, strchr(q, '&'), NULL);
    g_free(title);
    title = g_strdup_printf("Search: %s", uq ? uq : "");
    g_free(uq);
  }
  gtk_label_set_text(GTK_LABEL(t->tablabel), title);
  gtk_widget_set_tooltip_text(t->tabbtn, title);
  GIcon *ic = xp_loc_icon(t->loc);
  gtk_image_set_from_gicon(GTK_IMAGE(t->tabicon), ic);
  g_object_unref(ic);
  if (t == w->cur) {
    char *wt = g_strdup_printf("%s - Xplora", title);
    if (!g_object_get_data(G_OBJECT(w->win), "xp-portal-request"))
      gtk_window_set_title(GTK_WINDOW(w->win), wt);
    g_free(wt);
    update_nav_buttons(w);
    update_address(w);
    sidebar_select_current(w);
    update_bars(w);
    xp_window_update_status(w);
    xp_window_update_preview(w);
    char *ph = t->is_search ? g_strdup("Search again") : g_strdup_printf("Search %s", title);
    gtk_entry_set_placeholder_text(GTK_ENTRY(w->search_entry), ph);
    g_free(ph);
  }
  g_free(title);
}

/* ------------------------------------------------------------ nav buttons */
static void update_nav_buttons(XpWindow *w) {
  XpTab *t = w->cur;
  if (!t) return;
  gtk_widget_set_sensitive(w->btn_back, t->back->len > 0);
  gtk_widget_set_sensitive(w->btn_fwd, t->fwd->len > 0);
  GFile *f = xp_loc_file(t->loc);
  GFile *p = f ? g_file_get_parent(f) : NULL;
  gtk_widget_set_sensitive(w->btn_up, p != NULL || (t->loc && strcmp(t->loc, LOC_HOME) && strcmp(t->loc, LOC_THISPC)));
  g_clear_object(&p); g_clear_object(&f);
  GAction *a = g_action_map_lookup_action(G_ACTION_MAP(w->win), "back");
  g_simple_action_set_enabled(G_SIMPLE_ACTION(a), t->back->len > 0);
  a = g_action_map_lookup_action(G_ACTION_MAP(w->win), "forward");
  g_simple_action_set_enabled(G_SIMPLE_ACTION(a), t->fwd->len > 0);
}

/* ------------------------------------------------------------ address bar */
static void crumb_clicked(GtkButton *b, XpWindow *w) {
  const char *loc = g_object_get_data(G_OBJECT(b), "loc");
  if (loc && w->cur) xp_tab_go(w->cur, loc, TRUE);
}

static void subdir_row_activated(GtkListBox *lb, GtkListBoxRow *row, XpWindow *w) {
  const char *loc = g_object_get_data(G_OBJECT(row), "loc");
  GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(lb), GTK_TYPE_POPOVER);
  if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
  if (loc && w->cur) xp_tab_go(w->cur, loc, TRUE);
}

static int name_cmp(gconstpointer a, gconstpointer b) {
  return g_utf8_collate(*(char **)a, *(char **)b);
}

/* QTTabBar style: the chevron after a crumb lists the subfolders */
static void chevron_show(GtkMenuButton *mb, XpWindow *w) {
  GtkPopover *pop = gtk_menu_button_get_popover(mb);
  const char *loc = g_object_get_data(G_OBJECT(mb), "loc");
  GFile *f = xp_loc_file(loc);
  GtkWidget *lb = gtk_list_box_new();
  g_signal_connect(lb, "row-activated", G_CALLBACK(subdir_row_activated), w);
  if (f) {
    GFileEnumerator *en = g_file_enumerate_children(f, "standard::name,standard::type,standard::is-hidden,standard::display-name",
                                                    0, NULL, NULL);
    GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
    if (en) {
      GFileInfo *i;
      while ((i = g_file_enumerator_next_file(en, NULL, NULL)) && names->len < 500) {
        if (g_file_info_get_file_type(i) == G_FILE_TYPE_DIRECTORY &&
            (xp_set->show_hidden || !xp_info_is_hidden(i)))
          g_ptr_array_add(names, g_strdup(g_file_info_get_name(i)));
        g_object_unref(i);
      }
      g_object_unref(en);
    }
    g_ptr_array_sort(names, name_cmp);
    for (guint k = 0; k < names->len; k++) {
      GtkWidget *row = gtk_list_box_row_new();
      GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
      gtk_box_append(GTK_BOX(box), gtk_image_new_from_icon_name("folder"));
      GtkWidget *l = gtk_label_new(names->pdata[k]);
      gtk_label_set_xalign(GTK_LABEL(l), 0);
      gtk_box_append(GTK_BOX(box), l);
      gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
      GFile *c = g_file_get_child(f, names->pdata[k]);
      g_object_set_data_full(G_OBJECT(row), "loc", g_file_get_uri(c), g_free);
      g_object_unref(c);
      gtk_list_box_append(GTK_LIST_BOX(lb), row);
    }
    if (!names->len) gtk_list_box_append(GTK_LIST_BOX(lb), gtk_label_new("No subfolders"));
    g_ptr_array_free(names, TRUE);
    g_object_unref(f);
  }
  GtkWidget *sw = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(sw), 420);
  gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(sw), TRUE);
  gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(sw), TRUE);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), lb);
  gtk_popover_set_child(pop, sw);
}

static void chevron_notify_active(GObject *o, GParamSpec *p, XpWindow *w) {
  if (gtk_menu_button_get_active(GTK_MENU_BUTTON(o))) chevron_show(GTK_MENU_BUTTON(o), w);
}

static GtkWidget *make_crumb(XpWindow *w, const char *label, const char *loc, gboolean chevron) {
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  GtkWidget *b = gtk_button_new_with_label(label);
  gtk_widget_add_css_class(b, "flat");
  gtk_widget_add_css_class(b, "xp-crumb");
  g_object_set_data_full(G_OBJECT(b), "loc", g_strdup(loc), g_free);
  g_signal_connect(b, "clicked", G_CALLBACK(crumb_clicked), w);
  gtk_box_append(GTK_BOX(box), b);
  if (chevron) {
    GtkWidget *mb = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(mb), "pan-end-symbolic");
    gtk_menu_button_set_always_show_arrow(GTK_MENU_BUTTON(mb), FALSE);
    gtk_widget_add_css_class(mb, "flat");
    gtk_widget_add_css_class(mb, "xp-crumb-sep");
    GtkWidget *pop = gtk_popover_new();
    gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(mb), pop);
    g_object_set_data_full(G_OBJECT(mb), "loc", g_strdup(loc), g_free);
    g_signal_connect(mb, "notify::active", G_CALLBACK(chevron_notify_active), w);
    gtk_box_append(GTK_BOX(box), mb);
  }
  return box;
}

static void update_address(XpWindow *w) {
  XpTab *t = w->cur;
  GtkWidget *c;
  while ((c = gtk_widget_get_first_child(w->crumbs))) gtk_box_remove(GTK_BOX(w->crumbs), c);
  GIcon *gi = xp_loc_icon(t->loc);
  GtkWidget *icon = gtk_image_new_from_gicon(gi);
  g_object_unref(gi);
  gtk_widget_set_margin_start(icon, 8);
  gtk_widget_set_margin_end(icon, 4);
  gtk_box_append(GTK_BOX(w->crumbs), icon);
  GFile *f = xp_loc_file(t->loc);
  if (!f) {
    char *title = xp_loc_title(t->loc);
    if (t->is_search) {
      gtk_box_append(GTK_BOX(w->crumbs), make_crumb(w, "Search results", t->loc, FALSE));
    } else gtk_box_append(GTK_BOX(w->crumbs), make_crumb(w, title, t->loc, FALSE));
    g_free(title);
    gtk_editable_set_text(GTK_EDITABLE(w->addr_entry), !strcmp(t->loc, LOC_HOME) ? "Home" :
                          !strcmp(t->loc, LOC_THISPC) ? "This PC" : !strcmp(t->loc, LOC_TRASH) ? "Recycle Bin" : "");
    return;
  }
  GPtrArray *chain = g_ptr_array_new_with_free_func(g_object_unref);
  const char *home = g_get_home_dir();
  GFile *hf = g_file_new_for_path(home);
  GFile *cur = g_object_ref(f);
  gboolean under_home = FALSE;
  while (cur) {
    g_ptr_array_insert(chain, 0, cur);
    if (g_file_equal(cur, hf)) { under_home = TRUE; break; }
    /* inside an archive: the archive shows as a folder in its real place */
    char *inner = NULL;
    GFile *src = xp_archive_view_source(cur, &inner);
    if (src && inner && !*inner) {
      g_object_set_data_full(G_OBJECT(cur), "xp-arc-name", g_file_get_basename(src), g_free);
      cur = g_file_get_parent(src);
    } else cur = g_file_get_parent(cur);
    g_free(inner);
    if (src) g_object_unref(src);
  }
  /* "This PC >" root crumb, like Windows */
  gboolean remote = xp_net_is_remote(t->loc);
  if (remote && !g_str_has_prefix(t->loc, "network:")) {
    gtk_box_append(GTK_BOX(w->crumbs), make_crumb(w, "Network", xp_net_browse_ok() ? "network:///" : LOC_THISPC, FALSE));
    GtkWidget *sep = gtk_image_new_from_icon_name("pan-end-symbolic");
    gtk_widget_add_css_class(sep, "xp-crumb-root-sep");   /* same size as the chevron buttons */
    gtk_box_append(GTK_BOX(w->crumbs), sep);
  } else if (!remote) {
    gtk_box_append(GTK_BOX(w->crumbs), make_crumb(w, under_home ? "Home" : "This PC", under_home ? LOC_HOME : LOC_THISPC, FALSE));
    GtkWidget *sep = gtk_image_new_from_icon_name("pan-end-symbolic");
    gtk_widget_add_css_class(sep, "xp-crumb-root-sep");   /* same size as the chevron buttons */
    gtk_box_append(GTK_BOX(w->crumbs), sep);
  }
  for (guint i = 0; i < chain->len; i++) {
    GFile *cf = chain->pdata[i];
    char *u = g_file_get_uri(cf);
    char *name;
    char *p = g_file_get_path(cf);
    const char *an = g_object_get_data(G_OBJECT(cf), "xp-arc-name");
    if (an) name = g_strdup(an);
    else if (remote && i == 0) name = xp_net_title(u);
    else if (p && !strcmp(p, "/")) name = g_strdup("File System");
    else if (p && !strcmp(p, home)) name = g_strdup(g_get_user_name());
    else name = g_file_get_basename(cf);
    if (!name || !*name) { g_free(name); name = g_file_get_uri_scheme(cf); }
    gtk_box_append(GTK_BOX(w->crumbs), make_crumb(w, name, u, TRUE));
    g_free(u); g_free(name); g_free(p);
  }
  g_ptr_array_free(chain, TRUE);
  g_object_unref(hf);
  char *disp = xp_archive_display_path(f);
  if (!disp) disp = xp_file_display_path(f);
  gtk_editable_set_text(GTK_EDITABLE(w->addr_entry), disp);
  g_free(disp);
  g_object_unref(f);
}

static void addr_end_edit(XpWindow *w) {
  w->addr_editing = FALSE;
  gtk_stack_set_visible_child_name(GTK_STACK(w->addr_stack), "crumbs");
  gtk_widget_remove_css_class(gtk_widget_get_parent(w->addr_stack), "editing");
  if (w->addr_pop) gtk_popover_popdown(GTK_POPOVER(w->addr_pop));
}

static void addr_begin_edit(XpWindow *w) {
  w->addr_editing = TRUE;
  if (w->cur) {
    GFile *f = xp_loc_file(w->cur->loc);
    if (f) {
      char *d = xp_archive_display_path(f);
      if (!d) d = xp_file_display_path(f);
      gtk_editable_set_text(GTK_EDITABLE(w->addr_entry), d);
      g_free(d); g_object_unref(f);
    }
  }
  gtk_stack_set_visible_child_name(GTK_STACK(w->addr_stack), "entry");
  gtk_widget_add_css_class(gtk_widget_get_parent(w->addr_stack), "editing");
  gtk_widget_grab_focus(w->addr_entry);
  gtk_editable_select_region(GTK_EDITABLE(w->addr_entry), 0, -1);
}

static void run_command(XpWindow *w, const char *cmd) {
  GFile *dir = w->cur ? xp_tab_dir(w->cur) : NULL;
  char *path = dir ? g_file_get_path(dir) : NULL;
  if (!path) path = g_strdup(g_get_home_dir());
  GError *e = NULL;
  if (!strcmp(cmd, "@terminal")) xp_open_terminal(path, &e);
  else if (!strcmp(cmd, "@xplora")) xp_window_new(gtk_window_get_application(GTK_WINDOW(w->win)), NULL);
  else xp_spawn_in(cmd, path, &e);
  if (e) { xp_toast(w, "%s", e->message); g_error_free(e); }
  g_free(path);
  if (dir) g_object_unref(dir);
}

static void addr_activate(GtkEntry *e, XpWindow *w) {
  const char *text = gtk_editable_get_text(GTK_EDITABLE(e));
  char *cmd = NULL;
  char *loc = xp_resolve_input(text, w->cur ? w->cur->loc : NULL, &cmd);
  if (cmd) { run_command(w, cmd); g_free(cmd); addr_end_edit(w); xp_window_focus_view(w); return; }
  if (!loc) { xp_toast(w, "Xplora can't find '%s'. Check the spelling and try again.", text); return; }
  GFile *f = xp_loc_file(loc);
  if (f && g_file_is_native(f) && !g_file_query_exists(f, NULL)) {
    xp_toast(w, "Xplora can't find '%s'. Check the spelling and try again.", text);
    g_object_unref(f); g_free(loc); return;
  }
  if (f) {
    if (g_file_is_native(f)) {
      GFileInfo *i = g_file_query_info(f, "standard::type", 0, NULL, NULL);
      if (i && g_file_info_get_file_type(i) != G_FILE_TYPE_DIRECTORY) {
        /* a file path: open it */
        xp_open_file(w, f, NULL);
        g_object_unref(i); g_object_unref(f); g_free(loc); addr_end_edit(w); return;
      }
      if (i) g_object_unref(i);
    }
    g_object_unref(f);
  }
  addr_end_edit(w);
  if (w->cur) xp_tab_go(w->cur, loc, TRUE);
  xp_window_focus_view(w);
  g_free(loc);
}

static void addr_sugg_activated(GtkListBox *lb, GtkListBoxRow *row, XpWindow *w) {
  const char *p = g_object_get_data(G_OBJECT(row), "path");
  gtk_editable_set_text(GTK_EDITABLE(w->addr_entry), p);
  gtk_editable_set_position(GTK_EDITABLE(w->addr_entry), -1);
  gtk_widget_grab_focus(w->addr_entry);
  gtk_editable_select_region(GTK_EDITABLE(w->addr_entry), -1, -1);
}

static void addr_changed(GtkEditable *ed, XpWindow *w) {
  if (!w->addr_editing || !gtk_widget_has_focus(w->addr_entry) ) {
    if (!gtk_widget_is_focus(gtk_widget_get_first_child(w->addr_entry))) return;
  }
  const char *text = gtk_editable_get_text(ed);
  GtkWidget *c;
  while ((c = gtk_widget_get_first_child(w->addr_list))) gtk_list_box_remove(GTK_LIST_BOX(w->addr_list), c);
  char *t = NULL;
  if (text[0] == '~') t = g_strconcat(g_get_home_dir(), text + 1, NULL); else t = g_strdup(text);
  const char *slash = strrchr(t, '/');
  int n = 0;
  if (slash && t[0] == '/') {
    char *dir = g_strndup(t, slash - t + 1);
    const char *pre = slash + 1;
    GDir *d = g_dir_open(dir, 0, NULL);
    GPtrArray *m = g_ptr_array_new_with_free_func(g_free);
    if (d) {
      const char *nm;
      while ((nm = g_dir_read_name(d)) && m->len < 400) {
        if (nm[0] == '.' && pre[0] != '.' && !xp_set->show_hidden) continue;
        if (g_ascii_strncasecmp(nm, pre, strlen(pre))) continue;
        char *full = g_build_filename(dir, nm, NULL);
        if (g_file_test(full, G_FILE_TEST_IS_DIR)) g_ptr_array_add(m, full); else g_free(full);
      }
      g_dir_close(d);
    }
    g_ptr_array_sort(m, name_cmp);
    for (guint i = 0; i < m->len && i < 12; i++) {
      GtkWidget *row = gtk_list_box_row_new();
      GtkWidget *l = gtk_label_new(m->pdata[i]);
      gtk_label_set_xalign(GTK_LABEL(l), 0);
      gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_START);
      gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), l);
      g_object_set_data_full(G_OBJECT(row), "path", g_strdup(m->pdata[i]), g_free);
      gtk_list_box_append(GTK_LIST_BOX(w->addr_list), row);
      n++;
    }
    g_ptr_array_free(m, TRUE);
    g_free(dir);
  }
  g_free(t);
  if (n) {
    int wd = gtk_widget_get_width(w->addr_entry);
    gtk_widget_set_size_request(w->addr_list, MAX(wd - 20, 200), -1);
    gtk_popover_popup(GTK_POPOVER(w->addr_pop));
  } else gtk_popover_popdown(GTK_POPOVER(w->addr_pop));
}

static gboolean addr_key(GtkEventControllerKey *k, guint kv, guint code, GdkModifierType m, XpWindow *w) {
  if (kv == GDK_KEY_Escape) { addr_end_edit(w); xp_window_focus_view(w); return TRUE; }
  if (kv == GDK_KEY_Down && gtk_widget_get_visible(w->addr_pop)) {
    GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(w->addr_list), 0);
    if (r) { gtk_widget_grab_focus(GTK_WIDGET(r)); return TRUE; }
  }
  if (kv == GDK_KEY_Tab && gtk_widget_get_visible(w->addr_pop)) {
    GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(w->addr_list), 0);
    if (r) {
      char *p = g_strconcat(g_object_get_data(G_OBJECT(r), "path"), "/", NULL);
      gtk_editable_set_text(GTK_EDITABLE(w->addr_entry), p);
      gtk_editable_set_position(GTK_EDITABLE(w->addr_entry), -1);
      g_free(p);
      return TRUE;
    }
  }
  return FALSE;
}

static void addr_focus_leave(GtkEventControllerFocus *f, XpWindow *w) {
  /* leave edit mode when focus goes elsewhere, unless into the suggestions */
  GtkWidget *fw = gtk_root_get_focus(GTK_ROOT(w->win));
  if (fw && (gtk_widget_is_ancestor(fw, w->addr_pop) || fw == w->addr_pop)) return;
  if (w->addr_editing) addr_end_edit(w);
}

static void addr_bg_click(GtkGestureClick *g, int n, double x, double y, XpWindow *w) {
  GtkWidget *wd = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
  GtkWidget *picked = gtk_widget_pick(wd, x, y, GTK_PICK_DEFAULT);
  for (GtkWidget *p = picked; p && p != wd; p = gtk_widget_get_parent(p))
    if (GTK_IS_BUTTON(p) || GTK_IS_MENU_BUTTON(p)) return;
  if (!w->addr_editing) addr_begin_edit(w);
}

/* ----------------------------------------------------------- search entry */
static void search_activate(GtkEntry *e, XpWindow *w) {
  const char *q = gtk_editable_get_text(GTK_EDITABLE(e));
  XpTab *t = w->cur;
  if (!t) return;
  if (!*q) { if (t->is_search) xp_tab_back(t); return; }
  /* search where we are; inside search results keep the same root */
  char *root = NULL;
  if (t->is_search && t->loc) {
    const char *r = strstr(t->loc, "root=");
    if (r) root = g_uri_unescape_segment(r + 5, strchr(r + 5, '&'), NULL);
  }
  if (!root) {
    GFile *d = xp_tab_dir(t);
    if (d) { root = g_file_get_uri(d); g_object_unref(d); }
    else if (t->loc && !strcmp(t->loc, LOC_THISPC)) root = g_strdup("file:///");
    else { GFile *h = g_file_new_for_path(g_get_home_dir()); root = g_file_get_uri(h); g_object_unref(h); }
  }
  xp_search_start(t, root, q);
  g_free(root);
}

static gboolean search_key(GtkEventControllerKey *k, guint kv, guint code, GdkModifierType m, XpWindow *w) {
  if (kv == GDK_KEY_Escape) {
    gtk_editable_set_text(GTK_EDITABLE(w->search_entry), "");
    if (w->cur && w->cur->is_search) { xp_search_stop(w->cur); xp_tab_back(w->cur); }
    xp_window_focus_view(w);
    return TRUE;
  }
  return FALSE;
}

static void search_icon(GtkEntry *e, GtkEntryIconPosition pos, XpWindow *w) {
  if (pos != GTK_ENTRY_ICON_SECONDARY) return;
  GtkWidget *pop = xp_search_options_popover(w);
  gtk_widget_set_parent(pop, GTK_WIDGET(e));
  gtk_popover_popup(GTK_POPOVER(pop));
}

static void act_search_options(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  search_icon(GTK_ENTRY(w->search_entry), GTK_ENTRY_ICON_SECONDARY, w);
}

/* --------------------------------------------------------------- sidebar */
static void side_add_section(XpWindow *w, const char *title) {
  GtkWidget *row = gtk_list_box_row_new();
  gtk_widget_add_css_class(row, "xp-section");
  gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), FALSE);
  gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);
  GtkWidget *l = gtk_label_new(title);
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), l);
  gtk_list_box_append(GTK_LIST_BOX(w->side_list), row);
}

static GtkWidget *side_add(XpWindow *w, const char *label, GIcon *icon, const char *loc, const char *kind, const char *tip) {
  GtkWidget *row = gtk_list_box_row_new();
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  GtkWidget *img = gtk_image_new_from_gicon(icon);
  gtk_widget_add_css_class(img, "xp-side-ic");   /* 18 px, smaller with View > Size */
  GtkWidget *l = gtk_label_new(label);
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
  gtk_widget_set_hexpand(l, TRUE);
  gtk_box_append(GTK_BOX(box), img);
  gtk_box_append(GTK_BOX(box), l);
  if (!strcmp(kind, "pin")) {
    GtkWidget *pin = gtk_image_new_from_icon_name("xp-pin-symbolic");
    gtk_widget_add_css_class(pin, "dim-label");
    gtk_widget_add_css_class(pin, "xp-pin-ic");
    gtk_box_append(GTK_BOX(box), pin);
  }
  gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
  g_object_set_data_full(G_OBJECT(row), "loc", g_strdup(loc), g_free);
  g_object_set_data_full(G_OBJECT(row), "kind", g_strdup(kind), g_free);
  if (tip) gtk_widget_set_tooltip_text(row, tip);
  gtk_list_box_append(GTK_LIST_BOX(w->side_list), row);
  g_object_unref(icon);
  return row;
}

static gboolean side_drop(GtkDropTarget *dt, const GValue *v, double x, double y, XpWindow *w) {
  GtkListBoxRow *row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(w->side_list), (int)y);
  if (!row || !G_VALUE_HOLDS(v, GDK_TYPE_FILE_LIST)) return FALSE;
  const char *loc = g_object_get_data(G_OBJECT(row), "loc");
  if (loc && !strcmp(loc, LOC_TRASH)) {
    GList *l = NULL;
    for (GSList *s = g_value_get_boxed(v); s; s = s->next) l = g_list_append(l, g_object_ref(s->data));
    xp_ops_trash(w, l);
    g_list_free_full(l, g_object_unref);
    return TRUE;
  }
  GFile *dest = xp_loc_file(loc);
  if (!dest) return FALSE;
  GdkModifierType m = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(dt));
  xp_drop_files(w, g_value_get_boxed(v), dest, m & GDK_CONTROL_MASK ? GDK_ACTION_COPY : m & GDK_SHIFT_MASK ? GDK_ACTION_MOVE : 0);
  g_object_unref(dest);
  return TRUE;
}

static gboolean side_loading;
static void side_row_selected(GtkListBox *lb, GtkListBoxRow *row, XpWindow *w) {
  if (side_loading || !row || !w->cur) return;
  const char *loc = g_object_get_data(G_OBJECT(row), "loc");
  if (loc && (!w->cur->loc || strcmp(loc, w->cur->loc))) xp_tab_go(w->cur, loc, TRUE);
  /* a drive that is not mounted only opened the mount window: keep the row of the folder shown */
  if (loc && (g_str_has_prefix(loc, LOC_MOUNT) || !strcmp(loc, LOC_CONNECT))) sidebar_select_current(w);
}

static void side_click(GtkGestureClick *g, int n, double x, double y, XpWindow *w) {
  GtkListBoxRow *row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(w->side_list), (int)y);
  if (!row) return;
  const char *loc = g_object_get_data(G_OBJECT(row), "loc");
  if (!loc) return;
  guint b = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g));
  gboolean unmounted = g_str_has_prefix(loc, LOC_MOUNT) || !strcmp(loc, LOC_CONNECT);
  if (b == GDK_BUTTON_MIDDLE) { if (!unmounted) xp_window_add_tab(w, loc, FALSE); return; }
  if (b != GDK_BUTTON_SECONDARY) return;
  gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
  const char *kind = g_object_get_data(G_OBJECT(row), "kind");
  GMenu *m = g_menu_new();
  GMenuItem *it;
  if (!strcmp(loc, LOC_CONNECT)) {
    it = g_menu_item_new("Connect to server...", NULL);
    g_menu_item_set_action_and_target_value(it, "win.go", g_variant_new_string(LOC_CONNECT));
    g_menu_append_item(m, it); g_object_unref(it);
    goto pop;
  }
#define ITEM(label, act) it = g_menu_item_new(label, NULL); g_menu_item_set_action_and_target_value(it, act, g_variant_new_string(loc)); g_menu_append_item(m, it); g_object_unref(it);
#define VITEM(label, act) it = g_menu_item_new(label, NULL); g_menu_item_set_action_and_target_value(it, act, g_variant_new_string(vol->obj)); g_menu_append_item(m, it); g_object_unref(it);
  XpVol *vol = xp_vol_find(g_object_get_data(G_OBJECT(row), "vol"));
  if (unmounted) {
    if (vol) {
      ITEM("Mount...", "win.go");
      if (vol->fstab_item) { VITEM("Stop mounting at every start", "win.boot-mount"); }
      else { VITEM("Mount at every start", "win.boot-mount"); }
    }
    goto pop;
  }
  ITEM("Open", "win.go");
  ITEM("Open in new tab", "win.go-new-tab");
  ITEM("Open in new window", "win.go-new-window");
  if (xp_net_is_remote(loc)) {
    if (xp_pin_has(loc)) { ITEM("Unpin from Quick access", "win.unpin"); }
    else { ITEM("Pin to Quick access", "win.pin"); }
    if (!g_str_has_prefix(loc, "network:")) xp_net_menu_add(m, loc);
    goto pop;
  }
  if (!xp_loc_is_special(loc)) {
    if (xp_pin_has(loc)) { ITEM("Unpin from Quick access", "win.unpin"); }
    else { ITEM("Pin to Quick access", "win.pin"); }
    ITEM("Open in Terminal", "win.terminal-at");
    ITEM("Analyze disk usage", "win.du-at");
    ITEM("Always open Xplora here", "win.set-start");
  }
  if (vol && xp_vol_user_mount(vol)) {
    if (vol->fstab_item) { VITEM("Stop mounting at every start", "win.boot-mount"); }
    else { VITEM("Mount at every start", "win.boot-mount"); }
  }
  if ((kind && !strcmp(kind, "drive")) || (vol && xp_vol_user_mount(vol))) { ITEM("Eject / Unmount", "win.unmount"); }
  if (!strcmp(loc, LOC_TRASH)) {
    it = g_menu_item_new("Empty Recycle Bin", "win.empty-trash"); g_menu_append_item(m, it); g_object_unref(it);
  }
  if (!xp_loc_is_special(loc)) { ITEM("Properties", "win.properties-at"); }
#undef ITEM
#undef VITEM
pop:;
  GtkWidget *pop = gtk_popover_menu_new_from_model(G_MENU_MODEL(m));
  gtk_widget_set_parent(pop, w->side_list);
  gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
  gtk_popover_set_pointing_to(GTK_POPOVER(pop), &(GdkRectangle){(int)x, (int)y, 1, 1});
  xp_popover_drop_on_close(pop);
  gtk_popover_popup(GTK_POPOVER(pop));
  g_object_unref(m);
}

static char *uri_of(const char *path) {
  if (strstr(path, "://")) return g_strdup(path);
  GFile *f = g_file_new_for_path(path); char *u = g_file_get_uri(f); g_object_unref(f); return u;
}

void xp_window_refresh_sidebar(XpWindow *w) {
  side_loading = TRUE;
  /* not gtk_list_box_remove_all: it loops forever while the right click menu (a non row
     child of side_list until its idle unparent) is still there, e.g. Unpin from that menu */
  GtkListBoxRow *old;
  while ((old = gtk_list_box_get_row_at_index(GTK_LIST_BOX(w->side_list), 0)))
    gtk_list_box_remove(GTK_LIST_BOX(w->side_list), GTK_WIDGET(old));
  side_add(w, "Home", g_themed_icon_new_from_names((char *[]){"go-home", "user-home", NULL}, -1), LOC_HOME, "special", "Quick access, recent files and frequent folders");
  char *hu = uri_of(g_get_home_dir());
  side_add(w, g_get_user_name(), g_themed_icon_new("user-home"), hu, "place", g_get_home_dir());
  g_free(hu);
  side_add_section(w, "Quick access");
  for (int i = 0; xp_set->pins && xp_set->pins[i]; i++) {
    char *title = xp_loc_title(xp_set->pins[i]);
    GFile *f = g_file_new_for_uri(xp_set->pins[i]);
    char *p = xp_file_display_path(f);
    side_add(w, title, xp_loc_icon(xp_set->pins[i]), xp_set->pins[i], "pin", p);
    g_free(title); g_free(p); g_object_unref(f);
  }
  side_add_section(w, "This PC");
  side_add(w, "This PC", g_themed_icon_new("computer"), LOC_THISPC, "special", "Drives and devices");
  GPtrArray *drives = xp_drives_list();
  for (guint i = 0; i < drives->len; i++) {
    XpDrive *d = drives->pdata[i];
    char *u = uri_of(d->mount);
    char *lab = g_strdup_printf("%s", d->label);
    GtkWidget *r = side_add(w, lab, g_themed_icon_new(d->removable ? "drive-removable-media" : "drive-harddisk"),
                            u, d->removable ? "drive" : "place", d->mount);
    gtk_widget_add_css_class(r, "xp-sub");
    XpVol *vol = d->dev && d->dev[0] == '/' ? xp_vol_find(d->dev) : NULL;
    if (vol) g_object_set_data_full(G_OBJECT(r), "vol", g_strdup(vol->obj), g_free);
    g_free(u); g_free(lab);
  }
  g_ptr_array_free(drives, TRUE);
  /* drives nobody mounted yet, with an orange badge like in Dolphin */
  const GPtrArray *vols = xp_set->show_unmounted ? xp_vols() : NULL;
  for (guint i = 0; vols && i < vols->len; i++) {
    XpVol *v = vols->pdata[i];
    if (!v->listable || v->mount) continue;
    char *loc = g_strconcat(LOC_MOUNT, v->obj, NULL);
    char *tip = g_strdup_printf("Not mounted (%s, %s). Click to mount it.", v->fstype ? v->fstype : "?", v->dev);
    GtkWidget *r = side_add(w, v->label, g_themed_icon_new("drive-harddisk"), loc, "unmounted", tip);
    GtkWidget *box = gtk_list_box_row_get_child(GTK_LIST_BOX_ROW(r));
    gtk_box_remove(GTK_BOX(box), gtk_widget_get_first_child(box));
    gtk_box_prepend(GTK_BOX(box), xp_unmounted_icon(v->removable, 18));
    gtk_widget_add_css_class(r, "xp-sub");
    gtk_widget_add_css_class(r, "xp-unmounted");
    g_object_set_data_full(G_OBJECT(r), "vol", g_strdup(v->obj), g_free);
    g_free(loc); g_free(tip);
  }
  /* Network: browse the LAN, saved and connected servers, Connect to server */
  side_add_section(w, "Network");
  if (xp_net_browse_ok())
    side_add(w, "Network", g_themed_icon_new("network-workgroup"), "network:///", "net", "Computers and shares on your network");
  GPtrArray *net = xp_net_places();
  for (guint i = 0; i < net->len; i++) {
    XpNetPlace *p = net->pdata[i];
    char *tip = g_strdup_printf("%s\n%s", p->tip, p->mount ? "Connected" : "Not connected, click to connect");
    GtkWidget *r = side_add(w, p->name, g_themed_icon_new("folder-remote"), p->loc, "net", tip);
    gtk_widget_add_css_class(r, "xp-sub");
    if (!p->mount) gtk_widget_add_css_class(r, "xp-netoff");
    g_free(tip);
  }
  g_ptr_array_free(net, TRUE);
  GtkWidget *cr = side_add(w, "Connect to server...", g_themed_icon_new("list-add"), LOC_CONNECT, "connect",
                           "Windows shares, SSH (SFTP), FTP, FTPS, WebDAV, NFS");
  gtk_widget_add_css_class(cr, "xp-sub");
  side_add_section(w, "Other");
  side_add(w, "Recycle Bin", g_themed_icon_new("user-trash"), LOC_TRASH, "special", "Deleted files");
  side_add(w, "File System (/)", g_themed_icon_new("drive-harddisk-system"), "file:///", "place", "The root of everything");
  side_loading = FALSE;
  sidebar_select_current(w);
}

static void sidebar_select_current(XpWindow *w) {
  if (!w->cur || !w->cur->loc) return;
  side_loading = TRUE;
  GtkListBoxRow *best = NULL;
  for (int i = 0;; i++) {
    GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(w->side_list), i);
    if (!r) break;
    const char *loc = g_object_get_data(G_OBJECT(r), "loc");
    if (loc && !strcmp(loc, w->cur->loc)) { best = r; break; }
  }
  if (best) gtk_list_box_select_row(GTK_LIST_BOX(w->side_list), best);
  else gtk_list_box_unselect_all(GTK_LIST_BOX(w->side_list));
  side_loading = FALSE;
}

static void mounts_changed(GVolumeMonitor *m, gpointer x, XpWindow *w) {
  xp_window_refresh_sidebar(w);
  for (guint i = 0; i < w->tabs->len; i++) {
    XpTab *t = w->tabs->pdata[i];
    if (t->loc && !strcmp(t->loc, LOC_THISPC) && t->pc_page) xp_pc_page_refresh(t->pc_page);
  }
}
/* a server dropped or was disconnected elsewhere: tabs inside it leave (once, not per window) */
static void mount_removed(GVolumeMonitor *m, GMount *mt, XpWindow *w) {
  if (windows && w == windows->data) xp_net_mount_gone(mt);
}

/* ------------------------------------------------------------- status bar */
static gboolean status_idle(gpointer d) {
  XpWindow *w = d;
  w->status_src = 0;
  XpTab *t = w->cur;
  if (!t) return G_SOURCE_REMOVE;
  gboolean files = !g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(t->stack)), "files");
  if (!files) {
    gtk_widget_set_visible(w->status_spin, FALSE);
    gtk_spinner_set_spinning(GTK_SPINNER(w->status_spin), FALSE);
    gtk_label_set_text(GTK_LABEL(w->status_left), "");
    gtk_label_set_text(GTK_LABEL(w->status_sel), "");
  } else {
    guint n = xp_tab_n_items(t);
    char *s = g_strdup_printf("%u item%s", n, n == 1 ? "" : "s");
    if (t->is_search) {
      gboolean running = FALSE;
      const char *st = xp_search_status(t->search, &running);
      char *s2 = g_strdup_printf("%s   %s", s, st ? st : "");
      g_free(s); s = s2;
      gtk_widget_set_visible(w->status_spin, running);
      gtk_spinner_set_spinning(GTK_SPINNER(w->status_spin), running);
    } else {
      gtk_widget_set_visible(w->status_spin, t->loading);
      gtk_spinner_set_spinning(GTK_SPINNER(w->status_spin), t->loading);
    }
    gtk_label_set_text(GTK_LABEL(w->status_left), s);
    g_free(s);
    GList *sel = xp_tab_selected_infos(t);
    guint ns = g_list_length(sel);
    guint64 tot = 0; gboolean any_file = FALSE;
    for (GList *l = sel; l; l = l->next)
      if (!xp_info_is_dir(l->data)) { tot += g_file_info_get_size(l->data); any_file = TRUE; }
    if (ns) {
      char *sz = any_file ? xp_format_size(tot) : g_strdup("");
      char *ss = g_strdup_printf("%u item%s selected  %s", ns, ns == 1 ? "" : "s", sz);
      gtk_label_set_text(GTK_LABEL(w->status_sel), ss);
      g_free(ss); g_free(sz);
    } else gtk_label_set_text(GTK_LABEL(w->status_sel), "");
    g_list_free_full(sel, g_object_unref);
  }
  gboolean det = t->mode == XP_VIEW_DETAILS;
  g_signal_handlers_block_matched(w->view_details_btn, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, w);
  g_signal_handlers_block_matched(w->view_icons_btn, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, w);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->view_details_btn), det);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->view_icons_btn), t->mode == XP_VIEW_LARGE);
  g_signal_handlers_unblock_matched(w->view_details_btn, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, w);
  g_signal_handlers_unblock_matched(w->view_icons_btn, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, w);
  return G_SOURCE_REMOVE;
}

void xp_window_update_status(XpWindow *w) {
  if (!w->status_src) w->status_src = g_idle_add(status_idle, w);
}

static void view_btn_toggled(GtkToggleButton *b, XpWindow *w) {
  if (!gtk_toggle_button_get_active(b) || !w->cur) return;
  xp_tab_set_mode(w->cur, b == GTK_TOGGLE_BUTTON(w->view_details_btn) ? XP_VIEW_DETAILS : XP_VIEW_LARGE);
}

/* ------------------------------------------------------------ preview pane */
static void kv(GtkWidget *grid, int *row, const char *k, const char *v) {
  if (!v || !*v) return;
  GtkWidget *a = gtk_label_new(k), *b = gtk_label_new(v);
  gtk_widget_add_css_class(a, "xp-kv-key");
  gtk_label_set_xalign(GTK_LABEL(a), 0); gtk_label_set_xalign(GTK_LABEL(b), 0);
  gtk_label_set_yalign(GTK_LABEL(a), 0);
  gtk_label_set_wrap(GTK_LABEL(b), TRUE);
  gtk_label_set_wrap_mode(GTK_LABEL(b), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_selectable(GTK_LABEL(b), TRUE);
  gtk_widget_set_hexpand(b, TRUE);
  gtk_grid_attach(GTK_GRID(grid), a, 0, *row, 1, 1);
  gtk_grid_attach(GTK_GRID(grid), b, 1, *row, 1, 1);
  (*row)++;
}

static void preview_image_done(GObject *src, GAsyncResult *res, gpointer pic) {
  GError *e = NULL;
  GdkTexture *t = xp_thumb_load_preview_finish(res, &e);
  if (t) { gtk_picture_set_paintable(GTK_PICTURE(pic), GDK_PAINTABLE(t)); g_object_unref(t); }
  g_clear_error(&e);
  g_object_unref(pic);
}

/* the preview with a corner button that opens it big in Quick Look */
static GtkWidget *with_bigger(GtkWidget *child) {
  GtkWidget *ov = gtk_overlay_new();
  gtk_overlay_set_child(GTK_OVERLAY(ov), child);
  GtkWidget *b = gtk_button_new_from_icon_name("xp-fullscreen-symbolic");
  gtk_widget_add_css_class(b, "xp-bigger");
  gtk_widget_set_halign(b, GTK_ALIGN_END);
  gtk_widget_set_valign(b, GTK_ALIGN_START);
  gtk_widget_set_margin_top(b, 6);
  gtk_widget_set_margin_end(b, 6);
  gtk_widget_set_tooltip_text(b, "Bigger view (Space). Inside it, F11 or a double click fills the screen.");
  gtk_actionable_set_action_name(GTK_ACTIONABLE(b), "win.quick-look");
  gtk_overlay_add_overlay(GTK_OVERLAY(ov), b);
  return ov;
}

static gboolean preview_idle(gpointer d) {
  XpWindow *w = d;
  w->preview_src = 0;
  if (!gtk_widget_get_visible(w->preview) || !w->cur) return G_SOURCE_REMOVE;
  if (w->preview_cancel) { g_cancellable_cancel(w->preview_cancel); g_clear_object(&w->preview_cancel); }
  GtkWidget *box = w->preview_inner, *c;
  while ((c = gtk_widget_get_first_child(box))) gtk_box_remove(GTK_BOX(box), c);
  XpTab *t = w->cur;
  GList *sel = xp_tab_preview_infos(t);
  guint n = g_list_length(sel);
  GtkWidget *grid = gtk_grid_new();
  gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
  gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
  int row = 0;
  if (n == 0) {
    char *title = xp_loc_title(t->loc);
    GIcon *gi = xp_loc_icon(t->loc);
    GtkWidget *img = gtk_image_new_from_gicon(gi);
    g_object_unref(gi);
    gtk_image_set_pixel_size(GTK_IMAGE(img), 96);
    gtk_box_append(GTK_BOX(box), img);
    GtkWidget *l = gtk_label_new(title);
    gtk_widget_add_css_class(l, "xp-prev-title");
    gtk_label_set_wrap(GTK_LABEL(l), TRUE);
    gtk_box_append(GTK_BOX(box), l);
    guint nit = xp_tab_n_items(t);
    char *cnt = g_strdup_printf("%u item%s", nit, nit == 1 ? "" : "s");
    kv(grid, &row, "Items", cnt);
    GFile *f = xp_loc_file(t->loc);
    if (f) { char *p = xp_file_display_path(f); kv(grid, &row, "Path", p); g_free(p); g_object_unref(f); }
    g_free(cnt); g_free(title);
    GtkWidget *hint = gtk_label_new("Select a file to preview its content.");
    gtk_widget_add_css_class(hint, "dim-label");
    gtk_widget_set_margin_top(hint, 16);
    gtk_box_append(GTK_BOX(box), grid);
    gtk_box_append(GTK_BOX(box), hint);
  } else if (n == 1) {
    GFileInfo *i = sel->data;
    GFile *f = xp_info_file(i);
    const char *ct = xp_info_content_type(i);
    gboolean done = FALSE;
    if (ct && g_content_type_is_mime_type(ct, "image/*") && f && g_file_info_get_size(i) < (guint64)200 << 20) {
      GtkWidget *pic = gtk_picture_new();
      gtk_picture_set_content_fit(GTK_PICTURE(pic), GTK_CONTENT_FIT_CONTAIN);
      gtk_picture_set_can_shrink(GTK_PICTURE(pic), TRUE);
      gtk_widget_set_size_request(pic, -1, 260);
      gtk_box_append(GTK_BOX(box), with_bigger(pic));
      w->preview_cancel = g_cancellable_new();
      xp_thumb_load_preview(f, 640, w->preview_cancel, preview_image_done, g_object_ref(pic));
      done = TRUE;
    } else if (f && g_file_is_native(f) && xp_is_text_type(ct) && g_file_info_get_size(i) > 0) {
      char *data = NULL; gsize len = 0;
      GFileInputStream *in = g_file_read(f, NULL, NULL);
      if (in) {
        data = g_malloc(16385);
        gssize r = g_input_stream_read(G_INPUT_STREAM(in), data, 16384, NULL, NULL);
        len = r > 0 ? r : 0; data[len] = 0;
        g_object_unref(in);
      }
      if (data && len) {
        const char *end; g_utf8_validate(data, len, &end);
        GtkWidget *tv = gtk_text_view_new();
        gtk_text_view_set_editable(GTK_TEXT_VIEW(tv), FALSE);
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(tv), TRUE);
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(tv), GTK_WRAP_WORD_CHAR);
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv)), data, end - data);
        GtkWidget *sw = gtk_scrolled_window_new();
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), tv);
        gtk_widget_set_size_request(sw, -1, 300);
        gtk_box_append(GTK_BOX(box), with_bigger(sw));
        done = TRUE;
      }
      g_free(data);
    }
    if (!done && f && ct && (g_content_type_is_mime_type(ct, "video/*") || g_content_type_is_mime_type(ct, "audio/*") ||
                             g_content_type_is_a(ct, "application/pdf"))) {
      GtkWidget *mp = xp_media_preview_new(f, ct, FALSE);
      if (mp) { gtk_box_append(GTK_BOX(box), with_bigger(mp)); done = TRUE; }
    }
    if (!done) {
      GIcon *gi = xp_info_icon(i);
      GtkWidget *img = gtk_image_new_from_gicon(gi);
      g_object_unref(gi);
      gtk_image_set_pixel_size(GTK_IMAGE(img), 128);
      gtk_box_append(GTK_BOX(box), img);
    }
    GtkWidget *l = gtk_label_new(g_file_info_get_display_name(i));
    gtk_widget_add_css_class(l, "xp-prev-title");
    gtk_label_set_wrap(GTK_LABEL(l), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(l), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_selectable(GTK_LABEL(l), TRUE);
    gtk_box_append(GTK_BOX(box), l);
    GtkWidget *ty = gtk_label_new(xp_type_desc(i));
    gtk_widget_add_css_class(ty, "dim-label");
    gtk_box_append(GTK_BOX(box), ty);
    if (!xp_info_is_dir(i)) {
      char *s = xp_format_bytes_exact(g_file_info_get_size(i)); kv(grid, &row, "Size", s); g_free(s);
    }
    char *mt = xp_format_time(g_file_info_get_attribute_uint64(i, "time::modified"));
    kv(grid, &row, "Date modified", mt); g_free(mt);
    GFileInfo *full = f ? g_file_query_info(f, "time::created,time::access,unix::mode,unix::uid,unix::gid,standard::symlink-target,unix::inode,unix::nlink",
                                             G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL) : NULL;
    if (full) {
      char *ctd = xp_format_time(g_file_info_get_attribute_uint64(full, "time::created"));
      kv(grid, &row, "Date created", ctd); g_free(ctd);
      char *at = xp_format_time(g_file_info_get_attribute_uint64(full, "time::access"));
      kv(grid, &row, "Date accessed", at); g_free(at);
      guint32 mode = g_file_info_get_attribute_uint32(full, "unix::mode");
      char *perm = xp_perm_string(mode);
      char *pp = g_strdup_printf("%s  (%04o)", perm, mode & 07777);
      kv(grid, &row, "Permissions", pp); g_free(perm); g_free(pp);
      char *ou = xp_owner_name(g_file_info_get_attribute_uint32(full, "unix::uid"), FALSE);
      char *og = xp_owner_name(g_file_info_get_attribute_uint32(full, "unix::gid"), TRUE);
      char *own = g_strdup_printf("%s : %s", ou, og);
      kv(grid, &row, "Owner", own); g_free(ou); g_free(og); g_free(own);
      kv(grid, &row, "Link target", g_file_info_get_attribute_byte_string(full, G_FILE_ATTRIBUTE_STANDARD_SYMLINK_TARGET));
      g_object_unref(full);
    }
    kv(grid, &row, "Type (MIME)", ct);
    if (f) { char *p = xp_file_display_path(f); kv(grid, &row, "Path", p); g_free(p); }
    gtk_box_append(GTK_BOX(box), grid);
  } else {
    GtkWidget *img = gtk_image_new_from_icon_name("edit-copy");
    gtk_image_set_pixel_size(GTK_IMAGE(img), 96);
    gtk_box_append(GTK_BOX(box), img);
    char *s = g_strdup_printf("%u items selected", n);
    GtkWidget *l = gtk_label_new(s);
    gtk_widget_add_css_class(l, "xp-prev-title");
    gtk_box_append(GTK_BOX(box), l);
    guint64 tot = 0; guint nd = 0;
    for (GList *x = sel; x; x = x->next) { if (xp_info_is_dir(x->data)) nd++; else tot += g_file_info_get_size(x->data); }
    char *sz = xp_format_bytes_exact(tot);
    kv(grid, &row, "Total size", sz);
    char *fd = g_strdup_printf("%u files, %u folders", n - nd, nd);
    kv(grid, &row, "Contains", fd);
    gtk_box_append(GTK_BOX(box), grid);
    g_free(s); g_free(sz); g_free(fd);
  }
  g_list_free_full(sel, g_object_unref);
  return G_SOURCE_REMOVE;
}

void xp_window_update_preview(XpWindow *w) {
  if (!gtk_widget_get_visible(w->preview)) {
    /* hidden: a song must not keep playing, a picture must not keep its memory */
    if (w->preview_src) { g_source_remove(w->preview_src); w->preview_src = 0; }
    if (w->preview_cancel) { g_cancellable_cancel(w->preview_cancel); g_clear_object(&w->preview_cancel); }
    GtkWidget *c;
    while ((c = gtk_widget_get_first_child(w->preview_inner))) gtk_box_remove(GTK_BOX(w->preview_inner), c);
    return;
  }
  if (w->preview_src) g_source_remove(w->preview_src);
  w->preview_src = g_timeout_add(90, preview_idle, w);
}

/* ------------------------------------------------- infobars (trash/search) */
static void update_bars(XpWindow *w) {
  XpTab *t = w->cur;
  gtk_widget_set_visible(w->trash_bar, t && t->is_trash);
  GFile *lf = t ? xp_loc_file(t->loc) : NULL;
  GFile *arc = lf ? xp_archive_view_source(lf, NULL) : NULL;
  if (arc) {
    char *bn = g_file_get_basename(arc);
    char *m = g_strdup_printf("You are looking inside %s. This is a copy: changes made here are not saved into the archive.", bn);
    gtk_label_set_text(GTK_LABEL(w->arc_label), m);
    g_free(m); g_free(bn);
  }
  gtk_widget_set_visible(w->arc_bar, arc != NULL);
  if (arc) g_object_unref(arc);
  if (lf) g_object_unref(lf);
}

void xp_window_focus_view(XpWindow *w) { if (w->cur) xp_tab_focus(w->cur); }

void xp_window_all_refresh_views(void) {
  GPtrArray *all = xp_all_tabs();
  for (guint i = 0; i < all->len; i++) {
    XpTab *t = all->pdata[i];
    xp_tab_apply_columns(t);
    xp_tab_refilter(t);
    xp_tab_refresh_items(t);
    gtk_column_view_set_single_click_activate(GTK_COLUMN_VIEW(t->colview), xp_set->single_click);
    gtk_grid_view_set_single_click_activate(GTK_GRID_VIEW(t->gridview), xp_set->single_click);
    if (t->home_page) xp_home_page_refresh(t->home_page);
  }
  g_ptr_array_free(all, TRUE);
  for (GList *l = windows; l; l = l->next) {
    XpWindow *w = l->data;
    xp_window_refresh_sidebar(w);
    xp_window_update_status(w);
  }
}

/* TRUE when the user picked "Always this folder" */
gboolean xp_start_is_fixed(void) {
  const char *s = xp_set->start_loc;
  return s && *s && strcmp(s, LOC_HOME) && strcmp(s, LOC_THISPC) && strcmp(s, "last");
}

/* where a new window (or tab) opens, from Options > General > Start */
char *xp_resolve_start(void) {
  const char *s = xp_set->start_loc;
  if (!s || !*s) return g_strdup(LOC_HOME);
  if (!strcmp(s, "last")) return g_strdup(xp_set->last_loc && *xp_set->last_loc ? xp_set->last_loc : LOC_HOME);
  if (g_str_has_prefix(s, "xplora:") || strstr(s, "://")) return g_strdup(s);
  char *cmd = NULL;
  char *loc = xp_resolve_input(s, NULL, &cmd);
  g_free(cmd);
  return loc ? loc : g_strdup(LOC_HOME);
}

/* ----------------------------------------------------------------- actions */
static GList *sel_files(XpWindow *w) { return w->cur ? xp_tab_selected_files(w->cur) : NULL; }

static void act_new_tab(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  /* like Windows: a new tab opens the start folder ("Where I left off" means Home here) */
  char *loc = xp_set->start_loc && !strcmp(xp_set->start_loc, "last") ? g_strdup(LOC_HOME) : xp_resolve_start();
  xp_window_add_tab(w, loc, TRUE);
  g_free(loc);
}
static void act_close_tab(GSimpleAction *a, GVariant *p, gpointer d) { XpWindow *w = d; if (w->cur) xp_window_close_tab(w, w->cur); }
static void cycle_tab(XpWindow *w, int dir) {
  guint i = 0;
  if (!w->cur || !g_ptr_array_find(w->tabs, w->cur, &i)) return;
  switch_to(w, w->tabs->pdata[(i + w->tabs->len + dir) % w->tabs->len]);
}
static void act_next_tab(GSimpleAction *a, GVariant *p, gpointer d) { cycle_tab(d, 1); }
static void act_prev_tab(GSimpleAction *a, GVariant *p, gpointer d) { cycle_tab(d, -1); }
static void act_goto_tab(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d; int i = g_variant_get_int32(p);
  if (i == 9 || i > (int)w->tabs->len) i = w->tabs->len;
  if (i >= 1) switch_to(w, w->tabs->pdata[i - 1]);
}
static void act_reopen_tab(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  if (!w->closed->len) return;
  char *loc = g_strdup(w->closed->pdata[w->closed->len - 1]);
  g_ptr_array_remove_index(w->closed, w->closed->len - 1);
  xp_window_add_tab(w, loc, TRUE);
  g_free(loc);
}
static void act_new_window(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  const char *locs[] = {w->cur ? w->cur->loc : NULL, NULL};
  xp_window_new(gtk_window_get_application(GTK_WINDOW(w->win)), locs[0] ? locs : NULL);
}
static void act_back(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->cur) xp_tab_back(W(d)->cur); }
static void act_forward(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->cur) xp_tab_forward(W(d)->cur); }
static void act_up(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->cur) xp_tab_up(W(d)->cur); }
static void act_home(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->cur) xp_tab_go(W(d)->cur, LOC_HOME, TRUE); }
static void act_refresh(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d; if (w->cur) xp_tab_reload(w->cur); xp_window_refresh_sidebar(w);
}
static void act_focus_address(GSimpleAction *a, GVariant *p, gpointer d) { addr_begin_edit(d); }
static void act_focus_search(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d; gtk_widget_grab_focus(w->search_entry);
  gtk_editable_select_region(GTK_EDITABLE(w->search_entry), 0, -1);
}
static void act_go(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  const char *s = g_variant_get_string(p, NULL);
  if (!w->cur) return;
  if (!strstr(s, ":") || s[0] == '/' || s[0] == '~') {
    char *cmd = NULL; char *loc = xp_resolve_input(s, w->cur->loc, &cmd);
    if (cmd) run_command(w, cmd);
    else if (loc) xp_tab_go(w->cur, loc, TRUE);
    g_free(cmd); g_free(loc);
  } else xp_tab_go(w->cur, s, TRUE);
}
static void act_go_new_tab(GSimpleAction *a, GVariant *p, gpointer d) { xp_window_add_tab(d, g_variant_get_string(p, NULL), FALSE); }
static void act_go_new_window(GSimpleAction *a, GVariant *p, gpointer d) {
  const char *locs[] = {g_variant_get_string(p, NULL), NULL};
  xp_window_new(gtk_window_get_application(GTK_WINDOW(W(d)->win)), locs);
}
/* the pinned folders are on Home too */
static void homes_refresh(void) {
  GPtrArray *a = xp_all_tabs();
  for (guint i = 0; i < a->len; i++) { XpTab *t = a->pdata[i]; if (t->home_page) xp_home_page_refresh(t->home_page); }
  g_ptr_array_free(a, TRUE);
}
static void act_pin(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  const char *s = p ? g_variant_get_string(p, NULL) : "";
  if (*s) xp_pin_add(s);
  else {
    GList *f = sel_files(w);
    if (!f && w->cur && !xp_loc_is_special(w->cur->loc)) xp_pin_add(w->cur->loc);
    for (GList *l = f; l; l = l->next) { char *u = g_file_get_uri(l->data); xp_pin_add(u); g_free(u); }
    g_list_free_full(f, g_object_unref);
  }
  for (GList *l = windows; l; l = l->next) xp_window_refresh_sidebar(l->data);
  homes_refresh();
}
static void act_pin_sel(GSimpleAction *a, GVariant *p, gpointer d) { act_pin(a, NULL, d); }
static void act_set_start(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  const char *s = g_variant_get_string(p, NULL);
  if (!*s && w->cur) s = w->cur->loc;
  if (!s || !*s || xp_loc_is_special(s)) return;
  GFile *f = g_file_new_for_uri(s);
  char *path = g_file_is_native(f) ? g_file_get_path(f) : g_file_get_uri(f);
  g_object_unref(f);
  g_free(xp_set->start_loc);
  xp_set->start_loc = path;
  xp_settings_save();
  char *name = xp_loc_title(s);
  xp_toast(w, "Xplora will always open in %s. Change it in Options > General.", name);
  g_free(name);
}
static void act_unpin(GSimpleAction *a, GVariant *p, gpointer d) {
  xp_pin_remove(g_variant_get_string(p, NULL));
  for (GList *l = windows; l; l = l->next) xp_window_refresh_sidebar(l->data);
  homes_refresh();
}
static void act_terminal_at(GSimpleAction *a, GVariant *p, gpointer d) {
  GFile *f = g_file_new_for_uri(g_variant_get_string(p, NULL));
  char *path = g_file_get_path(f);
  GError *e = NULL;
  if (path) xp_open_terminal(path, &e);
  if (e) { xp_toast(d, "%s", e->message); g_error_free(e); }
  g_free(path); g_object_unref(f);
}
static void act_open_terminal(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  GFile *dir = w->cur ? xp_tab_dir(w->cur) : NULL;
  char *path = dir ? g_file_get_path(dir) : g_strdup(g_get_home_dir());
  GError *e = NULL;
  xp_open_terminal(path ? path : g_get_home_dir(), &e);
  if (e) { xp_toast(w, "%s", e->message); g_error_free(e); }
  g_free(path); if (dir) g_object_unref(dir);
}
static void act_du_at(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  char *loc = g_strdup_printf("%s?%s", LOC_DU, g_variant_get_string(p, NULL));
  XpTab *t = xp_window_add_tab(w, loc, TRUE);
  (void)t;
  g_free(loc);
}
static void act_test_props_ask(GSimpleAction *a, GVariant *p, gpointer d) { xp_props_test_ask(); }

static void act_test_du(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  if (w->cur) xp_du_test(w->cur, g_variant_get_string(p, NULL));
}
static void act_disk_usage(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  GFile *dir = w->cur ? xp_tab_dir(w->cur) : NULL;
  GList *sel = sel_files(w);
  char *u = NULL;
  if (sel && g_list_length(sel) == 1) {
    GFileInfo *i = g_file_query_info(sel->data, "standard::type", 0, NULL, NULL);
    if (i && g_file_info_get_file_type(i) == G_FILE_TYPE_DIRECTORY) u = g_file_get_uri(sel->data);
    if (i) g_object_unref(i);
  }
  if (!u) u = dir ? g_file_get_uri(dir) : g_strdup("file:///");
  GVariant *uv = g_variant_ref_sink(g_variant_new_string(u));
  act_du_at(a, uv, d);
  g_variant_unref(uv);
  g_free(u); g_list_free_full(sel, g_object_unref); if (dir) g_object_unref(dir);
}
static void act_properties_at(GSimpleAction *a, GVariant *p, gpointer d) {
  GList *l = g_list_append(NULL, g_file_new_for_uri(g_variant_get_string(p, NULL)));
  xp_properties_show(d, l);
  g_list_free_full(l, g_object_unref);
}
static void act_properties(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  GList *l = sel_files(w);
  if (!l && w->cur) { GFile *f = xp_tab_dir(w->cur); if (f) l = g_list_append(NULL, f); }
  if (l) xp_properties_show(w, l);
  g_list_free_full(l, g_object_unref);
}
static void act_metadata_edit(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  GList *l = sel_files(w);
  if (!l || l->next) xp_toast(w, "Select one file to view and edit its metadata.");
  else if (!g_file_is_native(l->data)) xp_toast(w, "Metadata can only be edited on files on this computer.");
  else if (g_file_query_file_type(l->data, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) == G_FILE_TYPE_DIRECTORY)
    xp_toast(w, "Select a file, not a folder, to edit its metadata.");
  else xp_meta_edit_dialog(w, l->data);
  g_list_free_full(l, g_object_unref);
}
static void act_metadata_remove(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  GList *l = sel_files(w), *reg = NULL;
  for (GList *it = l; it; it = it->next)
    if (g_file_is_native(it->data) && g_file_query_file_type(it->data, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) == G_FILE_TYPE_REGULAR)
      reg = g_list_append(reg, g_object_ref(it->data));
  if (reg) xp_meta_remove_dialog(w, reg);
  else xp_toast(w, "Select one or more files on this computer to remove metadata.");
  g_list_free_full(reg, g_object_unref);
  g_list_free_full(l, g_object_unref);
}
static void act_test_meta(GSimpleAction *a, GVariant *p, gpointer d) {
  gboolean ok = xp_meta_test(g_variant_get_string(p, NULL));
  printf("XPMETA %s\n", ok ? "ok" : "fail"); fflush(stdout);
}
static void act_unmount(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  GFile *f = g_file_new_for_uri(g_variant_get_string(p, NULL));
  GMount *m = g_file_find_enclosing_mount(f, NULL, NULL);
  char *path = g_file_get_path(f);
  XpVol *vol = path ? xp_vol_find(path) : NULL;
  g_free(path);
  /* internal drives through UDisks, so a refusal or a busy drive is told */
  if (vol && xp_vol_user_mount(vol) && !(m && g_mount_can_eject(m)) && xp_vol_unmount(w, vol->obj)) {
    if (m) g_object_unref(m);
    g_object_unref(f);
    return;
  }
  if (m) {
    if (g_mount_can_eject(m)) g_mount_eject_with_operation(m, 0, NULL, NULL, NULL, NULL);
    else g_mount_unmount_with_operation(m, 0, NULL, NULL, NULL, NULL);
    g_object_unref(m);
  } else xp_toast(w, "This drive can't be unmounted from here.");
  g_object_unref(f);
}

static void act_net_disconnect(GSimpleAction *a, GVariant *p, gpointer d) { xp_net_disconnect(d, g_variant_get_string(p, NULL)); }
static void act_net_keep(GSimpleAction *a, GVariant *p, gpointer d) { xp_net_save(g_variant_get_string(p, NULL), TRUE); }
static void act_net_forget(GSimpleAction *a, GVariant *p, gpointer d) { xp_net_save(g_variant_get_string(p, NULL), FALSE); }
static void act_net_copy(GSimpleAction *a, GVariant *p, gpointer d) {
  GFile *f = g_file_new_for_uri(g_variant_get_string(p, NULL));
  char *s = g_file_get_parse_name(f);
  gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(W(d)->win)), s);
  g_free(s); g_object_unref(f);
}
static void act_connect(GSimpleAction *a, GVariant *p, gpointer d) {
  const char *s = p ? g_variant_get_string(p, NULL) : "";
  xp_net_connect_dialog(d, *s ? s : NULL);
}
static void act_mount_vol(GSimpleAction *a, GVariant *p, gpointer d) { xp_mount_dialog(d, g_variant_get_string(p, NULL)); }
static void act_boot_mount(GSimpleAction *a, GVariant *p, gpointer d) { xp_vol_toggle_boot(d, g_variant_get_string(p, NULL)); }
static void act_unmount_vol(GSimpleAction *a, GVariant *p, gpointer d) {
  if (!xp_vol_unmount(d, g_variant_get_string(p, NULL))) xp_toast(d, "This drive is not mounted.");
}

/* UDisks changed (a drive was mounted, plugged or got an fstab line) */
void xp_window_all_drives_changed(void) {
  for (GList *l = windows; l; l = l->next) xp_window_refresh_sidebar(l->data);
  GPtrArray *tabs = xp_all_tabs();
  for (guint i = 0; i < tabs->len; i++) {
    XpTab *t = tabs->pdata[i];
    if (t->loc && !strcmp(t->loc, LOC_THISPC) && t->pc_page) xp_pc_page_refresh(t->pc_page);
  }
  g_ptr_array_free(tabs, TRUE);
}

static void toggle_state(GSimpleAction *a) {
  GVariant *s = g_action_get_state(G_ACTION(a));
  g_simple_action_set_state(a, g_variant_new_boolean(!g_variant_get_boolean(s)));
  g_variant_unref(s);
}
static void act_toggle_hidden(GSimpleAction *a, GVariant *p, gpointer d) {
  toggle_state(a);
  xp_set->show_hidden = !xp_set->show_hidden; xp_settings_save();
  for (GList *l = windows; l; l = l->next) {
    XpWindow *w = l->data;
    GAction *x = g_action_map_lookup_action(G_ACTION_MAP(w->win), "toggle-hidden");
    if (x != G_ACTION(a)) g_simple_action_set_state(G_SIMPLE_ACTION(x), g_variant_new_boolean(xp_set->show_hidden));
  }
  xp_window_all_refresh_views();
  xp_toast(d, xp_set->show_hidden ? "Hidden items are shown (dimmed)" : "Hidden items are not shown (Ctrl+H)");
}
/* a setting of the whole program: the check marks in the other windows follow */
static void sync_toggle(GSimpleAction *a, gboolean v) {
  for (GList *l = windows; l; l = l->next) {
    GAction *x = g_action_map_lookup_action(G_ACTION_MAP(((XpWindow *)l->data)->win), g_action_get_name(G_ACTION(a)));
    if (x) g_simple_action_set_state(G_SIMPLE_ACTION(x), g_variant_new_boolean(v));
  }
}
static void act_toggle_ext(GSimpleAction *a, GVariant *p, gpointer d) {
  xp_set->show_ext = !xp_set->show_ext; sync_toggle(a, xp_set->show_ext); xp_settings_save(); xp_window_all_refresh_views();
}
static void act_toggle_compact(GSimpleAction *a, GVariant *p, gpointer d) {
  xp_set->compact = !xp_set->compact; sync_toggle(a, xp_set->compact); xp_settings_save(); xp_theme_apply();
}
/* View > Size: Normal, Smaller, Smallest, for every window at once */
void xp_ui_size_set(int k) {
  k = CLAMP(k, 0, 2);
  xp_set->ui_size = k;
  xp_settings_save();
  xp_theme_apply();
  for (GList *l = xp_windows(); l; l = l->next) {
    XpWindow *ow = l->data;
    GAction *a = g_action_map_lookup_action(G_ACTION_MAP(ow->win), "ui-size");
    if (a) g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_int32(k));
  }
}
static void act_ui_size(GSimpleAction *a, GVariant *p, gpointer d) { xp_ui_size_set(g_variant_get_int32(p)); }
static void act_toggle_preview(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  toggle_state(a);
  xp_set->preview_pane = !xp_set->preview_pane; xp_settings_save();
  gtk_widget_set_visible(w->preview, xp_set->preview_pane);
  if (xp_set->preview_pane) {
    int wd = gtk_widget_get_width(w->paned_prev);
    if (wd > 0) gtk_paned_set_position(GTK_PANED(w->paned_prev), MAX(300, wd - xp_set->preview_w));
  }
  xp_window_update_preview(w);
}
static gboolean *col_field(const char *n) {
  if (!strcmp(n, "col-perms")) return &xp_set->show_perms_col;
  if (!strcmp(n, "col-owner")) return &xp_set->show_owner_col;
  if (!strcmp(n, "col-created")) return &xp_set->show_created_col;
  if (!strcmp(n, "col-date")) return &xp_set->show_date_col;
  if (!strcmp(n, "col-type")) return &xp_set->show_type_col;
  if (!strcmp(n, "col-size")) return &xp_set->show_size_col;
  return NULL;
}
static void act_col(GSimpleAction *a, GVariant *p, gpointer d) {
  const char *n = g_action_get_name(G_ACTION(a));
  gboolean *f = col_field(n);
  if (!f) return;
  *f = !*f;
  /* every window shows the same columns, so every menu shows the same checks */
  for (GList *l = windows; l; l = l->next) {
    GAction *x = g_action_map_lookup_action(G_ACTION_MAP(((XpWindow *)l->data)->win), n);
    if (x) g_simple_action_set_state(G_SIMPLE_ACTION(x), g_variant_new_boolean(*f));
  }
  xp_settings_save();
  xp_window_all_refresh_views();
}
static void act_tree_expand_all(GSimpleAction *a, GVariant *p, gpointer d) {
  XpTab *t = W(d)->cur;
  if (!t) return;
  if (!xp_set->tree) {
    xp_set->tree = TRUE;
    xp_settings_save();
    for (GList *l = windows; l; l = l->next) {
      GAction *x = g_action_map_lookup_action(G_ACTION_MAP(((XpWindow *)l->data)->win), "tree");
      if (x) g_simple_action_set_state(G_SIMPLE_ACTION(x), g_variant_new_boolean(TRUE));
    }
    xp_window_all_refresh_views();
  }
  if (!xp_tab_expand_all(t)) xp_toast(W(d), "Folders can't be opened in place here");
}
static void act_tree_collapse_all(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->cur) xp_tab_collapse_all(W(d)->cur); }
static void act_tree_expand_sel(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->cur) xp_tab_expand_selection(W(d)->cur); }
static void act_tree_toggle(GSimpleAction *a, GVariant *p, gpointer d) {
  const char *n = g_action_get_name(G_ACTION(a));
  gboolean v;
  if (!strcmp(n, "tree")) v = xp_set->tree = !xp_set->tree;
  else { xp_set->tree_style = !xp_set->tree_style; v = xp_set->tree_style; }
  for (GList *l = windows; l; l = l->next) {
    GAction *x = g_action_map_lookup_action(G_ACTION_MAP(((XpWindow *)l->data)->win), n);
    if (x) g_simple_action_set_state(G_SIMPLE_ACTION(x), g_variant_new_boolean(v));
  }
  xp_settings_save();
  xp_window_all_refresh_views();
  GPtrArray *all = xp_all_tabs();
  for (guint i = 0; i < all->len; i++) gtk_widget_queue_draw(((XpTab *)all->pdata[i])->colview);
  g_ptr_array_free(all, TRUE);
}
static void act_test_header_menu(GSimpleAction *a, GVariant *p, gpointer d) {
  if (W(d)->cur) xp_tab_header_menu(W(d)->cur, 360, 14);
}
static void act_cols_reset(GSimpleAction *a, GVariant *p, gpointer d) {
  xp_cols_reset(FALSE);
  GPtrArray *all = xp_all_tabs();
  for (guint i = 0; i < all->len; i++) xp_tab_reset_columns(all->pdata[i]);
  g_ptr_array_free(all, TRUE);
}
static void act_cols_manage(GSimpleAction *a, GVariant *p, gpointer d) { xp_cols_manage_dialog(W(d)); }
static void act_col_add_blank(GSimpleAction *a, GVariant *p, gpointer d) { xp_cols_add_blank(W(d), "", 120); }
static void act_col_toggle_extra(GSimpleAction *a, GVariant *p, gpointer d) { xp_cols_toggle_extra(g_variant_get_string(p, NULL)); }
static void act_test_cols(GSimpleAction *a, GVariant *p, gpointer d) {
  gboolean ok = xp_cols_test(g_variant_get_string(p, NULL));
  printf("XPCOLS %s\n", ok ? "ok" : "fail"); fflush(stdout);
}
static void act_view_mode(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  g_simple_action_set_state(a, p);
  if (w->cur) xp_tab_set_mode(w->cur, g_variant_get_int32(p));
}
static void act_sort_by(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  g_simple_action_set_state(a, p);
  const char *s = g_variant_get_string(p, NULL);
  XpColumn c = !strcmp(s, "date") ? XP_COL_DATE : !strcmp(s, "type") ? XP_COL_TYPE : !strcmp(s, "size") ? XP_COL_SIZE :
               !strcmp(s, "location") ? XP_COL_LOCATION : !strcmp(s, "deleted") ? XP_COL_DELETED : XP_COL_NAME;
  if (w->cur) xp_tab_set_sort(w->cur, c, w->cur->sort_desc);
}
static void act_sort_desc(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  g_simple_action_set_state(a, p);
  if (w->cur) xp_tab_set_sort(w->cur, w->cur->sort_col, g_variant_get_boolean(p));
}
static void act_folders_first(GSimpleAction *a, GVariant *p, gpointer d) {
  toggle_state(a); xp_set->folders_first = !xp_set->folders_first; xp_settings_save();
  GPtrArray *all = xp_all_tabs();
  for (guint i = 0; i < all->len; i++) xp_tab_resort(all->pdata[i]);
  g_ptr_array_free(all, TRUE);
}
static void act_zoom_in(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->cur) xp_tab_zoom(W(d)->cur, 1); }
static void act_zoom_out(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->cur) xp_tab_zoom(W(d)->cur, -1); }
static void act_fullscreen(GSimpleAction *a, GVariant *p, gpointer d) {
  GtkWindow *win = GTK_WINDOW(W(d)->win);
  if (gtk_window_is_fullscreen(win)) gtk_window_unfullscreen(win); else gtk_window_fullscreen(win);
}
static void act_cut(GSimpleAction *a, GVariant *p, gpointer d) { GList *f = sel_files(d); if (f) xp_clip_set(d, f, TRUE); g_list_free_full(f, g_object_unref); }
static void act_copy(GSimpleAction *a, GVariant *p, gpointer d) { GList *f = sel_files(d); if (f) xp_clip_set(d, f, FALSE); g_list_free_full(f, g_object_unref); }
static void act_paste(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  GFile *dir = w->cur ? xp_tab_dir(w->cur) : NULL;
  if (!dir) { xp_toast(w, "Open a folder to paste into."); return; }
  xp_clip_paste(w, dir);
  g_object_unref(dir);
}
static void act_rename(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  if (!w->cur) return;
  GList *f = w->cur->is_trash ? NULL : sel_files(w);
  if (g_list_length(f) > 1) xp_bulk_rename(w, f);
  else xp_tab_start_rename(w->cur);
  g_list_free_full(f, g_object_unref);
}
static void act_bulk_rename(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  GList *f = w->cur && !w->cur->is_trash ? sel_files(w) : NULL;
  if (f) xp_bulk_rename(w, f);
  g_list_free_full(f, g_object_unref);
}
static void act_quick_look(GSimpleAction *a, GVariant *p, gpointer d) { xp_quicklook_toggle(d); }
static void act_open_with_other(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  GList *f = sel_files(w);
  if (f) xp_openwith_dialog(w, f);
  g_list_free_full(f, g_object_unref);
}
static void act_dual_pane(GSimpleAction *a, GVariant *p, gpointer d) { xp_window_dual_toggle(d); }
static XpTab *other_pane(XpWindow *w) {
  if (!w->pane2) return NULL;
  return w->cur == w->pane2 ? stack_tab(w) : w->pane2;
}
static void pane_transfer(XpWindow *w, gboolean move) {
  XpTab *o = other_pane(w);
  GFile *dest = o && !o->is_search && !o->is_trash ? xp_tab_dir(o) : NULL;
  GList *f = sel_files(w);
  if (!dest) xp_toast(w, "Open a folder in the other pane first.");
  else if (!f) xp_toast(w, move ? "Select what to move to the other pane." : "Select what to copy to the other pane.");
  else xp_ops_copy(w, f, dest, move);
  g_list_free_full(f, g_object_unref);
  if (dest) g_object_unref(dest);
}
static void act_refresh(GSimpleAction *a, GVariant *p, gpointer d);
static void act_pane_copy(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  if (w->pane2) pane_transfer(w, FALSE);
  else act_refresh(a, p, d);   /* F5 still refreshes with one pane, like Windows */
}
static void act_pane_move(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->pane2) pane_transfer(d, TRUE); }
static void act_find_dupes(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  GList *f = sel_files(w);
  GFile *dir = NULL;
  if (f && g_list_length(f) == 1 && g_file_query_file_type(f->data, 0, NULL) == G_FILE_TYPE_DIRECTORY) dir = g_object_ref(f->data);
  else if (w->cur) dir = xp_tab_dir(w->cur);
  if (dir) { xp_dupes_show(w, dir); g_object_unref(dir); }
  g_list_free_full(f, g_object_unref);
}
static void act_image(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  GList *f = sel_files(w);
  if (f) xp_img_run(w, f, g_variant_get_string(p, NULL));
  g_list_free_full(f, g_object_unref);
}
static void act_wallpaper(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  GList *f = sel_files(w);
  if (f) xp_wall_set(w, f->data, g_variant_get_int32(p));
  g_list_free_full(f, g_object_unref);
}
static void act_locksmith(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  GList *f = sel_files(w);
  if (!f && w->cur) { GFile *dir = xp_tab_dir(w->cur); if (dir) f = g_list_append(NULL, dir); }
  if (f) xp_locksmith_show(w, f);
  g_list_free_full(f, g_object_unref);
}
static void act_delete(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  GList *f = sel_files(w);
  if (f) {
    if (w->cur && w->cur->is_trash) xp_ops_delete(w, f, TRUE);
    else xp_ops_trash(w, f);
  }
  g_list_free_full(f, g_object_unref);
}
static void act_delete_perm(GSimpleAction *a, GVariant *p, gpointer d) {
  GList *f = sel_files(d); if (f) xp_ops_delete(d, f, TRUE); g_list_free_full(f, g_object_unref);
}
static void act_select_all(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->cur) xp_tab_select_all(W(d)->cur); }
static void act_select_none(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->cur) xp_tab_select_none(W(d)->cur); }
static void act_invert(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->cur) xp_tab_invert_selection(W(d)->cur); }
static void act_undo(GSimpleAction *a, GVariant *p, gpointer d) { xp_ops_undo(d); }
static void act_redo(GSimpleAction *a, GVariant *p, gpointer d) { xp_ops_redo(d); }
static void act_new_folder(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->cur) xp_ops_new_folder(W(d)->cur); }
static void act_new_text(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->cur) xp_ops_new_file(W(d)->cur, "New Text Document.txt", ""); }
static void act_new_file(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->cur) xp_ops_new_file(W(d)->cur, "New File", ""); }
static void act_new_template(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  GFile *src = g_file_new_for_path(g_variant_get_string(p, NULL));
  char *data = NULL; gsize len = 0;
  g_file_load_contents(src, NULL, &data, &len, NULL, NULL);
  char *bn = g_file_get_basename(src);
  if (w->cur) xp_ops_new_file_bytes(w->cur, bn, data ? data : "", len);
  g_free(bn); g_free(data); g_object_unref(src);
}
static void act_copy_path(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  GList *f = sel_files(w);
  if (!f && w->cur) { GFile *x = xp_tab_dir(w->cur); if (x) f = g_list_append(NULL, x); }
  GString *s = g_string_new(NULL);
  for (GList *l = f; l; l = l->next) {
    char *pp = xp_file_display_path(l->data);
    if (s->len) g_string_append_c(s, '\n');
    /* quoted like Windows "Copy as path" only when needed */
    if (strchr(pp, ' ')) g_string_append_printf(s, "\"%s\"", pp); else g_string_append(s, pp);
    g_free(pp);
  }
  gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(w->win)), s->str);
  xp_toast(w, "Copied path: %s", s->str);
  g_string_free(s, TRUE);
  g_list_free_full(f, g_object_unref);
}
static void act_open(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->cur) xp_tab_open_selection(W(d)->cur, 0); }
static void act_open_new_tab(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->cur) xp_tab_open_selection(W(d)->cur, 1); }
static void act_open_new_window(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->cur) xp_tab_open_selection(W(d)->cur, 2); }
static void act_open_with_app(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  GDesktopAppInfo *ai = g_desktop_app_info_new(g_variant_get_string(p, NULL));
  if (!ai) return;
  GList *f = sel_files(w);
  GAppLaunchContext *ctx = xp_launch_context(GTK_WIDGET(w->win));
  GError *e = NULL;
  if (!g_app_info_launch(G_APP_INFO(ai), f, ctx, &e)) { xp_toast(w, "%s", e->message); g_error_free(e); }
  for (GList *l = f; l; l = l->next) {
    char *u = g_file_get_uri(l->data);
    if (xp_set->track_recent) gtk_recent_manager_add_item(gtk_recent_manager_get_default(), u);
    g_free(u);
  }
  g_object_unref(ctx); g_object_unref(ai);
  g_list_free_full(f, g_object_unref);
}
static void act_link(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d; GList *f = sel_files(w); GFile *dir = w->cur ? xp_tab_dir(w->cur) : NULL;
  if (f && dir) xp_ops_link(w, f, dir);
  g_list_free_full(f, g_object_unref); if (dir) g_object_unref(dir);
}
static void act_compress_to(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d; GList *f = sel_files(w); GFile *dir = w->cur ? xp_tab_dir(w->cur) : NULL;
  const char *fmt = p ? g_variant_get_string(p, NULL) : "zip";
  if (f && dir) {
    if (!strcmp(fmt, "dialog")) xp_archive_compress_dialog(w, f, dir);
    else xp_archive_compress(w, f, dir, *fmt ? fmt : NULL);
  }
  g_list_free_full(f, g_object_unref); if (dir) g_object_unref(dir);
}
static void act_compress(GSimpleAction *a, GVariant *p, gpointer d) { act_compress_to(a, NULL, d); }
static void act_compress_dialog(GSimpleAction *a, GVariant *p, gpointer d) {
  GVariant *v = g_variant_ref_sink(g_variant_new_string("dialog")); act_compress_to(a, v, d); g_variant_unref(v);
}
static void extract_sel(XpWindow *w, XpExMode mode) {
  GList *infos = w->cur ? xp_tab_selected_infos(w->cur) : NULL, *arcs = NULL;
  for (GList *l = infos; l; l = l->next)
    if (xp_archive_is_archive(l->data) && xp_info_file(l->data)) arcs = g_list_append(arcs, g_object_ref(xp_info_file(l->data)));
  GFile *dir = w->cur ? xp_tab_dir(w->cur) : NULL;
  if (!arcs) xp_toast(w, "Select a ZIP, 7z, RAR or TAR file to extract.");
  else if (dir) xp_archive_extract(w, arcs, dir, mode);
  g_list_free_full(arcs, g_object_unref); g_list_free_full(infos, g_object_unref);
  if (dir) g_object_unref(dir);
}
static void act_extract(GSimpleAction *a, GVariant *p, gpointer d) { extract_sel(d, XP_EX_FOLDER); }
/* "Extract all" on the bar shown inside an archive */
static void act_extract_shown(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  GFile *lf = w->cur ? xp_loc_file(w->cur->loc) : NULL;
  GFile *arc = lf ? xp_archive_view_source(lf, NULL) : NULL;
  if (arc) {
    GFile *par = g_file_get_parent(arc);
    GList *l = g_list_append(NULL, arc);
    if (par) xp_archive_extract(w, l, par, XP_EX_CHOOSE);
    g_list_free(l);
    if (par) g_object_unref(par);
    g_object_unref(arc);
  }
  if (lf) g_object_unref(lf);
}
static void act_extract_here(GSimpleAction *a, GVariant *p, gpointer d) { extract_sel(d, XP_EX_HERE); }
static void act_extract_all(GSimpleAction *a, GVariant *p, gpointer d) { extract_sel(d, XP_EX_CHOOSE); }
static void act_test_dialog(GSimpleAction *a, GVariant *p, gpointer d) {
  gboolean ok = xp_dialog_test(g_variant_get_string(p, NULL));
  printf("XPDIALOG %s\n", ok ? "ok" : "fail"); fflush(stdout);
}
static void act_get_rar(GSimpleAction *a, GVariant *p, gpointer d) { xp_archive_get_rar(d, NULL, NULL, NULL); }
static void act_empty_trash(GSimpleAction *a, GVariant *p, gpointer d) { xp_ops_empty_trash(d); }
static void act_restore(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  if (!w->cur || !w->cur->is_trash) return;
  GList *l = xp_tab_selected_infos(w->cur);
  if (l) xp_ops_restore(w, l);
  g_list_free_full(l, g_object_unref);
}
static void act_restore_all(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  if (!w->cur || !w->cur->is_trash) return;
  xp_tab_select_all(w->cur);
  act_restore(a, p, d);
}
static void act_options(GSimpleAction *a, GVariant *p, gpointer d) { xp_prefs_show(d); }
static void act_shortcuts(GSimpleAction *a, GVariant *p, gpointer d) { xp_shortcuts_show(d); }
static void act_about(GSimpleAction *a, GVariant *p, gpointer d) {
  const char *authors[] = {"Kxinha", NULL};
  gtk_show_about_dialog(GTK_WINDOW(W(d)->win), "program-name", "Xplora", "version", XP_VERSION,
                        "comments", "A light, Windows style file explorer for Linux, written in C with GTK4.",
                        "logo-icon-name", XP_APP_ID, "authors", authors, "license-type", GTK_LICENSE_GPL_3_0,
                        "website", "https://github.com/Kxinha/Xplora",
                        "copyright", "Icons and code GPL-3.0-or-later. Selawik font by Microsoft, SIL OFL 1.1.", NULL);
}
static void act_quit(GSimpleAction *a, GVariant *p, gpointer d) {
  g_autoptr(GList) all = g_list_copy(windows);
  for (GList *l = all; l; l = l->next) gtk_window_close(GTK_WINDOW(((XpWindow *)l->data)->win));
}
static void act_stop_search(GSimpleAction *a, GVariant *p, gpointer d) { if (W(d)->cur) xp_search_stop(W(d)->cur); }
static void act_context_menu(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  if (w->cur) xp_tab_context_menu(w->cur, NULL, -1, -1, TRUE);
}
/* test hook: prints state as one line of JSON-ish text on stdout */
static void act_dump(GSimpleAction *a, GVariant *p, gpointer d) {
  XpWindow *w = d;
  XpTab *t = w->cur;
  GList *sel = t ? xp_tab_selected_infos(t) : NULL;
  GString *s = g_string_new(NULL);
  g_string_append_printf(s, "XPDUMP tabs=%u cur=%s mode=%d items=%u sel=", w->tabs->len, t ? t->loc : "-",
                         t ? (int)t->mode : 0, t ? xp_tab_n_items(t) : 0);
  for (GList *l = sel; l; l = l->next) g_string_append_printf(s, "%s|", g_file_info_get_name(l->data));
  g_string_append_printf(s, " page=%s", t ? gtk_stack_get_visible_child_name(GTK_STACK(t->stack)) : "-");
  g_string_append_printf(s, " update_bar=%d dialog=%s", xp_update_bar_shown(), xp_dialog_test_title());
  g_string_append_printf(s, " dual=%d pane=%d pane2=%s ql=%s qlkind=%s", w->pane2 != NULL, w->pane2 && t == w->pane2,
                         w->pane2 && w->pane2->loc ? w->pane2->loc : "-", xp_quicklook_title(), xp_quicklook_kind());
  {
    char *ms = xp_quicklook_media_state();
    g_string_append_printf(s, " qlmedia=%s qlfs=%d", ms, xp_quicklook_fullscreen());
    g_free(ms);
  }
  xp_vols_dump(s);
  xp_net_dump(s);
  if (t) g_string_append_printf(s, " netbusy=%d nettried=%d", t->net_busy, t->net_tried != NULL);
  if (t && gtk_widget_get_visible(t->empty_box)) {
    char *e = g_strdup(gtk_label_get_text(GTK_LABEL(t->empty_label))); g_strdelimit(e, " ", '_');
    g_string_append_printf(s, " empty=%s", e); g_free(e);
  } else g_string_append(s, " empty=-");
  {
    /* sidebar rows of drives that are not mounted */
    int nun = 0;
    for (int i = 0;; i++) {
      GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(w->side_list), i);
      if (!r) break;
      const char *k = g_object_get_data(G_OBJECT(r), "kind");
      if (k && !strcmp(k, "unmounted")) nun++;
    }
    g_string_append_printf(s, " sideunmounted=%d", nun);
  }
  if (t) {
    /* preview pane: what it shows for, and what kind of preview */
    GList *ps = xp_tab_preview_infos(t);
    g_string_append(s, " pvfiles=");
    for (GList *l = ps; l; l = l->next) g_string_append_printf(s, "%s|", g_file_info_get_name(l->data));
    g_list_free_full(ps, g_object_unref);
    const char *pk = "none";
    GPtrArray *st = g_ptr_array_new();
    if (gtk_widget_get_visible(w->preview)) g_ptr_array_add(st, w->preview_inner);
    while (st->len) {
      GtkWidget *x = g_ptr_array_steal_index(st, st->len - 1);
      if (GTK_IS_VIDEO(x)) { pk = "media"; continue; }   /* a video holds a picture of its own */
      if (GTK_IS_PICTURE(x)) pk = gtk_picture_get_paintable(GTK_PICTURE(x)) ? "image" : "image-wait";
      else if (GTK_IS_TEXT_VIEW(x)) pk = "text";
      for (GtkWidget *c = gtk_widget_get_first_child(x); c; c = gtk_widget_get_next_sibling(c)) g_ptr_array_add(st, c);
    }
    g_ptr_array_free(st, TRUE);
    g_string_append_printf(s, " prevkind=%s prevvol=%.2f", pk, xp_media_preview_volume(w->preview_inner));
    /* Details: icon size, rows showing a thumbnail, visible columns */
    guint nth = 0, nrows = 0;
    GHashTableIter it; gpointer bw;
    g_hash_table_iter_init(&it, t->bound);
    while (g_hash_table_iter_next(&it, &bw, NULL)) {
      if (!g_object_get_data(G_OBJECT(bw), "xp-hit")) continue;
      GtkWidget *img = g_object_get_data(G_OBJECT(bw), "xp-img");
      nrows++;
      if (gtk_image_get_storage_type(GTK_IMAGE(img)) == GTK_IMAGE_PAINTABLE) nth++;
    }
    g_string_append_printf(s, " dicon=%d drows=%u dthumbs=%u cols=", xp_set->details_icon, nrows, nth);
    GListModel *cl = gtk_column_view_get_columns(GTK_COLUMN_VIEW(t->colview));
    for (guint i = 0; i < g_list_model_get_n_items(cl); i++) {
      GtkColumnViewColumn *c = g_list_model_get_item(cl, i);
      if (gtk_column_view_column_get_visible(c)) {
        const char *rt = gtk_column_view_column_get_title(c);
        char *ti = g_strstrip(g_strdup(rt ? rt : ""));
        g_strdelimit(ti, " ", '_');
        g_string_append_printf(s, "%s|", *ti ? ti : "(blank)");
        g_free(ti);
      }
      g_object_unref(c);
    }
    xp_cols_dump(t, s);
    g_string_append_printf(s, " sized=%d", t->cols_sized);
    int te = 0, td = 0;
    xp_tab_tree_state(t, &te, &td);
    g_string_append_printf(s, " tree=%d treeopen=%d treedepth=%d treeall=%d treestyle=%d meta=%s", t->tree_on, te, td, t->exp_all,
                           xp_set->tree_style, xp_meta_test_state());
  }
  {
    /* which font and icons really got used (checked by the tests) */
    PangoContext *pc = gtk_widget_get_pango_context(GTK_WIDGET(w->win));
    PangoFont *f = pango_context_load_font(pc, pango_context_get_font_description(pc));
    PangoFontDescription *fd = f ? pango_font_describe(f) : NULL;
    char *theme = NULL;
    g_object_get(gtk_settings_get_default(), "gtk-icon-theme-name", &theme, NULL);
    GtkIconPaintable *ip = gtk_icon_theme_lookup_icon(gtk_icon_theme_get_for_display(gdk_display_get_default()),
                                                      "folder", NULL, 32, 1, GTK_TEXT_DIR_LTR, 0);
    GFile *ifile = ip ? gtk_icon_paintable_get_file(ip) : NULL;
    char *ipath = ifile ? g_file_get_path(ifile) : NULL;
    GSList *fm = gdk_pixbuf_get_formats();
    gboolean svg = FALSE;
    for (GSList *l = fm; l; l = l->next) if (!g_strcmp0(gdk_pixbuf_format_get_name(l->data), "svg")) svg = TRUE;
    g_slist_free(fm);
    g_string_append_printf(s, " svg=%d", svg);
    g_string_append_printf(s, " gdk=%s font=%s icons=%s folder=%s", G_OBJECT_TYPE_NAME(gdk_display_get_default()), fd ? pango_font_description_get_family(fd) : "-",
                           theme ? theme : "-", ipath ? ipath : "-");
    g_free(ipath); if (ifile) g_object_unref(ifile); if (ip) g_object_unref(ip);
    g_free(theme); if (fd) pango_font_description_free(fd); if (f) g_object_unref(f);
  }
  char *pf = xp_props_test_free();   /* before props=, whose readers take the rest of the line */
  if (pf) {
    for (char *c = pf; *c; c++) if (*c == ' ' || *c == '\n') *c = '_';
    g_string_append_printf(s, " pfree=%s", pf);
    g_free(pf);
  }
  char *pt = xp_props_test_text();
  if (pt) {
    for (char *c = pt; *c; c++) if (*c == ' ' || *c == '\n') *c = '_';
    g_string_append_printf(s, " props=%s", pt);
    g_free(pt);
  }
  g_string_append_c(s, '\n');
  if (t && p && g_variant_get_boolean(p)) {
    for (guint i = 0; i < xp_tab_n_items(t); i++) {
      GFileInfo *inf = g_list_model_get_item(G_LIST_MODEL(t->sel), i);
      g_string_append_printf(s, "  ITEM %s\n", g_file_info_get_name(inf));
      g_object_unref(inf);
    }
  }
  fputs(s->str, stdout); fflush(stdout);
  g_string_free(s, TRUE);
  g_list_free_full(sel, g_object_unref);
}
static void act_select_name(GSimpleAction *a, GVariant *p, gpointer d) {
  XpTab *t = W(d)->cur;
  if (!t) return;
  const char *names = g_variant_get_string(p, NULL);
  xp_tab_select_names(t, names);
  /* folder still loading: select the first name when it shows up */
  GList *sel = xp_tab_selected_files(t);
  if (!sel) {
    char **v = g_strsplit(names, "|", 2);
    g_free(t->select_name);
    t->select_name = g_strdup(v[0]);
    g_strfreev(v);
  }
  g_list_free_full(sel, g_object_unref);
}

static const GActionEntry win_actions[] = {
  {"new-tab", act_new_tab}, {"close-tab", act_close_tab}, {"next-tab", act_next_tab}, {"prev-tab", act_prev_tab},
  {"goto-tab", act_goto_tab, "i"}, {"reopen-tab", act_reopen_tab}, {"new-window", act_new_window},
  {"back", act_back}, {"forward", act_forward}, {"up", act_up}, {"home", act_home}, {"refresh", act_refresh},
  {"focus-address", act_focus_address}, {"focus-search", act_focus_search}, {"search-options", act_search_options},
  {"go", act_go, "s"}, {"go-new-tab", act_go_new_tab, "s"}, {"go-new-window", act_go_new_window, "s"},
  {"pin", act_pin, "s"}, {"pin-selection", act_pin_sel}, {"set-start", act_set_start, "s"}, {"unpin", act_unpin, "s"},
  {"terminal-at", act_terminal_at, "s"}, {"open-terminal", act_open_terminal},
  {"du-at", act_du_at, "s"}, {"disk-usage", act_disk_usage}, {"test-du", act_test_du, "s"}, {"test-props-ask", act_test_props_ask},
  {"properties", act_properties}, {"properties-at", act_properties_at, "s"},
  {"metadata-edit", act_metadata_edit}, {"metadata-remove", act_metadata_remove}, {"test-meta", act_test_meta, "s"},
  {"unmount", act_unmount, "s"}, {"mount-vol", act_mount_vol, "s"}, {"boot-mount", act_boot_mount, "s"}, {"unmount-vol", act_unmount_vol, "s"},
  {"toggle-hidden", act_toggle_hidden, NULL, "false"}, {"toggle-ext", act_toggle_ext, NULL, "true"},
  {"toggle-compact", act_toggle_compact, NULL, "false"}, {"toggle-preview", act_toggle_preview, NULL, "false"},
  {"col-perms", act_col, NULL, "false"}, {"col-owner", act_col, NULL, "false"}, {"col-created", act_col, NULL, "false"},
  {"col-date", act_col, NULL, "true"}, {"col-type", act_col, NULL, "true"}, {"col-size", act_col, NULL, "true"},
  {"cols-reset", act_cols_reset}, {"cols-manage", act_cols_manage}, {"col-add-blank", act_col_add_blank},
  {"col-toggle-extra", act_col_toggle_extra, "s"}, {"test-cols", act_test_cols, "s"}, {"test-header-menu", act_test_header_menu},
  {"tree-expand-all", act_tree_expand_all}, {"tree-collapse-all", act_tree_collapse_all}, {"tree-expand-selection", act_tree_expand_sel},
  {"tree", act_tree_toggle, NULL, "true"}, {"tree-classic", act_tree_toggle, NULL, "false"},
  {"ui-size", act_ui_size, "i", "0"}, {"view-mode", act_view_mode, "i", "6"}, {"sort-by", act_sort_by, "s", "'name'"}, {"sort-desc", act_sort_desc, "b", "false"},
  {"folders-first", act_folders_first, NULL, "true"},
  {"zoom-in", act_zoom_in}, {"zoom-out", act_zoom_out}, {"fullscreen", act_fullscreen},
  {"cut", act_cut}, {"copy", act_copy}, {"paste", act_paste}, {"rename", act_rename},
  {"delete", act_delete}, {"delete-permanent", act_delete_perm},
  {"select-all", act_select_all}, {"select-none", act_select_none}, {"invert-selection", act_invert},
  {"undo", act_undo}, {"redo", act_redo},
  {"new-folder", act_new_folder}, {"new-text", act_new_text}, {"new-file", act_new_file}, {"new-template", act_new_template, "s"},
  {"copy-path", act_copy_path}, {"open", act_open}, {"open-new-tab", act_open_new_tab}, {"open-new-window", act_open_new_window},
  {"open-with-app", act_open_with_app, "s"}, {"create-link", act_link}, {"compress", act_compress}, {"extract", act_extract},
  {"compress-to", act_compress_to, "s"}, {"compress-dialog", act_compress_dialog}, {"extract-here", act_extract_here},
  {"extract-all", act_extract_all}, {"extract-shown", act_extract_shown}, {"get-rar", act_get_rar}, {"test-dialog", act_test_dialog, "s"},
  {"empty-trash", act_empty_trash}, {"restore", act_restore}, {"restore-all", act_restore_all},
  {"options", act_options}, {"shortcuts", act_shortcuts}, {"about", act_about}, {"quit", act_quit},
  {"stop-search", act_stop_search}, {"context-menu", act_context_menu},
  {"net-disconnect", act_net_disconnect, "s"}, {"net-keep", act_net_keep, "s"}, {"net-forget", act_net_forget, "s"},
  {"net-copy", act_net_copy, "s"}, {"connect", act_connect, "s"},
  {"test-dump", act_dump, "b"}, {"test-select", act_select_name, "s"},
  {"bulk-rename", act_bulk_rename}, {"quick-look", act_quick_look}, {"open-with-other", act_open_with_other},
  {"dual-pane", act_dual_pane}, {"pane-copy", act_pane_copy}, {"pane-move", act_pane_move},
  {"find-dupes", act_find_dupes}, {"image", act_image, "s"}, {"wallpaper", act_wallpaper, "i"}, {"locksmith", act_locksmith},
};


/* ------------------------------------------------------------- build UI */
static GtkWidget *icon_button(const char *icon, const char *tip, const char *action) {
  GtkWidget *b = gtk_button_new_from_icon_name(icon);
  gtk_widget_set_tooltip_text(b, tip);
  if (action) gtk_actionable_set_action_name(GTK_ACTIONABLE(b), action);
  gtk_widget_set_focus_on_click(b, FALSE);
  return b;
}

static GtkWidget *label_menu_button(const char *icon, const char *label, GMenuModel *menu, const char *tip) {
  GtkWidget *mb = gtk_menu_button_new();
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_append(GTK_BOX(box), gtk_image_new_from_icon_name(icon));
  if (label) gtk_box_append(GTK_BOX(box), gtk_label_new(label));
  gtk_menu_button_set_child(GTK_MENU_BUTTON(mb), box);
  gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(mb), menu);
  gtk_widget_set_tooltip_text(mb, tip);
  gtk_menu_button_set_always_show_arrow(GTK_MENU_BUTTON(mb), FALSE);
  return mb;
}

static void menu_add(GMenu *m, const char *label, const char *action, const char *accel) {
  GMenuItem *it = g_menu_item_new(label, action);
  if (accel) g_menu_item_set_attribute(it, "accel", "s", accel);
  g_menu_append_item(m, it);
  g_object_unref(it);
}

static GMenuModel *build_new_menu(void) {
  GMenu *m = g_menu_new();
  menu_add(m, "Folder", "win.new-folder", "<Control><Shift>n");
  menu_add(m, "Text Document", "win.new-text", NULL);
  menu_add(m, "Empty File", "win.new-file", NULL);
  /* ~/Templates like Windows ShellNew */
  const char *tp = g_get_user_special_dir(G_USER_DIRECTORY_TEMPLATES);
  if (tp && strcmp(tp, g_get_home_dir())) {
    GDir *d = g_dir_open(tp, 0, NULL);
    if (d) {
      GMenu *sec = g_menu_new();
      const char *n; int c = 0;
      while ((n = g_dir_read_name(d)) && c < 30) {
        char *full = g_build_filename(tp, n, NULL);
        if (g_file_test(full, G_FILE_TEST_IS_REGULAR)) {
          GMenuItem *it = g_menu_item_new(n, NULL);
          g_menu_item_set_action_and_target_value(it, "win.new-template", g_variant_new_string(full));
          g_menu_append_item(sec, it); g_object_unref(it); c++;
        }
        g_free(full);
      }
      g_dir_close(d);
      if (c) g_menu_append_section(m, "Templates", G_MENU_MODEL(sec));
      g_object_unref(sec);
    }
  }
  return G_MENU_MODEL(m);
}

static GMenuModel *build_sort_menu(void) {
  GMenu *m = g_menu_new(), *s1 = g_menu_new(), *s2 = g_menu_new(), *s3 = g_menu_new();
  const char *labels[][2] = {{"Name", "name"}, {"Date modified", "date"}, {"Type", "type"}, {"Size", "size"},
                             {"Folder (search)", "location"}, {"Date deleted (Recycle Bin)", "deleted"}};
  for (guint i = 0; i < G_N_ELEMENTS(labels); i++) {
    GMenuItem *it = g_menu_item_new(labels[i][0], NULL);
    g_menu_item_set_action_and_target_value(it, "win.sort-by", g_variant_new_string(labels[i][1]));
    g_menu_append_item(s1, it); g_object_unref(it);
  }
  GMenuItem *it = g_menu_item_new("Ascending", NULL);
  g_menu_item_set_action_and_target_value(it, "win.sort-desc", g_variant_new_boolean(FALSE));
  g_menu_append_item(s2, it); g_object_unref(it);
  it = g_menu_item_new("Descending", NULL);
  g_menu_item_set_action_and_target_value(it, "win.sort-desc", g_variant_new_boolean(TRUE));
  g_menu_append_item(s2, it); g_object_unref(it);
  menu_add(s3, "Folders first", "win.folders-first", NULL);
  g_menu_append_section(m, NULL, G_MENU_MODEL(s1));
  g_menu_append_section(m, NULL, G_MENU_MODEL(s2));
  g_menu_append_section(m, NULL, G_MENU_MODEL(s3));
  g_object_unref(s1); g_object_unref(s2); g_object_unref(s3);
  return G_MENU_MODEL(m);
}

static GMenuModel *build_view_menu(void) {
  GMenu *m = g_menu_new(), *s1 = g_menu_new(), *s2 = g_menu_new(), *show = g_menu_new(), *cols = g_menu_new();
  const char *names[] = {"Extra large icons", "Large icons", "Medium icons", "Small icons", "List", "Details", "Tiles", "Content"};
  for (int i = 0; i < 8; i++) {
    GMenuItem *it = g_menu_item_new(names[i], NULL);
    g_menu_item_set_action_and_target_value(it, "win.view-mode", g_variant_new_int32(i + 1));
    char *acc = g_strdup_printf("<Control><Shift>%d", i + 1);
    g_menu_item_set_attribute(it, "accel", "s", acc);
    g_free(acc);
    g_menu_append_item(s1, it); g_object_unref(it);
  }
  {
    GMenu *sz = g_menu_new();
    const char *sn[] = {"Normal", "Smaller", "Smallest"};
    for (int i = 0; i < 3; i++) {
      GMenuItem *it = g_menu_item_new(sn[i], NULL);
      g_menu_item_set_action_and_target_value(it, "win.ui-size", g_variant_new_int32(i));
      g_menu_append_item(sz, it); g_object_unref(it);
    }
    g_menu_append_submenu(s2, "Size of text and bars", G_MENU_MODEL(sz));
    g_object_unref(sz);
  }
  menu_add(s2, "Compact view", "win.toggle-compact", NULL);
  menu_add(show, "Details / preview pane", "win.toggle-preview", "<Alt>p");
  menu_add(show, "Hidden items", "win.toggle-hidden", "<Control>h");
  menu_add(show, "File name extensions", "win.toggle-ext", NULL);
  menu_add(cols, "Date modified column", "win.col-date", NULL);
  menu_add(cols, "Type column", "win.col-type", NULL);
  menu_add(cols, "Size column", "win.col-size", NULL);
  menu_add(cols, "Date created column", "win.col-created", NULL);
  menu_add(cols, "Permissions column", "win.col-perms", NULL);
  menu_add(cols, "Owner column", "win.col-owner", NULL);
  menu_add(cols, "Add empty column", "win.col-add-blank", NULL);
  menu_add(cols, "Manage columns…", "win.cols-manage", NULL);
  menu_add(cols, "Reset column widths", "win.cols-reset", NULL);
  GMenu *tree = g_menu_new(), *tree2 = g_menu_new();
  menu_add(tree, "Expandable folders (arrows)", "win.tree", NULL);
  menu_add(tree, "Classic look (lines and + boxes)", "win.tree-classic", NULL);
  menu_add(tree2, "Expand all folders", "win.tree-expand-all", "<Control><Shift>Right");
  menu_add(tree2, "Collapse all folders", "win.tree-collapse-all", "<Control><Shift>Left");
  menu_add(tree2, "Expand everything in the selected folders", "win.tree-expand-selection", "asterisk");
  g_menu_append_section(tree, NULL, G_MENU_MODEL(tree2));
  g_menu_append_section(m, NULL, G_MENU_MODEL(s1));
  g_menu_append_section(m, NULL, G_MENU_MODEL(s2));
  g_menu_append_submenu(m, "Show", G_MENU_MODEL(show));
  g_menu_append_submenu(m, "Columns", G_MENU_MODEL(cols));
  g_menu_append_submenu(m, "Folder tree", G_MENU_MODEL(tree));
  g_object_unref(s1); g_object_unref(s2); g_object_unref(show); g_object_unref(cols); g_object_unref(tree); g_object_unref(tree2);
  return G_MENU_MODEL(m);
}

static GMenuModel *build_more_menu(void) {
  GMenu *m = g_menu_new(), *a = g_menu_new(), *b = g_menu_new(), *c = g_menu_new(), *d = g_menu_new();
  menu_add(a, "Undo", "win.undo", "<Control>z");
  menu_add(a, "Redo", "win.redo", "<Control>y");
  menu_add(b, "Select all", "win.select-all", "<Control>a");
  menu_add(b, "Select none", "win.select-none", NULL);
  menu_add(b, "Invert selection", "win.invert-selection", NULL);
  menu_add(c, "Copy as path", "win.copy-path", "<Control><Shift>c");
  menu_add(c, "Pin to Quick access", "win.pin-selection", NULL);
  { GMenuItem *it = g_menu_item_new("Always open Xplora in this folder", NULL);
    g_menu_item_set_action_and_target_value(it, "win.set-start", g_variant_new_string(""));
    g_menu_append_item(c, it); g_object_unref(it); }
  menu_add(c, "Open in Terminal", "win.open-terminal", "<Control><Alt>t");
  menu_add(c, "Analyze disk usage", "win.disk-usage", "<Control><Shift>u");
  menu_add(c, "Compress to ZIP file", "win.compress", NULL);
  menu_add(c, "Create shortcut (link)", "win.create-link", NULL);
  menu_add(c, "Edit metadata…", "win.metadata-edit", NULL);
  menu_add(c, "Remove all metadata…", "win.metadata-remove", NULL);
  menu_add(c, "Properties", "win.properties", "<Alt>Return");
  { GMenuItem *it = g_menu_item_new("Connect to server (map network drive)...", NULL);
    g_menu_item_set_action_and_target_value(it, "win.connect", g_variant_new_string(""));
    g_menu_append_item(c, it); g_object_unref(it); }
  menu_add(d, "Options", "win.options", "<Control>comma");
  menu_add(d, "Keyboard shortcuts and aliases", "win.shortcuts", "F1");
  menu_add(d, "About Xplora", "win.about", NULL);
  g_menu_append_section(m, NULL, G_MENU_MODEL(a));
  g_menu_append_section(m, NULL, G_MENU_MODEL(b));
  g_menu_append_section(m, NULL, G_MENU_MODEL(c));
  g_menu_append_section(m, NULL, G_MENU_MODEL(d));
  g_object_unref(a); g_object_unref(b); g_object_unref(c); g_object_unref(d);
  return G_MENU_MODEL(m);
}

static void win_destroy(GtkWidget *wd, XpWindow *w) {
  windows = g_list_remove(windows, w);
  if (w->vm) { g_signal_handlers_disconnect_by_data(w->vm, w); g_clear_object(&w->vm); }
  if (w->preview_src) g_source_remove(w->preview_src);
  if (w->status_src) g_source_remove(w->status_src);
  if (w->preview_cancel) { g_cancellable_cancel(w->preview_cancel); g_object_unref(w->preview_cancel); }
  if (w->pane2) { XpTab *t = w->pane2; w->pane2 = NULL; xp_tab_free(t); }
  while (w->tabs->len) {
    XpTab *t = w->tabs->pdata[w->tabs->len - 1];
    g_ptr_array_remove_index(w->tabs, w->tabs->len - 1);
    xp_tab_free(t);
  }
  g_ptr_array_free(w->tabs, TRUE);
  g_ptr_array_free(w->closed, TRUE);
  g_free(w);
}

static gboolean win_close_request(GtkWindow *win, XpWindow *w) {
  if (g_object_get_data(G_OBJECT(win), "xp-portal-request")) return FALSE;
  /* remember geometry and the tabs of the last window closed */
  xp_set->maximized = gtk_window_is_maximized(win);
  if (!xp_set->maximized && !gtk_window_is_fullscreen(win)) {
    gtk_window_get_default_size(win, &xp_set->win_w, &xp_set->win_h);
  }
  int sw = gtk_paned_get_position(GTK_PANED(w->paned_side));
  if (sw > 0) xp_set->side_w = sw;
  g_strfreev(xp_set->session);
  GPtrArray *a = g_ptr_array_new();
  for (guint i = 0; i < w->tabs->len; i++) {
    XpTab *t = w->tabs->pdata[i];
    if (t->loc && !t->is_search) g_ptr_array_add(a, g_strdup(t->loc));
  }
  g_ptr_array_add(a, NULL);
  xp_set->session = (char **)g_ptr_array_free(a, FALSE);
  if (w->cur && w->cur->loc && !w->cur->is_search) { g_free(xp_set->last_loc); xp_set->last_loc = g_strdup(w->cur->loc); }
  xp_settings_save();
  return FALSE;
}

static void mouse_nav(GtkGestureClick *g, int n, double x, double y, XpWindow *w) {
  guint b = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g));
  if (!w->cur) return;
  if (b == 8) xp_tab_back(w->cur);
  else if (b == 9) xp_tab_forward(w->cur);
}

static void preview_pos(GObject *o, GParamSpec *p, XpWindow *w) {
  if (!gtk_widget_get_visible(w->preview)) return;
  int wd = gtk_widget_get_width(w->paned_prev);
  int pos = gtk_paned_get_position(GTK_PANED(w->paned_prev));
  if (wd > 0 && pos > 0 && wd - pos > 150) xp_set->preview_w = wd - pos;
}

static void paned_map(GtkWidget *pw, XpWindow *w) {
  int wd = gtk_widget_get_width(w->paned_prev);
  if (wd > 0) gtk_paned_set_position(GTK_PANED(w->paned_prev), MAX(300, wd - xp_set->preview_w));
}

static void maximized_changed(GtkWindow *win, GParamSpec *ps, GtkWidget *b) {
  gboolean m = gtk_window_is_maximized(win);
  gtk_button_set_icon_name(GTK_BUTTON(b), m ? "xp-win-restore-symbolic" : "xp-win-maximize-symbolic");
  gtk_widget_set_tooltip_text(b, m ? "Restore down" : "Maximize");
}

XpWindow *xp_window_build(GtkApplication *app, const char *const *locs) {
  XpWindow *w = g_new0(XpWindow, 1);
  w->tabs = g_ptr_array_new();
  w->closed = g_ptr_array_new_with_free_func(g_free);
  w->win = GTK_APPLICATION_WINDOW(gtk_application_window_new(app));
  GtkWindow *win = GTK_WINDOW(w->win);
  gtk_widget_add_css_class(GTK_WIDGET(win), "xplora");
  if (xp_set->compact) gtk_widget_add_css_class(GTK_WIDGET(win), "compact");
  gtk_window_set_default_size(win, xp_set->win_w, xp_set->win_h);
  if (xp_set->maximized) gtk_window_maximize(win);
  gtk_window_set_icon_name(win, XP_APP_ID);
  g_action_map_add_action_entries(G_ACTION_MAP(win), win_actions, G_N_ELEMENTS(win_actions), w);
#define SETB(name, val) g_simple_action_set_state(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(win), name)), g_variant_new_boolean(val))
  SETB("toggle-hidden", xp_set->show_hidden); SETB("toggle-ext", xp_set->show_ext);
  SETB("toggle-compact", xp_set->compact); SETB("toggle-preview", xp_set->preview_pane);
  SETB("col-perms", xp_set->show_perms_col); SETB("col-owner", xp_set->show_owner_col);
  SETB("col-created", xp_set->show_created_col); SETB("folders-first", xp_set->folders_first);
  SETB("tree", xp_set->tree); SETB("tree-classic", xp_set->tree_style == 1);
  SETB("col-date", xp_set->show_date_col); SETB("col-type", xp_set->show_type_col); SETB("col-size", xp_set->show_size_col);
#undef SETB
  g_simple_action_set_state(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(win), "ui-size")), g_variant_new_int32(xp_set->ui_size));

  /* title bar: tabs + window buttons */
  GtkWidget *handle = gtk_window_handle_new();
  GtkWidget *tb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class(tb, "xp-tabbar");
  w->tabstrip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
  w->tabscroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(w->tabscroll), GTK_POLICY_EXTERNAL, GTK_POLICY_NEVER);
  gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(w->tabscroll), TRUE);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(w->tabscroll), w->tabstrip);
  gtk_widget_set_valign(w->tabscroll, GTK_ALIGN_END);
  gtk_box_append(GTK_BOX(tb), w->tabscroll);
  GtkWidget *nt = icon_button("list-add-symbolic", "New tab (Ctrl+T)", "win.new-tab");
  gtk_widget_add_css_class(nt, "flat");
  gtk_widget_add_css_class(nt, "xp-newtab");
  gtk_box_append(GTK_BOX(tb), nt);
  GtkWidget *sp = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_hexpand(sp, TRUE);
  gtk_box_append(GTK_BOX(tb), sp);
  /* Windows 11 caption buttons, drawn the same on every icon theme */
  GtkWidget *wc = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class(wc, "xp-winctl");
  gtk_widget_set_valign(wc, GTK_ALIGN_START);
  const char *wcn[][4] = {{"minimize", "xp-win-minimize-symbolic", "window.minimize", "Minimize"},
                          {"maximize", "xp-win-maximize-symbolic", "window.toggle-maximized", "Maximize"},
                          {"close", "xp-win-close-symbolic", "window.close", "Close"}};
  for (int i = 0; i < 3; i++) {
    GtkWidget *b = gtk_button_new_from_icon_name(wcn[i][1]);
    gtk_widget_add_css_class(b, wcn[i][0]);
    gtk_actionable_set_action_name(GTK_ACTIONABLE(b), wcn[i][2]);
    gtk_widget_set_tooltip_text(b, wcn[i][3]);
    gtk_widget_set_focusable(b, FALSE);
    gtk_box_append(GTK_BOX(wc), b);
    if (i == 1) {
      g_object_set_data(G_OBJECT(win), "xp-maxbtn", b);
      g_signal_connect(win, "notify::maximized", G_CALLBACK(maximized_changed), b);
    }
  }
  gtk_box_append(GTK_BOX(tb), wc);
  gtk_window_handle_set_child(GTK_WINDOW_HANDLE(handle), tb);
  gtk_window_set_titlebar(win, handle);

  GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

  /* navigation bar */
  GtkWidget *nav = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
  gtk_widget_add_css_class(nav, "xp-navbar");
  w->btn_back = icon_button("go-previous-symbolic", "Back (Alt+Left)", "win.back");
  w->btn_fwd = icon_button("go-next-symbolic", "Forward (Alt+Right)", "win.forward");
  w->btn_up = icon_button("go-up-symbolic", "Up to parent folder (Alt+Up)", "win.up");
  w->btn_refresh = icon_button("view-refresh-symbolic", "Refresh (F5)", "win.refresh");
  gtk_box_append(GTK_BOX(nav), w->btn_back);
  gtk_box_append(GTK_BOX(nav), w->btn_fwd);
  gtk_box_append(GTK_BOX(nav), w->btn_up);
  gtk_box_append(GTK_BOX(nav), w->btn_refresh);
  GtkWidget *addr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class(addr, "xp-address");
  gtk_widget_set_hexpand(addr, TRUE);
  w->addr_stack = gtk_stack_new();
  gtk_widget_set_hexpand(w->addr_stack, TRUE);
  w->crumbs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  GtkWidget *crumb_scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(crumb_scroll), GTK_POLICY_EXTERNAL, GTK_POLICY_NEVER);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(crumb_scroll), w->crumbs);
  gtk_widget_set_hexpand(crumb_scroll, TRUE);
  w->addr_entry = gtk_entry_new();
  gtk_widget_set_hexpand(w->addr_entry, TRUE);
  gtk_stack_add_named(GTK_STACK(w->addr_stack), crumb_scroll, "crumbs");
  gtk_stack_add_named(GTK_STACK(w->addr_stack), w->addr_entry, "entry");
  gtk_box_append(GTK_BOX(addr), w->addr_stack);
  GtkGesture *ag = gtk_gesture_click_new();
  g_signal_connect(ag, "released", G_CALLBACK(addr_bg_click), w);
  gtk_widget_add_controller(crumb_scroll, GTK_EVENT_CONTROLLER(ag));
  g_signal_connect(w->addr_entry, "activate", G_CALLBACK(addr_activate), w);
  g_signal_connect(w->addr_entry, "changed", G_CALLBACK(addr_changed), w);
  GtkEventController *ak = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(ak, GTK_PHASE_CAPTURE);
  g_signal_connect(ak, "key-pressed", G_CALLBACK(addr_key), w);
  gtk_widget_add_controller(w->addr_entry, ak);
  GtkEventController *af = gtk_event_controller_focus_new();
  g_signal_connect(af, "leave", G_CALLBACK(addr_focus_leave), w);
  gtk_widget_add_controller(w->addr_entry, af);
  w->addr_pop = gtk_popover_new();
  gtk_popover_set_autohide(GTK_POPOVER(w->addr_pop), FALSE);
  gtk_popover_set_has_arrow(GTK_POPOVER(w->addr_pop), FALSE);
  gtk_popover_set_position(GTK_POPOVER(w->addr_pop), GTK_POS_BOTTOM);
  w->addr_list = gtk_list_box_new();
  g_signal_connect(w->addr_list, "row-activated", G_CALLBACK(addr_sugg_activated), w);
  gtk_popover_set_child(GTK_POPOVER(w->addr_pop), w->addr_list);
  gtk_widget_set_parent(w->addr_pop, addr);
  gtk_box_append(GTK_BOX(nav), addr);
  w->search_entry = gtk_entry_new();
  gtk_widget_add_css_class(w->search_entry, "xp-search");
  gtk_entry_set_icon_from_icon_name(GTK_ENTRY(w->search_entry), GTK_ENTRY_ICON_PRIMARY, "xp-search-symbolic");
  gtk_entry_set_icon_from_icon_name(GTK_ENTRY(w->search_entry), GTK_ENTRY_ICON_SECONDARY, "view-filter-symbolic");
  gtk_entry_set_icon_tooltip_text(GTK_ENTRY(w->search_entry), GTK_ENTRY_ICON_SECONDARY, "Search options (like KFind)");
  gtk_widget_set_size_request(w->search_entry, 280, -1);
  g_signal_connect(w->search_entry, "activate", G_CALLBACK(search_activate), w);
  g_signal_connect(w->search_entry, "icon-press", G_CALLBACK(search_icon), w);
  GtkEventController *sk = gtk_event_controller_key_new();
  g_signal_connect(sk, "key-pressed", G_CALLBACK(search_key), w);
  gtk_widget_add_controller(w->search_entry, sk);
  gtk_box_append(GTK_BOX(nav), w->search_entry);
  gtk_box_append(GTK_BOX(root), nav);

  /* command bar */
  GtkWidget *cmd = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
  gtk_widget_add_css_class(cmd, "xp-cmdbar");
  w->cmdbar = cmd;
  GMenuModel *nm = build_new_menu();
  GtkWidget *newb = label_menu_button("list-add-symbolic", "New", nm, "Create a new item");
  gtk_widget_add_css_class(newb, "xp-cmd-new");
  g_object_unref(nm);
  gtk_box_append(GTK_BOX(cmd), newb);
  gtk_box_append(GTK_BOX(cmd), gtk_separator_new(GTK_ORIENTATION_VERTICAL));
  gtk_box_append(GTK_BOX(cmd), icon_button("edit-cut-symbolic", "Cut (Ctrl+X)", "win.cut"));
  gtk_box_append(GTK_BOX(cmd), icon_button("edit-copy-symbolic", "Copy (Ctrl+C)", "win.copy"));
  w->btn_paste = icon_button("edit-paste-symbolic", "Paste (Ctrl+V)", "win.paste");
  gtk_box_append(GTK_BOX(cmd), w->btn_paste);
  gtk_box_append(GTK_BOX(cmd), icon_button("edit-rename-symbolic", "Rename (F2)", "win.rename"));
  gtk_box_append(GTK_BOX(cmd), icon_button("user-trash-symbolic", "Delete (Del), Shift+Del deletes permanently", "win.delete"));
  gtk_box_append(GTK_BOX(cmd), gtk_separator_new(GTK_ORIENTATION_VERTICAL));
  GMenuModel *sm = build_sort_menu();
  gtk_box_append(GTK_BOX(cmd), label_menu_button("view-sort-ascending-symbolic", "Sort", sm, "Sort items"));
  g_object_unref(sm);
  GMenuModel *vm = build_view_menu();
  gtk_box_append(GTK_BOX(cmd), label_menu_button("xp-view-icons-symbolic", "View", vm, "Layout and view options"));
  g_object_unref(vm);
  gtk_box_append(GTK_BOX(cmd), gtk_separator_new(GTK_ORIENTATION_VERTICAL));
  GMenuModel *mm = build_more_menu();
  gtk_box_append(GTK_BOX(cmd), label_menu_button("view-more-horizontal-symbolic", NULL, mm, "See more"));
  g_object_unref(mm);
  GtkWidget *sp2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_hexpand(sp2, TRUE);
  gtk_box_append(GTK_BOX(cmd), sp2);
  GtkWidget *det = gtk_toggle_button_new();
  GtkWidget *dbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_append(GTK_BOX(dbox), gtk_image_new_from_icon_name("xp-pane-symbolic"));
  gtk_box_append(GTK_BOX(dbox), gtk_label_new("Details"));
  gtk_button_set_child(GTK_BUTTON(det), dbox);
  gtk_actionable_set_action_name(GTK_ACTIONABLE(det), "win.toggle-preview");
  gtk_widget_set_tooltip_text(det, "Show the details and preview pane (Alt+P)");
  gtk_box_append(GTK_BOX(cmd), det);
  gtk_box_append(GTK_BOX(root), cmd);

  /* recycle bin bar */
  w->trash_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_add_css_class(w->trash_bar, "xp-infobar");
  GtkWidget *e1 = gtk_button_new_with_label("Empty Recycle Bin");
  gtk_actionable_set_action_name(GTK_ACTIONABLE(e1), "win.empty-trash");
  GtkWidget *e2 = gtk_button_new_with_label("Restore the selected items");
  gtk_actionable_set_action_name(GTK_ACTIONABLE(e2), "win.restore");
  GtkWidget *e3 = gtk_button_new_with_label("Restore all items");
  gtk_actionable_set_action_name(GTK_ACTIONABLE(e3), "win.restore-all");
  gtk_box_append(GTK_BOX(w->trash_bar), e1);
  gtk_box_append(GTK_BOX(w->trash_bar), e2);
  gtk_box_append(GTK_BOX(w->trash_bar), e3);
  gtk_widget_set_visible(w->trash_bar, FALSE);
  gtk_box_append(GTK_BOX(root), w->trash_bar);
  w->arc_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_add_css_class(w->arc_bar, "xp-infobar");
  w->arc_label = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(w->arc_label), 0);
  gtk_label_set_ellipsize(GTK_LABEL(w->arc_label), PANGO_ELLIPSIZE_END);
  gtk_widget_set_hexpand(w->arc_label, TRUE);
  GtkWidget *ax = gtk_button_new_with_label("Extract all");
  gtk_actionable_set_action_name(GTK_ACTIONABLE(ax), "win.extract-shown");
  gtk_box_append(GTK_BOX(w->arc_bar), w->arc_label);
  gtk_box_append(GTK_BOX(w->arc_bar), ax);
  gtk_widget_set_visible(w->arc_bar, FALSE);
  gtk_box_append(GTK_BOX(root), w->arc_bar);
  gtk_box_append(GTK_BOX(root), xp_update_bar_new());

  /* sidebar | content | preview */
  w->paned_side = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
  gtk_widget_set_vexpand(w->paned_side, TRUE);
  GtkWidget *side_scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(side_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_widget_add_css_class(side_scroll, "xp-sidebar");
  w->side_list = gtk_list_box_new();
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(w->side_list), GTK_SELECTION_SINGLE);
  gtk_widget_add_css_class(w->side_list, "navigation-sidebar");
  g_signal_connect(w->side_list, "row-selected", G_CALLBACK(side_row_selected), w);
  GtkGesture *sg = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(sg), 0);
  g_signal_connect(sg, "pressed", G_CALLBACK(side_click), w);
  gtk_widget_add_controller(w->side_list, GTK_EVENT_CONTROLLER(sg));
  GtkDropTarget *sdt = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY | GDK_ACTION_MOVE);
  g_signal_connect(sdt, "drop", G_CALLBACK(side_drop), w);
  gtk_widget_add_controller(w->side_list, GTK_EVENT_CONTROLLER(sdt));
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(side_scroll), w->side_list);
  gtk_paned_set_start_child(GTK_PANED(w->paned_side), side_scroll);
  gtk_paned_set_resize_start_child(GTK_PANED(w->paned_side), FALSE);
  gtk_paned_set_shrink_start_child(GTK_PANED(w->paned_side), FALSE);
  gtk_widget_set_size_request(side_scroll, 150, -1);
  gtk_paned_set_position(GTK_PANED(w->paned_side), xp_set->side_w);

  w->paned_prev = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
  w->content = gtk_stack_new();
  gtk_widget_set_hexpand(w->content, TRUE);
  w->dual_paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
  gtk_widget_set_hexpand(w->dual_paned, TRUE);
  gtk_paned_set_start_child(GTK_PANED(w->dual_paned), w->content);
  gtk_paned_set_end_child(GTK_PANED(w->dual_paned), build_pane2(w));
  gtk_paned_set_shrink_start_child(GTK_PANED(w->dual_paned), FALSE);
  gtk_paned_set_shrink_end_child(GTK_PANED(w->dual_paned), FALSE);
  watch_pane(w->content, w, FALSE);
  gtk_paned_set_start_child(GTK_PANED(w->paned_prev), w->dual_paned);
  gtk_paned_set_shrink_start_child(GTK_PANED(w->paned_prev), FALSE);
  gtk_paned_set_resize_end_child(GTK_PANED(w->paned_prev), FALSE);
  gtk_widget_set_size_request(w->content, 300, -1);
  w->preview = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(w->preview), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_widget_add_css_class(w->preview, "xp-preview");
  gtk_widget_set_size_request(w->preview, 220, -1);
  w->preview_inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(w->preview), w->preview_inner);
  gtk_paned_set_end_child(GTK_PANED(w->paned_prev), w->preview);
  gtk_paned_set_shrink_end_child(GTK_PANED(w->paned_prev), FALSE);
  gtk_widget_set_visible(w->preview, xp_set->preview_pane);
  g_signal_connect(w->paned_prev, "notify::position", G_CALLBACK(preview_pos), w);
  g_signal_connect_after(w->paned_prev, "map", G_CALLBACK(paned_map), w);
  gtk_paned_set_end_child(GTK_PANED(w->paned_side), w->paned_prev);

  GtkWidget *ov = gtk_overlay_new();
  gtk_overlay_set_child(GTK_OVERLAY(ov), w->paned_side);
  Toast *toast = g_new0(Toast, 1);
  toast->label = gtk_label_new("");
  gtk_widget_add_css_class(toast->label, "xp-toast");
  gtk_label_set_wrap(GTK_LABEL(toast->label), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(toast->label), 70);
  gtk_widget_set_halign(toast->label, GTK_ALIGN_CENTER);
  gtk_widget_set_valign(toast->label, GTK_ALIGN_END);
  gtk_widget_set_visible(toast->label, FALSE);
  gtk_widget_set_can_target(toast->label, FALSE);
  gtk_overlay_add_overlay(GTK_OVERLAY(ov), toast->label);
  g_object_set_data_full(G_OBJECT(win), "xp-toast", toast, (GDestroyNotify)toast_free);
  gtk_box_append(GTK_BOX(root), ov);

  /* status bar */
  GtkWidget *st = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  gtk_widget_add_css_class(st, "xp-status");
  w->status_left = gtk_label_new("");
  w->status_sel = gtk_label_new("");
  w->status_spin = gtk_spinner_new();
  gtk_widget_set_visible(w->status_spin, FALSE);
  gtk_box_append(GTK_BOX(st), w->status_left);
  gtk_box_append(GTK_BOX(st), w->status_sel);
  gtk_box_append(GTK_BOX(st), w->status_spin);
  GtkWidget *sp3 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_hexpand(sp3, TRUE);
  gtk_box_append(GTK_BOX(st), sp3);
  w->view_details_btn = gtk_toggle_button_new();
  gtk_button_set_icon_name(GTK_BUTTON(w->view_details_btn), "xp-view-details-symbolic");
  gtk_widget_set_tooltip_text(w->view_details_btn, "Details (Ctrl+Shift+6)");
  gtk_widget_add_css_class(w->view_details_btn, "flat");
  w->view_icons_btn = gtk_toggle_button_new();
  gtk_button_set_icon_name(GTK_BUTTON(w->view_icons_btn), "xp-view-icons-symbolic");
  gtk_widget_set_tooltip_text(w->view_icons_btn, "Large icons (Ctrl+Shift+2)");
  gtk_widget_add_css_class(w->view_icons_btn, "flat");
  g_signal_connect(w->view_details_btn, "toggled", G_CALLBACK(view_btn_toggled), w);
  g_signal_connect(w->view_icons_btn, "toggled", G_CALLBACK(view_btn_toggled), w);
  gtk_box_append(GTK_BOX(st), w->view_details_btn);
  gtk_box_append(GTK_BOX(st), w->view_icons_btn);
  gtk_box_append(GTK_BOX(root), st);

  gtk_window_set_child(win, root);

  GtkGesture *mg = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(mg), 0);
  gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(mg), GTK_PHASE_CAPTURE);
  g_signal_connect(mg, "pressed", G_CALLBACK(mouse_nav), w);
  gtk_widget_add_controller(GTK_WIDGET(win), GTK_EVENT_CONTROLLER(mg));

  g_signal_connect(win, "close-request", G_CALLBACK(win_close_request), w);
  g_signal_connect(win, "destroy", G_CALLBACK(win_destroy), w);
  w->vm = g_volume_monitor_get();
  g_signal_connect(w->vm, "mount-added", G_CALLBACK(mounts_changed), w);
  g_signal_connect(w->vm, "mount-removed", G_CALLBACK(mounts_changed), w);
  g_signal_connect(w->vm, "mount-removed", G_CALLBACK(mount_removed), w);
  xp_udisks_init();   /* drives that are not mounted yet, async */

  windows = g_list_append(windows, w);
  xp_window_refresh_sidebar(w);

  if (locs && locs[0]) {
    for (int i = 0; locs[i]; i++) xp_window_add_tab(w, locs[i], i == 0);
  } else {
    char *s = xp_resolve_start();
    xp_window_add_tab(w, s, TRUE);
    g_free(s);
  }
  return w;
}

XpWindow *xp_window_new(GtkApplication *app, const char *const *locs) {
  XpWindow *w = xp_window_build(app, locs);
  gtk_window_present(GTK_WINDOW(w->win));
  return w;
}
