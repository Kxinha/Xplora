/* Find duplicate files: same size first, then the first and last 64 KB, then
 * a full SHA-256. Only files on the same drive as the folder, no links.
 * The checked copies go to the Recycle Bin, so a mistake can be undone. */
#include "xplora.h"
#include <string.h>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

typedef struct { char *path; guint64 size; gint64 mtime; GtkWidget *check, *row; } DFile;
typedef struct { guint64 size; GPtrArray *files; GtkWidget *head; } DGroup;

typedef struct {
  XpWindow *w;
  char *root;
  GtkWidget *dlg, *status, *list, *keep_new, *keep_old, *trash_btn, *spinner;
  GCancellable *cancel;
  GPtrArray *groups;      /* DGroup*, filled by the thread, read after it ends */
  gint scanned, hashed;   /* atomics for the status line */
  guint tick, watch;
  gboolean done, hidden, busy;
  GHashTable *inodes;     /* hard links already seen: another name is not another copy */
} Dupes;

static void dfile_free(DFile *f) { g_free(f->path); g_free(f); }
static void dfile_free_each(gpointer p, gpointer u) { dfile_free(p); }
static void dgroup_free(DGroup *g) { g_ptr_array_free(g->files, TRUE); g_free(g); }

static void dupes_free(Dupes *d) {
  g_cancellable_cancel(d->cancel);
  if (d->tick) g_source_remove(d->tick);
  if (d->watch) g_source_remove(d->watch);
  g_object_unref(d->cancel);
  if (d->groups) g_ptr_array_free(d->groups, TRUE);
  g_free(d->root);
  g_free(d);
}

/* ----------------------------------------------------------- the thread */
static void walk(Dupes *d, int dfd, const char *path, dev_t dev, int depth, GHashTable *bysize) {
  if (depth > 64 || g_cancellable_is_cancelled(d->cancel)) { close(dfd); return; }
  DIR *dir = fdopendir(dfd);
  if (!dir) { close(dfd); return; }
  struct dirent *de;
  while ((de = readdir(dir))) {
    if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
    if (de->d_name[0] == '.' && !d->hidden) continue;
    struct stat st;
    if (fstatat(dirfd(dir), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
    char *p = g_build_filename(path, de->d_name, NULL);
    gboolean again = FALSE;
    if (S_ISREG(st.st_mode) && st.st_nlink > 1) {
      guint64 *k = g_new(guint64, 1);
      *k = st.st_ino;   /* never leaves the one drive */
      again = !g_hash_table_add(d->inodes, k);
    }
    if (S_ISREG(st.st_mode) && st.st_size > 0 && !again) {
      DFile *f = g_new0(DFile, 1);
      f->path = p; p = NULL;
      f->size = st.st_size; f->mtime = st.st_mtime;
      GPtrArray *a = g_hash_table_lookup(bysize, &f->size);
      if (!a) {
        a = g_ptr_array_new();
        guint64 *k = g_new(guint64, 1); *k = f->size;
        g_hash_table_insert(bysize, k, a);
      }
      g_ptr_array_add(a, f);
      g_atomic_int_inc(&d->scanned);
    } else if (S_ISDIR(st.st_mode) && st.st_dev == dev) {
      int fd = openat(dirfd(dir), de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
      if (fd >= 0) walk(d, fd, p, dev, depth + 1, bysize);
    }
    g_free(p);
  }
  closedir(dir);
}

/* partial: the size, the first and the last 64 KB. full: everything */
static char *hash_file(const char *path, guint64 size, gboolean full, GCancellable *c) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return NULL;
  GChecksum *ck = g_checksum_new(full ? G_CHECKSUM_SHA256 : G_CHECKSUM_MD5);
  static const gsize B = 65536;
  guchar *buf = g_malloc(B);
  gboolean ok = TRUE;
  if (!full) {
    g_checksum_update(ck, (guchar *)&size, sizeof size);
    ssize_t r = pread(fd, buf, B, 0);
    if (r < 0) ok = FALSE; else g_checksum_update(ck, buf, r);
    if (ok && size > B) {
      r = pread(fd, buf, B, size - B);
      if (r < 0) ok = FALSE; else g_checksum_update(ck, buf, r);
    }
  } else {
    ssize_t r;
    while ((r = read(fd, buf, B)) > 0) {
      g_checksum_update(ck, buf, r);
      if (g_cancellable_is_cancelled(c)) { ok = FALSE; break; }
    }
    if (r < 0) ok = FALSE;
  }
  close(fd);
  g_free(buf);
  char *s = ok ? g_strdup(g_checksum_get_string(ck)) : NULL;
  g_checksum_free(ck);
  return s;
}

/* split files into groups that share a hash; groups of one are dropped */
static GPtrArray *split(Dupes *d, GPtrArray *files, gboolean full) {
  GHashTable *h = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  GPtrArray *order = g_ptr_array_new();
  for (guint i = 0; i < files->len; i++) {
    DFile *f = files->pdata[i];
    if (g_cancellable_is_cancelled(d->cancel)) { dfile_free(f); continue; }
    char *k = hash_file(f->path, f->size, full, d->cancel);
    if (full) g_atomic_int_inc(&d->hashed);
    if (!k) { dfile_free(f); continue; }
    GPtrArray *a = g_hash_table_lookup(h, k);
    if (!a) { a = g_ptr_array_new(); g_hash_table_insert(h, k, a); g_ptr_array_add(order, a); }
    else g_free(k);
    g_ptr_array_add(a, f);
  }
  g_hash_table_destroy(h);
  GPtrArray *out = g_ptr_array_new();
  for (guint i = 0; i < order->len; i++) {
    GPtrArray *a = order->pdata[i];
    if (a->len > 1) g_ptr_array_add(out, a);
    else { g_ptr_array_foreach(a, dfile_free_each, NULL); g_ptr_array_free(a, TRUE); }
  }
  g_ptr_array_free(order, TRUE);
  return out;
}

static int by_waste(gconstpointer a, gconstpointer b) {
  const DGroup *x = *(DGroup **)a, *y = *(DGroup **)b;
  guint64 wx = x->size * (x->files->len - 1), wy = y->size * (y->files->len - 1);
  return wx < wy ? 1 : wx > wy ? -1 : 0;
}

static void scan_thread(GTask *task, gpointer src, gpointer data, GCancellable *c) {
  Dupes *d = data;
  GHashTable *bysize = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
  struct stat st;
  d->inodes = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
  int fd = open(d->root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd >= 0 && fstat(fd, &st) == 0) walk(d, fd, d->root, st.st_dev, 0, bysize);
  else if (fd >= 0) close(fd);
  GPtrArray *groups = g_ptr_array_new_with_free_func((GDestroyNotify)dgroup_free);
  GHashTableIter it;
  gpointer k, v;
  g_hash_table_iter_init(&it, bysize);
  while (g_hash_table_iter_next(&it, &k, &v)) {
    GPtrArray *same = v;
    if (same->len < 2 || g_cancellable_is_cancelled(d->cancel)) {
      g_ptr_array_foreach(same, dfile_free_each, NULL);
      g_ptr_array_free(same, TRUE);
      continue;
    }
    GPtrArray *part = split(d, same, FALSE);
    g_ptr_array_free(same, TRUE);
    for (guint i = 0; i < part->len; i++) {
      GPtrArray *cand = part->pdata[i];
      GPtrArray *full = split(d, cand, TRUE);
      g_ptr_array_free(cand, TRUE);
      for (guint j = 0; j < full->len; j++) {
        DGroup *g = g_new0(DGroup, 1);
        g->files = full->pdata[j];
        g_ptr_array_set_free_func(g->files, (GDestroyNotify)dfile_free);
        g->size = ((DFile *)g->files->pdata[0])->size;
        g_ptr_array_add(groups, g);
      }
      g_ptr_array_free(full, TRUE);
    }
    g_ptr_array_free(part, TRUE);
  }
  g_hash_table_destroy(bysize);
  g_clear_pointer(&d->inodes, g_hash_table_destroy);
  g_ptr_array_sort(groups, by_waste);
  g_task_return_pointer(task, groups, (GDestroyNotify)g_ptr_array_unref);
}

/* --------------------------------------------------------------- the UI */
static gboolean tick(gpointer p) {
  Dupes *d = p;
  char *s = g_strdup_printf("Looking... %d files checked, %d compared byte by byte", g_atomic_int_get(&d->scanned),
                            g_atomic_int_get(&d->hashed));
  gtk_label_set_text(GTK_LABEL(d->status), s);
  g_free(s);
  return G_SOURCE_CONTINUE;
}

static void summary(Dupes *d) {
  guint ng = 0, nf = 0, nchk = 0;
  guint64 waste = 0, freed = 0;
  for (guint i = 0; d->groups && i < d->groups->len; i++) {
    DGroup *g = d->groups->pdata[i];
    guint left = 0;
    for (guint j = 0; j < g->files->len; j++) {
      DFile *f = g->files->pdata[j];
      if (!f->row) continue;
      left++;
      if (gtk_check_button_get_active(GTK_CHECK_BUTTON(f->check))) { nchk++; freed += f->size; }
    }
    if (left > 1) { ng++; nf += left; waste += g->size * (left - 1); }
  }
  char *ws = xp_format_size(waste), *fs = xp_format_size(freed);
  char *s = !ng ? g_strdup("No duplicate files were found.") :
    g_strdup_printf("%u groups of duplicates, %u files, %s could be freed. %u checked (%s).", ng, nf, ws, nchk, fs);
  gtk_label_set_text(GTK_LABEL(d->status), s);
  gtk_widget_set_sensitive(d->trash_btn, nchk > 0);
  gtk_widget_set_sensitive(d->keep_new, ng > 0);
  gtk_widget_set_sensitive(d->keep_old, ng > 0);
  g_free(s); g_free(ws); g_free(fs);
}

static void check_toggled(GtkCheckButton *b, Dupes *d) { if (d->done && !d->busy) summary(d); }

/* rows of files that are gone (moved to the Recycle Bin) disappear */
static gboolean watch_gone(gpointer p) {
  Dupes *d = p;
  gboolean changed = FALSE;
  for (guint i = 0; d->groups && i < d->groups->len; i++) {
    DGroup *g = d->groups->pdata[i];
    guint left = 0;
    for (guint j = 0; j < g->files->len; j++) {
      DFile *f = g->files->pdata[j];
      if (!f->row) continue;
      if (!g_file_test(f->path, G_FILE_TEST_EXISTS)) {
        gtk_list_box_remove(GTK_LIST_BOX(d->list), f->row);
        f->row = f->check = NULL;
        changed = TRUE;
      } else left++;
    }
    if (left < 2 && g->head) {
      /* nothing left to compare: drop the whole group */
      for (guint j = 0; j < g->files->len; j++) {
        DFile *f = g->files->pdata[j];
        if (f->row) { gtk_list_box_remove(GTK_LIST_BOX(d->list), f->row); f->row = f->check = NULL; }
      }
      gtk_list_box_remove(GTK_LIST_BOX(d->list), g->head);
      g->head = NULL;
      changed = TRUE;
    }
  }
  if (changed) summary(d);
  return G_SOURCE_CONTINUE;
}

static void keep(Dupes *d, gboolean newest) {
  d->busy = TRUE;   /* one summary at the end, not one per box */
  for (guint i = 0; i < d->groups->len; i++) {
    DGroup *g = d->groups->pdata[i];
    DFile *best = NULL;
    for (guint j = 0; j < g->files->len; j++) {
      DFile *f = g->files->pdata[j];
      if (!f->row) continue;
      if (!best || (newest ? f->mtime > best->mtime : f->mtime < best->mtime)) best = f;
    }
    for (guint j = 0; j < g->files->len; j++) {
      DFile *f = g->files->pdata[j];
      if (f->row) gtk_check_button_set_active(GTK_CHECK_BUTTON(f->check), f != best);
    }
  }
  d->busy = FALSE;
  summary(d);
}
static void keep_new(GtkButton *b, Dupes *d) { keep(d, TRUE); }
static void keep_old(GtkButton *b, Dupes *d) { keep(d, FALSE); }

static void to_trash(GtkButton *b, Dupes *d) {
  GList *l = NULL;
  for (guint i = 0; i < d->groups->len; i++) {
    DGroup *g = d->groups->pdata[i];
    guint left = 0, chk = 0;
    for (guint j = 0; j < g->files->len; j++) {
      DFile *f = g->files->pdata[j];
      if (!f->row) continue;
      left++;
      if (gtk_check_button_get_active(GTK_CHECK_BUTTON(f->check))) chk++;
    }
    for (guint j = 0; j < g->files->len; j++) {
      DFile *f = g->files->pdata[j];
      if (!f->row || !gtk_check_button_get_active(GTK_CHECK_BUTTON(f->check))) continue;
      /* never every copy: the last one of a group always stays */
      if (chk == left) { chk--; gtk_check_button_set_active(GTK_CHECK_BUTTON(f->check), FALSE); continue; }
      l = g_list_prepend(l, g_file_new_for_path(f->path));
    }
  }
  l = g_list_reverse(l);
  if (l && g_list_find(xp_windows(), d->w)) xp_ops_trash(d->w, l);
  g_list_free_full(l, g_object_unref);
}

static void show_in_folder(GtkButton *b, Dupes *d) {
  const char *path = g_object_get_data(G_OBJECT(b), "path");
  if (!g_list_find(xp_windows(), d->w)) return;
  GFile *f = g_file_new_for_path(path), *par = g_file_get_parent(f);
  char *u = g_file_get_uri(par), *bn = g_file_get_basename(f);
  XpTab *t = xp_window_add_tab(d->w, u, TRUE);
  g_free(t->select_name);
  t->select_name = bn;
  g_free(u); g_object_unref(par); g_object_unref(f);
}

static void fill(Dupes *d) {
  for (guint i = 0; i < d->groups->len; i++) {
    DGroup *g = d->groups->pdata[i];
    char *sz = xp_format_size(g->size);
    char *h = g_strdup_printf("%u identical files, %s each", g->files->len, sz);
    GtkWidget *hl = gtk_label_new(h);
    gtk_label_set_xalign(GTK_LABEL(hl), 0);
    gtk_widget_add_css_class(hl, "xp-dupe-head");
    g->head = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(g->head), hl);
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(g->head), FALSE);
    gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(g->head), FALSE);
    gtk_list_box_append(GTK_LIST_BOX(d->list), g->head);
    g_free(sz); g_free(h);
    for (guint j = 0; j < g->files->len; j++) {
      DFile *f = g->files->pdata[j];
      const char *rel = g_str_has_prefix(f->path, d->root) ? f->path + strlen(d->root) : f->path;
      while (*rel == '/') rel++;
      GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
      gtk_widget_set_margin_start(row, 14);
      char *rl = g_filename_display_name(rel);
      f->check = gtk_check_button_new_with_label(rl);
      g_free(rl);
      gtk_widget_set_hexpand(f->check, TRUE);
      GtkWidget *lab = gtk_check_button_get_child(GTK_CHECK_BUTTON(f->check));
      if (GTK_IS_LABEL(lab)) gtk_label_set_ellipsize(GTK_LABEL(lab), PANGO_ELLIPSIZE_MIDDLE);
      g_signal_connect(f->check, "toggled", G_CALLBACK(check_toggled), d);
      char *mt = xp_format_time(f->mtime);
      GtkWidget *ml = gtk_label_new(mt);
      gtk_widget_add_css_class(ml, "dim-label");
      g_free(mt);
      GtkWidget *sb = gtk_button_new_from_icon_name("folder-open-symbolic");
      gtk_widget_add_css_class(sb, "flat");
      gtk_widget_set_tooltip_text(sb, "Show in folder");
      g_object_set_data_full(G_OBJECT(sb), "path", g_strdup(f->path), g_free);
      g_signal_connect(sb, "clicked", G_CALLBACK(show_in_folder), d);
      gtk_box_append(GTK_BOX(row), f->check);
      gtk_box_append(GTK_BOX(row), ml);
      gtk_box_append(GTK_BOX(row), sb);
      f->row = gtk_list_box_row_new();
      gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(f->row), row);
      gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(f->row), FALSE);
      gtk_list_box_append(GTK_LIST_BOX(d->list), f->row);
    }
  }
}

static void scan_done(GObject *o, GAsyncResult *r, gpointer p) {
  GPtrArray *groups = g_task_propagate_pointer(G_TASK(r), NULL);
  GtkWidget *dlg = p;   /* weak: the dialog may be closed already */
  Dupes *d = dlg ? g_object_get_data(G_OBJECT(dlg), "xp-dupes") : NULL;
  if (!d) { if (groups) g_ptr_array_unref(groups); if (dlg) g_object_unref(dlg); return; }
  if (d->tick) { g_source_remove(d->tick); d->tick = 0; }
  gtk_spinner_stop(GTK_SPINNER(d->spinner));
  gtk_widget_set_visible(d->spinner, FALSE);
  d->groups = groups ? groups : g_ptr_array_new_with_free_func((GDestroyNotify)dgroup_free);
  d->done = TRUE;
  fill(d);
  summary(d);
  d->watch = g_timeout_add(700, watch_gone, d);
  g_object_unref(dlg);
}

static void start_scan(Dupes *d) {
  GTask *task = g_task_new(NULL, d->cancel, scan_done, g_object_ref(d->dlg));
  g_task_set_task_data(task, d, NULL);
  g_task_run_in_thread(task, scan_thread);
  g_object_unref(task);
  d->tick = g_timeout_add(250, tick, d);
}

static void dlg_close(GtkButton *b, Dupes *d) { gtk_window_close(GTK_WINDOW(d->dlg)); }

static void dlg_gone(GtkWidget *w, Dupes *d) {
  /* the thread keeps a pointer: stop it, free when it returns */
  g_object_set_data(G_OBJECT(w), "xp-dupes", NULL);
  g_cancellable_cancel(d->cancel);
  if (d->tick) { g_source_remove(d->tick); d->tick = 0; }
  if (d->watch) { g_source_remove(d->watch); d->watch = 0; }
}

void xp_dupes_show(XpWindow *w, GFile *dir) {
  char *root = g_file_get_path(dir);
  if (!root) { xp_toast(w, "Duplicates can only be searched on this PC's drives."); return; }
  Dupes *d = g_new0(Dupes, 1);
  d->w = w;
  d->root = root;
  d->cancel = g_cancellable_new();
  d->hidden = xp_set->show_hidden;
  d->dlg = xp_dialog_new(w, "Find duplicate files", 720);
  gtk_window_set_default_size(GTK_WINDOW(d->dlg), 720, 560);
  GtkWidget *body = xp_dialog_body(d->dlg);
  char *disp = xp_file_display_path(dir);
  char *t = g_strdup_printf("Duplicate files in %s", disp);
  xp_dialog_label(body, t, "xp-big");
  g_free(t); g_free(disp);
  xp_dialog_label(body, "Files are the same when every byte is the same. Checked copies go to the Recycle Bin, "
                        "and one copy of each file is always kept.", "dim-label");
  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  d->spinner = gtk_spinner_new();
  gtk_spinner_start(GTK_SPINNER(d->spinner));
  d->status = gtk_label_new("Looking...");
  gtk_label_set_xalign(GTK_LABEL(d->status), 0);
  gtk_label_set_wrap(GTK_LABEL(d->status), TRUE);
  gtk_box_append(GTK_BOX(row), d->spinner);
  gtk_box_append(GTK_BOX(row), d->status);
  gtk_box_append(GTK_BOX(body), row);
  d->list = gtk_list_box_new();
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(d->list), GTK_SELECTION_NONE);
  gtk_widget_add_css_class(d->list, "xp-dupes");
  GtkWidget *sw = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), d->list);
  gtk_widget_set_vexpand(sw, TRUE);
  gtk_widget_set_size_request(sw, -1, 320);
  gtk_box_append(GTK_BOX(body), sw);
  d->keep_new = xp_dialog_button(d->dlg, "Keep newest", FALSE, G_CALLBACK(keep_new), d);
  d->keep_old = xp_dialog_button(d->dlg, "Keep oldest", FALSE, G_CALLBACK(keep_old), d);
  d->trash_btn = xp_dialog_button(d->dlg, "Move checked to Recycle Bin", FALSE, G_CALLBACK(to_trash), d);
  gtk_widget_add_css_class(d->trash_btn, "destructive-action");
  xp_dialog_button(d->dlg, "Close", TRUE, G_CALLBACK(dlg_close), d);
  gtk_widget_set_sensitive(d->keep_new, FALSE);
  gtk_widget_set_sensitive(d->keep_old, FALSE);
  gtk_widget_set_sensitive(d->trash_btn, FALSE);
  /* d lives as long as the dialog; the thread only touches the counters and
   * d->root/cancel/hidden, and scan_done looks d up again through the dialog */
  g_object_set_data_full(G_OBJECT(d->dlg), "xp-dupes-owner", d, (GDestroyNotify)dupes_free);
  g_object_set_data(G_OBJECT(d->dlg), "xp-dupes", d);
  g_signal_connect(d->dlg, "destroy", G_CALLBACK(dlg_gone), d);
  gtk_window_present(GTK_WINDOW(d->dlg));
  start_scan(d);
}
