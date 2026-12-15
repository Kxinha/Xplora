#include "xplora.h"
#include <string.h>
#include <stdlib.h>
#include <malloc.h>
#include <sys/stat.h>
#include <glib/gstdio.h>
#include <gdk-pixbuf/gdk-pixbuf.h>

static guint32 saved_umask = 0022;
guint32 xp_initial_umask(void) { return saved_umask; }

/* built against GTK 4.14 for old distros; newer GTK still gets the property at run time */
#if !GTK_CHECK_VERSION(4, 20, 0)
#define GTK_INTERFACE_COLOR_SCHEME_DARK 2
#define GTK_INTERFACE_COLOR_SCHEME_LIGHT 3
#endif

static GtkCssProvider *palette_css, *style_css;
static char *auto_icon_theme;   /* set when Xplora picked the icon theme itself */
static char *base_icon_theme;   /* the desktop's icon theme, before the Windows look covers it */
static gboolean fonts_registered;

static char *kde_accent(void) {
  GKeyFile *k = g_key_file_new();
  char *p = g_build_filename(g_get_user_config_dir(), "kdeglobals", NULL);
  char *r = NULL;
  if (g_key_file_load_from_file(k, p, 0, NULL)) {
    char *v = g_key_file_get_string(k, "General", "AccentColor", NULL);
    if (!v) v = g_key_file_get_string(k, "Colors:Selection", "BackgroundNormal", NULL);
    if (v) {
      int rr, gg, bb;
      if (sscanf(v, "%d,%d,%d", &rr, &gg, &bb) == 3) r = g_strdup_printf("#%02x%02x%02x", rr, gg, bb);
      else if (v[0] == '#') r = g_strdup(v);
      g_free(v);
    }
  }
  g_free(p); g_key_file_free(k);
  return r;
}

/* The desktop's GTK theme and dark preference, read once before Xplora switches
 * to GTK's built-in theme. Third party themes (Breeze, Arc, adw-gtk3...) style
 * widgets with their own fixed colours that clash with Xplora's palette, like
 * dark grey text on the dark background; they are only used to guess dark mode. */
static char *sys_theme;
static gboolean sys_prefer_dark;

static gboolean system_is_dark(void) {
  GtkSettings *s = gtk_settings_get_default();
  if (!s) return FALSE;
  if (g_object_class_find_property(G_OBJECT_GET_CLASS(s), "gtk-interface-color-scheme")) {
    int v = 0;
    g_object_get(s, "gtk-interface-color-scheme", &v, NULL);
    if (v == GTK_INTERFACE_COLOR_SCHEME_DARK) return TRUE;
    if (v == GTK_INTERFACE_COLOR_SCHEME_LIGHT) return FALSE;
  }
  if (sys_prefer_dark) return TRUE;
  if (!sys_theme) return FALSE;
  char *low = g_ascii_strdown(sys_theme, -1);
  gboolean d = strstr(low, "dark") != NULL;
  g_free(low);
  return d;
}

static gboolean applying;
static int effective_mode = -1;

/* View > Size: Normal, Smaller, Smallest. Text, sidebar and Home icons and the
 * bars around the files shrink together; the file views keep their own icon
 * sizes (Ctrl+wheel). Font sizes are written in pt from the desktop font, so
 * menus and dialogs do not shrink twice. */
static char *size_css(void) {
  static const double factor[] = {1.0, 0.88, 0.78};
  int k = CLAMP(xp_set->ui_size, 0, 2);
  if (!k) return g_strdup("");
  double f = factor[k];
  char *fn = NULL;
  g_object_get(gtk_settings_get_default(), "gtk-font-name", &fn, NULL);
  PangoFontDescription *fd = pango_font_description_from_string(fn ? fn : "Sans 10");
  double pt = pango_font_description_get_size(fd) / (double)PANGO_SCALE;
  if (pango_font_description_get_size_is_absolute(fd)) pt = pt * 72.0 / 96.0;
  if (pt < 6 || pt > 30) pt = 10;
  pango_font_description_free(fd);
  g_free(fn);
#define PX(v) ((int)((v) * f + 0.5))
  char ptb[G_ASCII_DTOSTR_BUF_SIZE];
  g_ascii_formatd(ptb, sizeof ptb, "%.1f", pt * f);
  return g_strdup_printf(
    "window, popover, tooltip { font-size: %spt; }"
    ".xp-tabbar { min-height: %dpx; } .xp-tab { min-height: %dpx; margin-top: %dpx; min-width: %dpx; }"
    ".xp-tab .xp-tab-close { min-width: %dpx; min-height: %dpx; }"
    ".xp-newtab { min-height: %dpx; min-width: %dpx; margin-top: %dpx; }"
    ".xp-winctl button { min-width: %dpx; min-height: %dpx; }"
    ".xp-navbar { padding: %dpx 8px %dpx 8px; } .xp-cmdbar { padding: %dpx 8px %dpx 8px; }"
    ".xp-flat, .xp-navbar button, .xp-cmdbar button, .xp-cmdbar menubutton > button { min-height: %dpx; }"
    ".xp-navbar button { min-width: %dpx; }"
    ".xp-address { min-height: %dpx; } .xp-address entry { min-height: %dpx; }"
    ".xp-crumb, .xp-crumb-sep { min-height: %dpx; }"
    "entry.xp-search { min-height: %dpx; }"
    ".xp-sidebar row { padding: %dpx 8px; min-height: %dpx; }"
    ".xp-sidebar row.xp-section { margin-top: %dpx; }"
    "columnview > header > button { padding: %dpx 10px; }"
    "columnview > listview > row > cell { padding: %dpx 8px; }"
    ".compact columnview > listview > row > cell { padding: 0 8px; }"
    ".xp-status { min-height: %dpx; } .xp-status button { min-height: %dpx; }"
    "popover.menu modelbutton { min-height: %dpx; }"
    "image.xp-side-ic { -gtk-icon-size: %dpx; } image.xp-pin-ic { -gtk-icon-size: %dpx; }"
    "image.xp-card-ic { -gtk-icon-size: %dpx; } image.xp-recent-ic { -gtk-icon-size: %dpx; }"
    "image.xp-drive-ic { -gtk-icon-size: %dpx; }"
    "button.xp-card { padding: %dpx %dpx; }",
    ptb,
    PX(40), PX(33), PX(7), PX(120), PX(24), PX(24), PX(30), PX(32), PX(8), PX(46), PX(36),
    PX(6), PX(4), PX(2), PX(6), PX(30), PX(32), PX(32), PX(30), PX(28), PX(32),
    PX(5) > 1 ? PX(5) - (k == 2 ? 1 : 0) : 1, PX(22), PX(10), PX(4), PX(3) > 0 ? PX(3) - (k == 2 ? 1 : 0) : 0,
    PX(26), PX(22), PX(28),
    PX(18), PX(12), PX(40), PX(20), PX(44), PX(8), PX(10));
#undef PX
}

void xp_theme_apply(void) {
  GtkSettings *s = gtk_settings_get_default();
  if (!s) return;
  applying = TRUE;
  gboolean has_ics = g_object_class_find_property(G_OBJECT_GET_CLASS(s), "gtk-interface-color-scheme") != NULL;
  int mode = xp_set->theme;              /* 0 system 1 light 2 dark 3 black */
  if (mode == 0) {
    if (has_ics) gtk_settings_reset_property(s, "gtk-interface-color-scheme");
    mode = system_is_dark() ? 2 : 1;
  }
  /* GTK's own theme has to be told the variant too (scrollbars, checks, menus) */
  if (has_ics) {
    int v = 0, want = mode == 1 ? GTK_INTERFACE_COLOR_SCHEME_LIGHT : GTK_INTERFACE_COLOR_SCHEME_DARK;
    g_object_get(s, "gtk-interface-color-scheme", &v, NULL);
    if (v != want) g_object_set(s, "gtk-interface-color-scheme", want, NULL);
  } else {
    g_object_set(s, "gtk-application-prefer-dark-theme", mode != 1, NULL);
  }
  effective_mode = mode;
  /* Breeze symbolic icons are not recolored by GTK, so dark mode needs breeze-dark */
  const char *base = base_icon_theme;
  if (auto_icon_theme && g_str_has_prefix(auto_icon_theme, "breeze")) {
    const char *want = mode == 1 ? "breeze" : "breeze-dark";
    char *dir = g_build_filename("/usr/share/icons", want, NULL);
    if (g_file_test(dir, G_FILE_TEST_IS_DIR)) base = want;
    g_free(dir);
  }
  if (xp_set->look == 0 && !fonts_registered) { xp_look_register_fonts(); fonts_registered = TRUE; }
  const char *icon_theme = xp_set->look == 0 ? xp_look_icon_theme(base) : NULL;
  if (!icon_theme) icon_theme = base;
  char *cur_icons = NULL;
  g_object_get(s, "gtk-icon-theme-name", &cur_icons, NULL);
  if (icon_theme && g_strcmp0(cur_icons, icon_theme)) g_object_set(s, "gtk-icon-theme-name", icon_theme, NULL);
  g_free(cur_icons);
  char *acc = NULL;
  if (xp_set->accent && !strcmp(xp_set->accent, "kde")) acc = kde_accent();
  else if (xp_set->accent && xp_set->accent[0] == '#') acc = g_strdup(xp_set->accent);
  GdkRGBA a;
  if (!acc || !gdk_rgba_parse(&a, acc)) {
    g_free(acc);
    acc = g_strdup(mode == 1 ? "#005fb8" : "#60cdff");
    gdk_rgba_parse(&a, acc);
  }
  double lum = 0.2126 * a.red + 0.7152 * a.green + 0.0722 * a.blue;
  const char *acc_fg = lum > 0.55 ? "#000000" : "#ffffff";
  const char *pal;
  if (mode == 1)
    pal = "@define-color xp_tabbar #e9edf2; @define-color xp_chrome #f9f9f9; @define-color xp_content #ffffff;"
          "@define-color xp_side #ffffff; @define-color xp_fg #1b1b1b; @define-color xp_fg2 #5f5f5f;"
          "@define-color xp_border #e5e5e5; @define-color xp_hover rgba(0,0,0,0.045); @define-color xp_press rgba(0,0,0,0.08);"
          "@define-color xp_entry #ffffff; @define-color xp_entry_hover #f6f6f6; @define-color xp_card #fbfbfb;"
          "@define-color xp_card_border #e8e8e8; @define-color xp_card_hover #f3f3f3;"
          "@define-color xp_sel mix(@xp_accent, #ffffff, 0.80); @define-color xp_sel_hover mix(@xp_accent, #ffffff, 0.72);"
          "@define-color xp_side_sel rgba(0,0,0,0.06);";
  else if (mode == 2)
    pal = "@define-color xp_tabbar #1c1c1c; @define-color xp_chrome #2b2b2b; @define-color xp_content #191919;"
          "@define-color xp_side #1f1f1f; @define-color xp_fg #ffffff; @define-color xp_fg2 #c5c5c5;"
          "@define-color xp_border #353535; @define-color xp_hover rgba(255,255,255,0.06); @define-color xp_press rgba(255,255,255,0.10);"
          "@define-color xp_entry #2f2f2f; @define-color xp_entry_hover #353535; @define-color xp_card #2b2b2b;"
          "@define-color xp_card_border #383838; @define-color xp_card_hover #323232;"
          "@define-color xp_sel mix(@xp_accent, #191919, 0.72); @define-color xp_sel_hover mix(@xp_accent, #191919, 0.64);"
          "@define-color xp_side_sel rgba(255,255,255,0.08);";
  else
    pal = "@define-color xp_tabbar #000000; @define-color xp_chrome #0d0d0d; @define-color xp_content #000000;"
          "@define-color xp_side #000000; @define-color xp_fg #f2f2f2; @define-color xp_fg2 #a8a8a8;"
          "@define-color xp_border #1e1e1e; @define-color xp_hover rgba(255,255,255,0.07); @define-color xp_press rgba(255,255,255,0.11);"
          "@define-color xp_entry #111111; @define-color xp_entry_hover #171717; @define-color xp_card #0d0d0d;"
          "@define-color xp_card_border #1e1e1e; @define-color xp_card_hover #161616;"
          "@define-color xp_sel mix(@xp_accent, #000000, 0.70); @define-color xp_sel_hover mix(@xp_accent, #000000, 0.62);"
          "@define-color xp_side_sel rgba(255,255,255,0.09);";
  /* Windows look with the Windows accent: the light blue (or grey in dark) item highlight of Explorer */
  const char *rows = "@define-color xp_row_hover @xp_hover;";
  if (xp_set->look == 0 && (!xp_set->accent || !*xp_set->accent))
    rows = mode == 1 ? "@define-color xp_row_hover #e5f3ff; @define-color xp_sel #cce8ff; @define-color xp_sel_hover #b9defc;"
         : mode == 2 ? "@define-color xp_row_hover #2a2a2a; @define-color xp_sel #3b3b3b; @define-color xp_sel_hover #454545;"
                     : "@define-color xp_row_hover #141414; @define-color xp_sel #2b2b2b; @define-color xp_sel_hover #353535;";
  const char *font_rule = xp_set->look == 0
    ? "window, popover, tooltip { font-family: \"Segoe UI Variable Text\", \"Segoe UI\", \"Selawik\", sans-serif; }"
    : "";
  char *size = size_css();
  char *css = g_strdup_printf(
    "@define-color xp_accent %s; @define-color xp_accent_fg %s; %s %s"
    "@define-color accent_bg_color @xp_accent; @define-color accent_color @xp_accent; @define-color accent_fg_color @xp_accent_fg;"
    "@define-color window_bg_color @xp_chrome; @define-color window_fg_color @xp_fg; @define-color view_bg_color @xp_content;"
    "@define-color view_fg_color @xp_fg; @define-color popover_bg_color @xp_card; @define-color popover_fg_color @xp_fg;"
    "@define-color card_bg_color @xp_card; @define-color dialog_bg_color @xp_chrome; @define-color theme_selected_bg_color @xp_accent;"
    "%s %s",
    acc, acc_fg, pal, rows, font_rule, size);
  g_free(size);
  if (!palette_css) {
    palette_css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(palette_css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
  }
  gtk_css_provider_load_from_string(palette_css, css);
  g_free(css); g_free(acc);
  for (GList *l = xp_windows(); l; l = l->next) {
    XpWindow *w = l->data;
    GtkWidget *ww = GTK_WIDGET(w->win);
    if (xp_set->compact) gtk_widget_add_css_class(ww, "compact"); else gtk_widget_remove_css_class(ww, "compact");
  }
  applying = FALSE;
}

static void on_scheme_changed(GObject *o, GParamSpec *p, gpointer u) {
  if (applying || xp_set->theme != 0) return;
  int m = system_is_dark() ? 2 : 1;
  if (m != effective_mode) xp_theme_apply();
}

/* ---- accelerators ---- */
typedef struct { const char *action; const char *accels[10]; } Accel;
static const Accel accels[] = {
  {"win.new-tab", {"<Control>t", NULL}},
  {"win.close-tab", {"<Control>w", "<Control>F4", NULL}},
  {"win.next-tab", {"<Control>Tab", "<Control>Page_Down", NULL}},
  {"win.prev-tab", {"<Control><Shift>Tab", "<Control><Shift>ISO_Left_Tab", "<Control>Page_Up", NULL}},
  {"win.reopen-tab", {"<Control><Shift>t", NULL}},
  {"win.new-window", {"<Control>n", NULL}},
  {"win.back", {"<Alt>Left", "Back", NULL}},
  {"win.forward", {"<Alt>Right", "Forward", NULL}},
  {"win.up", {"<Alt>Up", NULL}},
  {"win.home", {"<Alt>Home", NULL}},
  {"win.refresh", {"<Control>r", NULL}},
  {"win.pane-copy", {"F5", NULL}},
  {"win.pane-move", {"F6", NULL}},
  {"win.dual-pane", {"F3", NULL}},
  {"win.focus-address", {"<Control>l", "<Alt>d", "F4", NULL}},
  {"win.focus-search", {"<Control>f", "<Control>e", NULL}},
  {"win.new-folder", {"<Control><Shift>n", NULL}},
  {"win.search-options", {"<Control><Shift>f", NULL}},
  {"win.properties", {"<Alt>Return", "<Alt>KP_Enter", NULL}},
  {"win.toggle-hidden", {"<Control>h", NULL}},
  {"win.toggle-preview", {"<Alt>p", "<Alt><Shift>p", NULL}},
  {"win.zoom-in", {"<Control>plus", "<Control>equal", "<Control>KP_Add", NULL}},
  {"win.zoom-out", {"<Control>minus", "<Control>KP_Subtract", NULL}},
  {"win.fullscreen", {"F11", NULL}},
  {"win.shortcuts", {"F1", "<Control>question", NULL}},
  {"win.options", {"<Control>comma", NULL}},
  {"win.disk-usage", {"<Control><Shift>u", NULL}},
  {"win.open-terminal", {"<Control><Alt>t", NULL}},
  {"win.quit", {"<Control>q", NULL}},
  {"win.compress", {"<Control><Alt>z", NULL}},
  {"win.compress-dialog", {"<Control><Alt><Shift>z", NULL}},
  {"win.extract", {"<Control><Alt>x", NULL}},
  {"win.extract-here", {"<Control><Alt><Shift>x", NULL}},
  {"win.extract-all", {"<Control><Alt>e", NULL}},
};

static void set_accels(GtkApplication *app) {
  for (guint i = 0; i < G_N_ELEMENTS(accels); i++)
    gtk_application_set_accels_for_action(app, accels[i].action, accels[i].accels);
  /* Ctrl+Shift+1..8 view modes, with the shifted symbols of US and ABNT2 layouts */
  const char *sym[8][3] = {{"1", "exclam", NULL}, {"2", "at", NULL}, {"3", "numbersign", NULL}, {"4", "dollar", NULL},
                           {"5", "percent", NULL}, {"6", "asciicircum", "dead_diaeresis"}, {"7", "ampersand", NULL},
                           {"8", "asterisk", NULL}};
  for (int i = 0; i < 8; i++) {
    char *a = g_strdup_printf("win.view-mode(%d)", i + 1);
    const char *list[4] = {NULL};
    char *s[3] = {NULL};
    int n = 0;
    for (int j = 0; j < 3 && sym[i][j]; j++) { s[j] = g_strdup_printf("<Control><Shift>%s", sym[i][j]); list[n++] = s[j]; }
    gtk_application_set_accels_for_action(app, a, list);
    for (int j = 0; j < 3; j++) g_free(s[j]);
    g_free(a);
  }
  for (int i = 1; i <= 9; i++) {
    char *a = g_strdup_printf("win.goto-tab(%d)", i);
    char *k = g_strdup_printf("<Alt>%d", i);
    const char *list[] = {k, NULL};
    gtk_application_set_accels_for_action(app, a, list);
    g_free(a); g_free(k);
  }
}

/* X11 without a compositor (Openbox, i3, LXQt without picom) has no
 * transparent windows: the rounded corners and the shadow around menus and
 * tooltips came out as a black frame. There they get square corners and a
 * thin border instead; it follows a compositor starting or stopping. */
static GtkCssProvider *flat_css;
static void composited_changed(GdkDisplay *d, GParamSpec *ps, gpointer u) {
  gboolean flat = !gdk_display_is_composited(d);
  if (flat && !flat_css) {
    flat_css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(flat_css,
      "popover, popover.menu { box-shadow: none; margin: 0; padding: 0; }"
      "popover > contents, popover.menu contents { border-radius: 0; box-shadow: none; border: 1px solid @xp_border; }"
      "popover > arrow { background: none; border: none; }"
      "tooltip, tooltip.background { border-radius: 0; box-shadow: none; margin: 0; padding: 4px 8px; border: 1px solid @xp_border; }");
    gtk_style_context_add_provider_for_display(d, GTK_STYLE_PROVIDER(flat_css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 2);
  } else if (!flat && flat_css) {
    gtk_style_context_remove_provider_for_display(d, GTK_STYLE_PROVIDER(flat_css));
    g_clear_object(&flat_css);
  }
}

void xp_app_startup(GApplication *app, gpointer u) {
  xp_settings_load();
  style_css = gtk_css_provider_new();
  gtk_css_provider_load_from_resource(style_css, "/io/github/kxinha/Xplora/style.css");
  /* batch icon search paths before applying theme name once */
  GtkIconTheme *it = gtk_icon_theme_get_for_display(gdk_display_get_default());
  gtk_icon_theme_add_resource_path(it, "/io/github/kxinha/Xplora/icons");
  if (xp_appdir) {
    char *ic = g_build_filename(xp_appdir, "usr", "share", "icons", NULL);
    gtk_icon_theme_add_search_path(it, ic);
    g_free(ic);
  }
  gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(style_css),
                                             GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  composited_changed(gdk_display_get_default(), NULL, NULL);
  g_signal_connect(gdk_display_get_default(), "notify::composited", G_CALLBACK(composited_changed), NULL);
  /* a user stylesheet can override everything */
  char *user_css = g_build_filename(g_get_user_config_dir(), "xplora", "custom.css", NULL);
  if (g_file_test(user_css, G_FILE_TEST_EXISTS)) {
    GtkCssProvider *u2 = gtk_css_provider_new();
    gtk_css_provider_load_from_path(u2, user_css);
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(u2),
                                               GTK_STYLE_PROVIDER_PRIORITY_USER);
    g_object_unref(u2);
  }
  g_free(user_css);
  GtkSettings *s = gtk_settings_get_default();
  g_object_get(s, "gtk-theme-name", &sys_theme, "gtk-application-prefer-dark-theme", &sys_prefer_dark, NULL);
  if (xp_saved_gtk_theme) { g_free(sys_theme); sys_theme = g_strdup(xp_saved_gtk_theme); }
  g_object_set(s, "gtk-theme-name", "Default", NULL);
  char *gtk_ini = g_build_filename(g_get_user_config_dir(), "gtk-4.0", "settings.ini", NULL);
  /* on Plasma use the same icons as Dolphin when GTK was not told otherwise */
  char *cur_theme = NULL;
  g_object_get(s, "gtk-icon-theme-name", &cur_theme, NULL);
  g_clear_pointer(&base_icon_theme, g_free);
  if (!g_file_test(gtk_ini, G_FILE_TEST_EXISTS) && (!cur_theme || !g_ascii_strcasecmp(cur_theme, "Adwaita"))) {
    GKeyFile *k = g_key_file_new();
    char *kg = g_build_filename(g_get_user_config_dir(), "kdeglobals", NULL);
    char *theme = g_key_file_load_from_file(k, kg, 0, NULL) ? g_key_file_get_string(k, "Icons", "Theme", NULL) : NULL;
    const char *de = g_getenv("XDG_CURRENT_DESKTOP");
    if (!theme && de && strstr(de, "KDE")) theme = g_strdup("breeze");
    if (theme) {
      char *dir = g_build_filename("/usr/share/icons", theme, NULL);
      if (g_file_test(dir, G_FILE_TEST_IS_DIR)) {
        auto_icon_theme = g_strdup(theme);
        base_icon_theme = g_strdup(theme);
      }
      g_free(dir);
    }
    g_free(theme); g_free(kg); g_key_file_free(k);
  }
  if (!base_icon_theme) base_icon_theme = cur_theme ? g_strdup(cur_theme) : g_strdup("hicolor");
  g_free(cur_theme);
  g_free(gtk_ini);
  g_object_set(s, "gtk-decoration-layout", "icon:minimize,maximize,close", NULL);
  g_signal_connect(s, "notify::gtk-interface-color-scheme", G_CALLBACK(on_scheme_changed), NULL);
  g_signal_connect(s, "notify::gtk-application-prefer-dark-theme", G_CALLBACK(on_scheme_changed), NULL);
  xp_theme_apply();
  set_accels(GTK_APPLICATION(app));
  if (!u) xp_update_init(GTK_APPLICATION(app));
  xp_archive_init();
  gtk_window_set_default_icon_name(XP_APP_ID);
}

static void activate(GApplication *app, gpointer u) {
  GList *ws = xp_windows();
  if (ws && !g_getenv("XPLORA_NEW_WINDOW")) {
    /* a second launch opens a new window in the same process, like explorer.exe */
    xp_window_new(GTK_APPLICATION(app), NULL);
    return;
  }
  /* after an update the tabs come back whatever the options say */
  gboolean again = g_getenv("XPLORA_RESTARTED") != NULL;
  g_unsetenv("XPLORA_RESTARTED");
  if (!ws && (again || (xp_set->restore_tabs && !xp_start_is_fixed())) && xp_set->session && xp_set->session[0]) {
    xp_window_new(GTK_APPLICATION(app), (const char *const *)xp_set->session);
    return;
  }
  xp_window_new(GTK_APPLICATION(app), NULL);
}

/* AppImage: AppRun points GLib, GIO and gdk-pixbuf at the bundled modules.
 * Load them now (one thread still) and drop the variables, so programs that
 * Xplora opens later see the system's own setup. */
char *xp_appdir;
static void appimage_env(void) {
  const char *ad = g_getenv("XPLORA_APPDIR");
  if (!ad || !*ad) return;
  xp_appdir = g_strdup(ad);
  g_vfs_get_default();
  g_settings_schema_source_get_default();
  GSList *fm = gdk_pixbuf_get_formats();
  g_slist_free(fm);
  const char *lc = g_getenv("GDK_PIXBUF_MODULE_FILE");
  if (lc && strstr(lc, "xplora-appimage")) g_unlink(lc);
  const char *vars[] = {"GIO_MODULE_DIR", "GSETTINGS_SCHEMA_DIR", "GDK_PIXBUF_MODULE_FILE", "GDK_PIXBUF_MODULEDIR",
                        "XPLORA_APPDIR", NULL};
  for (int i = 0; vars[i]; i++) g_unsetenv(vars[i]);
}

static void open_files(GApplication *app, GFile **files, int n, const char *hint, gpointer u) {
  GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
  for (int i = 0; i < n; i++) {
    GFileInfo *inf = g_file_query_info(files[i], "standard::type", 0, NULL, NULL);
    gboolean dir = inf && g_file_info_get_file_type(inf) == G_FILE_TYPE_DIRECTORY;
    if (inf) g_object_unref(inf);
    if (dir || !g_file_is_native(files[i])) g_ptr_array_add(a, g_file_get_uri(files[i]));
    else {
      /* a file: open its folder and select it, like explorer /select */
      GFile *p = g_file_get_parent(files[i]);
      if (p) {
        char *pu = g_file_get_uri(p), *bn = g_file_get_basename(files[i]);
        char *esc = g_uri_escape_string(bn, NULL, TRUE);
        g_ptr_array_add(a, g_strdup_printf("%s#select=%s", pu, esc));
        g_free(esc); g_free(pu); g_free(bn); g_object_unref(p);
      }
    }
  }
  g_ptr_array_add(a, NULL);
  xp_window_new(GTK_APPLICATION(app), (const char *const *)a->pdata);
  g_ptr_array_free(a, TRUE);
}

static void on_shutdown(GApplication *app, gpointer u) {
  xp_cols_flush();
  xp_settings_flush();
  xp_meta_idle_shutdown();
}

int main(int argc, char **argv) {
  /* Limit glibc per-thread malloc arenas before any worker thread starts:
   * prevents multi-arena anonymous heap bloat after loading huge directories. */
  mallopt(M_ARENA_MAX, 2);
  /* Decoded pictures are tens of MB each: keep them out of the heap, so they go
   * back to the system at once (glibc would raise this limit by itself). */
  mallopt(M_MMAP_THRESHOLD, 512 * 1024);
  /* Capture initial umask while single-threaded (props.c uses it safely). */
  saved_umask = umask(0);
  umask(saved_umask);
  /* Software rendering keeps the process tiny: the GL/Vulkan renderers load
   * the whole GPU driver (about 300 MB RSS on NVIDIA) for a file list. GDK still
   * opened a GL context at start even with the cairo renderer (Mesa's LLVM and
   * one thread per core, about 55 of 88 MB measured), so GL and Vulkan are turned
   * off too: GDK_DISABLE since GTK 4.16, GDK_DEBUG keys before. Only when the user
   * did not pick a renderer; programs started from Xplora get the original back. */
  if (!g_getenv("GSK_RENDERER")) {
    xp_env_override("GSK_RENDERER", "cairo");
    if (gtk_get_minor_version() >= 16) { if (!g_getenv("GDK_DISABLE")) xp_env_override("GDK_DISABLE", "gl,vulkan"); }
    else {
      const char *d = g_getenv("GDK_DEBUG");
      char *v = d && *d ? g_strconcat(d, ",gl-disable,vulkan-disable", NULL) : g_strdup("gl-disable,vulkan-disable");
      xp_env_override("GDK_DEBUG", v);
      g_free(v);
    }
  }
  /* GTK_THEME would force a third party theme over the built-in one (see sys_theme);
   * programs started from Xplora get it back */
  if (g_getenv("GTK_THEME")) { xp_saved_gtk_theme = g_strdup(g_getenv("GTK_THEME")); g_unsetenv("GTK_THEME"); }
  appimage_env();
  if (argc == 2 && !strcmp(argv[1], "--file-chooser-portal")) return xp_portal_run();
  GtkApplication *app = gtk_application_new(XP_APP_ID, G_APPLICATION_HANDLES_OPEN);
  g_signal_connect(app, "startup", G_CALLBACK(xp_app_startup), NULL);
  g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
  g_signal_connect(app, "open", G_CALLBACK(open_files), NULL);
  g_signal_connect(app, "shutdown", G_CALLBACK(on_shutdown), NULL);
  int r = g_application_run(G_APPLICATION(app), argc, argv);
  g_object_unref(app);
  xp_update_restart();
  return r;
}
