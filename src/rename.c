/* Bulk rename, in the spirit of PowerToys PowerRename: search and replace
 * (plain text or regular expression), apply to name, extension or both, change
 * case, number the items with ${n}, see every new name before renaming, and
 * undo the whole batch with Ctrl+Z. */
#include "xplora.h"
#include <string.h>

typedef struct {
  XpWindow *w;
  GPtrArray *files;           /* GFile* */
  GPtrArray *names;           /* char* original names */
  GPtrArray *out;             /* char* new names (preview) */
  GtkWidget *dlg, *find, *repl, *regex, *all, *cased, *part, *fmt, *start, *pad, *list, *status, *apply;
  guint sync_src;
} Br;

static void br_free(Br *b) {
  if (b->sync_src) g_source_remove(b->sync_src);
  g_ptr_array_unref(b->files); g_ptr_array_unref(b->names); g_ptr_array_unref(b->out);
  g_free(b);
}

static char *title_case(const char *s, gboolean every_word) {
  GString *o = g_string_new(NULL);
  gboolean start = TRUE, first = TRUE;
  for (const char *p = s; *p; p = g_utf8_next_char(p)) {
    gunichar c = g_utf8_get_char(p);
    if (g_unichar_isalnum(c)) {
      gboolean up = start && (every_word || first);
      g_string_append_unichar(o, up ? g_unichar_totitle(c) : g_unichar_tolower(c));
      start = FALSE; first = FALSE;
    } else { g_string_append_unichar(o, c); start = TRUE; }
  }
  return g_string_free(o, FALSE);
}

/* the new name for item idx, or NULL when the pattern is broken (*err says why) */
static char *compute(Br *b, guint idx, GRegex *re, char **err) {
  const char *name = b->names->pdata[idx];
  const char *find = gtk_editable_get_text(GTK_EDITABLE(b->find));
  const char *repl = gtk_editable_get_text(GTK_EDITABLE(b->repl));
  guint part = gtk_drop_down_get_selected(GTK_DROP_DOWN(b->part));   /* 0 both, 1 name only, 2 extension only */
  guint fmt = gtk_drop_down_get_selected(GTK_DROP_DOWN(b->fmt));     /* 0 none, 1 lower, 2 upper, 3 title, 4 each word */
  gboolean all = gtk_check_button_get_active(GTK_CHECK_BUTTON(b->all));
  gboolean cased = gtk_check_button_get_active(GTK_CHECK_BUTTON(b->cased));
  const char *dot = strrchr(name, '.');
  if (dot == name) dot = NULL;
  char *stem = dot ? g_strndup(name, dot - name) : g_strdup(name);
  char *ext = g_strdup(dot ? dot + 1 : "");
  char *target = part == 1 ? g_strdup(stem) : part == 2 ? g_strdup(ext) : g_strdup(name);
  /* ${n} numbering */
  int n = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(b->start)) + (int)idx;
  int pad = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(b->pad));
  char *num = g_strdup_printf("%0*d", pad, n);
  GString *r2 = g_string_new(NULL);
  for (const char *p = repl; *p; ) {
    if (g_str_has_prefix(p, "${n}")) { g_string_append(r2, num); p += 4; }
    else { g_string_append_c(r2, *p); p++; }
  }
  char *res = NULL;
  if (!*find) res = *repl ? g_strdup(r2->str) : g_strdup(target);
  else if (re) {
    GError *e = NULL;
    res = g_regex_replace(re, target, -1, 0, r2->str, 0, &e);
    if (!all && res) {
      /* only the first match */
      g_free(res);
      GMatchInfo *mi = NULL;
      if (g_regex_match(re, target, 0, &mi)) {
        int s0, e0;
        g_match_info_fetch_pos(mi, 0, &s0, &e0);
        char *rep = g_match_info_expand_references(mi, r2->str, &e);
        res = rep ? g_strdup_printf("%.*s%s%s", s0, target, rep, target + e0) : NULL;
        g_free(rep);
      } else res = g_strdup(target);
      g_match_info_free(mi);
    }
    if (!res) { if (err) *err = g_strdup(e ? e->message : "bad replacement"); }
    g_clear_error(&e);
  } else {
    GString *o = g_string_new(NULL);
    size_t fl = strlen(find);
    const char *p = target;
    gboolean done = FALSE;
    while (*p) {
      gboolean hit = !done && (cased ? !strncmp(p, find, fl) : !g_ascii_strncasecmp(p, find, fl));
      if (hit) { g_string_append(o, r2->str); p += fl; if (!all) done = TRUE; }
      else { g_string_append_c(o, *p); p++; }
    }
    res = g_string_free(o, FALSE);
  }
  if (res && fmt) {
    char *t = fmt == 1 ? g_utf8_strdown(res, -1) : fmt == 2 ? g_utf8_strup(res, -1) : title_case(res, fmt == 4);
    g_free(res); res = t;
  }
  if (res) {
    char *full = part == 1 ? (dot ? g_strdup_printf("%s.%s", res, ext) : g_strdup(res))
               : part == 2 ? (*res ? g_strdup_printf("%s.%s", stem, res) : g_strdup(stem))
               : g_strdup(res);
    g_free(res); res = full;
  }
  g_free(stem); g_free(ext); g_free(target); g_free(num);
  g_string_free(r2, TRUE);
  return res;
}

static gboolean sync_now(gpointer d) {
  Br *b = d;
  b->sync_src = 0;
  /* typed numbers count before Enter is pressed */
  gtk_spin_button_update(GTK_SPIN_BUTTON(b->start));
  gtk_spin_button_update(GTK_SPIN_BUTTON(b->pad));
  if (b->sync_src) { g_source_remove(b->sync_src); b->sync_src = 0; }
  const char *find = gtk_editable_get_text(GTK_EDITABLE(b->find));
  gboolean use_re = gtk_check_button_get_active(GTK_CHECK_BUTTON(b->regex));
  gboolean cased = gtk_check_button_get_active(GTK_CHECK_BUTTON(b->cased));
  GRegex *re = NULL;
  char *err = NULL;
  if (use_re && *find) {
    GError *e = NULL;
    re = g_regex_new(find, cased ? 0 : G_REGEX_CASELESS, 0, &e);
    if (!re) { err = g_strdup(e->message); g_error_free(e); }
  }
  g_ptr_array_set_size(b->out, 0);
  GtkWidget *c;
  while ((c = gtk_widget_get_first_child(b->list))) gtk_list_box_remove(GTK_LIST_BOX(b->list), c);
  GHashTable *seen = g_hash_table_new_full(g_file_hash, (GEqualFunc)g_file_equal, g_object_unref, NULL);
  GHashTable *mine = g_hash_table_new(g_file_hash, (GEqualFunc)g_file_equal);
  for (guint i = 0; i < b->files->len; i++) g_hash_table_add(mine, b->files->pdata[i]);
  guint changed = 0, bad = 0;
  for (guint i = 0; i < b->files->len; i++) {
    char *nn = err ? NULL : compute(b, i, re, &err);
    const char *old = b->names->pdata[i];
    const char *problem = NULL;
    if (nn) {
      if (!*nn || strchr(nn, '/') || !strcmp(nn, ".") || !strcmp(nn, "..")) problem = "not a valid name";
      else {
        GFile *par = g_file_get_parent(b->files->pdata[i]);
        GFile *dst = par ? g_file_get_child(par, nn) : NULL;
        if (!dst) problem = "can't be renamed";
        else if (g_hash_table_contains(seen, dst)) problem = "same name twice";
        else if (strcmp(nn, old) && !g_hash_table_contains(mine, dst) && g_file_query_exists(dst, NULL)) {
          /* taken, unless only the case changes on a drive that ignores case */
          char *a = g_utf8_casefold(nn, -1), *z = g_utf8_casefold(old, -1);
          if (strcmp(a, z)) problem = "already exists";
          g_free(a); g_free(z);
        }
        if (dst) g_hash_table_add(seen, g_object_ref(dst));
        g_clear_object(&dst);
        g_clear_object(&par);
      }
    }
    g_ptr_array_add(b->out, g_strdup(nn ? nn : old));
    if (problem) bad++;
    else if (nn && strcmp(nn, old)) changed++;
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_set_homogeneous(GTK_BOX(row), TRUE);
    GtkWidget *a = gtk_label_new(old), *z = gtk_label_new(nn ? nn : "");
    gtk_label_set_xalign(GTK_LABEL(a), 0); gtk_label_set_xalign(GTK_LABEL(z), 0);
    gtk_label_set_ellipsize(GTK_LABEL(a), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_ellipsize(GTK_LABEL(z), PANGO_ELLIPSIZE_MIDDLE);
    if (problem) { gtk_widget_add_css_class(z, "error"); gtk_widget_set_tooltip_text(z, problem); }
    else if (nn && strcmp(nn, old)) gtk_widget_add_css_class(z, "xp-renamed");
    else gtk_widget_add_css_class(z, "dim-label");
    gtk_box_append(GTK_BOX(row), a);
    gtk_box_append(GTK_BOX(row), z);
    gtk_list_box_append(GTK_LIST_BOX(b->list), row);
    g_free(nn);
  }
  g_hash_table_destroy(seen);
  g_hash_table_destroy(mine);
  char *st = err ? g_strdup_printf("Pattern error: %s", err)
           : bad ? g_strdup_printf("%u of %u items would be renamed. %u can't be renamed (red).", changed, b->files->len, bad)
           : g_strdup_printf("%u of %u items will be renamed.", changed, b->files->len);
  gtk_label_set_text(GTK_LABEL(b->status), st);
  gtk_widget_set_sensitive(b->apply, !err && !bad && changed > 0);
  g_free(st); g_free(err);
  if (re) g_regex_unref(re);
  return G_SOURCE_REMOVE;
}

static void sync_later(GtkWidget *w, GParamSpec *ps, Br *b) {
  if (b->sync_src) g_source_remove(b->sync_src);
  b->sync_src = g_timeout_add(120, sync_now, b);
}

static void br_apply(GtkWidget *w, Br *b) {
  if (b->sync_src) { g_source_remove(b->sync_src); b->sync_src = 0; }
  sync_now(b);
  if (!gtk_widget_get_sensitive(b->apply)) return;
  XpWindow *win = b->w;
  GPtrArray *files = g_ptr_array_ref(b->files), *names = g_ptr_array_ref(b->out);
  gtk_window_destroy(GTK_WINDOW(b->dlg));
  xp_ops_rename_many(win, files, names);
  g_ptr_array_unref(files); g_ptr_array_unref(names);
}

static void br_cancel(GtkWidget *w, Br *b) { gtk_window_destroy(GTK_WINDOW(b->dlg)); }

static GtkWidget *lab(const char *t) {
  GtkWidget *l = gtk_label_new_with_mnemonic(t);
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  return l;
}

void xp_bulk_rename(XpWindow *w, GList *files) {
  if (!files) return;
  Br *b = g_new0(Br, 1);
  b->w = w;
  b->files = g_ptr_array_new_with_free_func(g_object_unref);
  b->names = g_ptr_array_new_with_free_func(g_free);
  b->out = g_ptr_array_new_with_free_func(g_free);
  for (GList *l = files; l; l = l->next) {
    g_ptr_array_add(b->files, g_object_ref(l->data));
    char *bn = g_file_get_basename(l->data);
    g_ptr_array_add(b->names, g_utf8_make_valid(bn, -1));
    g_free(bn);
  }
  b->dlg = xp_dialog_new(w, "Bulk rename", 640);
  gtk_window_set_default_size(GTK_WINDOW(b->dlg), 640, 620);
  g_object_set_data_full(G_OBJECT(b->dlg), "xp-br", b, (GDestroyNotify)br_free);
  GtkWidget *body = xp_dialog_body(b->dlg);
  GtkWidget *g = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(g), 8);
  gtk_grid_set_column_spacing(GTK_GRID(g), 12);
  b->find = gtk_entry_new();
  g_object_set(b->find, "placeholder-text", "Leave empty to replace the whole name", "hexpand", TRUE, NULL);
  b->repl = gtk_entry_new();
  g_object_set(b->repl, "placeholder-text", "${n} is the item number", "activates-default", TRUE, NULL);
  gtk_grid_attach(GTK_GRID(g), lab("_Search for"), 0, 0, 1, 1);
  gtk_grid_attach(GTK_GRID(g), b->find, 1, 0, 3, 1);
  gtk_grid_attach(GTK_GRID(g), lab("_Replace with"), 0, 1, 1, 1);
  gtk_grid_attach(GTK_GRID(g), b->repl, 1, 1, 3, 1);
  const char *parts[] = {"Name and extension", "Name only", "Extension only", NULL};
  const char *fmts[] = {"Keep case", "lowercase", "UPPERCASE", "Sentence case", "Capitalize Each Word", NULL};
  b->part = gtk_drop_down_new_from_strings(parts);
  b->fmt = gtk_drop_down_new_from_strings(fmts);
  gtk_grid_attach(GTK_GRID(g), lab("Apply to"), 0, 2, 1, 1);
  gtk_grid_attach(GTK_GRID(g), b->part, 1, 2, 1, 1);
  gtk_grid_attach(GTK_GRID(g), lab("Text"), 2, 2, 1, 1);
  gtk_grid_attach(GTK_GRID(g), b->fmt, 3, 2, 1, 1);
  b->start = gtk_spin_button_new_with_range(0, 1000000, 1);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(b->start), 1);
  b->pad = gtk_spin_button_new_with_range(1, 9, 1);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(b->pad), 1);
  gtk_grid_attach(GTK_GRID(g), lab("${n} starts at"), 0, 3, 1, 1);
  gtk_grid_attach(GTK_GRID(g), b->start, 1, 3, 1, 1);
  gtk_grid_attach(GTK_GRID(g), lab("Digits"), 2, 3, 1, 1);
  gtk_grid_attach(GTK_GRID(g), b->pad, 3, 3, 1, 1);
  gtk_box_append(GTK_BOX(body), g);
  GtkWidget *checks = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
  b->regex = gtk_check_button_new_with_label("Use regular expressions");
  b->all = gtk_check_button_new_with_label("Match all occurrences");
  gtk_check_button_set_active(GTK_CHECK_BUTTON(b->all), TRUE);
  b->cased = gtk_check_button_new_with_label("Case sensitive");
  gtk_box_append(GTK_BOX(checks), b->regex);
  gtk_box_append(GTK_BOX(checks), b->all);
  gtk_box_append(GTK_BOX(checks), b->cased);
  gtk_box_append(GTK_BOX(body), checks);
  GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_box_set_homogeneous(GTK_BOX(hdr), TRUE);
  GtkWidget *h1 = lab("Original"), *h2 = lab("Renamed");
  gtk_widget_add_css_class(h1, "heading"); gtk_widget_add_css_class(h2, "heading");
  gtk_box_append(GTK_BOX(hdr), h1); gtk_box_append(GTK_BOX(hdr), h2);
  gtk_widget_set_margin_top(hdr, 6);
  gtk_box_append(GTK_BOX(body), hdr);
  b->list = gtk_list_box_new();
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(b->list), GTK_SELECTION_NONE);
  GtkWidget *sw = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), b->list);
  gtk_widget_set_vexpand(sw, TRUE);
  gtk_widget_set_size_request(sw, -1, 260);
  gtk_box_append(GTK_BOX(body), sw);
  b->status = xp_dialog_label(body, "", "dim-label");
  xp_dialog_button(b->dlg, "Cancel", FALSE, G_CALLBACK(br_cancel), b);
  b->apply = xp_dialog_button(b->dlg, "Rename", TRUE, G_CALLBACK(br_apply), b);
  GtkWidget *ws[] = {b->find, b->repl};
  for (int i = 0; i < 2; i++) g_signal_connect(ws[i], "notify::text", G_CALLBACK(sync_later), b);
  GtkWidget *cs[] = {b->regex, b->all, b->cased};
  for (int i = 0; i < 3; i++) g_signal_connect(cs[i], "notify::active", G_CALLBACK(sync_later), b);
  g_signal_connect(b->part, "notify::selected", G_CALLBACK(sync_later), b);
  g_signal_connect(b->fmt, "notify::selected", G_CALLBACK(sync_later), b);
  g_signal_connect(b->start, "notify::value", G_CALLBACK(sync_later), b);
  g_signal_connect(b->pad, "notify::value", G_CALLBACK(sync_later), b);
  g_signal_connect(b->start, "notify::text", G_CALLBACK(sync_later), b);
  g_signal_connect(b->pad, "notify::text", G_CALLBACK(sync_later), b);
  sync_now(b);
  gtk_window_present(GTK_WINDOW(b->dlg));
  gtk_widget_grab_focus(b->find);
}
