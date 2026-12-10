#include "xplora.h"
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <glib/gstdio.h>

#define NOFOLLOW G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS

typedef enum { J_COPY, J_MOVE, J_TRASH, J_DELETE, J_RESTORE, J_EMPTY } JKind;
typedef enum { A_NONE = -1, A_REPLACE = 0, A_SKIP = 1, A_KEEP = 2, A_CANCEL = 3 } Answer;
typedef enum { U_COPY, U_MOVE, U_RENAME, U_NEW, U_TRASH, U_LINK, U_CREATED } UKind;

typedef struct {
  UKind kind;
  GPtrArray *a, *b;     /* GFile*: sources / results */
} Undo;

typedef struct {
  JKind kind;
  GPtrArray *src, *dst;           /* GFile*, dst = full target paths (same length) or NULL */
  GFile *dest_dir;
  XpWindow *w;
  GCancellable *cancel;
  GMutex lock;
  GCond cond;
  guint64 total_bytes, done_bytes;
  guint total_files, done_files;
  char *current;
  gint64 start;
  Answer answer, all_answer;
  gboolean apply_all;
  GFile *conf_src, *conf_dst;
  GPtrArray *res_src, *res_dst;   /* what really happened, for undo and selection */
  GPtrArray *failed_trash;        /* GFile* that could not be trashed */
  GString *errors;
  guint missed;                 /* items not copied: errors, skipped ones. Worker only */
  gboolean record_undo, from_undo;
  UKind undo_kind;
  GtkWidget *pwin, *bar, *l1, *l2, *l3;
  guint timer, show_src;
  gint64 ask_t;                 /* when the conflict dialog opened, to pause speed and ETA */
  gboolean done;
} Job;

static GQueue undo_q = G_QUEUE_INIT, redo_q = G_QUEUE_INIT;

static void undo_free(Undo *u) {
  if (u->a) g_ptr_array_unref(u->a);
  if (u->b) g_ptr_array_unref(u->b);
  g_free(u);
}

static void push_undo(UKind k, GPtrArray *a, GPtrArray *b, gboolean clear_redo) {
  Undo *u = g_new0(Undo, 1);
  u->kind = k;
  u->a = a ? g_ptr_array_ref(a) : NULL;
  u->b = b ? g_ptr_array_ref(b) : NULL;
  g_queue_push_head(&undo_q, u);
  while (g_queue_get_length(&undo_q) > 50) undo_free(g_queue_pop_tail(&undo_q));
  if (clear_redo) { while (!g_queue_is_empty(&redo_q)) undo_free(g_queue_pop_head(&redo_q)); }
}

gboolean xp_ops_can_undo(void) { return !g_queue_is_empty(&undo_q); }

static GPtrArray *files_array(void) { return g_ptr_array_new_with_free_func(g_object_unref); }

static gboolean window_alive(XpWindow *w) { return w && g_list_find(xp_windows(), w) != NULL; }

static GtkWindow *parent_win(XpWindow *w) { return window_alive(w) ? GTK_WINDOW(w->win) : NULL; }

static void reload_trash_tabs(void) {
  GPtrArray *a = xp_all_tabs();
  for (guint i = 0; i < a->len; i++) { XpTab *t = a->pdata[i]; if (t->is_trash) xp_tab_reload(t); }
  g_ptr_array_free(a, TRUE);
}

/* remote folders (sftp, ftp, smb, dav) have no inotify monitor: reload tabs showing them */
static void reload_remote_tabs(GFile *dir) {
  if (!dir || g_file_is_native(dir)) return;
  GPtrArray *a = xp_all_tabs();
  for (guint i = 0; i < a->len; i++) {
    XpTab *t = a->pdata[i];
    if (!t->loc || !xp_net_is_remote(t->loc)) continue;
    GFile *f = g_file_new_for_uri(t->loc);
    if (g_file_equal(f, dir)) xp_tab_reload(t);
    g_object_unref(f);
  }
  g_ptr_array_free(a, TRUE);
}

/* select new items in the tab showing their folder */
static void select_in_tabs(GPtrArray *files, gboolean rename) {
  if (!files || !files->len) return;
  GFile *par = g_file_get_parent(files->pdata[0]);
  if (!par) return;
  char *pu = g_file_get_uri(par);
  for (GList *l = xp_windows(); l; l = l->next) {
    XpWindow *w = l->data;
    if (w->cur && w->cur->loc && !strcmp(w->cur->loc, pu)) {
      GString *names = g_string_new(NULL);
      for (guint i = 0; i < files->len; i++) {
        char *b = g_file_get_basename(files->pdata[i]);
        g_string_append_printf(names, "%s|", b);
        g_free(b);
      }
      /* items appear through the folder monitor; select now and also later */
      g_free(w->cur->select_name);
      w->cur->select_name = g_file_get_basename(files->pdata[0]);
      w->cur->rename_after = rename;
      xp_tab_select_names(w->cur, names->str);
      g_string_free(names, TRUE);
    }
  }
  g_free(pu);
  g_object_unref(par);
}

/* --------------------------------------------------------- conflicts */
static gboolean ask_conflict_idle(gpointer d);
static gboolean progress_show(gpointer d);

static Answer conflict(Job *j, GFile *src, GFile *dst) {
  if (j->apply_all) return j->all_answer;
  g_mutex_lock(&j->lock);
  j->conf_src = src; j->conf_dst = dst; j->answer = A_NONE;
  g_idle_add(ask_conflict_idle, j);
  while (j->answer == A_NONE) g_cond_wait(&j->cond, &j->lock);
  Answer a = j->answer;
  g_mutex_unlock(&j->lock);
  if (a == A_CANCEL) g_cancellable_cancel(j->cancel);
  return a;
}

typedef struct { Job *j; GtkWidget *win, *check; } Conf;

static void conf_answer(GtkButton *b, Conf *c) {
  Answer a = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "answer"));
  g_mutex_lock(&c->j->lock);
  if (gtk_check_button_get_active(GTK_CHECK_BUTTON(c->check)) && a != A_CANCEL) {
    c->j->apply_all = TRUE; c->j->all_answer = a;
  }
  c->j->answer = a;
  g_cond_signal(&c->j->cond);
  g_mutex_unlock(&c->j->lock);
  gtk_window_destroy(GTK_WINDOW(c->win));
}

static gboolean conf_close(GtkWindow *w, Conf *c) {
  g_mutex_lock(&c->j->lock);
  if (c->j->answer == A_NONE) { c->j->answer = A_SKIP; g_cond_signal(&c->j->cond); }
  g_mutex_unlock(&c->j->lock);
  return FALSE;
}

/* dialog gone: time spent asking does not count for speed, bring progress back */
static void conf_destroyed(GtkWidget *w, Conf *c) {
  Job *j = c->j;
  g_mutex_lock(&j->lock);   /* went away unanswered: never leave the worker waiting */
  if (j->answer == A_NONE) { j->answer = A_CANCEL; g_cond_signal(&j->cond); }
  g_mutex_unlock(&j->lock);
  if (j->ask_t) { j->start += g_get_monotonic_time() - j->ask_t; j->ask_t = 0; }
  if (!j->done) {
    if (j->pwin) gtk_widget_set_visible(j->pwin, TRUE);
    else if (!j->show_src) j->show_src = g_timeout_add(400, progress_show, j);
  }
  g_free(c);
}

static GtkWidget *file_box(GFile *f, const char *title) {
  GtkWidget *b = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  GtkWidget *t = gtk_label_new(title);
  gtk_widget_add_css_class(t, "dim-label");
  gtk_label_set_xalign(GTK_LABEL(t), 0);
  gtk_box_append(GTK_BOX(b), t);
  GFileInfo *i = g_file_query_info(f, "standard::size,time::modified,standard::type", NOFOLLOW, NULL, NULL);
  if (i) {
    char *sz = g_file_info_get_file_type(i) == G_FILE_TYPE_DIRECTORY ? g_strdup("Folder") : xp_format_bytes_exact(g_file_info_get_size(i));
    char *dt = xp_format_time(g_file_info_get_attribute_uint64(i, "time::modified"));
    char *s = g_strdup_printf("%s\nModified %s", sz, dt);
    GtkWidget *l = gtk_label_new(s);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_box_append(GTK_BOX(b), l);
    g_free(s); g_free(sz); g_free(dt);
    g_object_unref(i);
  }
  return b;
}

static gboolean ask_conflict_idle(gpointer d) {
  Job *j = d;
  Conf *c = g_new0(Conf, 1);
  c->j = j;
  c->win = gtk_window_new();
  gtk_widget_add_css_class(c->win, "xp-dialog");
  gtk_window_set_title(GTK_WINDOW(c->win), "Replace or skip files");
  gtk_window_set_modal(GTK_WINDOW(c->win), TRUE);
  if (parent_win(j->w)) gtk_window_set_transient_for(GTK_WINDOW(c->win), parent_win(j->w));
  gtk_window_set_resizable(GTK_WINDOW(c->win), FALSE);
  GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_set_margin_start(v, 18); gtk_widget_set_margin_end(v, 18);
  gtk_widget_set_margin_top(v, 16); gtk_widget_set_margin_bottom(v, 16);
  char *bn = g_file_get_basename(j->conf_dst);
  char *dir = NULL; GFile *p = g_file_get_parent(j->conf_dst);
  if (p) { dir = xp_file_display_path(p); g_object_unref(p); }
  char *msg = g_strdup_printf("The destination already has an item named \"%s\"", bn);
  GtkWidget *l = gtk_label_new(msg);
  gtk_widget_add_css_class(l, "xp-big");
  gtk_label_set_wrap(GTK_LABEL(l), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(l), 50);
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_box_append(GTK_BOX(v), l);
  GtkWidget *l2 = gtk_label_new(dir);
  gtk_widget_add_css_class(l2, "dim-label");
  gtk_label_set_xalign(GTK_LABEL(l2), 0);
  gtk_box_append(GTK_BOX(v), l2);
  GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24);
  gtk_box_append(GTK_BOX(h), file_box(j->conf_src, "New item"));
  gtk_box_append(GTK_BOX(h), file_box(j->conf_dst, "Existing item"));
  gtk_box_append(GTK_BOX(v), h);
  c->check = gtk_check_button_new_with_label("Do this for all conflicts");
  gtk_box_append(GTK_BOX(v), c->check);
  GtkWidget *bb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_halign(bb, GTK_ALIGN_END);
  const char *labels[] = {"Replace", "Skip", "Keep both", "Cancel"};
  for (int i = 0; i < 4; i++) {
    GtkWidget *b = gtk_button_new_with_label(labels[i]);
    if (i == 0) gtk_widget_add_css_class(b, "xp-accent");
    g_object_set_data(G_OBJECT(b), "answer", GINT_TO_POINTER(i));
    g_signal_connect(b, "clicked", G_CALLBACK(conf_answer), c);
    gtk_box_append(GTK_BOX(bb), b);
  }
  gtk_box_append(GTK_BOX(v), bb);
  gtk_window_set_child(GTK_WINDOW(c->win), v);
  g_signal_connect(c->win, "close-request", G_CALLBACK(conf_close), c);
  g_signal_connect(c->win, "destroy", G_CALLBACK(conf_destroyed), c);
  /* the question matters more than the progress: hold the progress window back */
  j->ask_t = g_get_monotonic_time();
  if (j->show_src) { g_source_remove(j->show_src); j->show_src = 0; }
  if (j->pwin) gtk_widget_set_visible(j->pwin, FALSE);
  gtk_window_present(GTK_WINDOW(c->win));
  g_free(bn); g_free(dir); g_free(msg);
  return G_SOURCE_REMOVE;
}

/* --------------------------------------------------------- workers */
static void set_current(Job *j, GFile *f) {
  char *n = g_file_get_basename(f);
  g_mutex_lock(&j->lock);
  g_free(j->current); j->current = n;
  g_mutex_unlock(&j->lock);
}

static void add_error(Job *j, GFile *f, const GError *e) {
  char *p = xp_file_display_path(f);
  j->missed++;
  g_mutex_lock(&j->lock);
  if (j->errors->len < 4000) g_string_append_printf(j->errors, "%s: %s\n", p, e ? e->message : "failed");
  g_mutex_unlock(&j->lock);
  g_free(p);
}

static void scan(Job *j, GFile *f) {
  if (g_cancellable_is_cancelled(j->cancel)) return;
  GFileInfo *i = g_file_query_info(f, "standard::type,standard::size", NOFOLLOW, j->cancel, NULL);
  if (!i) return;
  j->total_files++;
  if (g_file_info_get_file_type(i) == G_FILE_TYPE_DIRECTORY) {
    GFileEnumerator *en = g_file_enumerate_children(f, "standard::name,standard::type,standard::size", NOFOLLOW, j->cancel, NULL);
    if (en) {
      GFileInfo *ci; GFile *cf;
      while (g_file_enumerator_iterate(en, &ci, &cf, j->cancel, NULL) && ci) {
        if (g_file_info_get_file_type(ci) == G_FILE_TYPE_DIRECTORY) scan(j, cf);
        else { j->total_files++; j->total_bytes += g_file_info_get_size(ci); }
      }
      g_object_unref(en);
    }
  } else j->total_bytes += g_file_info_get_size(i);
  g_object_unref(i);
}

typedef struct { Job *j; guint64 base; } Prog;
static void copy_progress(goffset cur, goffset total, gpointer d) {
  Prog *p = d;
  p->j->done_bytes = p->base + cur;
}

static gboolean delete_rec(Job *j, GFile *f, GError **err) {
  GFileInfo *i = g_file_query_info(f, "standard::type", NOFOLLOW, j->cancel, err);
  if (!i) return FALSE;
  gboolean ok = TRUE;
  if (g_file_info_get_file_type(i) == G_FILE_TYPE_DIRECTORY) {
    GFileEnumerator *en = g_file_enumerate_children(f, "standard::name", NOFOLLOW, j->cancel, err);
    if (!en) { g_object_unref(i); return FALSE; }
    GFileInfo *ci; GFile *cf;
    while (ok && g_file_enumerator_iterate(en, &ci, &cf, j->cancel, err) && ci) ok = delete_rec(j, cf, err);
    g_object_unref(en);
    if (err && *err) ok = FALSE;
  }
  g_object_unref(i);
  if (ok) { set_current(j, f); ok = g_file_delete(f, j->cancel, err); j->done_files++; }
  return ok;
}

static gboolean copy_item(Job *j, GFile *src, GFile *dst, gboolean top);

/* top_children: the folder was already there, so undo must only take back what was added */
static gboolean copy_rec(Job *j, GFile *src, GFile *dst, gboolean overwrite, gboolean top_children) {
  GError *e = NULL;
  GFileInfo *i = g_file_query_info(src, "standard::type,standard::size,standard::symlink-target", NOFOLLOW, j->cancel, &e);
  if (!i) { add_error(j, src, e); g_clear_error(&e); return !g_cancellable_is_cancelled(j->cancel); }
  GFileType t = g_file_info_get_file_type(i);
  set_current(j, src);
  gboolean ok = TRUE;
  if (t == G_FILE_TYPE_DIRECTORY) {
    if (!g_file_make_directory(dst, j->cancel, &e)) {
      if (!g_error_matches(e, G_IO_ERROR, G_IO_ERROR_EXISTS)) { add_error(j, dst, e); g_clear_error(&e); g_object_unref(i); return TRUE; }
      g_clear_error(&e);
    }
    GFileEnumerator *en = g_file_enumerate_children(src, "standard::name", NOFOLLOW, j->cancel, &e);
    if (!en) { add_error(j, src, e); g_clear_error(&e); }
    else {
      GFileInfo *ci; GFile *cf;
      while (g_file_enumerator_iterate(en, &ci, &cf, j->cancel, &e) && ci) {
        GFile *cd = g_file_get_child(dst, g_file_info_get_name(ci));
        ok = copy_item(j, cf, cd, top_children);
        g_object_unref(cd);
        if (!ok) break;
      }
      if (e) { add_error(j, src, e); g_clear_error(&e); }
      g_object_unref(en);
    }
    g_file_copy_attributes(src, dst, G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_ALL_METADATA, NULL, NULL);
    j->done_files++;
  } else if (t == G_FILE_TYPE_SYMBOLIC_LINK) {
    const char *lt = g_file_info_get_symlink_target(i);
    if (overwrite) g_file_delete(dst, NULL, NULL);
    if (!g_file_make_symbolic_link(dst, lt ? lt : "", j->cancel, &e)) { add_error(j, src, e); g_clear_error(&e); }
    j->done_files++;
  } else if (t == G_FILE_TYPE_SPECIAL) {
    GError *se = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "special file (socket, pipe or device) skipped");
    add_error(j, src, se); g_error_free(se);
    j->done_files++;
  } else {
    Prog p = {j, j->done_bytes};
    GFileCopyFlags fl = G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_ALL_METADATA | (overwrite ? G_FILE_COPY_OVERWRITE : 0);
    if (!g_file_copy(src, dst, fl, j->cancel, copy_progress, &p, &e)) {
      if (g_error_matches(e, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED) && (fl & G_FILE_COPY_ALL_METADATA)) {
        /* e.g. vfat can't take unix owners: retry without metadata */
        g_clear_error(&e);
        if (!g_file_copy(src, dst, (fl & ~G_FILE_COPY_ALL_METADATA) | G_FILE_COPY_OVERWRITE, j->cancel, copy_progress, &p, &e) &&
            !g_error_matches(e, G_IO_ERROR, G_IO_ERROR_CANCELLED)) add_error(j, src, e);
      } else if (!g_error_matches(e, G_IO_ERROR, G_IO_ERROR_CANCELLED)) add_error(j, src, e);
      g_clear_error(&e);
    }
    j->done_bytes = p.base + g_file_info_get_size(i);
    j->done_files++;
  }
  g_object_unref(i);
  return ok && !g_cancellable_is_cancelled(j->cancel);
}

static gboolean is_dir_nofollow(GFile *f) {
  return g_file_query_file_type(f, NOFOLLOW, NULL) == G_FILE_TYPE_DIRECTORY;
}

/* resolves a conflict on dst; returns FALSE to skip; may change *dst */
static gboolean resolve(Job *j, GFile *src, GFile **dst, gboolean *overwrite) {
  *overwrite = FALSE;
  if (!g_file_query_exists(*dst, NULL) && g_file_query_file_type(*dst, NOFOLLOW, NULL) == G_FILE_TYPE_UNKNOWN) return TRUE;
  if (is_dir_nofollow(src) && is_dir_nofollow(*dst)) return TRUE;   /* merge folders, like Windows */
  Answer a = conflict(j, src, *dst);
  if (a == A_SKIP || a == A_CANCEL) return FALSE;
  if (a == A_KEEP) {
    GFile *p = g_file_get_parent(*dst);
    char *bn = g_file_get_basename(*dst);
    char *nn = xp_unique_name(p, bn);
    GFile *nd = g_file_get_child(p, nn);
    g_object_unref(*dst); *dst = nd;
    g_free(bn); g_free(nn); g_object_unref(p);
    return TRUE;
  }
  /* replace: a file can't overwrite a folder or the other way round */
  if (is_dir_nofollow(src) != is_dir_nofollow(*dst)) {
    GError *e = NULL;
    if (!delete_rec(j, *dst, &e)) { add_error(j, *dst, e); g_clear_error(&e); return FALSE; }
  } else *overwrite = TRUE;
  return TRUE;
}

static gboolean copy_item(Job *j, GFile *src, GFile *dst_in, gboolean top) {
  if (g_cancellable_is_cancelled(j->cancel)) return FALSE;
  GFile *dst = g_object_ref(dst_in);
  gboolean ow = FALSE;
  if (!resolve(j, src, &dst, &ow)) { j->missed++; g_object_unref(dst); return !g_cancellable_is_cancelled(j->cancel); }
  gboolean merged = top && is_dir_nofollow(src) && is_dir_nofollow(dst);
  gboolean r = copy_rec(j, src, dst, ow, merged);
  if (top && !merged && g_file_query_file_type(dst, NOFOLLOW, NULL) != G_FILE_TYPE_UNKNOWN) { g_ptr_array_add(j->res_src, g_object_ref(src)); g_ptr_array_add(j->res_dst, g_object_ref(dst)); }
  g_object_unref(dst);
  return r;
}

static gboolean move_item(Job *j, GFile *src, GFile *dst_in, gboolean top) {
  if (g_cancellable_is_cancelled(j->cancel)) return FALSE;
  if (g_file_equal(src, dst_in)) return TRUE;
  GFile *dst = g_object_ref(dst_in);
  gboolean ow = FALSE;
  if (!resolve(j, src, &dst, &ow)) { j->missed++; g_object_unref(dst); return !g_cancellable_is_cancelled(j->cancel); }
  GError *e = NULL;
  set_current(j, src);
  gboolean merged = is_dir_nofollow(src) && g_file_query_exists(dst, NULL) && is_dir_nofollow(dst);
  gboolean ok;
  if (merged) {
    /* move children one by one into the existing folder */
    GFileEnumerator *en = g_file_enumerate_children(src, "standard::name", NOFOLLOW, j->cancel, &e);
    ok = en != NULL;
    if (en) {
      GFileInfo *ci; GFile *cf;
      while (g_file_enumerator_iterate(en, &ci, &cf, j->cancel, &e) && ci) {
        GFile *cd = g_file_get_child(dst, g_file_info_get_name(ci));
        gboolean r = move_item(j, cf, cd, top);
        g_object_unref(cd);
        if (!r) break;
      }
      g_object_unref(en);
    }
    if (e) { add_error(j, src, e); g_clear_error(&e); }
    g_file_delete(src, NULL, NULL);   /* only works if it became empty */
  } else {
    ok = g_file_move(src, dst, G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_ALL_METADATA | G_FILE_COPY_NO_FALLBACK_FOR_MOVE |
                     (ow ? G_FILE_COPY_OVERWRITE : 0), j->cancel, NULL, NULL, &e);
    if (!ok && (g_error_matches(e, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED) || g_error_matches(e, G_IO_ERROR, G_IO_ERROR_WOULD_RECURSE))) {
      /* another file system: copy, then delete the source */
      g_clear_error(&e);
      /* the source goes only when every last item made it across */
      guint before = j->missed;
      copy_rec(j, src, dst, ow, FALSE);
      ok = j->missed == before && !g_cancellable_is_cancelled(j->cancel);
      if (ok && !delete_rec(j, src, &e)) {
        if (!g_error_matches(e, G_IO_ERROR, G_IO_ERROR_CANCELLED)) add_error(j, src, e);
        g_clear_error(&e);
      }
    } else if (!ok) {
      if (!g_error_matches(e, G_IO_ERROR, G_IO_ERROR_CANCELLED)) add_error(j, src, e);
      g_clear_error(&e);
    } else j->done_files++;
  }
  if (top && ok && !merged) { g_ptr_array_add(j->res_src, g_object_ref(src)); g_ptr_array_add(j->res_dst, g_object_ref(dst)); }
  g_object_unref(dst);
  return !g_cancellable_is_cancelled(j->cancel);
}

static GFile *copy_target(Job *j, GFile *src, guint idx) {
  if (j->dst && idx < j->dst->len) return g_object_ref(j->dst->pdata[idx]);
  char *bn = g_file_get_basename(src);
  GFile *par = g_file_get_parent(src);
  GFile *t;
  if (j->kind == J_COPY && par && g_file_equal(par, j->dest_dir)) {
    /* copy into the same folder: "name - Copy.ext" like Windows */
    const char *dot = strrchr(bn, '.');
    if (!dot || dot == bn || is_dir_nofollow(src)) dot = bn + strlen(bn);
    char *base = g_strndup(bn, dot - bn);
    char *nm = g_strdup_printf("%s - Copy%s", base, dot);
    char *un = xp_unique_name(j->dest_dir, nm);
    t = g_file_get_child(j->dest_dir, un);
    g_free(base); g_free(nm); g_free(un);
  } else t = g_file_get_child(j->dest_dir, bn);
  if (par) g_object_unref(par);
  g_free(bn);
  return t;
}

/* trash dirs: home trash plus $topdir/.Trash-uid on other drives */
static GPtrArray *trash_dirs(void) {
  GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
  g_ptr_array_add(a, g_build_filename(g_get_user_data_dir(), "Trash", NULL));
  GPtrArray *d = xp_drives_list();
  char *uid = g_strdup_printf("%u", getuid());
  for (guint i = 0; i < d->len; i++) {
    XpDrive *dr = d->pdata[i];
    if (strstr(dr->mount, "://")) continue;
    char *t1 = g_strdup_printf("%s/.Trash-%s", strcmp(dr->mount, "/") ? dr->mount : "", uid);
    char *t2 = g_build_filename(dr->mount, ".Trash", uid, NULL);
    if (g_file_test(t1, G_FILE_TEST_IS_DIR)) g_ptr_array_add(a, t1); else g_free(t1);
    if (g_file_test(t2, G_FILE_TEST_IS_DIR)) g_ptr_array_add(a, t2); else g_free(t2);
  }
  g_free(uid);
  g_ptr_array_free(d, TRUE);
  return a;
}

/* info file belonging to a file inside some Trash/files/ */
static char *trashinfo_for(GFile *f) {
  char *p = g_file_get_path(f);
  if (!p) return NULL;
  char *dir = g_path_get_dirname(p), *bn = g_path_get_basename(p);
  char *r = NULL;
  if (g_str_has_suffix(dir, "/files")) {
    char *root = g_path_get_dirname(dir);
    char *nm = g_strconcat(bn, ".trashinfo", NULL);
    r = g_build_filename(root, "info", nm, NULL);
    g_free(root); g_free(nm);
    if (!g_file_test(r, G_FILE_TEST_EXISTS)) g_clear_pointer(&r, g_free);
  }
  g_free(p); g_free(dir); g_free(bn);
  return r;
}

static gboolean parse_trashinfo(const char *info, const char *trash_root, char **orig, char **date) {
  GKeyFile *k = g_key_file_new();
  gboolean ok = g_key_file_load_from_file(k, info, 0, NULL);
  *orig = NULL; *date = NULL;
  if (ok) {
    char *p = g_key_file_get_string(k, "Trash Info", "Path", NULL);
    *date = g_key_file_get_string(k, "Trash Info", "DeletionDate", NULL);
    if (p) {
      char *un = g_uri_unescape_string(p, NULL);
      if (!un) un = g_strdup(p);
      if (un[0] != '/') {
        /* relative to the top dir of the drive */
        char *top = g_path_get_dirname(trash_root);
        if (g_str_has_suffix(trash_root, "/.Trash") == FALSE && strstr(trash_root, "/.Trash/")) {
          char *t2 = g_path_get_dirname(top); g_free(top); top = t2;
        }
        *orig = g_build_filename(top, un, NULL);
        g_free(top); g_free(un);
      } else *orig = un;
      g_free(p);
    }
  }
  g_key_file_free(k);
  return *orig != NULL;
}

/* finds the newest trashed copy of path */
static GFile *find_in_trash(const char *path, char **info_out) {
  GPtrArray *dirs = trash_dirs();
  GFile *best = NULL; char *best_date = NULL;
  *info_out = NULL;
  for (guint i = 0; i < dirs->len; i++) {
    char *idir = g_build_filename(dirs->pdata[i], "info", NULL);
    GDir *d = g_dir_open(idir, 0, NULL);
    if (d) {
      const char *n;
      while ((n = g_dir_read_name(d))) {
        if (!g_str_has_suffix(n, ".trashinfo")) continue;
        char *ip = g_build_filename(idir, n, NULL);
        char *orig, *date;
        if (parse_trashinfo(ip, dirs->pdata[i], &orig, &date) && !strcmp(orig, path) &&
            (!best_date || g_strcmp0(date, best_date) > 0)) {
          char *fn = g_strndup(n, strlen(n) - strlen(".trashinfo"));
          char *fp = g_build_filename(dirs->pdata[i], "files", fn, NULL);
          if (best) g_object_unref(best);
          best = g_file_new_for_path(fp);
          g_free(best_date); best_date = g_strdup(date);
          g_free(*info_out); *info_out = g_strdup(ip);
          g_free(fn); g_free(fp);
        }
        g_free(orig); g_free(date); g_free(ip);
      }
      g_dir_close(d);
    }
    g_free(idir);
  }
  g_free(best_date);
  g_ptr_array_free(dirs, TRUE);
  return best;
}

static void job_thread(GTask *task, gpointer src_obj, gpointer data, GCancellable *c) {
  Job *j = data;
  GError *e = NULL;
  switch (j->kind) {
  case J_COPY:
    for (guint i = 0; i < j->src->len; i++) scan(j, j->src->pdata[i]);
    for (guint i = 0; i < j->src->len && !g_cancellable_is_cancelled(j->cancel); i++) {
      GFile *s = j->src->pdata[i];
      GFile *t = copy_target(j, s, i);
      if (!j->dst && (g_file_equal(t, s) || g_file_equal(j->dest_dir, s) || g_file_has_prefix(j->dest_dir, s))) {
        GError *se = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "The destination folder is a subfolder of the source folder.");
        add_error(j, s, se); g_error_free(se);
      } else copy_item(j, s, t, TRUE);
      g_object_unref(t);
    }
    break;
  case J_MOVE: {
    /* scan only what must really be copied (other drives) */
    for (guint i = 0; i < j->src->len; i++) {
      GFile *s = j->src->pdata[i];
      GFile *d = j->dst ? j->dst->pdata[i] : j->dest_dir;
      GFile *dp = j->dst ? g_file_get_parent(d) : g_object_ref(d);
      GFileInfo *a = g_file_query_info(s, "id::filesystem", NOFOLLOW, NULL, NULL);
      GFileInfo *b = dp ? g_file_query_info(dp, "id::filesystem", 0, NULL, NULL) : NULL;
      if (!a || !b || g_strcmp0(g_file_info_get_attribute_string(a, "id::filesystem"),
                                g_file_info_get_attribute_string(b, "id::filesystem"))) scan(j, s);
      else j->total_files++;
      if (a) g_object_unref(a);
      if (b) g_object_unref(b);
      if (dp) g_object_unref(dp);
    }
    for (guint i = 0; i < j->src->len && !g_cancellable_is_cancelled(j->cancel); i++) {
      GFile *s = j->src->pdata[i];
      if (!j->dst && (g_file_has_prefix(j->dest_dir, s) || g_file_equal(j->dest_dir, s))) {
        GError *se = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "The destination folder is a subfolder of the source folder.");
        add_error(j, s, se); g_error_free(se); continue;
      }
      GFile *t = copy_target(j, s, i);
      if (j->dst) {   /* undo: the folder it came from may be gone */
        GFile *par = g_file_get_parent(t);
        if (par) { g_file_make_directory_with_parents(par, NULL, NULL); g_object_unref(par); }
      }
      move_item(j, s, t, TRUE);
      g_object_unref(t);
    }
    break;
  }
  case J_TRASH:
    j->total_files = j->src->len;
    for (guint i = 0; i < j->src->len && !g_cancellable_is_cancelled(j->cancel); i++) {
      GFile *s = j->src->pdata[i];
      set_current(j, s);
      if (g_file_trash(s, j->cancel, &e)) g_ptr_array_add(j->res_src, g_object_ref(s));
      /* no Recycle Bin on that drive: offer deleting for good. Real errors are reported */
      else if (g_error_matches(e, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED) || g_error_matches(e, G_IO_ERROR, G_IO_ERROR_FAILED))
        g_ptr_array_add(j->failed_trash, g_object_ref(s));
      else if (!g_error_matches(e, G_IO_ERROR, G_IO_ERROR_CANCELLED)) add_error(j, s, e);
      g_clear_error(&e);
      j->done_files++;
    }
    break;
  case J_DELETE:
    for (guint i = 0; i < j->src->len; i++) scan(j, j->src->pdata[i]);
    for (guint i = 0; i < j->src->len && !g_cancellable_is_cancelled(j->cancel); i++) {
      GFile *s = j->src->pdata[i];
      char *info = trashinfo_for(s);
      if (!delete_rec(j, s, &e)) { if (!g_error_matches(e, G_IO_ERROR, G_IO_ERROR_CANCELLED)) add_error(j, s, e); g_clear_error(&e); }
      else { g_ptr_array_add(j->res_src, g_object_ref(s)); if (info) g_unlink(info); }
      g_free(info);
    }
    break;
  case J_RESTORE:
    j->total_files = j->src->len;
    for (guint i = 0; i < j->src->len && !g_cancellable_is_cancelled(j->cancel); i++) {
      GFile *s = j->src->pdata[i], *d = j->dst->pdata[i];
      char *info = trashinfo_for(s);
      GFile *par = g_file_get_parent(d);
      if (par) { g_file_make_directory_with_parents(par, NULL, NULL); g_object_unref(par); }
      guint before = j->res_src->len;
      move_item(j, s, d, TRUE);
      if (j->res_src->len > before && info) g_unlink(info);
      g_free(info);
    }
    break;
  case J_EMPTY: {
    GPtrArray *dirs = trash_dirs();
    for (guint i = 0; i < dirs->len; i++) {
      char *fd = g_build_filename(dirs->pdata[i], "files", NULL);
      GFile *f = g_file_new_for_path(fd);
      scan(j, f);
      g_object_unref(f); g_free(fd);
    }
    for (guint i = 0; i < dirs->len && !g_cancellable_is_cancelled(j->cancel); i++) {
      const char *subs[] = {"files", "info", "expunged"};
      for (int k = 0; k < 3; k++) {
        char *fd = g_build_filename(dirs->pdata[i], subs[k], NULL);
        GFile *f = g_file_new_for_path(fd);
        GFileEnumerator *en = g_file_enumerate_children(f, "standard::name", NOFOLLOW, j->cancel, NULL);
        if (en) {
          GFileInfo *ci; GFile *cf;
          while (g_file_enumerator_iterate(en, &ci, &cf, j->cancel, NULL) && ci)
            if (!delete_rec(j, cf, &e)) {
              if (!g_error_matches(e, G_IO_ERROR, G_IO_ERROR_CANCELLED)) add_error(j, cf, e);
              g_clear_error(&e);
            }
          g_object_unref(en);
        }
        g_object_unref(f); g_free(fd);
      }
    }
    g_ptr_array_free(dirs, TRUE);
    break;
  }
  }
  g_task_return_boolean(task, TRUE);
}

/* --------------------------------------------------------- progress UI */
static const char *verb(Job *j) {
  switch (j->kind) {
  case J_COPY: return "Copying";
  case J_MOVE: return "Moving";
  case J_TRASH: return "Moving to the Recycle Bin";
  case J_DELETE: return "Deleting";
  case J_RESTORE: return "Restoring";
  case J_EMPTY: return "Emptying the Recycle Bin";
  }
  return "";
}

static gboolean progress_tick(gpointer d) {
  Job *j = d;
  if (!j->pwin) return G_SOURCE_REMOVE;
  double frac = j->total_bytes ? (double)j->done_bytes / j->total_bytes :
                j->total_files ? (double)j->done_files / j->total_files : 0;
  gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(j->bar), CLAMP(frac, 0, 1));
  double secs = (g_get_monotonic_time() - j->start) / 1e6;
  char *line;
  if (j->total_bytes) {
    char *a = xp_format_size(j->done_bytes), *b = xp_format_size(j->total_bytes);
    double speed = secs > 0.2 ? j->done_bytes / secs : 0;
    char *sp = xp_format_size((guint64)speed);
    double left = speed > 1 && j->total_bytes > j->done_bytes ? (j->total_bytes - j->done_bytes) / speed : 0;
    char *tl = left > 3600 ? g_strdup_printf("about %.0f hours left", left / 3600) :
               left > 60 ? g_strdup_printf("about %.0f minutes left", left / 60) :
               left > 0 ? g_strdup_printf("about %.0f seconds left", left) : g_strdup("");
    line = g_strdup_printf("%.0f%% complete, %s of %s%s%s%s%s", frac * 100, a, b,
                           speed > 1 ? ", " : "", speed > 1 ? sp : "", speed > 1 ? "/s" : "", *tl ? ", " : "");
    char *full = g_strconcat(line, tl, NULL); g_free(line); line = full;
    g_free(a); g_free(b); g_free(sp); g_free(tl);
  } else line = g_strdup_printf("%.0f%% complete, %u of %u items", frac * 100, j->done_files, j->total_files);
  gtk_label_set_text(GTK_LABEL(j->l2), line);
  g_free(line);
  g_mutex_lock(&j->lock);
  gtk_label_set_text(GTK_LABEL(j->l3), j->current ? j->current : "");
  g_mutex_unlock(&j->lock);
  return G_SOURCE_CONTINUE;
}

static void progress_cancel(GtkButton *b, Job *j) { g_cancellable_cancel(j->cancel); }

static gboolean progress_show(gpointer d) {
  Job *j = d;
  j->show_src = 0;
  if (j->done) return G_SOURCE_REMOVE;
  j->pwin = gtk_window_new();
  gtk_widget_add_css_class(j->pwin, "xp-dialog");
  char *title = g_strdup_printf("%s %u item%s", verb(j), j->src ? j->src->len : 0, j->src && j->src->len == 1 ? "" : "s");
  gtk_window_set_title(GTK_WINDOW(j->pwin), title);
  if (parent_win(j->w)) gtk_window_set_transient_for(GTK_WINDOW(j->pwin), parent_win(j->w));
  gtk_window_set_default_size(GTK_WINDOW(j->pwin), 460, -1);
  gtk_window_set_hide_on_close(GTK_WINDOW(j->pwin), TRUE);
  GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_margin_start(v, 18); gtk_widget_set_margin_end(v, 18);
  gtk_widget_set_margin_top(v, 16); gtk_widget_set_margin_bottom(v, 16);
  char *to = j->dest_dir ? xp_file_display_path(j->dest_dir) : NULL;
  char *t1 = to ? g_strdup_printf("%s to %s", title, to) : g_strdup(title);
  j->l1 = gtk_label_new(t1);
  gtk_label_set_xalign(GTK_LABEL(j->l1), 0);
  gtk_label_set_ellipsize(GTK_LABEL(j->l1), PANGO_ELLIPSIZE_MIDDLE);
  gtk_widget_add_css_class(j->l1, "xp-big");
  j->bar = gtk_progress_bar_new();
  j->l2 = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(j->l2), 0);
  j->l3 = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(j->l3), 0);
  gtk_label_set_ellipsize(GTK_LABEL(j->l3), PANGO_ELLIPSIZE_MIDDLE);
  gtk_widget_add_css_class(j->l3, "dim-label");
  GtkWidget *cb = gtk_button_new_with_label("Cancel");
  gtk_widget_set_halign(cb, GTK_ALIGN_END);
  g_signal_connect(cb, "clicked", G_CALLBACK(progress_cancel), j);
  gtk_box_append(GTK_BOX(v), j->l1);
  gtk_box_append(GTK_BOX(v), j->bar);
  gtk_box_append(GTK_BOX(v), j->l2);
  gtk_box_append(GTK_BOX(v), j->l3);
  gtk_box_append(GTK_BOX(v), cb);
  gtk_window_set_child(GTK_WINDOW(j->pwin), v);
  gtk_window_present(GTK_WINDOW(j->pwin));
  j->timer = g_timeout_add(200, progress_tick, j);
  progress_tick(j);
  g_free(title); g_free(to); g_free(t1);
  return G_SOURCE_REMOVE;
}

/* --------------------------------------------------------- job finish */
typedef struct { XpWindow *w; GPtrArray *files; } TrashAsk;
static void trash_fail_done(GObject *o, GAsyncResult *r, gpointer d) {
  TrashAsk *ta = d;
  if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(o), r, NULL) == 0) {
    GList *l = NULL;
    for (guint i = 0; i < ta->files->len; i++) l = g_list_append(l, ta->files->pdata[i]);
    xp_ops_delete(ta->w, l, FALSE);
    g_list_free(l);
  }
  g_ptr_array_unref(ta->files); g_free(ta);
}

int xp_busy_jobs;

static void job_free(Job *j) {
  if (j->src) g_ptr_array_unref(j->src);
  if (j->dst) g_ptr_array_unref(j->dst);
  if (j->dest_dir) g_object_unref(j->dest_dir);
  g_ptr_array_unref(j->res_src); g_ptr_array_unref(j->res_dst); g_ptr_array_unref(j->failed_trash);
  g_object_unref(j->cancel);
  g_mutex_clear(&j->lock); g_cond_clear(&j->cond);
  g_free(j->current);
  g_string_free(j->errors, TRUE);
  g_free(j);
}

static void job_done(GObject *o, GAsyncResult *res, gpointer d) {
  Job *j = d;
  xp_busy_jobs--;
  j->done = TRUE;
  if (j->show_src) g_source_remove(j->show_src);
  if (j->timer) g_source_remove(j->timer);
  if (j->pwin) gtk_window_destroy(GTK_WINDOW(j->pwin));
  j->pwin = NULL;
  XpWindow *w = window_alive(j->w) ? j->w : (xp_windows() ? xp_windows()->data : NULL);
  if (j->record_undo && j->res_dst->len + j->res_src->len) {
    switch (j->kind) {
    case J_COPY: push_undo(U_COPY, j->res_src, j->res_dst, !j->from_undo); break;
    case J_MOVE: case J_RESTORE: push_undo(j->from_undo ? j->undo_kind : U_MOVE, j->res_src, j->res_dst, !j->from_undo); break;
    case J_TRASH: push_undo(U_TRASH, j->res_src, NULL, !j->from_undo); break;
    default: break;
    }
  }
  if (j->dest_dir && j->res_dst->len) reload_remote_tabs(j->dest_dir);
  if ((j->kind == J_MOVE || j->kind == J_DELETE || j->kind == J_TRASH) && j->res_src->len) {
    GFile *par = g_file_get_parent(j->res_src->pdata[0]);
    if (par) { reload_remote_tabs(par); g_object_unref(par); }
  }
  if ((j->kind == J_COPY || j->kind == J_MOVE) && j->res_dst->len) select_in_tabs(j->res_dst, FALSE);
  if (j->kind == J_TRASH || j->kind == J_RESTORE || j->kind == J_EMPTY || j->kind == J_DELETE) reload_trash_tabs();
  if (j->errors->len && w) {
    GtkAlertDialog *ad = gtk_alert_dialog_new("Some items could not be processed");
    gtk_alert_dialog_set_detail(ad, j->errors->str);
    gtk_alert_dialog_show(ad, parent_win(w));
    g_object_unref(ad);
  } else if (g_cancellable_is_cancelled(j->cancel) && w) xp_toast(w, "Canceled.");
  if (j->failed_trash->len && w) {
    TrashAsk *ta = g_new0(TrashAsk, 1);
    ta->w = w; ta->files = g_ptr_array_ref(j->failed_trash);
    GtkAlertDialog *ad = gtk_alert_dialog_new("%u item%s can't be moved to the Recycle Bin", j->failed_trash->len,
                                              j->failed_trash->len == 1 ? "" : "s");
    gtk_alert_dialog_set_detail(ad, "This drive has no Recycle Bin. Do you want to permanently delete them instead?");
    const char *b[] = {"Delete permanently", "Cancel", NULL};
    gtk_alert_dialog_set_buttons(ad, b);
    gtk_alert_dialog_set_cancel_button(ad, 1);
    gtk_alert_dialog_choose(ad, parent_win(w), NULL, trash_fail_done, ta);
    g_object_unref(ad);
  } else if (j->kind == J_TRASH && j->res_src->len && w)
    xp_toast(w, "%u item%s moved to the Recycle Bin. Ctrl+Z to undo.", j->res_src->len, j->res_src->len == 1 ? "" : "s");
  job_free(j);
}

static Job *job_new(XpWindow *w, JKind k) {
  Job *j = g_new0(Job, 1);
  j->kind = k; j->w = w;
  j->cancel = g_cancellable_new();
  g_mutex_init(&j->lock); g_cond_init(&j->cond);
  j->res_src = files_array(); j->res_dst = files_array(); j->failed_trash = files_array();
  j->errors = g_string_new(NULL);
  j->record_undo = TRUE;
  return j;
}

static void job_run(Job *j) {
  xp_busy_jobs++;
  j->start = g_get_monotonic_time();
  j->show_src = g_timeout_add(400, progress_show, j);
  GTask *task = g_task_new(NULL, NULL, job_done, j);
  g_task_set_task_data(task, j, NULL);   /* job_thread reads it; job_done frees it */
  g_task_run_in_thread(task, job_thread);
  g_object_unref(task);
}

static GPtrArray *list_to_array(GList *files) {
  GPtrArray *a = files_array();
  for (GList *l = files; l; l = l->next) g_ptr_array_add(a, g_object_ref(l->data));
  return a;
}

/* --------------------------------------------------------- public ops */
void xp_ops_copy(XpWindow *w, GList *files, GFile *dest, gboolean move) {
  if (!files || !dest) return;
  Job *j = job_new(w, move ? J_MOVE : J_COPY);
  j->src = list_to_array(files);
  j->dest_dir = g_object_ref(dest);
  job_run(j);
}

static void trash_confirm_done(GObject *o, GAsyncResult *r, gpointer d) {
  Job *j = d;
  if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(o), r, NULL) == 0) job_run(j);
  else job_free(j);
}

void xp_ops_trash(XpWindow *w, GList *files) {
  if (!files) return;
  Job *j = job_new(w, J_TRASH);
  j->src = list_to_array(files);
  if (xp_set->confirm_trash) {
    GtkAlertDialog *ad = gtk_alert_dialog_new("Move %u item%s to the Recycle Bin?", j->src->len, j->src->len == 1 ? "" : "s");
    const char *b[] = {"Yes", "No", NULL};
    gtk_alert_dialog_set_buttons(ad, b);
    gtk_alert_dialog_set_cancel_button(ad, 1);
    gtk_alert_dialog_choose(ad, parent_win(w), NULL, trash_confirm_done, j);
    g_object_unref(ad);
  } else job_run(j);
}

void xp_ops_delete(XpWindow *w, GList *files, gboolean ask) {
  if (!files) return;
  Job *j = job_new(w, J_DELETE);
  j->src = list_to_array(files);
  j->record_undo = FALSE;
  if (ask) {
    char *bn = g_file_get_basename(files->data);
    GtkAlertDialog *ad = j->src->len == 1 ?
      gtk_alert_dialog_new("Are you sure you want to permanently delete \"%s\"?", bn) :
      gtk_alert_dialog_new("Are you sure you want to permanently delete these %u items?", j->src->len);
    gtk_alert_dialog_set_detail(ad, "This can't be undone.");
    const char *b[] = {"Delete", "Cancel", NULL};
    gtk_alert_dialog_set_buttons(ad, b);
    gtk_alert_dialog_set_cancel_button(ad, 1);
    gtk_alert_dialog_set_default_button(ad, 1);
    gtk_alert_dialog_choose(ad, parent_win(w), NULL, trash_confirm_done, j);
    g_object_unref(ad);
    g_free(bn);
  } else job_run(j);
}

void xp_ops_link(XpWindow *w, GList *files, GFile *dest) {
  GPtrArray *made = files_array();
  for (GList *l = files; l; l = l->next) {
    char *bn = g_file_get_basename(l->data);
    const char *dot = strrchr(bn, '.');
    if (!dot || dot == bn || is_dir_nofollow(l->data)) dot = bn + strlen(bn);
    char *base = g_strndup(bn, dot - bn);
    char *nm = g_strdup_printf("%s - Shortcut%s", base, dot);
    char *un = xp_unique_name(dest, nm);
    GFile *lf = g_file_get_child(dest, un);
    char *target = g_file_get_path(l->data);
    GError *e = NULL;
    if (target && g_file_make_symbolic_link(lf, target, NULL, &e)) g_ptr_array_add(made, g_object_ref(lf));
    else if (e) { xp_toast(w, "%s", e->message); g_error_free(e); }
    g_free(bn); g_free(base); g_free(nm); g_free(un); g_free(target); g_object_unref(lf);
  }
  if (made->len) { push_undo(U_LINK, NULL, made, TRUE); select_in_tabs(made, FALSE); }
  g_ptr_array_unref(made);
}

void xp_ops_rename(XpWindow *w, GFile *f, const char *newname) {
  if (strchr(newname, '/')) { xp_toast(w, "A file name can't contain the / character."); return; }
  if (!strcmp(newname, ".") || !strcmp(newname, "..")) { xp_toast(w, "That name is reserved."); return; }
  GError *e = NULL;
  GFile *par = g_file_get_parent(f);
  GFile *target = par ? g_file_get_child(par, newname) : NULL;
  if (target && g_file_query_exists(target, NULL) && !g_file_equal(target, f)) {
    /* case-only renames on case-insensitive drives land here too */
    char *a = g_file_get_basename(f);
    if (g_ascii_strcasecmp(a, newname)) {
      xp_toast(w, "There is already an item named \"%s\" here.", newname);
      g_free(a); g_object_unref(target); g_object_unref(par); return;
    }
    g_free(a);
  }
  GFile *nf = g_file_set_display_name(f, newname, NULL, &e);
  if (!nf) { xp_toast(w, "Can't rename: %s", e->message); g_error_free(e); }
  else {
    GPtrArray *a = files_array(), *b = files_array();
    g_ptr_array_add(a, g_object_ref(f)); g_ptr_array_add(b, g_object_ref(nf));
    push_undo(U_RENAME, a, b, TRUE);
    reload_remote_tabs(par);
    select_in_tabs(b, FALSE);
    g_ptr_array_unref(a); g_ptr_array_unref(b);
    g_object_unref(nf);
  }
  if (target) g_object_unref(target);
  if (par) g_object_unref(par);
}

void xp_ops_new_folder(XpTab *t) {
  GFile *dir = xp_tab_dir(t);
  if (!dir) { xp_toast(t->win, "Open a folder to create items in it."); return; }
  char *nm = xp_unique_name(dir, "New folder");
  GFile *f = g_file_get_child(dir, nm);
  GError *e = NULL;
  if (g_file_make_directory(f, NULL, &e)) {
    GPtrArray *b = files_array(); g_ptr_array_add(b, g_object_ref(f));
    push_undo(U_NEW, NULL, b, TRUE);
    g_ptr_array_unref(b);
    reload_remote_tabs(dir);
    g_free(t->select_name);
    t->select_name = g_strdup(nm);
    t->rename_after = TRUE;
  } else { xp_toast(t->win, "Can't create the folder: %s", e->message); g_error_free(e); }
  g_object_unref(f); g_free(nm); g_object_unref(dir);
}

void xp_ops_new_file(XpTab *t, const char *name, const char *content) {
  xp_ops_new_file_bytes(t, name, content, content ? strlen(content) : 0);
}

void xp_ops_new_file_bytes(XpTab *t, const char *name, const char *content, gsize len) {
  GFile *dir = xp_tab_dir(t);
  if (!dir) { xp_toast(t->win, "Open a folder to create items in it."); return; }
  char *nm = xp_unique_name(dir, name);
  GFile *f = g_file_get_child(dir, nm);
  GError *e = NULL;
  GFileOutputStream *o = g_file_create(f, 0, NULL, &e);
  if (o) {
    gboolean wrote = !len || g_output_stream_write_all(G_OUTPUT_STREAM(o), content, len, NULL, NULL, &e);
    if (!g_output_stream_close(G_OUTPUT_STREAM(o), NULL, wrote ? &e : NULL)) wrote = FALSE;
    g_object_unref(o);
    if (!wrote) { xp_toast(t->win, "Can't write the file: %s", e ? e->message : "unknown error"); g_clear_error(&e); }
    GPtrArray *b = files_array(); g_ptr_array_add(b, g_object_ref(f));
    push_undo(U_NEW, NULL, b, TRUE);
    g_ptr_array_unref(b);
    reload_remote_tabs(dir);
    g_free(t->select_name);
    t->select_name = g_strdup(nm);
    t->rename_after = TRUE;
  } else { xp_toast(t->win, "Can't create the file: %s", e->message); g_error_free(e); }
  g_object_unref(f); g_free(nm); g_object_unref(dir);
}

/* --------------------------------------------------------- undo / redo */
static void run_pairs(XpWindow *w, GPtrArray *from, GPtrArray *to, UKind tag) {
  Job *j = job_new(w, J_MOVE);
  j->src = g_ptr_array_ref(from);
  j->dst = g_ptr_array_ref(to);
  j->from_undo = TRUE;
  j->undo_kind = tag;
  j->record_undo = FALSE;
  job_run(j);
}

static void restore_from_trash(XpWindow *w, GPtrArray *items) {
  GPtrArray *from = files_array(), *to = files_array();
  for (guint i = 0; i < items->len; i++) {
    char *p = g_file_get_path(items->pdata[i]), *info = NULL;
    GFile *tf = p ? find_in_trash(p, &info) : NULL;
    if (tf) { g_ptr_array_add(from, tf); g_ptr_array_add(to, g_object_ref(items->pdata[i])); }
    g_free(p); g_free(info);
  }
  if (from->len) {
    Job *j = job_new(w, J_RESTORE);
    j->src = from; j->dst = to; j->record_undo = FALSE;
    job_run(j);
    select_in_tabs(to, FALSE);
  } else { g_ptr_array_unref(from); g_ptr_array_unref(to); xp_toast(w, "The items are no longer in the Recycle Bin."); }
}

static void apply(XpWindow *w, Undo *u, gboolean undo) {
  switch (u->kind) {
  case U_RENAME: case U_MOVE: {
    GPtrArray *from = undo ? u->b : u->a, *to = undo ? u->a : u->b;
    if (u->kind == U_RENAME) {
      /* two passes through temporary names so swapped names work too */
      GPtrArray *tmp = files_array();
      for (guint i = 0; i < from->len; i++) {
        char *tn = g_strdup_printf(".xplora-undo-%u-%08x", i, g_random_int());
        GFile *t = g_file_set_display_name(from->pdata[i], tn, NULL, NULL);
        g_ptr_array_add(tmp, t ? t : g_object_ref(from->pdata[i]));
        g_free(tn);
      }
      for (guint i = 0; i < from->len; i++) {
        GError *e = NULL;
        char *bn = g_file_get_basename(to->pdata[i]);
        GFile *nf = g_file_set_display_name(tmp->pdata[i], bn, NULL, &e);
        if (!nf) {
          xp_toast(w, "%s", e->message); g_error_free(e);
          char *ob = g_file_get_basename(from->pdata[i]);   /* never leave the temporary name behind */
          nf = g_file_set_display_name(tmp->pdata[i], ob, NULL, NULL);
          g_free(ob);
        }
        if (nf) g_object_unref(nf);
        g_free(bn);
      }
      g_ptr_array_unref(tmp);
      for (guint i = 0; i < to->len; i++) {
        GFile *par = g_file_get_parent(to->pdata[i]);
        reload_remote_tabs(par);
        g_clear_object(&par);
      }
      select_in_tabs(to, FALSE);
    } else run_pairs(w, from, to, U_MOVE);
    break;
  }
  case U_COPY: case U_NEW: case U_LINK: case U_CREATED:
    if (undo) {
      /* the copies go to the Recycle Bin, so nothing is lost */
      GList *l = NULL;
      for (guint i = 0; i < u->b->len; i++) l = g_list_append(l, u->b->pdata[i]);
      Job *j = job_new(w, J_TRASH);
      j->src = list_to_array(l);
      j->record_undo = FALSE;
      job_run(j);
      g_list_free(l);
    } else if (u->kind == U_COPY) {
      Job *j = job_new(w, J_COPY);
      j->src = g_ptr_array_ref(u->a); j->dst = g_ptr_array_ref(u->b);
      j->record_undo = FALSE;
      j->dest_dir = g_file_get_parent(u->b->pdata[0]);
      job_run(j);
    } else restore_from_trash(w, u->b);   /* undo put them there */
    break;
  case U_TRASH:
    if (undo) {
      restore_from_trash(w, u->a);
    } else {
      Job *j = job_new(w, J_TRASH);
      j->src = g_ptr_array_ref(u->a); j->record_undo = FALSE;
      job_run(j);
    }
    break;
  }
}

static const char *undo_name(UKind k) {
  switch (k) {
  case U_COPY: return "Copy"; case U_MOVE: return "Move"; case U_RENAME: return "Rename";
  case U_NEW: return "New item"; case U_CREATED: return "Create"; case U_TRASH: return "Delete"; case U_LINK: return "Create shortcut";
  }
  return "";
}

void xp_ops_undo(XpWindow *w) {
  Undo *u = g_queue_pop_head(&undo_q);
  if (!u) { xp_toast(w, "Nothing to undo."); return; }
  apply(w, u, TRUE);
  xp_toast(w, "Undo %s", undo_name(u->kind));
  g_queue_push_head(&redo_q, u);
}

void xp_ops_redo(XpWindow *w) {
  Undo *u = g_queue_pop_head(&redo_q);
  if (!u) { xp_toast(w, "Nothing to redo."); return; }
  apply(w, u, FALSE);
  xp_toast(w, "Redo %s", undo_name(u->kind));
  g_queue_push_head(&undo_q, u);
}

/* --------------------------------------------------------- recycle bin */
GListStore *xp_trash_list(void) {
  GListStore *s = g_list_store_new(G_TYPE_FILE_INFO);
  GPtrArray *dirs = trash_dirs();
  for (guint i = 0; i < dirs->len; i++) {
    char *idir = g_build_filename(dirs->pdata[i], "info", NULL);
    GDir *d = g_dir_open(idir, 0, NULL);
    if (d) {
      const char *n;
      while ((n = g_dir_read_name(d))) {
        if (!g_str_has_suffix(n, ".trashinfo")) continue;
        char *ip = g_build_filename(idir, n, NULL);
        char *orig = NULL, *date = NULL;
        char *fn = g_strndup(n, strlen(n) - strlen(".trashinfo"));
        char *fp = g_build_filename(dirs->pdata[i], "files", fn, NULL);
        GFile *f = g_file_new_for_path(fp);
        GFileInfo *inf = parse_trashinfo(ip, dirs->pdata[i], &orig, &date) ?
          g_file_query_info(f, "standard::*,time::modified,unix::mode,unix::uid", NOFOLLOW, NULL, NULL) : NULL;
        if (inf) {
          g_file_info_set_attribute_object(inf, "standard::file", G_OBJECT(f));
          char *bn = g_path_get_basename(orig);
          char *dn = g_filename_display_name(bn);
          g_file_info_set_display_name(inf, dn);
          char *od = g_path_get_dirname(orig);
          g_file_info_set_attribute_string(inf, "trash::orig-path", od);
          if (date) g_file_info_set_attribute_string(inf, "trash::deletion-date", date);
          g_file_info_set_attribute_string(inf, "xp::orig", orig);
          g_list_store_append(s, inf);
          g_object_unref(inf);
          g_free(bn); g_free(dn); g_free(od);
        }
        g_object_unref(f);
        g_free(ip); g_free(orig); g_free(date); g_free(fn); g_free(fp);
      }
      g_dir_close(d);
    }
    g_free(idir);
  }
  g_ptr_array_free(dirs, TRUE);
  return s;
}

void xp_ops_restore(XpWindow *w, GList *infos) {
  GPtrArray *from = files_array(), *to = files_array();
  for (GList *l = infos; l; l = l->next) {
    const char *orig = g_file_info_get_attribute_string(l->data, "xp::orig");
    GFile *f = xp_info_file(l->data);
    if (!orig || !f) continue;
    g_ptr_array_add(from, g_object_ref(f));
    g_ptr_array_add(to, g_file_new_for_path(orig));
  }
  if (!from->len) { g_ptr_array_unref(from); g_ptr_array_unref(to); return; }
  Job *j = job_new(w, J_RESTORE);
  j->src = from; j->dst = to; j->record_undo = FALSE;
  job_run(j);
}

static void empty_done(GObject *o, GAsyncResult *r, gpointer d) {
  XpWindow *w = d;
  if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(o), r, NULL) != 0) return;
  Job *j = job_new(w, J_EMPTY);
  j->record_undo = FALSE;
  job_run(j);
}

void xp_ops_empty_trash(XpWindow *w) {
  GListStore *s = xp_trash_list();
  guint n = g_list_model_get_n_items(G_LIST_MODEL(s));
  g_object_unref(s);
  if (!n) { xp_toast(w, "The Recycle Bin is already empty."); return; }
  GtkAlertDialog *ad = gtk_alert_dialog_new("Permanently delete all %u items in the Recycle Bin?", n);
  gtk_alert_dialog_set_detail(ad, "This can't be undone.");
  const char *b[] = {"Empty Recycle Bin", "Cancel", NULL};
  gtk_alert_dialog_set_buttons(ad, b);
  gtk_alert_dialog_set_cancel_button(ad, 1);
  gtk_alert_dialog_set_default_button(ad, 1);
  gtk_alert_dialog_choose(ad, parent_win(w), NULL, empty_done, w);
  g_object_unref(ad);
}

/* --------------------------------------------------------- items made by others (archives, image tools) */
void xp_ops_created(XpWindow *w, GPtrArray *files) {
  if (!files || !files->len) return;
  push_undo(U_CREATED, NULL, files, TRUE);
  select_in_tabs(files, FALSE);
}

/* several renames as one undo step; swaps (a->b, b->a) go through temporary names */
void xp_ops_rename_many(XpWindow *w, GPtrArray *files, GPtrArray *names) {
  GPtrArray *tmp = files_array(), *from = files_array(), *to = files_array();
  GString *err = g_string_new(NULL);
  for (guint i = 0; i < files->len; i++) {
    GFile *f = files->pdata[i];
    char *bn = g_file_get_basename(f);
    if (!g_strcmp0(bn, names->pdata[i])) { g_free(bn); continue; }
    char *tn = g_strdup_printf(".xplora-rename-%u-%08x", i, g_random_int());
    GError *e = NULL;
    GFile *t = g_file_set_display_name(f, tn, NULL, &e);
    if (t) {
      GFile *par = g_file_get_parent(f);
      g_ptr_array_add(tmp, t); g_ptr_array_add(from, g_object_ref(f)); g_ptr_array_add(to, g_file_get_child(par, names->pdata[i]));
      g_object_unref(par);
    }
    else { g_string_append_printf(err, "%s: %s\n", bn, e->message); g_error_free(e); }
    g_free(bn); g_free(tn);
  }
  GPtrArray *done_from = files_array(), *done_to = files_array();
  for (guint i = 0; i < tmp->len; i++) {
    GFile *dst = to->pdata[i];
    char *nn = g_file_get_basename(dst);
    GError *e = NULL;
    GFile *r = NULL;
    if (g_file_query_file_type(dst, NOFOLLOW, NULL) != G_FILE_TYPE_UNKNOWN) g_set_error(&e, G_IO_ERROR, G_IO_ERROR_EXISTS, "%s already exists", nn);
    else r = g_file_set_display_name(tmp->pdata[i], nn, NULL, &e);
    if (r) { g_ptr_array_add(done_from, g_object_ref(from->pdata[i])); g_ptr_array_add(done_to, r); }
    else {
      char *ob = g_file_get_basename(from->pdata[i]);
      g_string_append_printf(err, "%s: %s\n", ob, e->message);
      GFile *back = g_file_set_display_name(tmp->pdata[i], ob, NULL, NULL);
      if (back) g_object_unref(back);
      g_free(ob); g_error_free(e);
    }
    g_free(nn);
  }
  if (done_from->len) { push_undo(U_RENAME, done_from, done_to, TRUE); select_in_tabs(done_to, FALSE); }
  if (err->len && window_alive(w)) {
    GtkAlertDialog *ad = gtk_alert_dialog_new("Some items could not be renamed");
    gtk_alert_dialog_set_detail(ad, err->str);
    gtk_alert_dialog_show(ad, GTK_WINDOW(w->win));
    g_object_unref(ad);
  } else if (done_from->len && window_alive(w)) xp_toast(w, "Renamed %u item%s. Ctrl+Z to undo.", done_from->len, done_from->len == 1 ? "" : "s");
  g_ptr_array_unref(tmp); g_ptr_array_unref(from); g_ptr_array_unref(to);
  g_ptr_array_unref(done_from); g_ptr_array_unref(done_to);
  g_string_free(err, TRUE);
}

/* --------------------------------------------------------- clipboard */
static GHashTable *cut_set;

gboolean xp_clip_is_cut(const char *uri) { return cut_set && g_hash_table_contains(cut_set, uri); }

static void set_cut(GList *files) {
  if (!cut_set) cut_set = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  g_hash_table_remove_all(cut_set);
  for (GList *l = files; l; l = l->next) g_hash_table_add(cut_set, g_file_get_uri(l->data));
  GPtrArray *a = xp_all_tabs();
  for (guint i = 0; i < a->len; i++) xp_tab_refresh_items(a->pdata[i]);
  g_ptr_array_free(a, TRUE);
}

void xp_clip_set(XpWindow *w, GList *files, gboolean cut) {
  GString *uris = g_string_new(NULL), *gnome = g_string_new(cut ? "cut" : "copy"), *text = g_string_new(NULL);
  GSList *sl = NULL;
  for (GList *l = files; l; l = l->next) {
    char *u = g_file_get_uri(l->data), *p = xp_file_display_path(l->data);
    g_string_append_printf(uris, "%s\r\n", u);
    g_string_append_printf(gnome, "\n%s", u);
    if (text->len) g_string_append_c(text, '\n');
    g_string_append(text, p);
    sl = g_slist_prepend(sl, l->data);
    g_free(u); g_free(p);
  }
  sl = g_slist_reverse(sl);
  GdkFileList *fl = gdk_file_list_new_from_list(sl);
  GBytes *b1 = g_bytes_new(gnome->str, gnome->len), *b2 = g_bytes_new(uris->str, uris->len);
  GBytes *b3 = g_bytes_new(cut ? "1" : "0", 1), *b4 = g_bytes_new(text->str, text->len);
  GdkContentProvider *ps[] = {
    gdk_content_provider_new_for_bytes("x-special/gnome-copied-files", b1),
    gdk_content_provider_new_for_bytes("text/uri-list", b2),
    gdk_content_provider_new_for_bytes("application/x-kde-cutselection", b3),
    gdk_content_provider_new_typed(GDK_TYPE_FILE_LIST, fl),
    gdk_content_provider_new_for_bytes("text/plain;charset=utf-8", b4),
  };
  GdkContentProvider *u = gdk_content_provider_new_union(ps, G_N_ELEMENTS(ps));
  gdk_clipboard_set_content(gtk_widget_get_clipboard(GTK_WIDGET(w->win)), u);
  g_object_unref(u);
  g_bytes_unref(b1); g_bytes_unref(b2); g_bytes_unref(b3); g_bytes_unref(b4);
  g_boxed_free(GDK_TYPE_FILE_LIST, fl);
  g_slist_free(sl);
  guint n = g_list_length(files);
  set_cut(cut ? files : NULL);
  xp_toast(w, "%s %u item%s", cut ? "Cut" : "Copied", n, n == 1 ? "" : "s");
  g_string_free(uris, TRUE); g_string_free(gnome, TRUE); g_string_free(text, TRUE);
}

typedef struct { XpWindow *w; GFile *dest; char *mime; gboolean kde_cut; GMemoryOutputStream *mem; } Paste;

static void paste_files(Paste *p, char **lines, gboolean cut) {
  GList *files = NULL;
  for (int i = 0; lines[i]; i++) {
    char *s = g_strstrip(lines[i]);
    if (!*s || s[0] == '#' || !strcmp(s, "copy") || !strcmp(s, "cut")) continue;
    files = g_list_prepend(files, s[0] == '/' ? g_file_new_for_path(s) : g_file_new_for_uri(s));
  }
  if (!files) { xp_toast(p->w, "There is nothing to paste."); return; }
  files = g_list_reverse(files);
  xp_ops_copy(p->w, files, p->dest, cut);
  if (cut) {
    set_cut(NULL);
    gdk_clipboard_set_content(gtk_widget_get_clipboard(GTK_WIDGET(p->w->win)), NULL);
  }
  g_list_free_full(files, g_object_unref);
}

static void paste_free(Paste *p) {
  g_object_unref(p->dest); g_free(p->mime);
  if (p->mem) g_object_unref(p->mem);
  g_free(p);
}

static void paste_spliced(GObject *o, GAsyncResult *r, gpointer d) {
  Paste *p = d;
  GError *e = NULL;
  if (g_output_stream_splice_finish(G_OUTPUT_STREAM(o), r, &e) < 0 || !window_alive(p->w)) {
    if (e) g_error_free(e);
    paste_free(p); return;
  }
  gsize len = g_memory_output_stream_get_data_size(p->mem);
  const char *raw = g_memory_output_stream_get_data(p->mem);
  char *data = raw ? g_strndup(raw, len) : g_strdup("");
  if (!strcmp(p->mime, "application/x-kde-cutselection")) {
    /* first read the cut flag, then the uri list */
    p->kde_cut = data[0] == '1';
    g_free(data);
    g_free(p->mime); p->mime = NULL;
    g_clear_object(&p->mem);
    extern void xp__paste_read(Paste *p, const char *mime);
    xp__paste_read(p, "text/uri-list");
    return;
  }
  char **lines = g_strsplit(data, "\n", -1);
  gboolean cut = p->kde_cut;
  if (!strcmp(p->mime, "x-special/gnome-copied-files")) cut = lines[0] && !strcmp(g_strstrip(lines[0]), "cut");
  paste_files(p, lines, cut);
  g_strfreev(lines);
  g_free(data);
  paste_free(p);
}

static void paste_read_done(GObject *o, GAsyncResult *r, gpointer d) {
  Paste *p = d;
  const char *mime = NULL;
  GError *e = NULL;
  GInputStream *in = gdk_clipboard_read_finish(GDK_CLIPBOARD(o), r, &mime, &e);
  if (!in) { if (window_alive(p->w)) xp_toast(p->w, "Can't read the clipboard: %s", e->message); g_error_free(e); paste_free(p); return; }
  g_free(p->mime); p->mime = g_strdup(mime);
  p->mem = G_MEMORY_OUTPUT_STREAM(g_memory_output_stream_new_resizable());
  g_output_stream_splice_async(G_OUTPUT_STREAM(p->mem), in, G_OUTPUT_STREAM_SPLICE_CLOSE_SOURCE | G_OUTPUT_STREAM_SPLICE_CLOSE_TARGET,
                               G_PRIORITY_DEFAULT, NULL, paste_spliced, p);
  g_object_unref(in);
}

void xp__paste_read(Paste *p, const char *mime) {
  const char *m[] = {mime, NULL};
  gdk_clipboard_read_async(gtk_widget_get_clipboard(GTK_WIDGET(p->w->win)), m, G_PRIORITY_DEFAULT, NULL, paste_read_done, p);
}

void xp_clip_paste(XpWindow *w, GFile *dest) {
  GdkClipboard *cb = gtk_widget_get_clipboard(GTK_WIDGET(w->win));
  GdkContentFormats *f = gdk_clipboard_get_formats(cb);
  Paste *p = g_new0(Paste, 1);
  p->w = w; p->dest = g_object_ref(dest);
  if (gdk_content_formats_contain_mime_type(f, "x-special/gnome-copied-files")) xp__paste_read(p, "x-special/gnome-copied-files");
  else if (gdk_content_formats_contain_mime_type(f, "application/x-kde-cutselection") &&
           gdk_content_formats_contain_mime_type(f, "text/uri-list")) xp__paste_read(p, "application/x-kde-cutselection");
  else if (gdk_content_formats_contain_mime_type(f, "text/uri-list")) xp__paste_read(p, "text/uri-list");
  else { xp_toast(w, "There are no files on the clipboard."); paste_free(p); }
}

void xp_drop_files(XpWindow *w, GSList *files, GFile *dest, GdkDragAction act) {
  GList *l = NULL;
  for (GSList *s = files; s; s = s->next) {
    GFile *f = s->data;
    GFile *par = g_file_get_parent(f);
    gboolean same_dir = par && g_file_equal(par, dest);
    if (par) g_object_unref(par);
    if (g_file_equal(f, dest) || (same_dir && act != GDK_ACTION_COPY && act != GDK_ACTION_LINK)) continue;
    l = g_list_append(l, g_object_ref(f));
  }
  if (!l) return;
  if (act == GDK_ACTION_LINK) { xp_ops_link(w, l, dest); g_list_free_full(l, g_object_unref); return; }
  if (!act) {
    /* Windows rule: same drive moves, another drive copies */
    GFileInfo *a = g_file_query_info(l->data, "id::filesystem", NOFOLLOW, NULL, NULL);
    GFileInfo *b = g_file_query_info(dest, "id::filesystem", 0, NULL, NULL);
    act = a && b && !g_strcmp0(g_file_info_get_attribute_string(a, "id::filesystem"),
                                g_file_info_get_attribute_string(b, "id::filesystem")) ? GDK_ACTION_MOVE : GDK_ACTION_COPY;
    if (a) g_object_unref(a);
    if (b) g_object_unref(b);
  }
  xp_ops_copy(w, l, dest, act == GDK_ACTION_MOVE);
  g_list_free_full(l, g_object_unref);
}
