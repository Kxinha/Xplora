#include "xplora.h"
#include <string.h>
#include <sys/statvfs.h>

/* ----------------------------------------------------------------- drives */
void xp_drive_free(XpDrive *d) {
  g_free(d->mount); g_free(d->dev); g_free(d->fstype); g_free(d->label);
  if (d->gmount) g_object_unref(d->gmount);
  g_free(d);
}

static gboolean real_fs(const char *t) {
  static const char *ok[] = {"ext2", "ext3", "ext4", "btrfs", "xfs", "f2fs", "vfat", "exfat", "ntfs", "ntfs3",
    "fuseblk", "iso9660", "udf", "zfs", "bcachefs", "jfs", "reiserfs", "hfsplus", "nilfs2", "msdos", "erofs",
    "squashfs", "fuse.sshfs", "nfs", "nfs4", "cifs", "smb3", "fuse.rclone", "virtiofs", "9p", NULL};
  for (int i = 0; ok[i]; i++) if (!strcmp(t, ok[i])) return TRUE;
  return FALSE;
}

static char *unescape_mount(const char *s) {
  /* mountinfo escapes space, tab, newline and backslash as \ooo */
  GString *o = g_string_new(NULL);
  for (const char *p = s; *p; p++) {
    if (p[0] == '\\' && g_ascii_isdigit(p[1]) && g_ascii_isdigit(p[2]) && g_ascii_isdigit(p[3])) {
      g_string_append_c(o, (char)((p[1] - '0') * 64 + (p[2] - '0') * 8 + (p[3] - '0')));
      p += 3;
    } else g_string_append_c(o, *p);
  }
  return g_string_free(o, FALSE);
}

static int drive_cmp(gconstpointer a, gconstpointer b) {
  const XpDrive *x = *(XpDrive **)a, *y = *(XpDrive **)b;
  if (x->removable != y->removable) return x->removable ? 1 : -1;
  return strcmp(x->mount, y->mount);
}

GPtrArray *xp_drives_list(void) {
  GPtrArray *r = g_ptr_array_new_with_free_func((GDestroyNotify)xp_drive_free);
  char *data = NULL;
  if (!g_file_get_contents("/proc/self/mountinfo", &data, NULL, NULL)) return r;
  GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  GList *gm = NULL;
  GVolumeMonitor *vm = g_volume_monitor_get();
  gm = g_volume_monitor_get_mounts(vm);
  g_object_unref(vm);
  char **lines = g_strsplit(data, "\n", -1);
  for (int i = 0; lines[i]; i++) {
    char **f = g_strsplit(lines[i], " ", -1);
    int n = g_strv_length(f), dash = -1;
    for (int k = 6; k < n; k++) if (!strcmp(f[k], "-")) { dash = k; break; }
    if (dash < 0 || dash + 2 >= n) { g_strfreev(f); continue; }
    char *root = unescape_mount(f[3]), *mnt = unescape_mount(f[4]);
    const char *fstype = f[dash + 1];
    char *src = unescape_mount(f[dash + 2]);
    gboolean sys = !real_fs(fstype);
    gboolean skip = (sys && !xp_set->show_sys_mounts) ||
                    g_str_has_prefix(mnt, "/snap/") || g_str_has_prefix(mnt, "/var/lib/") ||
                    g_str_has_prefix(mnt, "/proc") || g_str_has_prefix(mnt, "/sys") ||
                    (g_str_has_prefix(mnt, "/run/") && !g_str_has_prefix(mnt, "/run/media/")) ||
                    g_str_has_prefix(mnt, "/dev") || !strcmp(fstype, "squashfs") || !strcmp(fstype, "erofs") ||
                    g_str_has_prefix(mnt, "/tmp/.mount_") || g_str_has_prefix(mnt, "/var/cache/");
    if (sys && xp_set->show_sys_mounts)
      skip = !strcmp(fstype, "proc") || !strcmp(fstype, "sysfs") || !strcmp(fstype, "cgroup2") ||
             !strcmp(fstype, "devpts") || !strcmp(fstype, "mqueue") || !strcmp(fstype, "debugfs") ||
             !strcmp(fstype, "tracefs") || !strcmp(fstype, "securityfs") || !strcmp(fstype, "pstore") ||
             !strcmp(fstype, "bpf") || !strcmp(fstype, "configfs") || !strcmp(fstype, "fusectl") ||
             !strcmp(fstype, "binfmt_misc") || !strcmp(fstype, "hugetlbfs") || !strcmp(fstype, "efivarfs") ||
             !strcmp(fstype, "autofs") || !strcmp(fstype, "nsfs") || !strcmp(fstype, "rpc_pipefs");
    char *key = g_strdup_printf("%s|%s", src, root);
    if (!skip && !g_hash_table_contains(seen, mnt) && (sys || !g_hash_table_contains(seen, key) || strcmp(fstype, "btrfs") == 0)) {
      g_hash_table_add(seen, g_strdup(mnt));
      g_hash_table_add(seen, g_strdup(key));
      XpDrive *d = g_new0(XpDrive, 1);
      d->mount = g_strdup(mnt); d->dev = g_strdup(src); d->fstype = g_strdup(fstype); d->system = sys;
      struct statvfs sv;
      if (statvfs(mnt, &sv) == 0) {
        d->total = (guint64)sv.f_blocks * sv.f_frsize;
        d->avail = (guint64)sv.f_bavail * sv.f_frsize;
      }
      for (GList *l = gm; l; l = l->next) {
        GFile *rt = g_mount_get_root(l->data);
        char *p = g_file_get_path(rt);
        if (p && !strcmp(p, mnt)) {
          d->gmount = g_object_ref(l->data);
          d->removable = g_mount_can_eject(l->data) || g_str_has_prefix(mnt, "/run/media/") || g_str_has_prefix(mnt, "/media/");
          char *nm = g_mount_get_name(l->data);
          if (nm && d->removable) d->label = g_strdup_printf("%s", nm);
          g_free(nm);
        }
        g_free(p); g_object_unref(rt);
      }
      XpVol *vol = d->label ? NULL : xp_vol_find(src);
      if (vol && xp_vol_user_mount(vol)) d->label = g_strdup(vol->label);
      if (!d->label) {
        if (!strcmp(mnt, "/")) d->label = g_strdup("Local Disk (/)");
        else {
          char *bn = g_path_get_basename(mnt);
          d->label = g_strdup_printf("%s (%s)", bn, mnt);
          if (bn[0]) d->label[0] = g_ascii_toupper(d->label[0]);
          g_free(bn);
        }
      }
      g_ptr_array_add(r, d);
    }
    g_free(key); g_free(root); g_free(mnt); g_free(src);
    g_strfreev(f);
  }
  /* gvfs mounts without a local path (phones, network shares) */
  for (GList *l = gm; l; l = l->next) {
    GFile *rt = g_mount_get_root(l->data);
    char *p = g_file_get_path(rt);
    char *ru = g_file_get_uri(rt);
    gboolean net = xp_net_is_remote(ru);   /* servers live in the Network section */
    g_free(ru);
    if (!net && (!p || g_str_has_prefix(p, "/run/user/"))) {
      if (!g_mount_is_shadowed(l->data)) {
        XpDrive *d = g_new0(XpDrive, 1);
        d->mount = g_file_get_uri(rt);   /* phones, cameras: through GVFS, not the fuse path */
        d->label = g_mount_get_name(l->data); d->dev = g_file_get_uri(rt); d->fstype = g_strdup("gvfs");
        d->removable = TRUE; d->gmount = g_object_ref(l->data);
        g_ptr_array_add(r, d);
      }
    }
    g_free(p); g_object_unref(rt);
  }
  g_list_free_full(gm, g_object_unref);
  g_strfreev(lines);
  g_free(data);
  g_hash_table_destroy(seen);
  g_ptr_array_sort(r, drive_cmp);
  return r;
}

/* ----------------------------------------------------------------- shared */
static void go_loc(GtkWidget *b, XpTab *t) {
  const char *loc = g_object_get_data(G_OBJECT(b), "loc");
  if (loc) xp_tab_go(t, loc, TRUE);
}

static char *uri_of(const char *path) {
  if (strstr(path, "://")) return g_strdup(path);
  GFile *f = g_file_new_for_path(path); char *u = g_file_get_uri(f); g_object_unref(f); return u;
}

/* the card clicked last looks selected, like an item in a folder */
static GtkWidget *picked;
static void pick_card(GtkWidget *w) {
  if (picked == w) return;
  if (picked) {
    gtk_widget_remove_css_class(picked, "xp-picked");
    g_object_remove_weak_pointer(G_OBJECT(picked), (gpointer *)&picked);
  }
  picked = w;
  if (!w) return;
  g_object_add_weak_pointer(G_OBJECT(picked), (gpointer *)&picked);
  gtk_widget_add_css_class(w, "xp-picked");
  /* only one thing looks selected on the page */
  GtkWidget *page = gtk_widget_get_ancestor(w, GTK_TYPE_SCROLLED_WINDOW);
  GtkWidget *lb = page ? g_object_get_data(G_OBJECT(page), "recent") : NULL;
  if (lb) gtk_list_box_unselect_all(GTK_LIST_BOX(lb));
}

/* Recent files take Ctrl and Shift clicks like a folder, and what is picked
 * shows in the details/preview pane and in Quick Look */
static void recent_selected(GtkListBox *lb, XpTab *t) {
  GList *rows = gtk_list_box_get_selected_rows(lb);
  if (rows) pick_card(NULL);
  g_list_free(rows);
  if (t->win->cur == t) xp_window_update_preview(t->win);
}

#define RECENT_ATTRS "standard::name,standard::display-name,standard::type,standard::size,standard::icon," \
                     "standard::content-type,standard::is-symlink,standard::symlink-target,time::modified,time::created"

GList *xp_home_selected_infos(GtkWidget *page) {
  GtkWidget *lb = page ? g_object_get_data(G_OBJECT(page), "recent") : NULL;
  if (!lb) return NULL;
  GList *rows = gtk_list_box_get_selected_rows(GTK_LIST_BOX(lb)), *r = NULL;
  for (GList *l = rows; l; l = l->next) {
    const char *uri = g_object_get_data(G_OBJECT(l->data), "uri");
    if (!uri) continue;
    GFile *f = g_file_new_for_uri(uri);
    /* only local files: a recent file on a network share that went away would
       freeze the window while the preview asks for it */
    GFileInfo *i = g_file_is_native(f) ? g_file_query_info(f, RECENT_ATTRS, 0, NULL, NULL) : NULL;
    if (i) { g_file_info_set_attribute_object(i, "standard::file", G_OBJECT(f)); r = g_list_prepend(r, i); }
    g_object_unref(f);
  }
  g_list_free(rows);
  return g_list_reverse(r);
}

/* arrow keys in Quick Look walk the Recent files list */
void xp_home_select_step(GtkWidget *page, int dir) {
  GtkWidget *lb = page ? g_object_get_data(G_OBJECT(page), "recent") : NULL;
  if (!lb) return;
  GList *rows = gtk_list_box_get_selected_rows(GTK_LIST_BOX(lb));
  int idx = rows ? gtk_list_box_row_get_index(rows->data) : -1;
  g_list_free(rows);
  GtkListBoxRow *next = gtk_list_box_get_row_at_index(GTK_LIST_BOX(lb), MAX(0, idx + dir));
  if (!next) return;
  gtk_list_box_unselect_all(GTK_LIST_BOX(lb));
  gtk_list_box_select_row(GTK_LIST_BOX(lb), next);
}

static void card_menu(GtkGestureClick *g, int n, double x, double y, XpTab *t) {
  GtkWidget *w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
  const char *loc = g_object_get_data(G_OBJECT(w), "loc");
  guint b = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g));
  if (!loc) return;
  if (b == GDK_BUTTON_PRIMARY) {
    /* one click selects, a double click opens (or one click with Options >
     * Single click); the button itself never opens on a click. Enter opens. */
    gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
    pick_card(w);
    gtk_widget_grab_focus(w);
    if (n == 2 || (n == 1 && xp_set->single_click)) go_loc(w, t);
    return;
  }
  gboolean unmounted = g_str_has_prefix(loc, LOC_MOUNT) || !strcmp(loc, LOC_CONNECT);
  if (b == GDK_BUTTON_MIDDLE) { if (!unmounted) xp_window_add_tab(t->win, loc, FALSE); return; }
  if (b != GDK_BUTTON_SECONDARY) return;
  gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
  GMenu *m = g_menu_new();
  GMenuItem *it;
  if (!strcmp(loc, LOC_CONNECT)) {
    it = g_menu_item_new("Connect to server...", NULL);
    g_menu_item_set_action_and_target_value(it, "win.go", g_variant_new_string(LOC_CONNECT));
    g_menu_append_item(m, it); g_object_unref(it);
    goto pop;
  }
  if (xp_net_is_remote(loc)) {
    it = g_menu_item_new("Open", NULL); g_menu_item_set_action_and_target_value(it, "win.go", g_variant_new_string(loc)); g_menu_append_item(m, it); g_object_unref(it);
    it = g_menu_item_new("Open in new tab", NULL); g_menu_item_set_action_and_target_value(it, "win.go-new-tab", g_variant_new_string(loc)); g_menu_append_item(m, it); g_object_unref(it);
    it = g_menu_item_new(xp_pin_has(loc) ? "Unpin from Quick access" : "Pin to Quick access", NULL);
    g_menu_item_set_action_and_target_value(it, xp_pin_has(loc) ? "win.unpin" : "win.pin", g_variant_new_string(loc));
    g_menu_append_item(m, it); g_object_unref(it);
    if (!g_str_has_prefix(loc, "network:")) xp_net_menu_add(m, loc);
    goto pop;
  }
#define ITEM(label, act) it = g_menu_item_new(label, NULL); g_menu_item_set_action_and_target_value(it, act, g_variant_new_string(loc)); g_menu_append_item(m, it); g_object_unref(it);
#define VITEM(label, act) it = g_menu_item_new(label, NULL); g_menu_item_set_action_and_target_value(it, act, g_variant_new_string(vol->obj)); g_menu_append_item(m, it); g_object_unref(it);
  XpVol *vol = xp_vol_find(g_object_get_data(G_OBJECT(w), "vol"));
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
  if (!xp_loc_is_special(loc)) {
    if (xp_pin_has(loc)) { ITEM("Unpin from Quick access", "win.unpin"); } else { ITEM("Pin to Quick access", "win.pin"); }
    ITEM("Open in Terminal", "win.terminal-at");
    ITEM("Analyze disk usage", "win.du-at");
    ITEM("Properties", "win.properties-at");
  }
  if (vol && xp_vol_user_mount(vol)) {
    if (vol->fstab_item) { VITEM("Stop mounting at every start", "win.boot-mount"); }
    else { VITEM("Mount at every start", "win.boot-mount"); }
  }
  if (g_object_get_data(G_OBJECT(w), "drive") || (vol && xp_vol_user_mount(vol))) { ITEM("Eject / Unmount", "win.unmount"); }
#undef ITEM
#undef VITEM
pop:;
  GtkWidget *pop = gtk_popover_menu_new_from_model(G_MENU_MODEL(m));
  gtk_widget_set_parent(pop, w);
  gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
  gtk_popover_set_pointing_to(GTK_POPOVER(pop), &(GdkRectangle){(int)x, (int)y, 1, 1});
  xp_popover_drop_on_close(pop);
  gtk_popover_popup(GTK_POPOVER(pop));
  g_object_unref(m);
}

static GtkWidget *folder_card(XpTab *t, const char *loc, const char *title, const char *sub, gboolean pinned) {
  GtkWidget *b = gtk_button_new();
  gtk_widget_add_css_class(b, "xp-card");
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  GIcon *ic = xp_loc_icon(loc);
  GtkWidget *img = gtk_image_new_from_gicon(ic);
  g_object_unref(ic);
  gtk_image_set_pixel_size(GTK_IMAGE(img), 40);
  GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  gtk_widget_set_valign(v, GTK_ALIGN_CENTER);
  GtkWidget *l1 = gtk_label_new(title), *l2 = gtk_label_new(sub);
  gtk_label_set_xalign(GTK_LABEL(l1), 0); gtk_label_set_xalign(GTK_LABEL(l2), 0);
  gtk_label_set_ellipsize(GTK_LABEL(l1), PANGO_ELLIPSIZE_END);
  gtk_label_set_ellipsize(GTK_LABEL(l2), PANGO_ELLIPSIZE_MIDDLE);
  gtk_label_set_max_width_chars(GTK_LABEL(l1), 22);
  gtk_label_set_max_width_chars(GTK_LABEL(l2), 24);
  gtk_label_set_width_chars(GTK_LABEL(l1), 18);
  gtk_widget_add_css_class(l2, "dim-label");
  gtk_box_append(GTK_BOX(v), l1);
  gtk_box_append(GTK_BOX(v), l2);
  gtk_box_append(GTK_BOX(box), img);
  gtk_box_append(GTK_BOX(box), v);
  if (pinned) {
    GtkWidget *pin = gtk_image_new_from_icon_name("xp-pin-symbolic");
    gtk_widget_add_css_class(pin, "dim-label");
    gtk_widget_set_valign(pin, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(box), pin);
  }
  gtk_button_set_child(GTK_BUTTON(b), box);
  g_object_set_data_full(G_OBJECT(b), "loc", g_strdup(loc), g_free);
  g_signal_connect(b, "activate", G_CALLBACK(go_loc), t);   /* Enter or Space */
  GtkGesture *g = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(g), 0);
  gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(g), GTK_PHASE_CAPTURE);
  g_signal_connect(g, "pressed", G_CALLBACK(card_menu), t);
  gtk_widget_add_controller(b, GTK_EVENT_CONTROLLER(g));
  gtk_widget_set_tooltip_text(b, sub);
  return b;
}

/* Section heading with a chevron that hides the section, like Windows 11.
   The state is remembered in settings ([view] collapsed) and shared by every
   open Home / This PC page. */
static GSList *sections;   /* header buttons alive right now */

static gboolean section_hidden(const char *id) {
  return xp_set->collapsed && g_strv_contains((const char *const *)xp_set->collapsed, id);
}

static void section_show(GtkWidget *hb) {
  const char *id = g_object_get_data(G_OBJECT(hb), "section");
  gboolean hide = section_hidden(id);
  gtk_image_set_from_icon_name(GTK_IMAGE(g_object_get_data(G_OBJECT(hb), "chev")),
                               hide ? "pan-end-symbolic" : "pan-down-symbolic");
  GtkWidget *body = g_object_get_data(G_OBJECT(hb), "body");
  if (body) gtk_widget_set_visible(body, !hide);
  gtk_accessible_update_state(GTK_ACCESSIBLE(hb), GTK_ACCESSIBLE_STATE_EXPANDED, !hide, -1);
  gtk_widget_set_tooltip_text(hb, hide ? "Show this section" : "Hide this section");
}

static void section_toggle(GtkWidget *hb) {
  const char *id = g_object_get_data(G_OBJECT(hb), "section");
  GStrvBuilder *b = g_strv_builder_new();
  gboolean was = section_hidden(id);
  for (int i = 0; xp_set->collapsed && xp_set->collapsed[i]; i++)
    if (strcmp(xp_set->collapsed[i], id)) g_strv_builder_add(b, xp_set->collapsed[i]);
  if (!was) g_strv_builder_add(b, id);
  g_strfreev(xp_set->collapsed);
  xp_set->collapsed = g_strv_builder_end(b);
  g_strv_builder_unref(b);
  xp_settings_save();
  for (GSList *l = sections; l; l = l->next)
    if (!strcmp(g_object_get_data(G_OBJECT(l->data), "section"), id)) section_show(l->data);
}

static void section_gone(gpointer u, GObject *dead) { sections = g_slist_remove(sections, dead); }

static GtkWidget *section_title(const char *id, const char *s) {
  GtkWidget *hb = gtk_button_new();
  gtk_widget_add_css_class(hb, "xp-section");
  gtk_widget_set_halign(hb, GTK_ALIGN_START);
  GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *chev = gtk_image_new();
  gtk_widget_add_css_class(chev, "xp-section-chev");
  GtkWidget *l = gtk_label_new(s);
  gtk_widget_add_css_class(l, "xp-page-title");
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_box_append(GTK_BOX(h), chev);
  gtk_box_append(GTK_BOX(h), l);
  gtk_button_set_child(GTK_BUTTON(hb), h);
  g_object_set_data_full(G_OBJECT(hb), "section", g_strdup(id), g_free);
  g_object_set_data(G_OBJECT(hb), "chev", chev);
  g_signal_connect(hb, "clicked", G_CALLBACK(section_toggle), NULL);
  sections = g_slist_prepend(sections, hb);
  g_object_weak_ref(G_OBJECT(hb), section_gone, NULL);
  return hb;
}

/* the widget under a heading; call once it is built */
static void section_body(GtkWidget *hb, GtkWidget *body) {
  g_object_set_data(G_OBJECT(hb), "body", body);
  section_show(hb);
}

static GtkWidget *flow(void) {
  GtkWidget *f = gtk_flow_box_new();
  gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(f), GTK_SELECTION_NONE);
  gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(f), 8);
  gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(f), 1);
  gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(f), 8);
  gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(f), 8);
  gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(f), TRUE);
  return f;
}

/* ------------------------------------------------------------------- home */
typedef struct { GtkRecentInfo *ri; } RecentHolder;

static int recent_cmp(gconstpointer a, gconstpointer b) {
  GDateTime *x = gtk_recent_info_get_modified(*(GtkRecentInfo **)a);
  GDateTime *y = gtk_recent_info_get_modified(*(GtkRecentInfo **)b);
  return g_date_time_compare(y, x);
}

static void recent_activated(GtkListBox *lb, GtkListBoxRow *row, XpTab *t) {
  const char *uri = g_object_get_data(G_OBJECT(row), "uri");
  if (!uri) return;
  GFile *f = g_file_new_for_uri(uri);
  xp_open_file(t->win, f, NULL);
  g_object_unref(f);
}

static void recent_click(GtkGestureClick *g, int n, double x, double y, XpTab *t) {
  GtkWidget *lb = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
  GtkListBoxRow *row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(lb), (int)y);
  if (!row) return;
  const char *uri = g_object_get_data(G_OBJECT(row), "uri");
  if (!uri) return;
  gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
  GFile *f = g_file_new_for_uri(uri), *p = g_file_get_parent(f);
  GMenu *m = g_menu_new();
  if (p) {
    char *pu = g_file_get_uri(p), *bn = g_file_get_basename(f);
    char *esc = g_uri_escape_string(bn, NULL, TRUE);
    char *target = g_strdup_printf("%s#select=%s", pu, esc);
    GMenuItem *it = g_menu_item_new("Open file location", NULL);
    g_menu_item_set_action_and_target_value(it, "win.go", g_variant_new_string(target));
    g_menu_append_item(m, it); g_object_unref(it);
    it = g_menu_item_new("Properties", NULL);
    g_menu_item_set_action_and_target_value(it, "win.properties-at", g_variant_new_string(uri));
    g_menu_append_item(m, it); g_object_unref(it);
    g_free(pu); g_free(bn); g_free(esc); g_free(target);
    g_object_unref(p);
  }
  g_object_unref(f);
  GtkWidget *pop = gtk_popover_menu_new_from_model(G_MENU_MODEL(m));
  gtk_widget_set_parent(pop, lb);
  gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
  gtk_popover_set_pointing_to(GTK_POPOVER(pop), &(GdkRectangle){(int)x, (int)y, 1, 1});
  xp_popover_drop_on_close(pop);
  gtk_popover_popup(GTK_POPOVER(pop));
  g_object_unref(m);
}

static void build_home(GtkWidget *page) {
  XpTab *t = g_object_get_data(G_OBJECT(page), "tab");
  GtkWidget *box = g_object_get_data(G_OBJECT(page), "box"), *c;
  while ((c = gtk_widget_get_first_child(box))) gtk_box_remove(GTK_BOX(box), c);

  GtkWidget *qh = section_title("quick", "Quick access");
  gtk_box_append(GTK_BOX(box), qh);
  GtkWidget *qf = flow();
  for (int i = 0; xp_set->pins && xp_set->pins[i]; i++) {
    char *title = xp_loc_title(xp_set->pins[i]);
    GFile *f = g_file_new_for_uri(xp_set->pins[i]);
    char *p = xp_file_display_path(f);
    gtk_flow_box_append(GTK_FLOW_BOX(qf), folder_card(t, xp_set->pins[i], title, p, TRUE));
    g_free(title); g_free(p); g_object_unref(f);
  }
  GPtrArray *fr = xp_history_frequent(24);
  int shown = 0;
  for (guint i = 0; i < fr->len && shown < 8; i++) {
    const char *u = fr->pdata[i];
    if (xp_pin_has(u)) continue;
    GFile *hf = g_file_new_for_path(g_get_home_dir());
    char *hu = g_file_get_uri(hf); g_object_unref(hf);
    gboolean is_home = !strcmp(hu, u);
    g_free(hu);
    if (is_home) continue;
    char *title = xp_loc_title(u);
    GFile *f = g_file_new_for_uri(u);
    char *p = xp_file_display_path(f);
    gtk_flow_box_append(GTK_FLOW_BOX(qf), folder_card(t, u, title, p, FALSE));
    g_free(title); g_free(p); g_object_unref(f);
    shown++;
  }
  g_ptr_array_free(fr, TRUE);
  gtk_box_append(GTK_BOX(box), qf);
  section_body(qh, qf);

  GtkWidget *rh = section_title("recent", "Recent files");
  gtk_box_append(GTK_BOX(box), rh);
  GtkWidget *lb = gtk_list_box_new();
  gtk_widget_add_css_class(lb, "xp-recent");
  /* one click selects, a double click (or Enter) opens, unless Single click is on */
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(lb), GTK_SELECTION_MULTIPLE);
  gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(lb), xp_set->single_click);
  g_signal_connect(lb, "selected-rows-changed", G_CALLBACK(recent_selected), t);
  g_object_set_data(G_OBJECT(page), "recent", lb);
  g_signal_connect(lb, "row-activated", G_CALLBACK(recent_activated), t);
  GtkGesture *g = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(g), GDK_BUTTON_SECONDARY);
  g_signal_connect(g, "pressed", G_CALLBACK(recent_click), t);
  gtk_widget_add_controller(lb, GTK_EVENT_CONTROLLER(g));
  int count = 0;
  if (xp_set->track_recent) {
    GList *items = gtk_recent_manager_get_items(gtk_recent_manager_get_default());
    GPtrArray *a = g_ptr_array_new();
    for (GList *l = items; l; l = l->next) g_ptr_array_add(a, l->data);
    g_ptr_array_sort(a, recent_cmp);
    for (guint i = 0; i < a->len && count < 40; i++) {
      GtkRecentInfo *ri = a->pdata[i];
      if (!gtk_recent_info_is_local(ri) || !gtk_recent_info_exists(ri)) continue;
      const char *uri = gtk_recent_info_get_uri(ri);
      GFile *f = g_file_new_for_uri(uri);
      char *path = g_file_get_path(f);
      if (!path || g_file_test(path, G_FILE_TEST_IS_DIR)) { g_free(path); g_object_unref(f); continue; }
      GtkWidget *row = gtk_list_box_row_new();
      GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
      GIcon *ic = gtk_recent_info_get_gicon(ri);
      GtkWidget *img = ic ? gtk_image_new_from_gicon(ic) : gtk_image_new_from_icon_name("text-x-generic");
      if (ic) g_object_unref(ic);
      gtk_image_set_pixel_size(GTK_IMAGE(img), 20);
      GtkWidget *nm = gtk_label_new(gtk_recent_info_get_display_name(ri));
      gtk_label_set_xalign(GTK_LABEL(nm), 0);
      gtk_label_set_ellipsize(GTK_LABEL(nm), PANGO_ELLIPSIZE_END);
      gtk_widget_set_size_request(nm, 280, -1);
      gtk_label_set_max_width_chars(GTK_LABEL(nm), 40);
      char *dir = g_path_get_dirname(path);
      GtkWidget *loc = gtk_label_new(dir);
      gtk_label_set_xalign(GTK_LABEL(loc), 0);
      gtk_label_set_ellipsize(GTK_LABEL(loc), PANGO_ELLIPSIZE_MIDDLE);
      gtk_widget_set_hexpand(loc, TRUE);
      gtk_widget_add_css_class(loc, "dim-label");
      GDateTime *dt = gtk_recent_info_get_modified(ri);
      char *ds = g_date_time_format(dt, "%x %H:%M");
      GtkWidget *dl = gtk_label_new(ds);
      gtk_widget_add_css_class(dl, "dim-label");
      gtk_box_append(GTK_BOX(h), img);
      gtk_box_append(GTK_BOX(h), nm);
      gtk_box_append(GTK_BOX(h), loc);
      gtk_box_append(GTK_BOX(h), dl);
      gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), h);
      g_object_set_data_full(G_OBJECT(row), "uri", g_strdup(uri), g_free);
      gtk_widget_set_tooltip_text(row, path);
      gtk_list_box_append(GTK_LIST_BOX(lb), row);
      g_free(ds); g_free(dir); g_free(path); g_object_unref(f);
      count++;
    }
    g_ptr_array_free(a, TRUE);
    g_list_free_full(items, (GDestroyNotify)gtk_recent_info_unref);
  }
  if (!count) {
    GtkWidget *l = gtk_label_new(xp_set->track_recent ? "Files you open will show up here." :
                                 "Recent files are turned off in Options.");
    gtk_widget_add_css_class(l, "dim-label");
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_widget_set_margin_start(l, 6);
    gtk_box_append(GTK_BOX(box), l);
    section_body(rh, l);
  } else { gtk_box_append(GTK_BOX(box), lb); section_body(rh, lb); }
}

GtkWidget *xp_home_page_new(XpTab *t) {
  GtkWidget *sw = gtk_scrolled_window_new();
  gtk_widget_add_css_class(sw, "xp-page");
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  gtk_widget_set_margin_start(box, 18); gtk_widget_set_margin_end(box, 18); gtk_widget_set_margin_bottom(box, 18);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), box);
  g_object_set_data(G_OBJECT(sw), "tab", t);
  g_object_set_data(G_OBJECT(sw), "box", box);
  build_home(sw);
  return sw;
}

void xp_home_page_refresh(GtkWidget *page) { build_home(page); }

/* ---------------------------------------------------------------- this pc */
static GtkWidget *drive_card(XpTab *t, XpDrive *d) {
  GtkWidget *b = gtk_button_new();
  gtk_widget_add_css_class(b, "xp-card");
  gtk_widget_add_css_class(b, "xp-drive");
  GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  const char *dn[] = {d->removable ? "drive-removable-media" : !strcmp(d->mount, "/") ? "drive-harddisk-system" : "drive-harddisk",
                      "drive-harddisk", NULL};
  GIcon *dic = g_themed_icon_new_from_names((char **)dn, -1);
  GtkWidget *img = gtk_image_new_from_gicon(dic);
  g_object_unref(dic);
  gtk_image_set_pixel_size(GTK_IMAGE(img), 44);
  GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
  gtk_widget_set_hexpand(v, TRUE);
  GtkWidget *l1 = gtk_label_new(d->label);
  gtk_label_set_xalign(GTK_LABEL(l1), 0);
  gtk_label_set_ellipsize(GTK_LABEL(l1), PANGO_ELLIPSIZE_END);
  gtk_box_append(GTK_BOX(v), l1);
  if (d->total) {
    GtkWidget *lv = gtk_level_bar_new_for_interval(0, 1);
    double used = 1.0 - (double)d->avail / d->total;
    gtk_level_bar_set_value(GTK_LEVEL_BAR(lv), used);
    gtk_level_bar_remove_offset_value(GTK_LEVEL_BAR(lv), GTK_LEVEL_BAR_OFFSET_LOW);
    gtk_level_bar_remove_offset_value(GTK_LEVEL_BAR(lv), GTK_LEVEL_BAR_OFFSET_HIGH);
    gtk_level_bar_remove_offset_value(GTK_LEVEL_BAR(lv), GTK_LEVEL_BAR_OFFSET_FULL);
    if (used > 0.9) gtk_widget_add_css_class(lv, "full");
    gtk_widget_set_size_request(lv, 200, -1);
    gtk_box_append(GTK_BOX(v), lv);
    char *fr = xp_format_size(d->avail), *to = xp_format_size(d->total);
    char *s = g_strdup_printf("%s free of %s", fr, to);
    GtkWidget *l2 = gtk_label_new(s);
    gtk_label_set_xalign(GTK_LABEL(l2), 0);
    gtk_widget_add_css_class(l2, "dim-label");
    gtk_box_append(GTK_BOX(v), l2);
    g_free(fr); g_free(to); g_free(s);
  }
  char *s3 = g_strdup_printf("%s  ·  %s", d->fstype, d->dev);
  GtkWidget *l3 = gtk_label_new(s3);
  gtk_label_set_xalign(GTK_LABEL(l3), 0);
  gtk_label_set_ellipsize(GTK_LABEL(l3), PANGO_ELLIPSIZE_MIDDLE);
  gtk_widget_add_css_class(l3, "dim-label");
  gtk_box_append(GTK_BOX(v), l3);
  g_free(s3);
  gtk_box_append(GTK_BOX(h), img);
  gtk_box_append(GTK_BOX(h), v);
  gtk_button_set_child(GTK_BUTTON(b), h);
  char *u = uri_of(d->mount);
  g_object_set_data_full(G_OBJECT(b), "loc", u, g_free);
  if (d->removable) g_object_set_data(G_OBJECT(b), "drive", GINT_TO_POINTER(1));
  XpVol *vol = d->dev && d->dev[0] == '/' ? xp_vol_find(d->dev) : NULL;
  if (vol) g_object_set_data_full(G_OBJECT(b), "vol", g_strdup(vol->obj), g_free);
  g_signal_connect(b, "activate", G_CALLBACK(go_loc), t);   /* Enter or Space */
  GtkGesture *g = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(g), 0);
  gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(g), GTK_PHASE_CAPTURE);
  g_signal_connect(g, "pressed", G_CALLBACK(card_menu), t);
  gtk_widget_add_controller(b, GTK_EVENT_CONTROLLER(g));
  char *tip = g_strdup_printf("%s\n%s on %s", d->mount, d->fstype, d->dev);
  gtk_widget_set_tooltip_text(b, tip);
  g_free(tip);
  return b;
}

/* a drive UDisks sees but nobody mounted yet, like Dolphin's dimmed entries */
static GtkWidget *unmounted_card(XpTab *t, XpVol *v) {
  GtkWidget *b = gtk_button_new();
  gtk_widget_add_css_class(b, "xp-card");
  gtk_widget_add_css_class(b, "xp-drive");
  gtk_widget_add_css_class(b, "xp-unmounted");
  GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  GtkWidget *img = xp_unmounted_icon(v->removable, 44);
  GtkWidget *bx = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
  gtk_widget_set_hexpand(bx, TRUE);
  GtkWidget *l1 = gtk_label_new(v->label);
  gtk_label_set_xalign(GTK_LABEL(l1), 0);
  gtk_label_set_ellipsize(GTK_LABEL(l1), PANGO_ELLIPSIZE_END);
  gtk_box_append(GTK_BOX(bx), l1);
  GtkWidget *l2 = gtk_label_new("Not mounted, open it to mount");
  gtk_label_set_xalign(GTK_LABEL(l2), 0);
  gtk_widget_add_css_class(l2, "xp-unmounted-note");
  gtk_box_append(GTK_BOX(bx), l2);
  char *sz = xp_format_size(v->size);
  char *s3 = g_strdup_printf("%s  ·  %s  ·  %s", sz, v->fstype ? v->fstype : "?", v->dev);
  GtkWidget *l3 = gtk_label_new(s3);
  gtk_label_set_xalign(GTK_LABEL(l3), 0);
  gtk_label_set_ellipsize(GTK_LABEL(l3), PANGO_ELLIPSIZE_MIDDLE);
  gtk_widget_add_css_class(l3, "dim-label");
  gtk_box_append(GTK_BOX(bx), l3);
  g_free(sz); g_free(s3);
  gtk_box_append(GTK_BOX(h), img);
  gtk_box_append(GTK_BOX(h), bx);
  gtk_button_set_child(GTK_BUTTON(b), h);
  g_object_set_data_full(G_OBJECT(b), "loc", g_strconcat(LOC_MOUNT, v->obj, NULL), g_free);
  g_object_set_data_full(G_OBJECT(b), "vol", g_strdup(v->obj), g_free);
  g_signal_connect(b, "activate", G_CALLBACK(go_loc), t);
  GtkGesture *g = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(g), 0);
  gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(g), GTK_PHASE_CAPTURE);
  g_signal_connect(g, "pressed", G_CALLBACK(card_menu), t);
  gtk_widget_add_controller(b, GTK_EVENT_CONTROLLER(g));
  gtk_widget_set_tooltip_text(b, "Not mounted. Open it to mount, your password is asked once.");
  return b;
}

/* a server under Network locations, or the Connect to server card */
static GtkWidget *net_card(XpTab *t, const char *loc, const char *name, const char *icon, const char *l2, const char *l3, gboolean off) {
  GtkWidget *b = gtk_button_new();
  gtk_widget_add_css_class(b, "xp-card");
  gtk_widget_add_css_class(b, "xp-drive");
  if (off) gtk_widget_add_css_class(b, "xp-netoff");
  GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  GtkWidget *img = gtk_image_new_from_icon_name(icon);
  gtk_image_set_pixel_size(GTK_IMAGE(img), 44);
  GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
  gtk_widget_set_hexpand(v, TRUE);
  const char *txt[] = {name, l2, l3};
  for (int i = 0; i < 3; i++) {
    if (!txt[i]) continue;
    GtkWidget *l = gtk_label_new(txt[i]);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_label_set_ellipsize(GTK_LABEL(l), i == 2 ? PANGO_ELLIPSIZE_MIDDLE : PANGO_ELLIPSIZE_END);
    if (i) gtk_widget_add_css_class(l, "dim-label");
    gtk_box_append(GTK_BOX(v), l);
  }
  gtk_box_append(GTK_BOX(h), img);
  gtk_box_append(GTK_BOX(h), v);
  gtk_button_set_child(GTK_BUTTON(b), h);
  g_object_set_data_full(G_OBJECT(b), "loc", g_strdup(loc), g_free);
  g_signal_connect(b, "activate", G_CALLBACK(go_loc), t);
  GtkGesture *g = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(g), 0);
  gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(g), GTK_PHASE_CAPTURE);
  g_signal_connect(g, "pressed", G_CALLBACK(card_menu), t);
  gtk_widget_add_controller(b, GTK_EVENT_CONTROLLER(g));
  if (l3) gtk_widget_set_tooltip_text(b, l3);
  return b;
}

static void build_pc(GtkWidget *page) {
  XpTab *t = g_object_get_data(G_OBJECT(page), "tab");
  GtkWidget *box = g_object_get_data(G_OBJECT(page), "box"), *c;
  while ((c = gtk_widget_get_first_child(box))) gtk_box_remove(GTK_BOX(box), c);
  GtkWidget *fh = section_title("folders", "Folders");
  gtk_box_append(GTK_BOX(box), fh);
  GtkWidget *ff = flow();
  GUserDirectory dirs[] = {G_USER_DIRECTORY_DESKTOP, G_USER_DIRECTORY_DOCUMENTS, G_USER_DIRECTORY_DOWNLOAD,
                           G_USER_DIRECTORY_MUSIC, G_USER_DIRECTORY_PICTURES, G_USER_DIRECTORY_VIDEOS};
  char *hu = uri_of(g_get_home_dir());
  gtk_flow_box_append(GTK_FLOW_BOX(ff), folder_card(t, hu, g_get_user_name(), g_get_home_dir(), FALSE));
  g_free(hu);
  for (guint i = 0; i < G_N_ELEMENTS(dirs); i++) {
    const char *p = g_get_user_special_dir(dirs[i]);
    if (!p || !strcmp(p, g_get_home_dir()) || !g_file_test(p, G_FILE_TEST_IS_DIR)) continue;
    char *u = uri_of(p);
    char *title = xp_loc_title(u);
    gtk_flow_box_append(GTK_FLOW_BOX(ff), folder_card(t, u, title, p, FALSE));
    g_free(u); g_free(title);
  }
  gtk_box_append(GTK_BOX(box), ff);
  section_body(fh, ff);
  GtkWidget *dh = section_title("drives", "Devices and drives");
  gtk_box_append(GTK_BOX(box), dh);
  GtkWidget *df = flow();
  gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(df), 4);
  GPtrArray *drives = xp_drives_list();
  for (guint i = 0; i < drives->len; i++) gtk_flow_box_append(GTK_FLOW_BOX(df), drive_card(t, drives->pdata[i]));
  g_ptr_array_free(drives, TRUE);
  const GPtrArray *vols = xp_set->show_unmounted ? xp_vols() : NULL;
  for (guint i = 0; vols && i < vols->len; i++) {
    XpVol *v = vols->pdata[i];
    if (v->listable && !v->mount) gtk_flow_box_append(GTK_FLOW_BOX(df), unmounted_card(t, v));
  }
  GtkWidget *dbody = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_box_append(GTK_BOX(dbody), df);
  gtk_box_append(GTK_BOX(box), dbody);
  GtkWidget *hint = gtk_label_new(xp_set->show_sys_mounts ? "Showing system file systems too (Options > View)." :
                                  "Virtual file systems (tmpfs, proc...) can be shown in Options > View.");
  gtk_widget_add_css_class(hint, "dim-label");
  gtk_label_set_xalign(GTK_LABEL(hint), 0);
  gtk_widget_set_margin_top(hint, 12);
  gtk_box_append(GTK_BOX(dbody), hint);
  section_body(dh, dbody);
  /* Network locations, like Windows This PC: saved and connected servers */
  GtkWidget *nh = section_title("network", "Network locations");
  gtk_box_append(GTK_BOX(box), nh);
  GtkWidget *nf = flow();
  gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(nf), 4);
  GPtrArray *net = xp_net_places();
  for (guint i = 0; i < net->len; i++) {
    XpNetPlace *p = net->pdata[i];
    gtk_flow_box_append(GTK_FLOW_BOX(nf), net_card(t, p->loc, p->name, "folder-remote",
                        p->mount ? "Connected" : "Not connected, open it to connect", p->tip, !p->mount));
  }
  g_ptr_array_free(net, TRUE);
  if (xp_net_browse_ok())
    gtk_flow_box_append(GTK_FLOW_BOX(nf), net_card(t, "network:///", "Network", "network-workgroup",
                        "Computers and shares nearby", NULL, FALSE));
  gtk_flow_box_append(GTK_FLOW_BOX(nf), net_card(t, LOC_CONNECT, "Connect to server", "list-add",
                      "Windows share, SSH, FTP, FTPS, WebDAV, NFS", NULL, FALSE));
  gtk_box_append(GTK_BOX(box), nf);
  section_body(nh, nf);
}

GtkWidget *xp_pc_page_new(XpTab *t) {
  GtkWidget *sw = gtk_scrolled_window_new();
  gtk_widget_add_css_class(sw, "xp-page");
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  gtk_widget_set_margin_start(box, 18); gtk_widget_set_margin_end(box, 18); gtk_widget_set_margin_bottom(box, 18);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), box);
  g_object_set_data(G_OBJECT(sw), "tab", t);
  g_object_set_data(G_OBJECT(sw), "box", box);
  build_pc(sw);
  return sw;
}

void xp_pc_page_refresh(GtkWidget *page) { build_pc(page); }
