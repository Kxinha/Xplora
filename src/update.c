/* Update notice. Once a day Xplora asks GitHub (GitLab when GitHub can't be
 * reached) for the number of the latest release, with curl, and when it is newer
 * every window shows a bar: Update now, What's new, Skip this version, close.
 * Only the version number is fetched; nothing about the user is sent.
 * Options > General turns it off. Update now downloads, checks and installs it
 * with the release's own install.sh (the curl one-liner from the README) pinned
 * to that version, then Restart now starts the new one. */
#include "xplora.h"
#include <errno.h>
#include <string.h>
#include <unistd.h>

#define GITHUB_API   "https://api.github.com/repos/Kxinha/Xplora/releases/latest"
#define GITLAB_API   "https://gitlab.com/api/v4/projects/kxinha%2FXplora/releases/permalink/latest"
#define RELEASES_URL "https://github.com/Kxinha/Xplora/releases"
#define CHECK_EVERY  (20 * 3600)    /* seconds between automatic checks */

enum { IDLE, CHECKING, UPDATING, UPDATED, FAILED };

static char *latest;          /* newest version seen, without the v */
static gint64 last_check;     /* unix time of the last successful check */
static gboolean dismissed;    /* bar closed for this session */
static gboolean forced;       /* "Check now": show the bar even for a skipped version */
static int state = IDLE;
static char *fail_msg;
static gboolean need_reboot;  /* rpm-ostree: the new version comes with the next boot */
static char *self_exe;        /* this program (the .AppImage file for AppImages), taken at start */
static char *restart_prog;    /* run this once every window is closed */
static GPtrArray *bars;       /* Bar*, one per window */
static GtkWidget *prefs_label; /* status line in Options, weak */

typedef struct { GtkWidget *box, *icon, *spin, *label, *update, *notes, *skip, *close; } Bar;

/* ---------------------------------------------------------------- state */
static char *state_path(void) { return g_build_filename(g_get_user_state_dir(), "xplora", "update", NULL); }

static void state_load(void) {
  GKeyFile *k = g_key_file_new();
  char *p = state_path();
  if (g_key_file_load_from_file(k, p, 0, NULL)) {
    g_free(latest);
    latest = g_key_file_get_string(k, "update", "latest", NULL);
    last_check = g_key_file_get_int64(k, "update", "last_check", NULL);
  }
  g_free(p); g_key_file_free(k);
}

static void state_save(void) {
  GKeyFile *k = g_key_file_new();
  if (latest) g_key_file_set_string(k, "update", "latest", latest);
  g_key_file_set_int64(k, "update", "last_check", last_check);
  char *p = state_path(), *dir = g_path_get_dirname(p);
  g_mkdir_with_parents(dir, 0700);
  g_key_file_save_to_file(k, p, NULL);
  g_free(dir); g_free(p); g_key_file_free(k);
}

/* "1.10.2" > "1.9.9"; anything that isn't a version (a "dev" build) never is older */
static int vcmp(const char *a, const char *b) {
  int x[3] = {0}, y[3] = {0};
  if (!a || !b || sscanf(a, "%d.%d.%d", &x[0], &x[1], &x[2]) < 1 || sscanf(b, "%d.%d.%d", &y[0], &y[1], &y[2]) < 1)
    return 0;
  for (int i = 0; i < 3; i++) if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
  return 0;
}

static gboolean newer_available(void) { return latest && vcmp(latest, XP_VERSION) > 0; }

static gboolean is_prog(const char *p) { return p && g_file_test(p, G_FILE_TEST_IS_EXECUTABLE) && !g_file_test(p, G_FILE_TEST_IS_DIR); }

static void set_prefs_label(const char *text) {
  if (prefs_label) gtk_label_set_text(GTK_LABEL(prefs_label), text);
}

/* ------------------------------------------------------------------ bar */
void xp_update_refresh(void) {
  if (!bars) return;
  gboolean offer = newer_available() && !dismissed &&
                   (forced || (xp_set->check_updates && g_strcmp0(xp_set->skip_version, latest)));
  gboolean show = state == UPDATING || state == UPDATED || state == FAILED || offer;
  char *text = NULL;
  switch (state) {
  case UPDATING: text = g_strdup_printf("Updating Xplora to %s...", latest); break;
  case UPDATED:
    text = need_reboot ? g_strdup_printf("Xplora %s is installed. Restart the computer to use it.", latest)
                       : g_strdup_printf("Xplora %s is installed. Restart Xplora to use it, your tabs come back.", latest);
    break;
  case FAILED:   text = g_strdup_printf("The update didn't finish: %s", fail_msg ? fail_msg : "unknown error"); break;
  default:
    text = g_strdup_printf("A new version of Xplora is available: %s (you have %s).", latest ? latest : "", XP_VERSION);
  }
  for (guint i = 0; i < bars->len; i++) {
    Bar *b = bars->pdata[i];
    gtk_widget_set_visible(b->box, show);
    if (!show) continue;
    gtk_label_set_text(GTK_LABEL(b->label), text);
    gtk_widget_set_visible(b->spin, state == UPDATING);
    gtk_spinner_set_spinning(GTK_SPINNER(b->spin), state == UPDATING);
    gtk_widget_set_visible(b->icon, state != UPDATING);
    gtk_image_set_from_icon_name(GTK_IMAGE(b->icon), state == FAILED ? "xp-warn-symbolic"
                                 : state == UPDATED ? "xp-ok-symbolic" : "xp-update-symbolic");
    gtk_widget_set_visible(b->update, state != UPDATING && !(state == UPDATED && need_reboot));
    gtk_button_set_label(GTK_BUTTON(b->update), state == UPDATED ? "Restart now" : state == FAILED ? "Try again" : "Update now");
    gtk_widget_set_tooltip_text(b->update, state == UPDATED ? "Close every Xplora window and open the new version"
                                : xp_appdir ? "Download and install the new version (no password needed)"
                                : "Download and install the new version (your password is asked once)");
    gtk_widget_set_visible(b->notes, state != UPDATING);
    gtk_widget_set_visible(b->skip, state == IDLE);
    gtk_widget_set_visible(b->close, state != UPDATING);
  }
  g_free(text);
}

static void bar_gone(gpointer data, GObject *box) {
  for (guint i = 0; bars && i < bars->len; i++)
    if (((Bar *)bars->pdata[i])->box == (GtkWidget *)box) { g_free(g_ptr_array_steal_index(bars, i)); break; }
}

GtkWidget *xp_update_bar_new(void) {
  Bar *b = g_new0(Bar, 1);
  b->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_add_css_class(b->box, "xp-infobar");
  gtk_widget_add_css_class(b->box, "xp-update-bar");
  b->icon = gtk_image_new_from_icon_name("xp-update-symbolic");
  b->spin = gtk_spinner_new();
  b->label = gtk_label_new(NULL);
  gtk_label_set_xalign(GTK_LABEL(b->label), 0);
  gtk_label_set_wrap(GTK_LABEL(b->label), TRUE);
  gtk_widget_set_hexpand(b->label, TRUE);
  b->update = gtk_button_new_with_label("Update now");
  gtk_widget_add_css_class(b->update, "suggested-action");
  gtk_actionable_set_action_name(GTK_ACTIONABLE(b->update), "app.update-now");
  b->notes = gtk_button_new_with_label("What's new");
  gtk_actionable_set_action_name(GTK_ACTIONABLE(b->notes), "app.update-notes");
  b->skip = gtk_button_new_with_label("Skip this version");
  gtk_widget_set_tooltip_text(b->skip, "Don't tell me about this version again (Options > General can check again)");
  gtk_actionable_set_action_name(GTK_ACTIONABLE(b->skip), "app.update-skip");
  b->close = gtk_button_new_from_icon_name("xp-win-close-symbolic");
  gtk_widget_add_css_class(b->close, "flat");
  gtk_widget_set_tooltip_text(b->close, "Hide until Xplora is opened again");
  gtk_actionable_set_action_name(GTK_ACTIONABLE(b->close), "app.update-dismiss");
  GtkWidget *kids[] = {b->icon, b->spin, b->label, b->update, b->notes, b->skip, b->close};
  for (guint i = 0; i < G_N_ELEMENTS(kids); i++) {
    gtk_widget_set_valign(kids[i], GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(b->box), kids[i]);
  }
  if (!bars) bars = g_ptr_array_new();
  g_ptr_array_add(bars, b);
  g_object_weak_ref(G_OBJECT(b->box), bar_gone, NULL);
  gtk_widget_set_visible(b->box, FALSE);
  xp_update_refresh();
  return b->box;
}

gboolean xp_update_bar_shown(void) {
  return bars && bars->len && gtk_widget_get_visible(((Bar *)bars->pdata[0])->box);
}

/* ---------------------------------------------------------------- check */
static const char *const apis[] = {GITHUB_API, GITLAB_API};

static void fetch(guint which);

static char *parse_tag(const char *json) {
  if (!json) return NULL;
  GMatchInfo *mi = NULL;
  GRegex *re = g_regex_new("\"tag_name\"\\s*:\\s*\"v?([0-9]+(?:\\.[0-9]+){0,2})\"", 0, 0, NULL);
  char *v = NULL;
  if (g_regex_match(re, json, 0, &mi)) v = g_match_info_fetch(mi, 1);
  g_match_info_free(mi); g_regex_unref(re);
  return v;
}

static void check_done(const char *ver) {
  gboolean was_forced = forced;
  state = IDLE;
  if (ver) {
    g_free(latest); latest = g_strdup(ver);
    last_check = g_get_real_time() / G_USEC_PER_SEC;
    state_save();
    char *t = newer_available() ? g_strdup_printf("Xplora %s is available.", latest)
                                : g_strdup_printf("You have the latest version (%s).", XP_VERSION);
    set_prefs_label(t);
    g_free(t);
    if (was_forced) dismissed = FALSE;
  } else {
    set_prefs_label("Couldn't reach GitHub or GitLab. Check the connection and try again.");
    forced = FALSE;
  }
  xp_update_refresh();
}

static void fetched(GObject *src, GAsyncResult *res, gpointer data) {
  guint which = GPOINTER_TO_UINT(data);
  char *out = NULL;
  GSubprocess *p = G_SUBPROCESS(src);
  gboolean ok = g_subprocess_communicate_utf8_finish(p, res, &out, NULL, NULL) && g_subprocess_get_successful(p);
  char *ver = ok ? parse_tag(out) : NULL;
  g_free(out);
  g_object_unref(p);
  if (ver || g_getenv("XPLORA_UPDATE_URL") || which + 1 >= G_N_ELEMENTS(apis)) check_done(ver);
  else fetch(which + 1);
  g_free(ver);
}

static void fetch(guint which) {
  const char *url = g_getenv("XPLORA_UPDATE_URL");   /* tests: a file:// JSON */
  if (!url) url = apis[which];
  GError *e = NULL;
  GSubprocess *p = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, &e,
                                    "curl", "-fsSL", "--max-time", "20", "--proto", "=https,file",
                                    "-A", "Xplora/" XP_VERSION, url, NULL);
  if (!p) {   /* no curl: nothing to check with */
    g_clear_error(&e);
    state = IDLE; forced = FALSE;
    set_prefs_label("Checking needs curl, which isn't installed.");
    return;
  }
  g_subprocess_communicate_utf8_async(p, NULL, NULL, fetched, GUINT_TO_POINTER(which));
}

static void start_check(gboolean force) {
  if (state == CHECKING && force) { forced = TRUE; set_prefs_label("Checking..."); }
  if (state == CHECKING || state == UPDATING) return;
  forced = force;
  state = CHECKING;
  set_prefs_label("Checking...");
  fetch(0);
}

static gboolean due_tick(gpointer u) {
  gint64 now = g_get_real_time() / G_USEC_PER_SEC;
  if (xp_set->check_updates && (now - last_check > CHECK_EVERY || now < last_check)) start_check(FALSE);
  return G_SOURCE_CONTINUE;
}

static gboolean first_tick(gpointer u) { due_tick(NULL); return G_SOURCE_REMOVE; }

void xp_update_check_now(GtkWidget *status_label) {
  if (prefs_label) g_object_remove_weak_pointer(G_OBJECT(prefs_label), (gpointer *)&prefs_label);
  prefs_label = status_label;
  if (prefs_label) g_object_add_weak_pointer(G_OBJECT(prefs_label), (gpointer *)&prefs_label);
  start_check(TRUE);
}

/* -------------------------------------------------------------- actions */
static void open_url(GtkApplication *app, const char *url) {
  GtkWindow *w = gtk_application_get_active_window(app);
  GtkUriLauncher *l = gtk_uri_launcher_new(url);
  gtk_uri_launcher_launch(l, w, NULL, NULL, NULL);
  g_object_unref(l);
}

static char *last_line(const char *out) {
  if (!out) return NULL;
  char **lines = g_strsplit(out, "\n", -1);
  char *r = NULL;
  for (int i = g_strv_length(lines) - 1; i >= 0 && !r; i--) {
    GString *s = g_string_new(NULL);
    for (const char *c = lines[i]; *c; c++) {   /* drop the installer's colour codes */
      if (*c == '\033') {
        if (c[1] == '[') { c += 2; while (*c && !(*c >= 0x40 && *c <= 0x7e)) c++; }
        else if (c[1]) c++;
        if (!*c) break;
        continue;
      }
      if ((guchar)*c < 0x20 && *c != '\t') continue;
      g_string_append_c(s, *c);
    }
    char *t = g_strstrip(g_string_free(s, FALSE));
    if (*t) r = t; else g_free(t);
  }
  g_strfreev(lines);
  return r;
}

static void updated(GObject *src, GAsyncResult *res, gpointer u) {
  GSubprocess *p = G_SUBPROCESS(src);
  char *out = NULL;
  g_subprocess_communicate_utf8_finish(p, res, &out, NULL, NULL);
  if (g_subprocess_get_if_exited(p) && g_subprocess_get_exit_status(p) == 0) {
    char *t = last_line(out);
    state = UPDATED;
    need_reboot = t && strstr(t, "Reboot to finish");
    g_free(t);
  }
  else {
    state = FAILED;
    g_free(fail_msg);
    int code = g_subprocess_get_if_exited(p) ? g_subprocess_get_exit_status(p) : 0;
    fail_msg = code == 126 || code == 127 ? g_strdup("the password wasn't given, nothing was changed.") : last_line(out);
  }
  g_free(out);
  g_object_unref(p);
  xp_update_refresh();
}

/* no controlling terminal: the installer then asks for the password with
 * pkexec (a desktop dialog) instead of sudo in a terminal nobody sees */
static void detach(gpointer u) { setsid(); }

/* Restart now: close every window (which saves the tabs), then main() runs the
 * new program in place of this one once the application has shut down. */
static void restart_now(GtkApplication *app) {
  if (xp_busy_jobs > 0) {
    XpWindow *w = xp_windows() ? xp_windows()->data : NULL;
    if (w) xp_toast(w, "Files are still being copied. Restart when that is done.");
    return;
  }
  char *local = g_build_filename(g_get_home_dir(), ".local", "bin", "xplora", NULL);
  const char *test = g_getenv("XPLORA_RESTART_PROG");
  const char *c[] = {test, xp_appdir ? self_exe : NULL, xp_appdir ? NULL : "/usr/bin/xplora", local, self_exe};
  for (guint i = 0; i < G_N_ELEMENTS(c) && !restart_prog; i++) if (is_prog(c[i])) restart_prog = g_strdup(c[i]);
  g_free(local);
  if (!restart_prog) return;
  g_autoptr(GList) all = g_list_copy(gtk_application_get_windows(app));
  for (GList *l = all; l; l = l->next) gtk_window_close(l->data);
  g_application_quit(G_APPLICATION(app));
}

void xp_update_restart(void) {
  if (!restart_prog) return;
  char **env = g_environ_setenv(xp_child_environ(), "XPLORA_RESTARTED", "1", TRUE);
  char *av[] = {restart_prog, NULL};
  execve(restart_prog, av, env);
  g_printerr("Xplora couldn't start again: %s\n", g_strerror(errno));
}

static void act_update_now(GSimpleAction *a, GVariant *pa, gpointer app) {
  if (!latest || state == UPDATING) return;
  if (state == UPDATED) { restart_now(app); return; }
  char *installer = g_getenv("XPLORA_INSTALLER_URL") ? g_strdup(g_getenv("XPLORA_INSTALLER_URL"))
                  : g_strdup_printf("https://raw.githubusercontent.com/Kxinha/Xplora/v%s/install.sh", latest);
  char *second = g_getenv("XPLORA_INSTALLER_URL") ? g_strdup("")
               : g_strdup_printf("https://gitlab.com/kxinha/Xplora/-/raw/v%s/install.sh", latest);
  GSubprocessLauncher *l = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE |
                                                     G_SUBPROCESS_FLAGS_STDIN_INHERIT);
  char **env = xp_child_environ();
  env = g_environ_setenv(env, "XPLORA_VERSION", latest, TRUE);
  /* the copy that is running, so the installer updates that one too */
  if (self_exe) env = g_environ_setenv(env, "XPLORA_REPLACE", self_exe, TRUE);
  g_subprocess_launcher_set_environ(l, env);
  g_strfreev(env);
  g_subprocess_launcher_set_child_setup(l, detach, NULL, NULL);
  GError *e = NULL;
  GSubprocess *p = g_subprocess_launcher_spawn(l, &e, "bash", "-c",
      "get() { [ -n \"$1\" ] && curl -fsSL --connect-timeout 15 --proto =https,file \"$1\"; }; "
      "s=$(get \"$1\") || { s=$(get \"$2\") && export XPLORA_MIRROR=gitlab; } || "
      "{ echo \"couldn't download the installer, check the connection\"; exit 1; }; "
      "bash -s -- --no-rar $3 <<<\"$s\"", "xplora-update",
      installer, second, xp_appdir ? "--user" : "", NULL);
  g_object_unref(l); g_free(installer); g_free(second);
  if (!p) {
    state = FAILED; g_free(fail_msg); fail_msg = g_strdup(e->message); g_error_free(e);
  } else {
    state = UPDATING;
    g_subprocess_communicate_utf8_async(p, NULL, NULL, updated, NULL);
  }
  xp_update_refresh();
}

static void act_update_notes(GSimpleAction *a, GVariant *pa, gpointer app) {
  char *u = latest ? g_strdup_printf(RELEASES_URL "/tag/v%s", latest) : g_strdup(RELEASES_URL);
  open_url(app, u); g_free(u);
}

static void act_update_skip(GSimpleAction *a, GVariant *pa, gpointer app) {
  g_free(xp_set->skip_version);
  xp_set->skip_version = g_strdup(latest ? latest : "");
  forced = FALSE;
  xp_settings_save();
  xp_update_refresh();
}

static void act_update_dismiss(GSimpleAction *a, GVariant *pa, gpointer app) {
  dismissed = TRUE; forced = FALSE;
  if (state == UPDATED || state == FAILED) state = IDLE;
  xp_update_refresh();
}

static void act_update_check(GSimpleAction *a, GVariant *pa, gpointer app) { xp_update_check_now(NULL); }

void xp_update_init(GtkApplication *app) {
  static const GActionEntry acts[] = {
    {"update-now", act_update_now}, {"update-notes", act_update_notes}, {"update-skip", act_update_skip},
    {"update-dismiss", act_update_dismiss}, {"update-check", act_update_check},
  };
  g_action_map_add_action_entries(G_ACTION_MAP(app), acts, G_N_ELEMENTS(acts), app);
  state_load();
  const char *ai = xp_appdir ? g_getenv("APPIMAGE") : NULL;
  self_exe = ai ? g_strdup(ai) : xp_appdir ? NULL : g_file_read_link("/proc/self/exe", NULL);
  /* a few seconds after start, so opening a window never waits on the network */
  g_timeout_add_seconds(g_getenv("XPLORA_UPDATE_URL") ? 1 : 8, first_tick, NULL);
  g_timeout_add_seconds(3600, due_tick, NULL);
}
