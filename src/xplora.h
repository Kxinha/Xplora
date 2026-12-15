/* Xplora, a Windows style file explorer for Linux. C + GTK4. */
#pragma once
#include <gtk/gtk.h>

#define XP_APP_ID   "io.github.kxinha.Xplora"
#ifndef XP_VERSION
#define XP_VERSION  "dev"
#endif

#define LOC_HOME    "xplora:home"
#define LOC_THISPC  "xplora:thispc"
#define LOC_TRASH   "xplora:trash"
#define LOC_SEARCH  "xplora:search"
#define LOC_DU      "xplora:du"      /* xplora:du?<uri> */
#define LOC_MOUNT   "xplora:mount?"  /* xplora:mount?<udisks object>: asks to mount it */
#define LOC_CONNECT "xplora:connect" /* opens Connect to server */

/* View modes, numbered like Windows Ctrl+Shift+1..8 */
typedef enum {
  XP_VIEW_XLARGE = 1, XP_VIEW_LARGE, XP_VIEW_MEDIUM, XP_VIEW_SMALL,
  XP_VIEW_LIST, XP_VIEW_DETAILS, XP_VIEW_TILES, XP_VIEW_CONTENT
} XpViewMode;

typedef enum {
  XP_COL_NAME, XP_COL_DATE, XP_COL_TYPE, XP_COL_SIZE, XP_COL_LOCATION,
  XP_COL_ORIGIN, XP_COL_DELETED, XP_COL_PERMS, XP_COL_OWNER, XP_COL_CREATED,
  XP_COL_COUNT
} XpColumn;

typedef struct {
  char *start_loc;        /* xplora:home, xplora:thispc, "last", or a path/uri */
  char *last_loc;
  gboolean show_hidden, show_ext, dim_hidden, folders_first, single_click, drag_hold;
  gboolean restore_tabs, track_recent, confirm_trash, compact, preview_pane;
  gboolean show_sys_mounts, show_unmounted, thumbnails, show_perms_col, show_owner_col, show_created_col;
  gboolean show_date_col, show_type_col, show_size_col;
  int details_icon;       /* icon size in Details view, 18..64 (Ctrl+wheel) */
  int media_volume;       /* 0..100, video and music previews start at this volume */
  gboolean search_hidden, search_case, search_pseudo, search_skip_binary;
  int search_max_mb;
  int theme;              /* 0 system, 1 light, 2 dark, 3 black */
  int look;               /* 0 Windows 11 (own icons, font, selection), 1 Linux desktop */
  char *accent;           /* "" windows blue, "kde" plasma accent, "#rrggbb" */
  int default_view;
  int win_w, win_h; gboolean maximized;
  int side_w, preview_w;
  char **pins;            /* uris pinned in Quick access */
  char **session;         /* tabs at last exit */
  char *terminal;         /* custom terminal command, "" = auto */
  int ui_size;            /* 0 normal, 1 smaller, 2 smallest: text, sidebar icons and bars */
  gboolean check_updates; /* look for a new release once a day */
  char *skip_version;     /* "Skip this version" */
  gboolean open_archives; /* double click opens ZIP, 7z, RAR... as a folder */
  char *archive_fmt;      /* last format picked in Compress > Additional options */
  int archive_level;      /* 0 store .. 5 ultra */
  char *archive_zip_method, *archive_7z_method;   /* method last picked for ZIP and 7z */
  int du_view, du_style;  /* Disk usage: 0 tree and map, 1 tree, 2 map, 3 overview; map 0 boxes with names, 1 cushions */
  gboolean du_btrfs_real; /* Disk usage counts btrfs compression (helper) */
  int du_depth;           /* Disk usage map: levels of folders drawn, 0 = all */
  gboolean du_free;       /* Disk usage map: free space of the drive as a box */
  char *du_cols;          /* Disk usage tree column widths "name,share,pct,size,items" once dragged, "" = fit */
  gboolean folder_sizes;  /* Size column adds up folders */
  char **collapsed;       /* Home / This PC sections hidden with their chevron */
  char **servers;         /* saved network places (uris), Connect to server keeps them */
  gboolean tree;          /* Details: folders open in place with an arrow (expandable folders) */
  int tree_style;         /* 0 modern arrows, 1 classic dotted lines and +/- boxes */
  char **col_order;       /* Details column ids in display order */
  char **col_widths;      /* "id=px" saved column widths */
  char **extra_cols;      /* custom columns: "id|kind|visible|width|tag|title" */
} XpSettings;

extern XpSettings *xp_set;

typedef struct _XpWindow XpWindow;
typedef struct _XpTab XpTab;
typedef struct _XpSearch XpSearch;
typedef struct _XpDu XpDu;

struct _XpWindow {
  GtkApplicationWindow *win;
  GtkWidget *tabstrip, *tabscroll;
  GtkWidget *content;           /* GtkStack of tab pages */
  GPtrArray *tabs;              /* XpTab* */
  XpTab *cur;
  GtkFileFilter *picker_filter; /* portal file type filter, owned by the request */
  GtkWidget *btn_back, *btn_fwd, *btn_up, *btn_refresh;
  GtkWidget *addr_stack, *crumbs, *addr_entry, *addr_pop, *addr_list;
  GtkWidget *search_entry, *search_btn;
  GtkWidget *side_list;
  GtkWidget *status_left, *status_sel, *status_spin, *view_details_btn, *view_icons_btn;
  GtkWidget *preview, *preview_inner, *paned_side, *paned_prev;
  GtkWidget *cmdbar, *trash_bar, *btn_paste, *arc_bar, *arc_label;
  GPtrArray *closed;            /* char* locations of closed tabs */
  guint preview_src, status_src;
  gboolean addr_editing;
  GCancellable *preview_cancel;
  XpTab *pane2;                 /* right pane in dual pane mode (F3), not in tabs */
  GtkWidget *dual_paned, *pane2_box, *pane2_head;
  GVolumeMonitor *vm;           /* kept alive so mount-added / mount-removed fire */
};

struct _XpTab {
  XpWindow *win;
  GtkWidget *page, *stack;      /* page = root in window content stack */
  GtkWidget *tabbtn, *tablabel, *tabicon;
  char *loc;
  GPtrArray *back, *fwd;
  /* file listing */
  GtkDirectoryList *dirlist;
  GListStore *store;            /* trash, search results */
  GtkFilterListModel *filtered;
  GtkCustomFilter *filter;
  GtkSortListModel *sorted;
  GtkCustomSorter *sorter;
  GtkMultiSelection *sel;
  GtkWidget *files_stack, *colview, *gridview, *grid_scroll, *col_scroll, *overlay;
  GtkWidget *empty_box, *empty_label;
  GtkColumnViewColumn *cols[XP_COL_COUNT];
  GHashTable *extra_cols;        /* id -> GtkColumnViewColumn* (custom blank/note/metadata columns) */
  XpViewMode mode;
  XpColumn sort_col; gboolean sort_desc;
  gboolean is_search, is_trash, loading;
  char *filter_text;            /* folder filter (Filter menu) */
  GHashTable *bound;            /* GtkWidget* name widgets currently bound */
  GString *typeahead; gint64 typeahead_t;
  char *select_name;            /* select this name when it shows up */
  guint pending_idle, rename_src;
  gboolean select_final;
  gboolean rename_after;        /* and start renaming it */
  gulong dir_err_id, dir_load_id;
  /* other pages */
  GtkWidget *home_page, *pc_page, *du_page;
  XpSearch *search;
  XpDu *du;
  gboolean closing;
  gboolean cols_sized;           /* user dragged a column border: no column stretches any more */
  char *net_tried;               /* location we already tried to mount (GVFS), cleared on navigation or F5 */
  char *net_msg;                 /* why connecting failed, shown in the empty folder */
  gboolean net_busy;             /* connecting right now */
  GCancellable *net_cancel;      /* cancels an in-flight mount when leaving the tab or reloading */
  GMountOperation *net_op;       /* open password / cert dialog, aborted if we leave the tab */
  /* expandable folders (Details): the tree wraps the sorted list, items stay GFileInfo */
  GtkTreeListModel *tree;
  gboolean tree_on;              /* t->sel shows the tree right now */
  gboolean exp_all;              /* Expand all: every folder that shows up opens too */
  GPtrArray *exp_roots;          /* GFileInfo*: open everything under these (the * key) */
  GPtrArray *exp_queue;          /* GtkTreeListRow* waiting to be opened */
  guint exp_src, exp_quiet;
};

/* dialog.c */
GtkWidget *xp_dialog_new(XpWindow *w, const char *title, int width);
GtkWidget *xp_dialog_body(GtkWidget *dlg);
GtkWidget *xp_dialog_button(GtkWidget *dlg, const char *label, gboolean suggested, GCallback cb, gpointer data);
GtkWidget *xp_dialog_label(GtkWidget *box, const char *text, const char *css);
gboolean   xp_dialog_test(const char *spec);
const char*xp_dialog_test_title(void);
typedef struct _XpProg XpProg;
XpProg    *xp_prog_new(XpWindow *w, const char *title, GFile *where);
GCancellable *xp_prog_cancellable(XpProg *p);
void       xp_prog_set(XpProg *p, guint64 done, guint64 total, const char *current);  /* any thread */
void       xp_prog_line(XpProg *p, const char *line);                                   /* any thread */
void       xp_prog_hold(XpProg *p, gboolean hold);
void       xp_prog_free(XpProg *p);

/* fscomp.c: what file system compression saves (btrfs through the xplora-fscomp helper) */
enum { XP_FSC_NONE, XP_FSC_BTRFS, XP_FSC_ZFS, XP_FSC_F2FS, XP_FSC_BCACHEFS, XP_FSC_NTFS };
typedef struct {
  int kind;
  char *method;                    /* how new data gets compressed there, NULL when unknown */
  gboolean exact, need_ask;        /* measured; btrfs needs the helper and polkit would ask */
  char *err;
  guint64 disk, uncomp;            /* all files: on disk, real size */
  guint64 comp_disk, comp_uncomp;  /* the compressed part */
  guint64 saved;                   /* F2FS: what compression saved */
  guint64 files, comp_files, denied;
  GString *algos;                  /* "zstd", "zstd, lzo" */
  char *server;                    /* measured on this SFTP server over ssh, NULL when local */
  char *remote_fs;                 /* the server's file system type when it is not one that compresses */
  gboolean files_unknown;          /* compsize does not say how many files are compressed */
} XpFsComp;
gboolean   xp_fscomp_is_remote(const char *path_or_uri);   /* an SFTP place (gvfs path or sftp:// uri) */
int        xp_fscomp_kind(const char *path);
const char *xp_fscomp_kind_name(int kind);
gboolean   xp_fscomp_mount_of(const char *path, char **source, char **type, char **opts);
char      *xp_fscomp_method(const char *path, int kind);
char      *xp_fscomp_helper_path(void);
gboolean   xp_fscomp_helper_auto(void);
GPtrArray *xp_fscomp_argv(void);   /* pkexec helper, not NULL terminated */
void       xp_fscomp_measure_async(GPtrArray *paths, gboolean allow_prompt, GCancellable *c, GAsyncReadyCallback cb, gpointer data);
XpFsComp  *xp_fscomp_measure_finish(GAsyncResult *r);
char      *xp_fscomp_describe(const XpFsComp *c);
void       xp_fscomp_free(XpFsComp *c);

/* archive.c */
typedef enum { XP_EX_HERE, XP_EX_FOLDER, XP_EX_CHOOSE } XpExMode;
void       xp_archive_init(void);
gboolean   xp_archive_is_archive_name(const char *name);
gboolean   xp_archive_opens_inside(GFileInfo *i);           /* double click shows it as a folder */
gboolean   xp_archive_is_archive(GFileInfo *i);
void       xp_archive_compress(XpWindow *w, GList *files, GFile *dest, const char *fmt);  /* NULL: last used */
void       xp_archive_compress_dialog(XpWindow *w, GList *files, GFile *dest);
void       xp_archive_extract(XpWindow *w, GList *files, GFile *dest, XpExMode mode);
gboolean   xp_archive_browse(XpTab *t, GFile *archive);
GFile     *xp_archive_view_source(GFile *f, char **inner);   /* archive shown by this folder, or NULL */
char      *xp_archive_map_virtual(const char *path);
char      *xp_archive_display_path(GFile *f);                 /* NULL when not inside an archive */
char      *xp_archive_rar_path(void);
void       xp_archive_get_rar(XpWindow *w, void (*ready)(XpWindow *w, gpointer data), gpointer data, GDestroyNotify free_data);

/* openwith.c */
void       xp_openwith_dialog(XpWindow *w, GList *files);
gboolean   xp_openwith_has_default(GFile *f);

/* quicklook.c */
void       xp_quicklook_toggle(XpWindow *w);
gboolean   xp_quicklook_open(void);
GtkWidget *xp_media_preview_new(GFile *f, const char *content_type, gboolean big);
double     xp_media_preview_volume(GtkWidget *preview);   /* test hook, -1 when no media */
gboolean   xp_quicklook_fullscreen(void);                 /* test hook */
const char*xp_quicklook_title(void);
const char*xp_quicklook_kind(void);
char      *xp_quicklook_media_state(void);

/* rename.c */
void       xp_bulk_rename(XpWindow *w, GList *files);

/* foldersize.c */
gint64     xp_foldersize_peek(const char *path, gboolean ask);
gint64     xp_foldersize_peek_fast(const char *path, gint64 mtime, gboolean ask);
void       xp_foldersize_bind(GtkWidget *label, GFile *dir, gint64 mtime);
void       xp_foldersize_unbind(GtkWidget *label);
void       xp_foldersize_forget(void);

/* dupes.c */
void       xp_dupes_show(XpWindow *w, GFile *dir);

/* imgtools.c */
gboolean   xp_img_is_image(GFileInfo *i);
void       xp_img_run(XpWindow *w, GList *files, const char *op);   /* resize-small, rotate-right, to-png... */
gboolean   xp_wall_can_set(GFile *f);                     /* a local file */
void       xp_wall_menu(GMenu *m, GtkWidget *w);          /* "Set as desktop background", per screen where the desktop allows */
void       xp_wall_set(XpWindow *w, GFile *f, int screen); /* screen: index from the left, -1 all */

/* locksmith.c */
void       xp_locksmith_show(XpWindow *w, GList *files);

/* update.c */
void       xp_update_init(GtkApplication *app);
GtkWidget *xp_update_bar_new(void);
void       xp_update_refresh(void);
void       xp_update_check_now(GtkWidget *status_label);
gboolean   xp_update_bar_shown(void);
void       xp_update_restart(void);               /* after the main loop: exec the new version if Restart now was pressed */
extern int xp_busy_jobs;                          /* copies, deletes and archives running right now */

/* util.c */
char      *xp_format_size(guint64 bytes);
char      *xp_format_bytes_exact(guint64 bytes);
char      *xp_format_time(gint64 unix_s);
const char*xp_type_desc(GFileInfo *info);
const char*xp_info_content_type(GFileInfo *info);
GIcon     *xp_info_icon(GFileInfo *info);
const char*xp_sort_key(GFileInfo *info);
GFile     *xp_info_file(GFileInfo *info);
gboolean   xp_info_is_dir(GFileInfo *info);
gboolean   xp_info_is_hidden(GFileInfo *info);
gboolean   xp_info_is_symlink(GFileInfo *info);
char      *xp_info_display_name(GFileInfo *info);
char      *xp_perm_string(guint32 mode);
char      *xp_loc_title(const char *loc);
char      *xp_resolve_start(void);
gboolean   xp_start_is_fixed(void);
GIcon     *xp_loc_icon(const char *loc);
gboolean   xp_loc_is_special(const char *loc);
GFile     *xp_loc_file(const char *loc);
char      *xp_loc_for_file(GFile *f);
char      *xp_file_display_path(GFile *f);
char      *xp_resolve_input(const char *text, const char *cwd_loc, char **command);
gboolean   xp_open_terminal(const char *dir, GError **err);
gboolean   xp_spawn_in(const char *cmdline, const char *dir, GError **err);
extern char *xp_saved_gtk_theme;  /* GTK_THEME from the environment, given back to children */
void xp_env_override(const char *name, const char *value);   /* set for Xplora only, children get the old value */
char     **xp_child_environ(void);
char      *xp_find_program(const char *name);
void       xp_popover_drop_on_close(GtkWidget *pop);
void       xp_colview_ellipsize_titles(GtkWidget *colview);
GAppLaunchContext *xp_launch_context(GtkWidget *w);
extern char *xp_appdir;            /* set when running from the AppImage */
char      *xp_unique_name(GFile *dir, const char *name);
gboolean   xp_is_text_type(const char *ctype);
const char*xp_user_dir(GUserDirectory d);
char      *xp_owner_name(guint32 uid, gboolean group);
void       xp_toast(XpWindow *w, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
GdkTexture*xp_texture_from_pixbuf(GdkPixbuf *pb);
void       xp_trim_memory(void);
guint32    xp_initial_umask(void);
GVolumeMonitor *xp_volume_monitor(void);

/* settings.c */
void       xp_settings_load(void);
void       xp_settings_save(void);
void       xp_settings_save_soon(void);
void       xp_settings_flush(void);
void       xp_history_visit(const char *loc);
GPtrArray *xp_history_frequent(int max);   /* char* uris */
void       xp_history_clear(void);
gboolean   xp_pin_has(const char *uri);
void       xp_pin_add(const char *uri);
void       xp_pin_remove(const char *uri);

/* theme (main.c) */
void       xp_app_startup(GApplication *app, gpointer portal);
int        xp_portal_run(void);
gboolean   xp_portal_file_activated(XpWindow *w, GFile *file);
void       xp_theme_apply(void);
/* look.c */
const char *xp_look_icon_theme(const char *base);
void       xp_look_register_fonts(void);

/* window.c */
XpWindow  *xp_window_new(GtkApplication *app, const char *const *locs);
XpWindow  *xp_window_build(GtkApplication *app, const char *const *locs);
XpTab     *xp_window_add_tab(XpWindow *w, const char *loc, gboolean focus);
void       xp_window_close_tab(XpWindow *w, XpTab *t);
void       xp_window_tab_changed(XpWindow *w, XpTab *t);   /* loc/title changed */
void       xp_window_update_status(XpWindow *w);
void       xp_window_update_preview(XpWindow *w);
void       xp_window_refresh_sidebar(XpWindow *w);
void       xp_window_all_refresh_views(void);
GList     *xp_windows(void);
void       xp_window_focus_view(XpWindow *w);
gboolean   xp_tab_alive(XpTab *t);
GPtrArray *xp_all_tabs(void);   /* new array, free with g_ptr_array_free(a, TRUE) */
void       xp_window_dual_toggle(XpWindow *w);

/* tab.c */
XpTab     *xp_tab_new(XpWindow *w);
void       xp_tab_free(XpTab *t);
void       xp_tab_go(XpTab *t, const char *loc, gboolean push_history);
void       xp_tab_back(XpTab *t);
void       xp_tab_forward(XpTab *t);
void       xp_tab_up(XpTab *t);
void       xp_tab_reload(XpTab *t);
void       xp_tab_set_mode(XpTab *t, XpViewMode m);
void       xp_tab_set_sort(XpTab *t, XpColumn c, gboolean desc);
GList     *xp_tab_selected_files(XpTab *t);         /* GFile* list, free with g_list_free_full(g_object_unref) */
GList     *xp_tab_selected_infos(XpTab *t);         /* GFileInfo* refs */
GList     *xp_tab_preview_infos(XpTab *t);          /* same, plus files picked on Home (Recent files) */
void       xp_tab_preview_step(XpTab *t, int dir);  /* next/previous item for Quick Look */
void       xp_tab_reset_columns(XpTab *t);
void       xp_tab_header_menu(XpTab *t, double x, double y);   /* column picker, also a test hook */
void       xp_ui_size_set(int k);                 /* View > Size: 0 normal, 1 smaller, 2 smallest */
void       xp_tab_set_details_icon(int px);       /* Details icon size for every open folder */
guint      xp_tab_n_items(XpTab *t);
GFile     *xp_tab_dir(XpTab *t);                    /* current folder or NULL */
void       xp_tab_select_names(XpTab *t, const char *name);
void       xp_tab_select_all(XpTab *t);
void       xp_tab_select_none(XpTab *t);
void       xp_tab_invert_selection(XpTab *t);
void       xp_tab_start_rename(XpTab *t);
void       xp_tab_open_selection(XpTab *t, int where);  /* 0 here, 1 new tab, 2 new window */
void       xp_tab_refilter(XpTab *t);
void       xp_tab_resort(XpTab *t);
void       xp_tab_refresh_items(XpTab *t);
void       xp_tab_set_filter_text(XpTab *t, const char *s);
void       xp_tab_focus(XpTab *t);
void       xp_tab_show_store(XpTab *t, GListStore *store, gboolean search, gboolean trash);
void       xp_tab_context_menu(XpTab *t, GtkWidget *w, double x, double y, gboolean on_item);
void       xp_tab_apply_columns(XpTab *t);
void       xp_tab_zoom(XpTab *t, int dir);
void       xp_tab_update_empty(XpTab *t);
void       xp_tab_select_step(XpTab *t, int dir);
void       xp_tab_tree_sync(XpTab *t);              /* tree on or off for the current view and settings */
gboolean   xp_tab_expand_all(XpTab *t);             /* FALSE when this view can't show a tree */
void       xp_tab_collapse_all(XpTab *t);
void       xp_tab_expand_selection(XpTab *t);       /* open the selected folders and everything inside */
int        xp_tab_tree_state(XpTab *t, int *expanded, int *maxdepth);  /* test hook: rows; expanded rows, deepest level */
void       xp_open_file(XpWindow *w, GFile *f, GFileInfo *info);

/* home.c */
GtkWidget *xp_home_page_new(XpTab *t);
void       xp_home_page_refresh(GtkWidget *page);
GList     *xp_home_selected_infos(GtkWidget *page);  /* picked Recent files, GFileInfo* refs */
void       xp_home_select_step(GtkWidget *page, int dir);
GtkWidget *xp_pc_page_new(XpTab *t);
void       xp_pc_page_refresh(GtkWidget *page);
GPtrArray *xp_drives_list(void);   /* XpDrive* */
typedef struct { char *mount, *dev, *fstype, *label; guint64 total, avail; gboolean removable, system; GMount *gmount; } XpDrive;
void       xp_drive_free(XpDrive *d);

/* mount.c: drives UDisks2 knows, mounted or not */
typedef struct {
  char *obj, *dev, *label, *fstype, *uuid, *partuuid, *mount, *fstab_dir;
  guint64 size;
  gboolean removable, boot, listable;
  GVariant *fstab_item;   /* (sa{sv}) fstab line UDisks reports, or NULL */
} XpVol;
void       xp_udisks_init(void);
gboolean   xp_udisks_ok(void);
const GPtrArray *xp_vols(void);              /* XpVol*, may be NULL */
XpVol     *xp_vol_find(const char *key);     /* by object path, device or mount point */
gboolean   xp_vol_posix(const XpVol *v);
gboolean   xp_vol_user_mount(const XpVol *v);
const char*xp_vol_label_for_dev(const char *dev);
void       xp_mount_dialog(XpWindow *w, const char *key);
void       xp_vol_toggle_boot(XpWindow *w, const char *key);
gboolean   xp_vol_unmount(XpWindow *w, const char *key);
void       xp_vols_dump(GString *s);
void       xp_window_all_drives_changed(void);
GtkWidget *xp_unmounted_icon(gboolean removable, int size);

/* network.c: smb, sftp, ftp, ftps, WebDAV, NFS, AFP through GVFS */
typedef struct { char *name, *loc, *tip; GMount *mount; gboolean saved; } XpNetPlace;
gboolean   xp_net_is_remote(const char *loc);       /* a network scheme (smb, sftp, ftp...) */
char      *xp_net_title(const char *loc);           /* "share on server", host, or the folder name */
gboolean   xp_net_browse_ok(void);                  /* network:/// works (gvfs network backend) */
gboolean   xp_net_mount_tab(XpTab *t);              /* NOT_MOUNTED: mount it, asks password; FALSE if tried */
void       xp_net_cancel_tab(XpTab *t);             /* cancel an in-flight mount on navigation / reload / close */
char      *xp_net_error_text(const GError *e, const char *loc);
GPtrArray *xp_net_places(void);                     /* XpNetPlace*: saved ones and connected servers */
gboolean   xp_net_saved(const char *loc);
void       xp_net_save(const char *loc, gboolean on);
void       xp_net_connect_dialog(XpWindow *w, const char *prefill);
void       xp_net_disconnect(XpWindow *w, const char *loc);
void       xp_net_menu_add(GMenu *m, const char *loc);    /* Disconnect, keep / remove in Network places */
void       xp_net_mount_gone(GMount *m);                  /* tabs inside it go to This PC */
void       xp_net_dump(GString *s);

/* fileops.c */
void       xp_ops_copy(XpWindow *w, GList *files, GFile *dest, gboolean move);
void       xp_ops_trash(XpWindow *w, GList *files);
void       xp_ops_delete(XpWindow *w, GList *files, gboolean ask);
void       xp_ops_link(XpWindow *w, GList *files, GFile *dest);
void       xp_ops_rename(XpWindow *w, GFile *f, const char *newname);
void       xp_ops_new_folder(XpTab *t);
void       xp_ops_new_file(XpTab *t, const char *name, const char *content);
void       xp_ops_new_file_bytes(XpTab *t, const char *name, const char *content, gsize len);
void       xp_ops_undo(XpWindow *w);
void       xp_ops_redo(XpWindow *w);
gboolean   xp_ops_can_undo(void);
void       xp_ops_restore(XpWindow *w, GList *trash_infos);
void       xp_ops_empty_trash(XpWindow *w);
GListStore*xp_trash_list(void);
void       xp_ops_created(XpWindow *w, GPtrArray *files);            /* new items: select them, Ctrl+Z trashes them */
void       xp_ops_rename_many(XpWindow *w, GPtrArray *files, GPtrArray *new_names);
void       xp_clip_set(XpWindow *w, GList *files, gboolean cut);
void       xp_clip_paste(XpWindow *w, GFile *dest);
gboolean   xp_clip_is_cut(const char *uri);
void       xp_drop_files(XpWindow *w, GSList *files, GFile *dest, GdkDragAction act);

/* search.c */
void       xp_search_start(XpTab *t, const char *root_uri, const char *query);
void       xp_search_stop(XpTab *t);
void       xp_search_free(XpSearch *s);
GtkWidget *xp_search_options_popover(XpWindow *w);
const char*xp_search_status(XpSearch *s, gboolean *running);

/* metadata.c */
const char*xp_meta_exiftool(void);
const char*xp_meta_ffmpeg(void);
void       xp_meta_column_bind(GtkWidget *label, GFileInfo *info, const char *tag);
void       xp_meta_column_unbind(GtkWidget *label);
void       xp_meta_column_forget_all(void);
void       xp_meta_forget(const char *path);
void       xp_meta_idle_shutdown(void);
GtkWidget *xp_meta_editor_new(XpWindow *w, GFile *f);
void       xp_meta_edit_dialog(XpWindow *w, GFile *f);
void       xp_meta_remove_dialog(XpWindow *w, GList *files);
gboolean   xp_meta_test(const char *spec);
const char*xp_meta_test_state(void);
char      *xp_note_get(const char *path);
gboolean   xp_note_set(const char *path, const char *text, char **err);

/* columns.c */
gboolean   xp_cols_syncing(void);
void       xp_cols_sync_tab(XpTab *t, GCallback width_cb);
void       xp_cols_note_width(const char *id, int px);
void       xp_cols_note_order(XpTab *t);
void       xp_cols_reset(gboolean full);
void       xp_cols_add_blank(XpWindow *w, const char *title, int width);
void       xp_cols_toggle_extra(const char *id);
void       xp_cols_menu_append(GMenu *sec);
void       xp_cols_dump(XpTab *t, GString *s);
void       xp_cols_manage_dialog(XpWindow *w);
void       xp_cols_flush(void);
void       xp_cols_refresh_notes(void);
/* TRUE when a metadata column shows this ExifTool tag */
gboolean   xp_cols_wants(const char *group, const char *tag, gboolean (*match)(const char *group, const char *tag, const char *spec));
gboolean   xp_cols_test(const char *spec);

/* props.c */
void       xp_properties_show(XpWindow *w, GList *files);
char      *xp_props_test_text(void);   /* tests: compression|size on disk|button shown */
char      *xp_props_test_free(void);
void       xp_props_test_ask(void);    /* tests: press "Show the real size on disk" */

/* diskusage.c */
GtkWidget *xp_du_page_new(XpTab *t);
void       xp_du_scan(XpTab *t, GFile *root);
void       xp_du_free(XpDu *d);
void       xp_du_left(XpTab *t);   /* the tab went elsewhere: drop the result after a while */
void       xp_du_test(XpTab *t, const char *cmd);   /* tests: "view N", "style N", "real 0|1", "zoom NAME", "dump" */

/* prefs.c */
void       xp_prefs_show(XpWindow *w);
void       xp_shortcuts_show(XpWindow *w);

/* thumbs.c */
void       xp_thumb_request(GtkWidget *image, GFileInfo *info, int size);
void       xp_thumb_cancel(GtkWidget *image);       /* row scrolled away: drop its pending thumbnail */
void       xp_thumb_forget(const char *uri);
void       xp_thumbs_trim(void);
void       xp_thumb_load_preview(GFile *f, int size, GCancellable *c, GAsyncReadyCallback cb, gpointer data);
GdkTexture*xp_thumb_load_preview_finish(GAsyncResult *res, GError **err);
