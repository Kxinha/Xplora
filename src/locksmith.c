/* "What's using this?" like PowerToys File Locksmith: which programs hold a
 * file or anything inside a folder open (open files, working folder, the
 * program itself, mapped libraries), with End task. Reads /proc only. */
#include "xplora.h"
#include <string.h>
#include <dirent.h>
#include <signal.h>
#include <unistd.h>
#include <errno.h>
#include <sys/types.h>

typedef struct { int pid; guint uid; char *name, *cmd, *what; } Proc;

typedef struct {
  XpWindow *w;
  GPtrArray *paths;    /* char*, what we look for */
  GtkWidget *dlg, *list, *status, *spinner, *hint;
  gboolean busy, hidden_others;
  guint again;
  GHashTable *termed;  /* pids sent SIGTERM: their button becomes Force end */
} Lock;

static void proc_free(Proc *p) { g_free(p->name); g_free(p->cmd); g_free(p->what); g_free(p); }

static gboolean under(const char *target, GPtrArray *paths) {
  for (guint i = 0; i < paths->len; i++) {
    const char *p = paths->pdata[i];
    size_t n = strlen(p);
    if (!strncmp(target, p, n) && (target[n] == 0 || target[n] == '/' || (n == 1 && p[0] == '/'))) return TRUE;
  }
  return FALSE;
}

static char *link_at(const char *dir, const char *name) {
  char *p = g_build_filename(dir, name, NULL);
  char *t = g_file_read_link(p, NULL);
  g_free(p);
  if (t && g_str_has_suffix(t, " (deleted)")) t[strlen(t) - 10] = 0;
  return t;
}

typedef struct { GPtrArray *paths; GPtrArray *procs; gboolean others; } Scan;

static void scan_thread(GTask *task, gpointer s, gpointer data, GCancellable *c) {
  Scan *sc = data;
  sc->procs = g_ptr_array_new_with_free_func((GDestroyNotify)proc_free);
  DIR *d = opendir("/proc");
  if (!d) { g_task_return_boolean(task, TRUE); return; }
  struct dirent *de;
  int me = getpid();
  guint myuid = getuid();
  while ((de = readdir(d))) {
    int pid = atoi(de->d_name);
    if (pid <= 0 || pid == me) continue;
    char *base = g_strdup_printf("/proc/%d", pid);
    GString *what = g_string_new(NULL);
    guint nhit = 0;
    const char *first = NULL;
    char *firstbuf = NULL;
    /* working folder and program */
    const char *links[][2] = {{"cwd", "working folder"}, {"exe", "program"}};
    for (guint k = 0; k < 2; k++) {
      char *t = link_at(base, links[k][0]);
      if (t && under(t, sc->paths)) {
        if (!nhit++) firstbuf = g_strdup(t);
        g_string_append_printf(what, "%s%s", what->len ? ", " : "", links[k][1]);
      }
      g_free(t);
    }
    /* open files */
    char *fdd = g_build_filename(base, "fd", NULL);
    DIR *fd = opendir(fdd);
    if (fd) {
      struct dirent *fe;
      guint nf = 0;
      while ((fe = readdir(fd))) {
        if (fe->d_name[0] == '.') continue;
        char *t = link_at(fdd, fe->d_name);
        if (t && t[0] == '/' && under(t, sc->paths)) { nf++; if (!nhit++) firstbuf = g_strdup(t); }
        g_free(t);
      }
      closedir(fd);
      if (nf) g_string_append_printf(what, "%s%u open file%s", what->len ? ", " : "", nf, nf == 1 ? "" : "s");
    } else if (errno == EACCES) {
      /* someone else's process: say so once */
      char *st = g_build_filename(base, "status", NULL);
      char *txt = NULL;
      if (g_file_get_contents(st, &txt, NULL, NULL)) {
        char *u = strstr(txt, "\nUid:");
        if (u && (guint)atoi(u + 5) != myuid) sc->others = TRUE;
      }
      g_free(txt); g_free(st);
    }
    g_free(fdd);
    /* mapped files (libraries, memory mapped data) */
    char *mp = g_build_filename(base, "maps", NULL);
    char *maps = NULL;
    if (g_file_get_contents(mp, &maps, NULL, NULL)) {
      guint nm = 0;
      GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
      char *save = NULL;
      for (char *line = strtok_r(maps, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *sl = strchr(line, '/');
        if (!sl) continue;
        if (g_str_has_suffix(sl, " (deleted)")) sl[strlen(sl) - 10] = 0;
        if (under(sl, sc->paths) && !g_hash_table_contains(seen, sl)) {
          g_hash_table_add(seen, sl);
          nm++;
          if (!nhit++) firstbuf = g_strdup(sl);
        }
      }
      g_hash_table_destroy(seen);
      if (nm) g_string_append_printf(what, "%s%u mapped file%s", what->len ? ", " : "", nm, nm == 1 ? "" : "s");
    }
    g_free(maps); g_free(mp);
    first = firstbuf;
    if (nhit) {
      Proc *p = g_new0(Proc, 1);
      p->pid = pid;
      char *cp = g_build_filename(base, "comm", NULL);
      if (g_file_get_contents(cp, &p->name, NULL, NULL)) g_strstrip(p->name);
      g_free(cp);
      cp = g_build_filename(base, "cmdline", NULL);
      gsize len = 0;
      if (g_file_get_contents(cp, &p->cmd, &len, NULL)) {
        for (gsize i = 0; i + 1 < len; i++) if (!p->cmd[i]) p->cmd[i] = ' ';
      }
      g_free(cp);
      cp = g_build_filename(base, "status", NULL);
      char *txt = NULL;
      if (g_file_get_contents(cp, &txt, NULL, NULL)) { char *u = strstr(txt, "\nUid:"); if (u) p->uid = atoi(u + 5); }
      g_free(txt); g_free(cp);
      if (first) g_string_append_printf(what, "\n%s", first);
      p->what = g_string_free(what, FALSE);
      what = NULL;
      g_ptr_array_add(sc->procs, p);
    }
    if (what) g_string_free(what, TRUE);
    g_free(firstbuf);
    g_free(base);
  }
  closedir(d);
  g_task_return_boolean(task, TRUE);
}

static void scan(Lock *l);

static gboolean rescan(gpointer d) {
  Lock *l = d;
  l->again = 0;
  scan(l);
  return G_SOURCE_REMOVE;
}

static void end_task(GtkButton *b, Lock *l) {
  int pid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "pid"));
  gboolean force = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "force"));
  if (kill(pid, force ? SIGKILL : SIGTERM) != 0) {
    char *s = g_strdup_printf("Could not end process %d: %s", pid, g_strerror(errno));
    gtk_label_set_text(GTK_LABEL(l->status), s);
    g_free(s);
    return;
  }
  gtk_widget_set_sensitive(GTK_WIDGET(b), FALSE);
  /* still there at the next look? the button turns into Force end */
  if (!force) g_hash_table_add(l->termed, GINT_TO_POINTER(pid));
  if (l->again) g_source_remove(l->again);
  l->again = g_timeout_add(1200, rescan, l);
}

static void end_all(GtkButton *b, Lock *l) {
  for (GtkWidget *r = gtk_widget_get_first_child(l->list); r; r = gtk_widget_get_next_sibling(r)) {
    GtkWidget *eb = g_object_get_data(G_OBJECT(r), "end");
    if (eb && gtk_widget_get_sensitive(eb)) end_task(GTK_BUTTON(eb), l);
  }
}

static void fill(Lock *l, GPtrArray *procs) {
  GtkWidget *c;
  while ((c = gtk_widget_get_first_child(l->list))) gtk_list_box_remove(GTK_LIST_BOX(l->list), c);
  guint myuid = getuid();
  GString *dump = g_string_new("XPLOCK n=");
  g_string_append_printf(dump, "%u pids=", procs->len);
  for (guint i = 0; i < procs->len; i++) {
    Proc *p = procs->pdata[i];
    g_string_append_printf(dump, "%d|", p->pid);
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_margin_top(row, 4); gtk_widget_set_margin_bottom(row, 4);
    GtkWidget *ic = gtk_image_new_from_icon_name("application-x-executable");
    gtk_image_set_pixel_size(GTK_IMAGE(ic), 24);
    GtkWidget *txt = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(txt, TRUE);
    char *who = xp_owner_name(p->uid, FALSE);
    char *h = g_strdup_printf("%s  (PID %d, %s)", p->name ? p->name : "?", p->pid, who);
    GtkWidget *hl = gtk_label_new(h);
    gtk_label_set_xalign(GTK_LABEL(hl), 0);
    gtk_widget_add_css_class(hl, "heading");
    GtkWidget *wl = gtk_label_new(p->what);
    gtk_label_set_xalign(GTK_LABEL(wl), 0);
    gtk_label_set_ellipsize(GTK_LABEL(wl), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_add_css_class(wl, "dim-label");
    if (p->cmd) gtk_widget_set_tooltip_text(txt, p->cmd);
    gtk_box_append(GTK_BOX(txt), hl);
    gtk_box_append(GTK_BOX(txt), wl);
    gboolean termed = g_hash_table_contains(l->termed, GINT_TO_POINTER(p->pid));
    GtkWidget *eb = gtk_button_new_with_label(termed ? "Force end" : "End task");
    gtk_widget_set_valign(eb, GTK_ALIGN_CENTER);
    if (termed) gtk_widget_add_css_class(eb, "destructive-action");
    g_object_set_data(G_OBJECT(eb), "pid", GINT_TO_POINTER(p->pid));
    g_object_set_data(G_OBJECT(eb), "force", GINT_TO_POINTER(termed));
    g_signal_connect(eb, "clicked", G_CALLBACK(end_task), l);
    if (p->uid != myuid && myuid != 0) gtk_widget_set_sensitive(eb, FALSE);
    gtk_box_append(GTK_BOX(row), ic);
    gtk_box_append(GTK_BOX(row), txt);
    gtk_box_append(GTK_BOX(row), eb);
    GtkWidget *lr = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(lr), row);
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(lr), FALSE);
    g_object_set_data(G_OBJECT(lr), "end", eb);
    gtk_list_box_append(GTK_LIST_BOX(l->list), lr);
    g_free(h); g_free(who);
  }
  char *s = procs->len ? g_strdup_printf("%u program%s using %s", procs->len, procs->len == 1 ? " is" : "s are",
                                         l->paths->len == 1 ? "this" : "these items")
                       : g_strdup("Nothing is using this right now.");
  gtk_label_set_text(GTK_LABEL(l->status), s);
  g_free(s);
  gtk_widget_set_visible(l->hint, l->hidden_others);
  puts(dump->str); fflush(stdout);
  g_string_free(dump, TRUE);
}

static void scan_done(GObject *o, GAsyncResult *r, gpointer d) {
  GtkWidget *dlg = d;
  Scan *sc = g_task_get_task_data(G_TASK(r));
  Lock *l = g_object_get_data(G_OBJECT(dlg), "xp-lock");
  if (l) {
    l->busy = FALSE;
    l->hidden_others = sc->others;
    gtk_spinner_stop(GTK_SPINNER(l->spinner));
    fill(l, sc->procs);
  }
  g_object_unref(dlg);
}

static void scan_free(Scan *sc) {
  g_ptr_array_free(sc->paths, TRUE);
  if (sc->procs) g_ptr_array_free(sc->procs, TRUE);
  g_free(sc);
}

static void scan(Lock *l) {
  if (l->busy) return;
  l->busy = TRUE;
  gtk_spinner_start(GTK_SPINNER(l->spinner));
  Scan *sc = g_new0(Scan, 1);
  sc->paths = g_ptr_array_new_with_free_func(g_free);
  for (guint i = 0; i < l->paths->len; i++) g_ptr_array_add(sc->paths, g_strdup(l->paths->pdata[i]));
  GTask *t = g_task_new(NULL, NULL, scan_done, g_object_ref(l->dlg));
  g_task_set_task_data(t, sc, (GDestroyNotify)scan_free);
  g_task_run_in_thread(t, scan_thread);
  g_object_unref(t);
}

static void refresh(GtkButton *b, Lock *l) { scan(l); }
static void close_dlg(GtkButton *b, Lock *l) { gtk_window_close(GTK_WINDOW(l->dlg)); }

static void lock_free(Lock *l) {
  if (l->again) g_source_remove(l->again);
  g_ptr_array_free(l->paths, TRUE);
  g_hash_table_destroy(l->termed);
  g_free(l);
}

static void dlg_gone(GtkWidget *w, Lock *l) {
  if (l->again) { g_source_remove(l->again); l->again = 0; }
  g_object_set_data(G_OBJECT(w), "xp-lock", NULL);
}

void xp_locksmith_show(XpWindow *w, GList *files) {
  Lock *l = g_new0(Lock, 1);
  l->w = w;
  l->paths = g_ptr_array_new_with_free_func(g_free);
  l->termed = g_hash_table_new(g_direct_hash, g_direct_equal);
  for (GList *x = files; x; x = x->next) {
    char *p = g_file_get_path(x->data);
    if (p) g_ptr_array_add(l->paths, p);
  }
  if (!l->paths->len) { xp_toast(w, "Only files on this PC can be checked."); lock_free(l); return; }
  l->dlg = xp_dialog_new(w, "What's using this?", 600);
  gtk_window_set_default_size(GTK_WINDOW(l->dlg), 600, 460);
  GtkWidget *body = xp_dialog_body(l->dlg);
  char *bn = g_path_get_basename(l->paths->pdata[0]);
  char *t = l->paths->len == 1 ? g_strdup_printf("Programs using \"%s\"", bn) : g_strdup_printf("Programs using %u items", l->paths->len);
  xp_dialog_label(body, t, "xp-big");
  g_free(t); g_free(bn);
  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  l->spinner = gtk_spinner_new();
  l->status = gtk_label_new("Looking...");
  gtk_label_set_xalign(GTK_LABEL(l->status), 0);
  gtk_box_append(GTK_BOX(row), l->spinner);
  gtk_box_append(GTK_BOX(row), l->status);
  gtk_box_append(GTK_BOX(body), row);
  l->list = gtk_list_box_new();
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(l->list), GTK_SELECTION_NONE);
  GtkWidget *sw = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), l->list);
  gtk_widget_set_vexpand(sw, TRUE);
  gtk_widget_set_size_request(sw, -1, 260);
  gtk_box_append(GTK_BOX(body), sw);
  l->hint = xp_dialog_label(body, "Programs of other users are hidden. Only an administrator can see and end them.", "dim-label");
  gtk_widget_set_visible(l->hint, FALSE);
  xp_dialog_button(l->dlg, "End all", FALSE, G_CALLBACK(end_all), l);
  xp_dialog_button(l->dlg, "Refresh", FALSE, G_CALLBACK(refresh), l);
  xp_dialog_button(l->dlg, "Close", TRUE, G_CALLBACK(close_dlg), l);
  g_object_set_data_full(G_OBJECT(l->dlg), "xp-lock-owner", l, (GDestroyNotify)lock_free);
  g_object_set_data(G_OBJECT(l->dlg), "xp-lock", l);
  g_signal_connect(l->dlg, "destroy", G_CALLBACK(dlg_gone), l);
  gtk_window_present(GTK_WINDOW(l->dlg));
  scan(l);
}
