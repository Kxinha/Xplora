/* Options dialog (like Windows Folder Options, plus more) and the
 * keyboard shortcut and alias cheat sheet. */
#include "xplora.h"
#include <string.h>

typedef struct { XpWindow *w; GtkWidget *win, *start_dd, *custom, *browse, *accent_dd, *color, *restore; } Prefs;

static void save_refresh(void) { xp_settings_save(); xp_window_all_refresh_views(); }

static void sync_state(const char *action, gboolean v) {
  for (GList *l = xp_windows(); l; l = l->next) {
    XpWindow *w = l->data;
    GAction *a = g_action_map_lookup_action(G_ACTION_MAP(w->win), action);
    if (a) g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(v));
  }
}

typedef struct { gboolean *field; const char *action; int kind; } Bind;   /* kind 0 refresh, 1 theme, 2 preview, 3 save only */

static void bool_toggled(GtkCheckButton *b, Bind *bd) {
  *bd->field = gtk_check_button_get_active(b);
  if (bd->action) sync_state(bd->action, *bd->field);
  if (bd->kind == 1) { xp_settings_save(); xp_theme_apply(); }
  else if (bd->kind == 2) {
    xp_settings_save();
    for (GList *l = xp_windows(); l; l = l->next) {
      XpWindow *w = l->data;
      gtk_widget_set_visible(w->preview, xp_set->preview_pane);
      xp_window_update_preview(w);
    }
  } else if (bd->kind == 3) xp_settings_save();
  else save_refresh();
}

static GtkWidget *check(const char *label, const char *tip, gboolean *field, const char *action, int kind) {
  GtkWidget *c = gtk_check_button_new_with_label(label);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(c), *field);
  if (tip) gtk_widget_set_tooltip_text(c, tip);
  Bind *bd = g_new0(Bind, 1);
  bd->field = field; bd->action = action; bd->kind = kind;
  g_object_set_data_full(G_OBJECT(c), "bind", bd, g_free);
  g_signal_connect(c, "toggled", G_CALLBACK(bool_toggled), bd);
  return c;
}

/* A "?" after an option: point at it (or click it) for what the option does */
static GtkWidget *help_btn(const char *text) {
  GtkWidget *mb = gtk_menu_button_new();
  gtk_menu_button_set_child(GTK_MENU_BUTTON(mb), gtk_label_new("?"));   /* a child instead of a label: no arrow */
  gtk_widget_add_css_class(mb, "xp-help");
  gtk_widget_set_valign(mb, GTK_ALIGN_CENTER);
  gtk_widget_set_tooltip_text(mb, text);
  GtkWidget *pop = gtk_popover_new();
  GtkWidget *l = gtk_label_new(text);
  gtk_label_set_wrap(GTK_LABEL(l), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(l), 48);
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_widget_add_css_class(l, "xp-help-text");
  gtk_popover_set_child(GTK_POPOVER(pop), l);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(mb), pop);
  return mb;
}

static GtkWidget *with_help(GtkWidget *w, const char *help) {
  if (!help) return w;
  GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_append(GTK_BOX(h), w);
  gtk_box_append(GTK_BOX(h), help_btn(help));
  return h;
}

/* a check box with its "?" added to the page; returns the check box */
static GtkWidget *opt(GtkWidget *v, const char *label, const char *help, gboolean *field, const char *action, int kind) {
  GtkWidget *c = check(label, NULL, field, action, kind);
  gtk_box_append(GTK_BOX(v), with_help(c, help));
  return c;
}

static GtkWidget *page(void) {
  GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_margin_start(v, 18); gtk_widget_set_margin_end(v, 18);
  gtk_widget_set_margin_top(v, 14); gtk_widget_set_margin_bottom(v, 14);
  return v;
}

static void heading(GtkWidget *v, const char *t) {
  GtkWidget *l = gtk_label_new(t);
  gtk_widget_add_css_class(l, "xp-big");
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  if (gtk_widget_get_first_child(v)) gtk_widget_set_margin_top(l, 10);
  gtk_box_append(GTK_BOX(v), l);
}

static void hint(GtkWidget *v, const char *t) {
  GtkWidget *l = gtk_label_new(t);
  gtk_widget_add_css_class(l, "dim-label");
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_label_set_wrap(GTK_LABEL(l), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(l), 60);
  gtk_box_append(GTK_BOX(v), l);
}

static GtkWidget *labeled(GtkWidget *v, const char *t, GtkWidget *w, const char *help) {
  GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  GtkWidget *l = gtk_label_new(t);
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_widget_set_size_request(l, 170, -1);
  gtk_box_append(GTK_BOX(h), l);
  gtk_widget_set_hexpand(w, TRUE);
  gtk_box_append(GTK_BOX(h), w);
  if (help) gtk_box_append(GTK_BOX(h), help_btn(help));
  gtk_box_append(GTK_BOX(v), h);
  return h;
}

/* ------------------------------------------------------------ general */
static void start_changed(GObject *o, GParamSpec *ps, Prefs *p) {
  guint i = gtk_drop_down_get_selected(GTK_DROP_DOWN(p->start_dd));
  gboolean custom = i == 3;
  gtk_widget_set_sensitive(p->custom, custom);
  gtk_widget_set_sensitive(p->browse, custom);
  gtk_widget_set_sensitive(p->restore, !custom);
  if (custom && !*gtk_editable_get_text(GTK_EDITABLE(p->custom))) {
    /* suggest the folder the window is showing now */
    char *cur = NULL;
    if (p->w && p->w->cur && !xp_loc_is_special(p->w->cur->loc)) {
      GFile *f = g_file_new_for_uri(p->w->cur->loc);
      cur = g_file_is_native(f) ? g_file_get_path(f) : g_file_get_uri(f);
      g_object_unref(f);
    }
    gtk_editable_set_text(GTK_EDITABLE(p->custom), cur ? cur : g_get_home_dir());
    g_free(cur);
  }
  const char *v = i == 0 ? LOC_HOME : i == 1 ? LOC_THISPC : i == 2 ? "last" : NULL;
  if (v) { g_free(xp_set->start_loc); xp_set->start_loc = g_strdup(v); xp_settings_save(); }
  else {
    const char *t = gtk_editable_get_text(GTK_EDITABLE(p->custom));
    if (*t) { g_free(xp_set->start_loc); xp_set->start_loc = g_strdup(t); xp_settings_save(); }
  }
}

static void custom_changed(GtkEditable *e, Prefs *p) {
  if (gtk_drop_down_get_selected(GTK_DROP_DOWN(p->start_dd)) != 3) return;
  const char *t = gtk_editable_get_text(e);
  if (!*t) return;
  g_free(xp_set->start_loc);
  xp_set->start_loc = g_strdup(t);
  xp_settings_save();
}

static void browse_done(GObject *o, GAsyncResult *r, gpointer d) {
  GtkWidget *entry = d;   /* Options may have been closed meanwhile */
  GFile *f = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(o), r, NULL);
  char *path = f ? g_file_get_path(f) : NULL;
  if (path && gtk_widget_get_root(entry)) gtk_editable_set_text(GTK_EDITABLE(entry), path);
  g_free(path);
  g_clear_object(&f);
  g_object_unref(entry);
}

static void browse_clicked(GtkButton *b, Prefs *p) {
  GtkFileDialog *fd = gtk_file_dialog_new();
  gtk_file_dialog_set_title(fd, "Choose the start folder");
  gtk_file_dialog_select_folder(fd, GTK_WINDOW(p->win), NULL, browse_done, g_object_ref(p->custom));
  g_object_unref(fd);
}

static void entry_to_string(GtkEditable *e, char **field) {
  g_free(*field);
  *field = g_strdup(gtk_editable_get_text(e));
  xp_settings_save();
}

static void updates_toggled(GtkCheckButton *b, gpointer u) { xp_update_refresh(); }
static void check_now_clicked(GtkButton *b, GtkWidget *label) { xp_update_check_now(label); }

/* the action lives in the explorer window, not in this one */
static void rar_clicked(GtkButton *b, Prefs *p) {
  if (g_list_find(xp_windows(), p->w)) g_action_group_activate_action(G_ACTION_GROUP(p->w->win), "get-rar", NULL);
}

static GtkWidget *general_page(Prefs *p) {
  GtkWidget *v = page();
  heading(v, "Start");
  const char *starts[] = {"Home", "This PC", "Where I left off", "Always this folder", NULL};
  p->start_dd = gtk_drop_down_new_from_strings(starts);
  const char *sl = xp_set->start_loc ? xp_set->start_loc : LOC_HOME;
  guint idx = !strcmp(sl, LOC_HOME) ? 0 : !strcmp(sl, LOC_THISPC) ? 1 : !strcmp(sl, "last") ? 2 : 3;
  gtk_drop_down_set_selected(GTK_DROP_DOWN(p->start_dd), idx);
  labeled(v, "Open Xplora and new tabs to", p->start_dd,
          "Where a new window or tab starts. Home shows Quick access and Recent files. This PC shows your drives. "
          "Where I left off opens the last folder you were in. Always this folder uses the folder below.");
  GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  p->custom = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(p->custom), "/path, ~/folder or shell:downloads");
  if (idx == 3) gtk_editable_set_text(GTK_EDITABLE(p->custom), sl);
  gtk_widget_set_hexpand(p->custom, TRUE);
  p->browse = gtk_button_new_with_label("Browse...");
  gtk_box_append(GTK_BOX(h), p->custom);
  gtk_box_append(GTK_BOX(h), p->browse);
  labeled(v, "Folder", h, "The folder used by Always this folder. Type a path, ~/something or a Windows style name like "
          "shell:downloads, or pick one with Browse.");
  gtk_widget_set_sensitive(p->custom, idx == 3);
  gtk_widget_set_sensitive(p->browse, idx == 3);
  g_signal_connect(p->start_dd, "notify::selected", G_CALLBACK(start_changed), p);
  g_signal_connect(p->custom, "changed", G_CALLBACK(custom_changed), p);
  g_signal_connect(p->browse, "clicked", G_CALLBACK(browse_clicked), p);
  p->restore = opt(v, "Reopen my tabs from last time",
                   "When Xplora starts, the tabs you had open when you closed it come back. "
                   "Not used while Always this folder is chosen.", &xp_set->restore_tabs, NULL, 3);
  gtk_widget_set_sensitive(p->restore, idx != 3);
  hint(v, "Tip: right click any folder and pick Always open Xplora here.");

  heading(v, "Opening and clicking");
  opt(v, "Single click to open an item (point to select)",
      "Off, like Windows: one click selects and a double click opens. "
      "On: pointing at an item selects it and one click opens it, like a link on a web page.", &xp_set->single_click, NULL, 0);
  opt(v, "Hold on an item before dragging it (a quick drag draws a selection box)",
      "Off, like Windows: a drag that starts on a file's icon or name moves the file at once, and a drag that starts anywhere "
      "else (empty space, the rest of the row in Details) draws a selection box. Hold Ctrl while drawing to add to the selection. "
      "On: you must hold the button a moment before a file moves, and a quick drag always draws a box.",
      &xp_set->drag_hold, NULL, 3);
  opt(v, "Ask before moving items to the Recycle Bin",
      "Shows a question before Delete moves files to the Recycle Bin. Off, like Windows 11: they go at once and Ctrl+Z brings them back.",
      &xp_set->confirm_trash, NULL, 3);
  opt(v, "Open archives (ZIP, 7z, RAR, TAR...) as folders",
      "On: a double click on a ZIP, 7z, RAR, TAR and similar file opens it like a folder, so you can look inside and copy files out. "
      "Off: archives open in their default app.", &xp_set->open_archives, NULL, 3);

  heading(v, "Archives");
  GtkWidget *rh = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  char *rar = xp_archive_rar_path();
  GtkWidget *rl = gtk_label_new(rar ? "RAR files can be made (RAR for Linux by RARLAB is installed)." :
                                      "Making RAR files needs RAR for Linux by RARLAB. Opening RAR files works without it when 7-Zip is installed.");
  gtk_label_set_wrap(GTK_LABEL(rl), TRUE);
  gtk_label_set_xalign(GTK_LABEL(rl), 0);
  gtk_widget_set_hexpand(rl, TRUE);
  gtk_box_append(GTK_BOX(rh), rl);
  if (!rar) {
    GtkWidget *rb = gtk_button_new_with_label("Get RAR support");
    g_signal_connect(rb, "clicked", G_CALLBACK(rar_clicked), p);
    gtk_widget_set_valign(rb, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(rh), rb);
  }
  g_free(rar);
  gtk_box_append(GTK_BOX(v), rh);

  heading(v, "Terminal");
  GtkWidget *term = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(term), "automatic (Konsole, kgx, xterm...)");
  if (xp_set->terminal) gtk_editable_set_text(GTK_EDITABLE(term), xp_set->terminal);
  g_signal_connect(term, "changed", G_CALLBACK(entry_to_string), &xp_set->terminal);
  labeled(v, "Terminal command", term,
          "The program started by Open in Terminal, Ctrl+Alt+T and the cmd, powershell and wt address bar words. "
          "Empty: Xplora uses the first one it finds (Konsole, GNOME Console, xterm and others).");
  hint(v, "Used by Open in Terminal, Ctrl+Alt+T and typing cmd, powershell or wt in the address bar.");

  heading(v, "Updates");
  GtkWidget *upd = opt(v, "Tell me when a new version of Xplora is out",
                       "A bar at the top offers the new version, with Update now (downloads and installs it) or Skip this version. "
                       "Off: no bar and Xplora never asks GitHub for anything.", &xp_set->check_updates, NULL, 3);
  g_signal_connect(upd, "toggled", G_CALLBACK(updates_toggled), NULL);
  hint(v, "Once a day Xplora asks GitHub for the number of the latest version. Nothing about you or your files is sent. Turn this off to never see the update bar.");
  GtkWidget *uh = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  GtkWidget *now = gtk_button_new_with_label("Check now");
  GtkWidget *ul = gtk_label_new(NULL);
  gtk_widget_add_css_class(ul, "dim-label");
  gtk_label_set_xalign(GTK_LABEL(ul), 0);
  gtk_label_set_wrap(GTK_LABEL(ul), TRUE);
  if (xp_set->skip_version && *xp_set->skip_version) {
    char *t = g_strdup_printf("Skipped version %s. Check now shows it again.", xp_set->skip_version);
    gtk_label_set_text(GTK_LABEL(ul), t); g_free(t);
  }
  g_signal_connect(now, "clicked", G_CALLBACK(check_now_clicked), ul);
  gtk_box_append(GTK_BOX(uh), now);
  gtk_box_append(GTK_BOX(uh), ul);
  gtk_box_append(GTK_BOX(v), uh);
  return v;
}

/* ------------------------------------------------------------ view */
static void view_changed(GObject *o, GParamSpec *ps, gpointer d) {
  xp_set->default_view = gtk_drop_down_get_selected(GTK_DROP_DOWN(o)) + 1;
  xp_settings_save();
}

static void details_icon_changed(GObject *o, GParamSpec *ps, gpointer d) {
  static const int dpx[] = {18, 24, 32, 48, 64};
  guint i = gtk_drop_down_get_selected(GTK_DROP_DOWN(o));
  if (i < G_N_ELEMENTS(dpx)) xp_tab_set_details_icon(dpx[i]);
}

static void ui_size_changed(GObject *o, GParamSpec *ps, gpointer d) {
  xp_ui_size_set((int)gtk_drop_down_get_selected(GTK_DROP_DOWN(o)));
}

static void tree_style_changed(GtkDropDown *d, GParamSpec *ps, gpointer u) {
  xp_set->tree_style = gtk_drop_down_get_selected(d) ? 1 : 0;
  sync_state("tree-classic", xp_set->tree_style == 1);
  save_refresh();
  GPtrArray *all = xp_all_tabs();
  for (guint i = 0; i < all->len; i++) gtk_widget_queue_draw(((XpTab *)all->pdata[i])->colview);
  g_ptr_array_free(all, TRUE);
}
static void prefs_manage_cols(GtkButton *b, Prefs *p) { xp_cols_manage_dialog(p->w); }
static void prefs_add_blank_col(GtkButton *b, Prefs *p) { xp_cols_add_blank(p->w, "", 120); }

static GtkWidget *view_page(Prefs *p) {
  GtkWidget *v = page();
  heading(v, "Layout");
  const char *views[] = {"Extra large icons", "Large icons", "Medium icons", "Small icons", "List", "Details", "Tiles", "Content", NULL};
  GtkWidget *dd = gtk_drop_down_new_from_strings(views);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(dd), CLAMP(xp_set->default_view, 1, 8) - 1);
  g_signal_connect(dd, "notify::selected", G_CALLBACK(view_changed), NULL);
  labeled(v, "Default view for folders", dd,
          "The view a folder gets the first time you open it. After that each folder remembers the view you pick for it, like Windows.");
  const char *dsz[] = {"18 px (like Windows)", "24 px", "32 px", "48 px", "64 px", NULL};
  static const int dpx[] = {18, 24, 32, 48, 64};
  GtkWidget *dsd = gtk_drop_down_new_from_strings(dsz);
  guint di = 0;
  for (guint i = 0; i < G_N_ELEMENTS(dpx); i++) if (dpx[i] <= xp_set->details_icon) di = i;
  gtk_drop_down_set_selected(GTK_DROP_DOWN(dsd), di);
  g_signal_connect(dsd, "notify::selected", G_CALLBACK(details_icon_changed), NULL);
  labeled(v, "Icon size in Details", dsd,
          "From 32 px on, pictures show a thumbnail in Details; smaller sizes show type icons like Windows "
          "and stay as light as before. Ctrl+mouse wheel in Details changes it too, and past the biggest size the wheel "
          "moves on to the next view.");
  {
    const char *szn[] = {"Normal", "Smaller", "Smallest", NULL};
    GtkWidget *szd = gtk_drop_down_new_from_strings(szn);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(szd), (guint)CLAMP(xp_set->ui_size, 0, 2));
    g_signal_connect(szd, "notify::selected", G_CALLBACK(ui_size_changed), NULL);
    labeled(v, "Size of text and bars", szd,
            "Smaller text, sidebar and Home icons, tabs, address bar and rows, for people who find Xplora too big. "
            "Normal follows the desktop font size. Also in the View menu. The file icons keep their own size (Ctrl+mouse wheel).");
  }
  opt(v, "Compact spacing", "Less space around rows and items, so more files fit on the screen.", &xp_set->compact, "toggle-compact", 1);
  opt(v, "Show the details and preview pane",
      "The pane on the right (Alt+P) with a preview of the selected file (picture, video, song, PDF or text) and its details. "
      "The button in the preview's corner opens it bigger, and F11 there fills the screen.", &xp_set->preview_pane, "toggle-preview", 2);
  opt(v, "Show thumbnails instead of icons",
      "Pictures show a small copy of themselves instead of a file type icon, in every view including Details. "
      "Videos, PDFs and others show thumbnails other apps (Dolphin, Gwenview, Nautilus) already made. "
      "They are kept in ~/.cache/thumbnails, shared with those apps. Off uses less CPU in folders full of pictures.",
      &xp_set->thumbnails, NULL, 0);

  heading(v, "Files and folders");
  opt(v, "Show hidden files and folders",
      "Files and folders whose name starts with a dot, usually settings of programs. Ctrl+H turns them on and off.",
      &xp_set->show_hidden, "toggle-hidden", 0);
  opt(v, "Dim hidden items so they stand out", "Hidden items look faded, so you can tell them apart from the others.", &xp_set->dim_hidden, NULL, 0);
  opt(v, "Show file name extensions", "Shows the end of file names, like .jpg or .pdf, which tells what kind of file it is.",
      &xp_set->show_ext, "toggle-ext", 0);
  opt(v, "Keep folders above files when sorting", "Folders come before files whatever the sort order, like Windows.",
      &xp_set->folders_first, "folders-first", 0);
  opt(v, "Show folder sizes in the Size column",
      "The Size column also shows how much each folder holds, added up in the background while you browse. "
      "Network drives are skipped so they stay fast.", &xp_set->folder_sizes, NULL, 0);

  heading(v, "Folder tree in Details view");
  opt(v, "Expandable folders (arrows)",
      "An arrow before each folder in Details opens it in place, so you can see and work with what is inside "
      "without leaving the folder, like Dolphin and Directory Opus. Ctrl+Shift+Right opens every folder (and the ones inside them), "
      "Ctrl+Shift+Left closes them all, * opens everything inside the selected folders, and Right or Left opens or closes one.",
      &xp_set->tree, "tree", 0);
  {
    const char *st[] = {"Modern (arrows)", "Classic (dotted lines and + boxes)", NULL};
    GtkWidget *sd = gtk_drop_down_new_from_strings(st);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(sd), xp_set->tree_style);
    g_signal_connect(sd, "notify::selected", G_CALLBACK(tree_style_changed), NULL);
    labeled(v, "Tree look", sd, "Modern shows a small arrow like Windows 11. Classic draws the dotted lines and +/- boxes of the old Windows Explorer tree.");
  }

  heading(v, "Columns in Details view");
  hint(v, "Right click the column titles to pick columns from there too.");
  opt(v, "Date modified", "When the file was last changed.", &xp_set->show_date_col, "col-date", 0);
  opt(v, "Type", "What kind of file it is, like PNG image or Folder.", &xp_set->show_type_col, "col-type", 0);
  opt(v, "Size", "How big the file is. Folders too when Show folder sizes is on.", &xp_set->show_size_col, "col-size", 0);
  opt(v, "Date created", "When the file was made, on file systems that keep it.", &xp_set->show_created_col, "col-created", 0);
  opt(v, "Permissions (rwxr-xr-x)",
      "Who may read (r), change (w) and run (x) the file. Three groups of letters, for the owner, the owner's group and everyone else.",
      &xp_set->show_perms_col, "col-perms", 0);
  opt(v, "Owner", "The user the file belongs to.", &xp_set->show_owner_col, "col-owner", 0);
  {
    GtkWidget *cb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *mb = gtk_button_new_with_label("Manage columns…");
    g_signal_connect(mb, "clicked", G_CALLBACK(prefs_manage_cols), p);
    GtkWidget *ab = gtk_button_new_with_label("Add empty column");
    g_signal_connect(ab, "clicked", G_CALLBACK(prefs_add_blank_col), p);
    gtk_box_append(GTK_BOX(cb), mb);
    gtk_box_append(GTK_BOX(cb), ab);
    gtk_box_append(GTK_BOX(v), cb);
  }

  heading(v, "This PC");
  opt(v, "Also list system mounts (boot, snaps, containers, tmpfs)",
      "Also shows boot partitions, snap packages, container and memory (tmpfs) file systems in This PC. "
      "Off keeps the list to the drives you normally use.", &xp_set->show_sys_mounts, NULL, 0);
  opt(v, "List drives that are not mounted yet",
      "Shows drives and partitions nobody opened yet (a Windows partition, a second disk) with an orange mark, in This PC "
      "and the sidebar. Opening one asks your password once and mounts it, with write access and, if you like, at every start.",
      &xp_set->show_unmounted, NULL, 0);
  return v;
}

/* ------------------------------------------------------------ search */
static void mb_changed(GtkSpinButton *s, gpointer d) { xp_set->search_max_mb = gtk_spin_button_get_value_as_int(s); xp_settings_save(); }

static GtkWidget *search_page(Prefs *p) {
  GtkWidget *v = page();
  heading(v, "Search defaults");
  opt(v, "Include hidden files and folders",
      "Searches also go into hidden files and folders (names starting with a dot). "
      "For one search only, type hidden:yes or hidden:no in the search box.", &xp_set->search_hidden, NULL, 3);
  opt(v, "Match case", "On: Photo and photo count as different words. For one search only, type case:yes.", &xp_set->search_case, NULL, 3);
  opt(v, "Skip binary files when searching inside files",
      "When you search for words inside files (content:\"text\"), programs, pictures and other files that are not text are skipped, "
      "which is much faster. For one search only, type binary:yes to read them too.", &xp_set->search_skip_binary, NULL, 3);
  opt(v, "Also search /proc, /sys, /dev and /run",
      "The system makes these folders up on the fly. Searching them is slow and finds thousands of entries that are not real files, "
      "so they are skipped unless this is on. For one search only, type system:yes.", &xp_set->search_pseudo, NULL, 3);
  GtkWidget *sp = gtk_spin_button_new_with_range(1, 4096, 1);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(sp), xp_set->search_max_mb);
  g_signal_connect(sp, "value-changed", G_CALLBACK(mb_changed), NULL);
  labeled(v, "Read files up to (MB)", sp,
          "When searching for words inside files, files bigger than this are not read, so one huge file cannot slow the search down.");
  heading(v, "Search syntax");
  GtkWidget *l = gtk_label_new(
    "words           all words must be in the name\n"
    "*.pdf  IMG_??   wildcards\n"
    "ext:pdf,odt     extensions\n"
    "kind:image      folder file image video audio document text\n"
    "                archive program link broken special\n"
    "size:>100MB     also <1K, 10MB..1GB, empty tiny small medium\n"
    "                large huge gigantic\n"
    "modified:today  yesterday week month year 3d 12h\n"
    "                2026-01-01..2026-06-30  >2026-01-01\n"
    "content:\"text\"  words inside files\n"
    "regex:^IMG_\\d+  regular expression on the name\n"
    "owner:root      owner:me, uid number\n"
    "perm:suid       sgid sticky exec world-writable private 755\n"
    "empty:yes       empty files and folders\n"
    "depth:2         how deep to go\n"
    "hidden:no       case:yes  system:yes  binary:yes");
  gtk_widget_add_css_class(l, "xp-mono");
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_label_set_selectable(GTK_LABEL(l), TRUE);
  gtk_box_append(GTK_BOX(v), l);
  return v;
}

/* ------------------------------------------------------------ appearance */
static void theme_changed(GObject *o, GParamSpec *ps, gpointer d) {
  xp_set->theme = gtk_drop_down_get_selected(GTK_DROP_DOWN(o));
  xp_settings_save();
  xp_theme_apply();
}

static void look_changed(GObject *o, GParamSpec *ps, gpointer d) {
  xp_set->look = gtk_drop_down_get_selected(GTK_DROP_DOWN(o));
  xp_settings_save();
  if (xp_set->look == 0) xp_look_register_fonts();
  xp_theme_apply();
}

static void accent_changed(GObject *o, GParamSpec *ps, Prefs *p) {
  guint i = gtk_drop_down_get_selected(GTK_DROP_DOWN(p->accent_dd));
  gtk_widget_set_sensitive(p->color, i == 2);
  g_free(xp_set->accent);
  if (i == 0) xp_set->accent = g_strdup("");
  else if (i == 1) xp_set->accent = g_strdup("kde");
  else {
    const GdkRGBA *c = gtk_color_dialog_button_get_rgba(GTK_COLOR_DIALOG_BUTTON(p->color));
    xp_set->accent = g_strdup_printf("#%02x%02x%02x", (int)(c->red * 255 + .5), (int)(c->green * 255 + .5), (int)(c->blue * 255 + .5));
  }
  xp_settings_save();
  xp_theme_apply();
}

static void edit_css(GtkButton *b, Prefs *p) {
  char *dir = g_build_filename(g_get_user_config_dir(), "xplora", NULL);
  char *path = g_build_filename(dir, "custom.css", NULL);
  g_mkdir_with_parents(dir, 0700);
  if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
    const char *tpl =
      "/* Xplora custom style. Loaded after the built in theme, restart Xplora to apply.\n"
      " * Colors you can override: xp_accent xp_tabbar xp_chrome xp_content xp_side xp_fg xp_fg2\n"
      " * xp_border xp_hover xp_row_hover xp_sel xp_card. Example:\n"
      " *   @define-color xp_accent #e81123;\n"
      " *   .xp-sidebar row { min-height: 30px; }\n"
      " */\n";
    g_file_set_contents(path, tpl, -1, NULL);
  }
  GFile *f = g_file_new_for_path(path);
  GtkFileLauncher *fl = gtk_file_launcher_new(f);
  gtk_file_launcher_launch(fl, GTK_WINDOW(p->win), NULL, NULL, NULL);
  g_object_unref(fl); g_object_unref(f);
  g_free(dir); g_free(path);
}

static GtkWidget *appearance_page(Prefs *p) {
  GtkWidget *v = page();
  heading(v, "Theme");
  const char *themes[] = {"Follow the system", "Light", "Dark", "Black (OLED)", NULL};
  GtkWidget *dd = gtk_drop_down_new_from_strings(themes);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(dd), CLAMP(xp_set->theme, 0, 3));
  g_signal_connect(dd, "notify::selected", G_CALLBACK(theme_changed), NULL);
  labeled(v, "Mode", dd, "Follow the system goes light or dark with your desktop. Black (OLED) is dark with pure black backgrounds.");
  const char *looks[] = {"Windows 11 (Xplora icons and font)", "Linux desktop (system icons and font)", NULL};
  GtkWidget *ld = gtk_drop_down_new_from_strings(looks);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(ld), CLAMP(xp_set->look, 0, 1));
  g_signal_connect(ld, "notify::selected", G_CALLBACK(look_changed), NULL);
  labeled(v, "Style", ld,
          "Windows 11 uses Xplora's own icons and the Selawik font, so it looks the same on every Linux. "
          "Linux desktop uses your system's icon theme and font.");
  const char *accents[] = {"Windows blue", "Same as KDE Plasma", "Custom color", NULL};
  p->accent_dd = gtk_drop_down_new_from_strings(accents);
  const char *ac = xp_set->accent ? xp_set->accent : "";
  gtk_drop_down_set_selected(GTK_DROP_DOWN(p->accent_dd), !*ac ? 0 : !strcmp(ac, "kde") ? 1 : 2);
  labeled(v, "Accent color", p->accent_dd,
          "The color of selections and highlights. Same as KDE Plasma follows the accent color picked in Plasma's System Settings.");
  GtkColorDialog *cd = gtk_color_dialog_new();
  gtk_color_dialog_set_with_alpha(cd, FALSE);
  p->color = gtk_color_dialog_button_new(cd);
  GdkRGBA rgba;
  if (ac[0] == '#' && gdk_rgba_parse(&rgba, ac)) gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(p->color), &rgba);
  else { gdk_rgba_parse(&rgba, "#005fb8"); gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(p->color), &rgba); }
  gtk_widget_set_sensitive(p->color, ac[0] == '#');
  gtk_widget_set_halign(p->color, GTK_ALIGN_START);
  labeled(v, "Custom color", p->color, "The color used when Accent color is set to Custom color.");
  g_signal_connect(p->accent_dd, "notify::selected", G_CALLBACK(accent_changed), p);
  g_signal_connect(p->color, "notify::rgba", G_CALLBACK(accent_changed), p);
  heading(v, "Advanced");
  GtkWidget *b = gtk_button_new_with_label("Edit custom CSS...");
  gtk_widget_set_halign(b, GTK_ALIGN_START);
  g_signal_connect(b, "clicked", G_CALLBACK(edit_css), p);
  gtk_box_append(GTK_BOX(v), b);
  hint(v, "~/.config/xplora/custom.css lets you restyle anything.");
  return v;
}

/* ------------------------------------------------------------ privacy */
static void clear_hist(GtkButton *b, Prefs *p) {
  xp_history_clear();
  xp_toast(p->w, "Recent files and frequent folders were cleared.");
  for (GList *l = xp_windows(); l; l = l->next) {
    XpWindow *w = l->data;
    for (guint i = 0; i < w->tabs->len; i++) {
      XpTab *t = w->tabs->pdata[i];
      if (t->home_page) xp_home_page_refresh(t->home_page);
    }
    if (w->pane2 && w->pane2->home_page) xp_home_page_refresh(w->pane2->home_page);
  }
}

static GtkWidget *privacy_page(Prefs *p) {
  GtkWidget *v = page();
  heading(v, "Privacy");
  opt(v, "Show recently used files in Home",
      "Home lists the files you opened lately, taken from the recently used list that KDE and GTK apps share. "
      "Off hides the list. Clear history below empties it.", &xp_set->track_recent, NULL, 0);
  hint(v, "Frequent folders are stored only on this PC in ~/.local/state/xplora. Recent files come from the shared recently used list that KDE and GTK apps also use.");
  GtkWidget *b = gtk_button_new_with_label("Clear history");
  gtk_widget_set_halign(b, GTK_ALIGN_START);
  g_signal_connect(b, "clicked", G_CALLBACK(clear_hist), p);
  gtk_box_append(GTK_BOX(v), b);
  return v;
}

static GtkWidget *scrolled(GtkWidget *c) {
  GtkWidget *s = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(s), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(s), c);
  return s;
}

static GtkWidget *prefs_win;

static void prefs_destroyed(GtkWidget *w, Prefs *p) { prefs_win = NULL; g_free(p); }

static void add_esc(GtkWidget *win) {
  GtkEventController *k = gtk_shortcut_controller_new();
  gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(k),
    gtk_shortcut_new(gtk_keyval_trigger_new(GDK_KEY_Escape, 0), gtk_named_action_new("window.close")));
  gtk_widget_add_controller(win, k);
}

void xp_prefs_show(XpWindow *w) {
  if (prefs_win) { gtk_window_present(GTK_WINDOW(prefs_win)); return; }
  Prefs *p = g_new0(Prefs, 1);
  p->w = w;
  p->win = prefs_win = gtk_window_new();
  gtk_widget_add_css_class(p->win, "xp-dialog");
  gtk_window_set_title(GTK_WINDOW(p->win), "Xplora Options");
  gtk_window_set_transient_for(GTK_WINDOW(p->win), GTK_WINDOW(w->win));
  gtk_window_set_destroy_with_parent(GTK_WINDOW(p->win), TRUE);
  gtk_window_set_default_size(GTK_WINDOW(p->win), 600, 640);
  GtkWidget *nb = gtk_notebook_new();
  gtk_notebook_append_page(GTK_NOTEBOOK(nb), scrolled(general_page(p)), gtk_label_new("General"));
  gtk_notebook_append_page(GTK_NOTEBOOK(nb), scrolled(view_page(p)), gtk_label_new("View"));
  gtk_notebook_append_page(GTK_NOTEBOOK(nb), scrolled(search_page(p)), gtk_label_new("Search"));
  gtk_notebook_append_page(GTK_NOTEBOOK(nb), scrolled(appearance_page(p)), gtk_label_new("Appearance"));
  gtk_notebook_append_page(GTK_NOTEBOOK(nb), scrolled(privacy_page(p)), gtk_label_new("Privacy"));
  gtk_window_set_child(GTK_WINDOW(p->win), nb);
  g_signal_connect(p->win, "destroy", G_CALLBACK(prefs_destroyed), p);
  add_esc(p->win);
  gtk_window_present(GTK_WINDOW(p->win));
}

/* ------------------------------------------------------------ cheat sheet */
static const char *sheet[][2] = {
  {"#", "Navigation"},
  {"Alt+Left  /  Backspace  /  Mouse back", "Back"},
  {"Alt+Right  /  Mouse forward", "Forward"},
  {"Alt+Up", "Up one level"},
  {"Alt+Home", "Home"},
  {"Ctrl+L  /  Alt+D  /  F4", "Type an address"},
  {"F5  /  Ctrl+R", "Refresh (F5 copies to the other pane in dual pane)"},
  {"Enter", "Open the selected item"},
  {"Ctrl+Enter", "Open folder in a new tab"},
  {"Shift+Enter", "Open folder in a new window"},
  {"Type letters", "Jump to a name"},
  {"#", "Tabs and windows"},
  {"Ctrl+T", "New tab"},
  {"Ctrl+W  /  Ctrl+F4  /  Middle click", "Close tab"},
  {"Ctrl+Shift+T", "Reopen closed tab"},
  {"Ctrl+Tab  /  Ctrl+Shift+Tab", "Next / previous tab"},
  {"Alt+1 ... Alt+9", "Go to tab"},
  {"Ctrl+N", "New window"},
  {"F11", "Full screen"},
  {"F3", "Dual pane on or off"},
  {"F5  /  F6", "Dual pane: copy / move the selection to the other pane"},
  {"Ctrl+Q", "Quit"},
  {"#", "Files"},
  {"Ctrl+C  /  Ctrl+X  /  Ctrl+V", "Copy / cut / paste"},
  {"Ctrl+Shift+C", "Copy as path"},
  {"F2", "Rename (several selected: Bulk rename)"},
  {"Space", "Quick Look (arrows go to the next file, Space or Esc closes)"},
  {"Delete", "Move to the Recycle Bin"},
  {"Shift+Delete", "Delete permanently"},
  {"Ctrl+Z  /  Ctrl+Y", "Undo / redo"},
  {"Ctrl+Shift+N", "New folder"},
  {"Ctrl+Shift+F", "Advanced search (like KFind)"},
  {"Ctrl+A", "Select all"},
  {"Alt+Enter", "Properties"},
  {"Menu  /  Shift+F10", "Context menu"},
  {"Drag", "Move on the same drive, copy to another"},
  {"Ctrl / Shift / Alt while dropping", "Force copy / move / link"},
  {"#", "View"},
  {"Ctrl+Shift+1 ... 8", "Extra large, large, medium, small, list, details, tiles, content"},
  {"Ctrl+wheel  /  Ctrl+plus  /  Ctrl+minus", "Bigger or smaller icons"},
  {"Ctrl+H", "Show hidden items"},
  {"Alt+P", "Details and preview pane"},
  {"Ctrl+Shift+Right  /  Ctrl+Shift+Left", "Expand all / collapse all folders in Details"},
  {"*  (asterisk)", "Expand everything inside the selected folders"},
  {"Right  /  Left  (in Details)", "Expand or collapse one folder"},
  {"Ctrl+comma", "Options"},
  {"#", "Search and tools"},
  {"Ctrl+F  /  Ctrl+E", "Search"},
  {"Esc", "Leave the search"},
  {"#", "Archives"},
  {"Ctrl+Alt+Z", "Compress to ZIP"},
  {"Ctrl+Alt+Shift+Z", "Compress with options (7z, TAR, RAR, password)"},
  {"Ctrl+Alt+X", "Extract to a folder named like the archive"},
  {"Ctrl+Alt+Shift+X", "Extract here"},
  {"Ctrl+Alt+E", "Extract all to a folder you choose"},
  {"Ctrl+Shift+U", "Disk usage of this folder"},
  {"Ctrl+Alt+T", "Terminal here"},
  {"F1", "This sheet"},
  {"#", "Address bar aliases (Windows names work)"},
  {"This PC  /  Computer  /  shell:mycomputerfolder", "All drives"},
  {"Recycle Bin  /  Lixeira  /  shell:recyclebinfolder", "Recycle Bin"},
  {"C:\\  /  C:\\Users\\you", "/  and  /home/you"},
  {"%USERPROFILE%  %APPDATA%  %LOCALAPPDATA%  %TEMP%", "~  ~/.config  ~/.local/share  /tmp"},
  {"%PROGRAMFILES%  %WINDIR%  %PROGRAMDATA%", "/usr  /usr  /var/lib"},
  {"shell:desktop  downloads  personal  startup  fonts  sendto", "Matching Linux folders"},
  {"\\\\server\\share", "smb://server/share"},
  {"cmd  powershell  wt  terminal", "Terminal in this folder"},
  {"notepad  calc  mspaint  taskmgr  control  explorer", "Linux equivalents"},
  {"devmgmt.msc  diskmgmt.msc  msinfo32", "Hardware and disk tools"},
  {"Any program name", "Runs it here"},
};

void xp_shortcuts_show(XpWindow *w) {
  GtkWidget *win = gtk_window_new();
  gtk_widget_add_css_class(win, "xp-dialog");
  gtk_window_set_title(GTK_WINDOW(win), "Keyboard shortcuts and aliases");
  gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(w->win));
  gtk_window_set_default_size(GTK_WINDOW(win), 760, 680);
  GtkWidget *g = gtk_grid_new();
  gtk_grid_set_column_spacing(GTK_GRID(g), 24);
  gtk_grid_set_row_spacing(GTK_GRID(g), 5);
  gtk_widget_set_margin_start(g, 20); gtk_widget_set_margin_end(g, 20);
  gtk_widget_set_margin_top(g, 16); gtk_widget_set_margin_bottom(g, 16);
  int r = 0;
  for (guint i = 0; i < G_N_ELEMENTS(sheet); i++) {
    if (sheet[i][0][0] == '#') {
      GtkWidget *h = gtk_label_new(sheet[i][1]);
      gtk_widget_add_css_class(h, "xp-big");
      gtk_label_set_xalign(GTK_LABEL(h), 0);
      if (r) gtk_widget_set_margin_top(h, 12);
      gtk_grid_attach(GTK_GRID(g), h, 0, r++, 2, 1);
      continue;
    }
    GtkWidget *k = gtk_label_new(sheet[i][0]);
    gtk_widget_add_css_class(k, "xp-key");
    gtk_label_set_xalign(GTK_LABEL(k), 0);
    gtk_label_set_selectable(GTK_LABEL(k), TRUE);
    gtk_widget_set_focusable(k, FALSE);   /* still selectable with the mouse, but the first one is not pre-selected */
    GtkWidget *d = gtk_label_new(sheet[i][1]);
    gtk_label_set_xalign(GTK_LABEL(d), 0);
    gtk_label_set_wrap(GTK_LABEL(d), TRUE);
    gtk_widget_set_hexpand(d, TRUE);
    gtk_grid_attach(GTK_GRID(g), k, 0, r, 1, 1);
    gtk_grid_attach(GTK_GRID(g), d, 1, r++, 1, 1);
  }
  gtk_window_set_child(GTK_WINDOW(win), scrolled(g));
  add_esc(win);
  gtk_window_present(GTK_WINDOW(win));
}
