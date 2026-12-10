/* Small dialog and progress window helpers shared by the newer features
 * (archives, bulk rename, open with, duplicates, image tools, locksmith). */
#include "xplora.h"
#include <string.h>

static GPtrArray *open_dialogs;   /* GtkWindow*, newest last, for the test hook */

static void dlg_destroyed(GtkWidget *w, gpointer d) { if (open_dialogs) g_ptr_array_remove(open_dialogs, w); }

static gboolean dlg_esc(GtkWidget *w, GVariant *a, gpointer d) { gtk_window_close(GTK_WINDOW(w)); return TRUE; }

GtkWidget *xp_dialog_new(XpWindow *w, const char *title, int width) {
  GtkWidget *win = gtk_window_new();
  gtk_widget_add_css_class(win, "xp-dialog");
  gtk_window_set_title(GTK_WINDOW(win), title);
  if (w && g_list_find(xp_windows(), w)) {
    gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(w->win));
    gtk_window_set_modal(GTK_WINDOW(win), TRUE);
  }
  gtk_window_set_default_size(GTK_WINDOW(win), width, -1);
  gtk_window_set_destroy_with_parent(GTK_WINDOW(win), TRUE);
  GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
  gtk_widget_set_margin_start(v, 18); gtk_widget_set_margin_end(v, 18);
  gtk_widget_set_margin_top(v, 16); gtk_widget_set_margin_bottom(v, 16);
  GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_vexpand(body, TRUE);
  GtkWidget *btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_halign(btns, GTK_ALIGN_END);
  gtk_widget_set_margin_top(btns, 6);
  gtk_box_append(GTK_BOX(v), body);
  gtk_box_append(GTK_BOX(v), btns);
  gtk_window_set_child(GTK_WINDOW(win), v);
  g_object_set_data(G_OBJECT(win), "xp-body", body);
  g_object_set_data(G_OBJECT(win), "xp-buttons", btns);
  GtkEventController *sc = gtk_shortcut_controller_new();
  gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(sc),
    gtk_shortcut_new(gtk_shortcut_trigger_parse_string("Escape"), gtk_callback_action_new(dlg_esc, NULL, NULL)));
  gtk_widget_add_controller(win, sc);
  if (!open_dialogs) open_dialogs = g_ptr_array_new();
  g_ptr_array_add(open_dialogs, win);
  g_signal_connect(win, "destroy", G_CALLBACK(dlg_destroyed), NULL);
  return win;
}

GtkWidget *xp_dialog_body(GtkWidget *dlg) { return g_object_get_data(G_OBJECT(dlg), "xp-body"); }

GtkWidget *xp_dialog_button(GtkWidget *dlg, const char *label, gboolean suggested, GCallback cb, gpointer data) {
  GtkWidget *b = gtk_button_new_with_mnemonic(label);
  gtk_widget_set_size_request(b, 96, -1);
  if (suggested) { gtk_widget_add_css_class(b, "suggested-action"); gtk_window_set_default_widget(GTK_WINDOW(dlg), b); }
  if (cb) g_signal_connect(b, "clicked", cb, data);
  gtk_box_append(GTK_BOX(g_object_get_data(G_OBJECT(dlg), "xp-buttons")), b);
  return b;
}

GtkWidget *xp_dialog_label(GtkWidget *box, const char *text, const char *css) {
  GtkWidget *l = gtk_label_new(text);
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_label_set_wrap(GTK_LABEL(l), TRUE);
  gtk_label_set_wrap_mode(GTK_LABEL(l), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_max_width_chars(GTK_LABEL(l), 60);
  if (css) gtk_widget_add_css_class(l, css);
  if (box) gtk_box_append(GTK_BOX(box), l);
  return l;
}

/* ------------------------------------------------------------- test hook
 * "a|b|=OK": fills the editable fields of the newest dialog in order
 * (empty parts are left alone), "+label"/"-label" sets a check button,
 * "~n" picks item n of the first dropdown, "=label" clicks that button. */
static void collect(GtkWidget *w, GPtrArray *ed, GPtrArray *bt, GPtrArray *ck, GPtrArray *dd) {
  for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
    if (!gtk_widget_get_visible(c)) continue;
    if (GTK_IS_PASSWORD_ENTRY(c) || GTK_IS_ENTRY(c) || GTK_IS_SPIN_BUTTON(c)) { g_ptr_array_add(ed, c); continue; }
    if (GTK_IS_TEXT(c) && !gtk_widget_get_ancestor(c, GTK_TYPE_ENTRY) && !gtk_widget_get_ancestor(c, GTK_TYPE_PASSWORD_ENTRY) &&
        !gtk_widget_get_ancestor(c, GTK_TYPE_SPIN_BUTTON)) { g_ptr_array_add(ed, c); continue; }
    if (GTK_IS_CHECK_BUTTON(c)) { g_ptr_array_add(ck, c); continue; }
    if (GTK_IS_DROP_DOWN(c)) { g_ptr_array_add(dd, c); continue; }
    if (GTK_IS_BUTTON(c)) g_ptr_array_add(bt, c);
    collect(c, ed, bt, ck, dd);
  }
}

static const char *button_text(GtkWidget *b) {
  const char *l = gtk_button_get_label(GTK_BUTTON(b));
  if (l) return l;
  GtkWidget *c = gtk_button_get_child(GTK_BUTTON(b));
  return c && GTK_IS_LABEL(c) ? gtk_label_get_text(GTK_LABEL(c)) : "";
}

static gboolean label_is(const char *have, const char *want) {
  char *h = g_strdup(have), *o = h;
  for (char *p = h; *p; p++) if (*p != '_') *o++ = *p;
  *o = 0;
  gboolean r = !g_ascii_strcasecmp(h, want);
  g_free(h);
  return r;
}

/* "#Label" opens that page of any window with pages (Properties, Options) */
static gboolean open_page(GtkWidget *w, const char *label) {
  if (GTK_IS_NOTEBOOK(w)) {
    GtkNotebook *nb = GTK_NOTEBOOK(w);
    for (int i = 0; i < gtk_notebook_get_n_pages(nb); i++) {
      const char *l = gtk_notebook_get_tab_label_text(nb, gtk_notebook_get_nth_page(nb, i));
      if (l && label_is(l, label)) { gtk_notebook_set_current_page(nb, i); return TRUE; }
    }
  }
  for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) if (open_page(c, label)) return TRUE;
  return FALSE;
}

gboolean xp_dialog_test(const char *spec) {
  if (*spec == '#') {
    gboolean hit = FALSE;
    GList *tops = gtk_window_list_toplevels();
    for (GList *l = tops; l && !hit; l = l->next) hit = open_page(l->data, spec + 1);
    g_list_free(tops);
    return hit;
  }
  if (!open_dialogs || !open_dialogs->len) return FALSE;
  GtkWidget *dlg = open_dialogs->pdata[open_dialogs->len - 1];
  GPtrArray *ed = g_ptr_array_new(), *bt = g_ptr_array_new(), *ck = g_ptr_array_new(), *dd = g_ptr_array_new();
  collect(dlg, ed, bt, ck, dd);
  char **parts = g_strsplit(spec, "|", -1);
  guint ei = 0;
  gboolean ok = TRUE;
  for (int i = 0; parts[i]; i++) {
    const char *p = parts[i];
    if (*p == '=') {
      gboolean hit = FALSE;
      for (guint k = 0; k < bt->len && !hit; k++)
        if (label_is(button_text(bt->pdata[k]), p + 1) && gtk_widget_is_sensitive(bt->pdata[k])) {
          g_signal_emit_by_name(bt->pdata[k], "clicked"); hit = TRUE;
        }
      if (!hit) ok = FALSE;
      break;   /* the dialog may be gone now */
    } else if (*p == '+' || *p == '-') {
      for (guint k = 0; k < ck->len; k++) {
        const char *l = gtk_check_button_get_label(GTK_CHECK_BUTTON(ck->pdata[k]));
        if (l && label_is(l, p + 1)) gtk_check_button_set_active(GTK_CHECK_BUTTON(ck->pdata[k]), *p == '+');
      }
    } else if (*p == '~') {
      char *colon = strchr(p, ':');
      guint which = colon ? atoi(p + 1) : 0, item = atoi(colon ? colon + 1 : p + 1);
      if (which < dd->len) gtk_drop_down_set_selected(GTK_DROP_DOWN(dd->pdata[which]), item);
    } else {
      if (ei < ed->len && *p) gtk_editable_set_text(GTK_EDITABLE(ed->pdata[ei]), p);
      ei++;
    }
  }
  g_strfreev(parts);
  g_ptr_array_free(ed, TRUE); g_ptr_array_free(bt, TRUE); g_ptr_array_free(ck, TRUE); g_ptr_array_free(dd, TRUE);
  return ok;
}

const char *xp_dialog_test_title(void) {
  if (!open_dialogs || !open_dialogs->len) return "-";
  const char *t = gtk_window_get_title(GTK_WINDOW(open_dialogs->pdata[open_dialogs->len - 1]));
  return t ? t : "-";
}

/* ------------------------------------------------------------- progress */
struct _XpProg {
  XpWindow *w;
  char *title, *where;
  GCancellable *cancel;
  GMutex lock;
  guint64 done, total;
  char *current, *line;
  gint64 start;
  guint show_src, timer;
  GtkWidget *win, *bar, *l2, *l3;
  gboolean pulse;
};

static gboolean prog_tick(gpointer d) {
  XpProg *p = d;
  if (!p->win) return G_SOURCE_REMOVE;
  g_mutex_lock(&p->lock);
  guint64 done = p->done, total = p->total;
  char *cur = g_strdup(p->current ? p->current : "");
  char *line = g_strdup(p->line);
  g_mutex_unlock(&p->lock);
  double frac = total ? CLAMP((double)done / total, 0, 1) : 0;
  if (!total) gtk_progress_bar_pulse(GTK_PROGRESS_BAR(p->bar));
  else gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(p->bar), frac);
  if (!line && total) {
    double secs = (g_get_monotonic_time() - p->start) / 1e6;
    double left = frac > 0.02 && secs > 1 ? secs / frac - secs : 0;
    char *tl = left > 3600 ? g_strdup_printf(", about %.0f hours left", left / 3600) :
               left > 60 ? g_strdup_printf(", about %.0f minutes left", left / 60) :
               left > 0 ? g_strdup_printf(", about %.0f seconds left", left) : g_strdup("");
    line = g_strdup_printf("%.0f%% complete%s", frac * 100, tl);
    g_free(tl);
  }
  gtk_label_set_text(GTK_LABEL(p->l2), line ? line : "");
  gtk_label_set_text(GTK_LABEL(p->l3), cur);
  g_free(cur); g_free(line);
  return G_SOURCE_CONTINUE;
}

static void prog_cancel(GtkButton *b, XpProg *p) { g_cancellable_cancel(p->cancel); }

static gboolean prog_close(GtkWindow *w, XpProg *p) { g_cancellable_cancel(p->cancel); return TRUE; }

static gboolean prog_show(gpointer d) {
  XpProg *p = d;
  p->show_src = 0;
  p->win = gtk_window_new();
  gtk_widget_add_css_class(p->win, "xp-dialog");
  gtk_window_set_title(GTK_WINDOW(p->win), p->title);
  if (p->w && g_list_find(xp_windows(), p->w)) gtk_window_set_transient_for(GTK_WINDOW(p->win), GTK_WINDOW(p->w->win));
  gtk_window_set_default_size(GTK_WINDOW(p->win), 460, -1);
  g_signal_connect(p->win, "close-request", G_CALLBACK(prog_close), p);
  GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_margin_start(v, 18); gtk_widget_set_margin_end(v, 18);
  gtk_widget_set_margin_top(v, 16); gtk_widget_set_margin_bottom(v, 16);
  char *t1 = p->where ? g_strdup_printf("%s to %s", p->title, p->where) : g_strdup(p->title);
  GtkWidget *l1 = gtk_label_new(t1);
  g_free(t1);
  gtk_label_set_xalign(GTK_LABEL(l1), 0);
  gtk_label_set_ellipsize(GTK_LABEL(l1), PANGO_ELLIPSIZE_MIDDLE);
  gtk_widget_add_css_class(l1, "xp-big");
  p->bar = gtk_progress_bar_new();
  p->l2 = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(p->l2), 0);
  p->l3 = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(p->l3), 0);
  gtk_label_set_ellipsize(GTK_LABEL(p->l3), PANGO_ELLIPSIZE_MIDDLE);
  gtk_widget_add_css_class(p->l3, "dim-label");
  GtkWidget *cb = gtk_button_new_with_label("Cancel");
  gtk_widget_set_halign(cb, GTK_ALIGN_END);
  g_signal_connect(cb, "clicked", G_CALLBACK(prog_cancel), p);
  gtk_box_append(GTK_BOX(v), l1);
  gtk_box_append(GTK_BOX(v), p->bar);
  gtk_box_append(GTK_BOX(v), p->l2);
  gtk_box_append(GTK_BOX(v), p->l3);
  gtk_box_append(GTK_BOX(v), cb);
  gtk_window_set_child(GTK_WINDOW(p->win), v);
  gtk_window_present(GTK_WINDOW(p->win));
  p->timer = g_timeout_add(200, prog_tick, p);
  prog_tick(p);
  return G_SOURCE_REMOVE;
}

XpProg *xp_prog_new(XpWindow *w, const char *title, GFile *where) {
  xp_busy_jobs++;
  XpProg *p = g_new0(XpProg, 1);
  p->w = w;
  p->title = g_strdup(title);
  p->where = where ? xp_file_display_path(where) : NULL;
  p->cancel = g_cancellable_new();
  g_mutex_init(&p->lock);
  p->start = g_get_monotonic_time();
  p->show_src = g_timeout_add(400, prog_show, p);
  return p;
}

GCancellable *xp_prog_cancellable(XpProg *p) { return p->cancel; }

void xp_prog_set(XpProg *p, guint64 done, guint64 total, const char *current) {
  g_mutex_lock(&p->lock);
  p->done = done; p->total = total;
  if (current) { g_free(p->current); p->current = g_strdup(current); }
  g_mutex_unlock(&p->lock);
}

void xp_prog_line(XpProg *p, const char *line) {
  g_mutex_lock(&p->lock);
  g_free(p->line); p->line = g_strdup(line);
  g_mutex_unlock(&p->lock);
}

/* hide while a question is asked, show again after */
void xp_prog_hold(XpProg *p, gboolean hold) {
  if (hold) {
    if (p->show_src) { g_source_remove(p->show_src); p->show_src = 0; }
    if (p->win) gtk_widget_set_visible(p->win, FALSE);
  } else {
    if (p->win) gtk_widget_set_visible(p->win, TRUE);
    else if (!p->show_src) p->show_src = g_timeout_add(400, prog_show, p);
  }
}

void xp_prog_free(XpProg *p) {
  xp_busy_jobs--;
  if (p->show_src) g_source_remove(p->show_src);
  if (p->timer) g_source_remove(p->timer);
  if (p->win) gtk_window_destroy(GTK_WINDOW(p->win));
  g_object_unref(p->cancel);
  g_mutex_clear(&p->lock);
  g_free(p->title); g_free(p->where); g_free(p->current); g_free(p->line);
  g_free(p);
}
