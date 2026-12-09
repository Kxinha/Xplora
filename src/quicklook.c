/* Quick Look: Space shows the selected file in a big window (pictures, video,
 * music, PDF pages, text), arrows walk through the folder, Space or Esc close.
 * The same media and PDF widgets feed the preview pane. */
#include "xplora.h"
#include <string.h>
#include <glib/gstdio.h>
#include <dlfcn.h>

/* ------------------------------------------------------------ PDF pages through pdftocairo */
typedef struct {
  GFile *file;
  char *tmpdir;
  int page, pages, res;
  GtkWidget *pic, *label, *prev, *next;
  GCancellable *cancel;
  GSubprocess *run;      /* the page being drawn */
} Pdf;

static void pdf_free(Pdf *p) {
  g_cancellable_cancel(p->cancel);
  g_object_unref(p->cancel);
  if (p->run) { g_subprocess_force_exit(p->run); g_object_unref(p->run); }
  if (p->tmpdir) {
    GDir *d = g_dir_open(p->tmpdir, 0, NULL);
    const char *n;
    while (d && (n = g_dir_read_name(d))) { char *f = g_build_filename(p->tmpdir, n, NULL); g_unlink(f); g_free(f); }
    if (d) g_dir_close(d);
    g_rmdir(p->tmpdir);
  }
  g_free(p->tmpdir);
  g_object_unref(p->file);
  g_free(p);
}

typedef struct { char *png; GtkWidget *pic; GCancellable *c; guint seq; } PdfJob;

static void pdf_rendered(GObject *o, GAsyncResult *r, gpointer d) {
  PdfJob *j = d;
  gboolean ok = g_subprocess_wait_check_finish(G_SUBPROCESS(o), r, NULL);
  /* only the newest render shows (Page Down pressed fast, or the page count re-rendering page 1) */
  gboolean newest = j->seq == GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(j->pic), "xp-pdf-seq"));
  if (ok && newest && !g_cancellable_is_cancelled(j->c)) {
    GdkTexture *t = gdk_texture_new_from_filename(j->png, NULL);
    if (t) { gtk_picture_set_paintable(GTK_PICTURE(j->pic), GDK_PAINTABLE(t)); g_object_unref(t); }
  }
  g_unlink(j->png);
  g_object_unref(j->pic); g_object_unref(j->c);
  g_free(j->png);
  g_free(j);
}

static void pdf_nav(Pdf *p) {
  if (!p->label) return;
  char *t = p->pages > 0 ? g_strdup_printf("Page %d of %d", p->page, p->pages) : g_strdup_printf("Page %d", p->page);
  gtk_label_set_text(GTK_LABEL(p->label), t);
  g_free(t);
  gtk_widget_set_sensitive(p->prev, p->page > 1);
  gtk_widget_set_sensitive(p->next, p->pages <= 0 || p->page < p->pages);
}

static void pdf_show(Pdf *p) {
  char *path = g_file_get_path(p->file);
  if (!path) return;
  /* one file per render: the page count arriving re-renders page 1, and two jobs
   * sharing a name deleted each other's picture */
  static guint seq;
  char *prefix = g_strdup_printf("%s/p%d-%u", p->tmpdir, p->page, ++seq);
  char *fp = g_strdup_printf("%d", p->page), *rs = g_strdup_printf("%d", p->res);
  char *exe = xp_find_program("pdftocairo");
  const char *argv[] = {exe, "-png", "-singlefile", "-r", rs, "-f", fp, "-l", fp, path, prefix, NULL};
  GSubprocess *sp = exe ? g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL) : NULL;
  g_free(exe);
  if (sp) {
    PdfJob *j = g_new0(PdfJob, 1);
    j->c = g_object_ref(p->cancel); j->png = g_strdup_printf("%s.png", prefix); j->pic = g_object_ref(p->pic);
    j->seq = seq;
    g_object_set_data(G_OBJECT(p->pic), "xp-pdf-seq", GUINT_TO_POINTER(seq));
    g_subprocess_wait_check_async(sp, p->cancel, pdf_rendered, j);
    if (p->run) { g_subprocess_force_exit(p->run); g_object_unref(p->run); }   /* only the newest page matters */
    p->run = sp;
  }
  pdf_nav(p);
  g_free(path); g_free(prefix); g_free(fp); g_free(rs);
}

static void pdf_prev(GtkWidget *b, Pdf *p) { if (p->page > 1) { p->page--; pdf_show(p); } }
static void pdf_next(GtkWidget *b, Pdf *p) { if (p->pages <= 0 || p->page < p->pages) { p->page++; pdf_show(p); } }

typedef struct { Pdf *p; GCancellable *c; } PdfInfo;

static void pdfinfo_done(GObject *o, GAsyncResult *r, gpointer d) {
  PdfInfo *pi = d;
  char *out = NULL;
  gboolean ok = g_subprocess_communicate_utf8_finish(G_SUBPROCESS(o), r, &out, NULL, NULL);
  if (ok && out && !g_cancellable_is_cancelled(pi->c)) {
    char *l = strstr(out, "\nPages:");
    if (!l && g_str_has_prefix(out, "Pages:")) l = out - 1;
    if (l) { pi->p->pages = atoi(l + 7); pdf_nav(pi->p); }
  }
  g_free(out);
  g_object_unref(pi->c);
  g_free(pi);
}

static gboolean have(const char *prog) {
  char *p = xp_find_program(prog);
  gboolean r = p != NULL;
  g_free(p);
  return r;
}

static GtkWidget *pdf_widget(GFile *f, gboolean big) {
  if (!have("pdftocairo") || !g_file_is_native(f)) return NULL;
  Pdf *p = g_new0(Pdf, 1);
  p->file = g_object_ref(f);
  p->page = 1; p->res = big ? 110 : 50;
  p->cancel = g_cancellable_new();
  p->tmpdir = g_dir_make_tmp("xplora-pdf-XXXXXX", NULL);
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  p->pic = gtk_picture_new();
  gtk_picture_set_content_fit(GTK_PICTURE(p->pic), GTK_CONTENT_FIT_CONTAIN);
  gtk_picture_set_can_shrink(GTK_PICTURE(p->pic), TRUE);
  gtk_widget_set_vexpand(p->pic, TRUE);
  gtk_widget_add_css_class(p->pic, "xp-ql-page");
  gtk_box_append(GTK_BOX(box), p->pic);
  if (big) {
    GtkWidget *nav = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(nav, GTK_ALIGN_CENTER);
    p->prev = gtk_button_new_from_icon_name("go-previous-symbolic");
    p->next = gtk_button_new_from_icon_name("go-next-symbolic");
    gtk_widget_set_tooltip_text(p->prev, "Previous page (Page Up)");
    gtk_widget_set_tooltip_text(p->next, "Next page (Page Down)");
    p->label = gtk_label_new("");
    g_signal_connect(p->prev, "clicked", G_CALLBACK(pdf_prev), p);
    g_signal_connect(p->next, "clicked", G_CALLBACK(pdf_next), p);
    gtk_box_append(GTK_BOX(nav), p->prev);
    gtk_box_append(GTK_BOX(nav), p->label);
    gtk_box_append(GTK_BOX(nav), p->next);
    gtk_box_append(GTK_BOX(box), nav);
    char *path = g_file_get_path(f);
    char *exe = xp_find_program("pdfinfo");
    const char *argv[] = {exe, path, NULL};
    GSubprocess *sp = exe ? g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL) : NULL;
    g_free(exe);
    if (sp) {
      PdfInfo *pi = g_new0(PdfInfo, 1);
      pi->p = p; pi->c = g_object_ref(p->cancel);
      g_subprocess_communicate_utf8_async(sp, NULL, p->cancel, pdfinfo_done, pi);
      g_object_unref(sp);
    }
    g_free(path);
  }
  g_object_set_data_full(G_OBJECT(box), "xp-pdf", p, (GDestroyNotify)pdf_free);
  pdf_show(p);
  return box;
}

static Pdf *pdf_of(GtkWidget *w) { return w ? g_object_get_data(G_OBJECT(w), "xp-pdf") : NULL; }

/* ------------------------------------------------------------ media and PDF for both places */
static gboolean is_av(const char *ct) {
  return ct && (g_content_type_is_mime_type(ct, "video/*") || g_content_type_is_mime_type(ct, "audio/*"));
}

static gboolean is_pdf(const char *ct) { return ct && g_content_type_is_a(ct, "application/pdf"); }

/* GStreamer 1.28.0 to 1.28.8 abort the whole program on some MP3 files
 * ("decodebin3: mq_slot_handle_stream_start: assertion failed: (collection)",
 * fixed in 1.28.9). With those, MP3s show their details instead of playing. */
static gboolean gst_mp3_aborts(void) {
  static int r = -1;
  if (r < 0) {
    r = 0;
    void *h = dlopen("libgstreamer-1.0.so.0", RTLD_LAZY | RTLD_LOCAL);   /* GTK loads it for media anyway */
    void (*ver)(guint *, guint *, guint *, guint *) = NULL;
    if (h) *(void **)&ver = dlsym(h, "gst_version");
    if (ver) {
      guint a = 0, b = 0, c = 0, d = 0;
      ver(&a, &b, &c, &d);
      r = a == 1 && b == 28 && c < 9;
    }
  }
  return r;
}
static gboolean skipped_mp3;   /* test hook: the last media preview was left out for that */

/* Volume in percent under every video and song: click, type 2 or 70, Enter.
 * The last volume picked is kept for the next file (a loud file stays quiet). */
static guint vol_save_src;
static gboolean vol_save(gpointer d) { vol_save_src = 0; xp_settings_save(); return G_SOURCE_REMOVE; }

static void vol_spin_changed(GtkSpinButton *sp, GtkWidget *video) {
  GtkMediaStream *ms = gtk_video_get_media_stream(GTK_VIDEO(video));
  int pct = gtk_spin_button_get_value_as_int(sp);
  if (ms) {
    if (ABS(gtk_media_stream_get_volume(ms) * 100 - pct) > 0.4) gtk_media_stream_set_volume(ms, pct / 100.0);
    if (pct > 0 && gtk_media_stream_get_muted(ms)) gtk_media_stream_set_muted(ms, FALSE);
  }
  if (xp_set->media_volume != pct) {
    xp_set->media_volume = pct;
    if (vol_save_src) g_source_remove(vol_save_src);
    vol_save_src = g_timeout_add(600, vol_save, NULL);
  }
}

/* GTK's own volume slider moved: show the same number */
static void vol_stream_changed(GtkMediaStream *ms, GParamSpec *ps, GtkSpinButton *sp) {
  int pct = (int)(gtk_media_stream_get_volume(ms) * 100 + .5);
  if (gtk_spin_button_get_value_as_int(sp) != pct) gtk_spin_button_set_value(sp, pct);
}

static GtkWidget *volume_row(GtkWidget *video, GtkMediaStream *ms) {
  GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_add_css_class(h, "xp-volume");
  gtk_widget_set_halign(h, GTK_ALIGN_END);
  GtkWidget *l = gtk_label_new("Volume");
  gtk_widget_add_css_class(l, "dim-label");
  GtkWidget *sp = gtk_spin_button_new_with_range(0, 100, 1);
  gtk_spin_button_set_numeric(GTK_SPIN_BUTTON(sp), TRUE);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(sp), xp_set->media_volume);
  gtk_editable_set_width_chars(GTK_EDITABLE(sp), 3);
  gtk_widget_set_tooltip_text(sp, "Volume in percent. Click, type a number like 2 or 70 and press Enter. Kept for the next file.");
  GtkWidget *pc = gtk_label_new("%");
  gtk_widget_add_css_class(pc, "dim-label");
  gtk_box_append(GTK_BOX(h), l);
  gtk_box_append(GTK_BOX(h), sp);
  gtk_box_append(GTK_BOX(h), pc);
  g_signal_connect(sp, "value-changed", G_CALLBACK(vol_spin_changed), video);
  g_signal_connect_object(ms, "notify::volume", G_CALLBACK(vol_stream_changed), sp, 0);
  return h;
}

double xp_media_preview_volume(GtkWidget *root) {
  GPtrArray *st = g_ptr_array_new();
  double r = -1;
  if (root) g_ptr_array_add(st, root);
  while (st->len && r < 0) {
    GtkWidget *x = g_ptr_array_steal_index(st, st->len - 1);
    if (GTK_IS_VIDEO(x) && gtk_video_get_media_stream(GTK_VIDEO(x))) r = gtk_media_stream_get_volume(gtk_video_get_media_stream(GTK_VIDEO(x)));
    for (GtkWidget *c = gtk_widget_get_first_child(x); c; c = gtk_widget_get_next_sibling(c)) g_ptr_array_add(st, c);
  }
  g_ptr_array_free(st, TRUE);
  return r;
}

/* GstPlay (GTK's media backend) keeps posting messages from its own thread
 * while it plays; freeing the stream at that moment crashed now and then when
 * Quick Look moved on from a playing song. Stop it first and let the player
 * settle before the last unref. */
static gboolean ms_unref_later(gpointer ms) { g_object_unref(ms); return G_SOURCE_REMOVE; }
static void ms_release(gpointer ms) {
  gtk_media_stream_pause(ms);
  g_timeout_add_seconds_full(G_PRIORITY_LOW, 2, ms_unref_later, ms, NULL);
}

/* video, music or PDF, NULL for anything else. big = Quick Look (plays at once) */
GtkWidget *xp_media_preview_new(GFile *f, const char *ct, gboolean big) {
  skipped_mp3 = FALSE;
  if (is_pdf(ct)) return pdf_widget(f, big);
  if (!is_av(ct)) return NULL;
  if (g_content_type_is_a(ct, "audio/mpeg") && gst_mp3_aborts()) { skipped_mp3 = TRUE; return NULL; }
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  if (g_content_type_is_mime_type(ct, "audio/*")) {
    GIcon *ic = g_content_type_get_icon(ct);
    GtkWidget *img = gtk_image_new_from_gicon(ic);
    g_object_unref(ic);
    gtk_image_set_pixel_size(GTK_IMAGE(img), big ? 160 : 96);
    gtk_widget_set_vexpand(img, big);
    gtk_box_append(GTK_BOX(box), img);
  }
  GtkMediaStream *ms = gtk_media_file_new_for_file(f);
  gtk_media_stream_set_volume(ms, xp_set->media_volume / 100.0);
  GtkWidget *v = gtk_video_new_for_media_stream(ms);
  g_object_set_data_full(G_OBJECT(v), "xp-ms", g_object_ref(ms), ms_release);
  gtk_video_set_autoplay(GTK_VIDEO(v), big);
  gtk_widget_set_vexpand(v, !g_content_type_is_mime_type(ct, "audio/*"));
  if (!big) gtk_widget_set_size_request(v, -1, g_content_type_is_mime_type(ct, "audio/*") ? 48 : 220);
  gtk_box_append(GTK_BOX(box), v);
  gtk_box_append(GTK_BOX(box), volume_row(v, ms));
  g_object_unref(ms);
  return box;
}

/* ------------------------------------------------------------ the Quick Look window */
typedef struct {
  XpWindow *w;
  XpTab *t;
  GtkWidget *win, *title, *body, *openbtn, *fsbtn;
  GFile *file;
  GCancellable *cancel;
} QL;

static QL *ql;

static GtkWidget *info_block(GFileInfo *i, GFile *f);

static void ql_image_done(GObject *src, GAsyncResult *res, gpointer pic) {
  GdkTexture *t = xp_thumb_load_preview_finish(res, NULL);
  if (t) { gtk_picture_set_paintable(GTK_PICTURE(pic), GDK_PAINTABLE(t)); g_object_unref(t); }
  else if (ql && gtk_widget_get_parent(pic) == ql->body) {
    /* can't be decoded: show what is known about the file instead of nothing */
    GList *sel = xp_tab_alive(ql->t) ? xp_tab_preview_infos(ql->t) : NULL;
    GFile *f = sel ? xp_info_file(sel->data) : NULL;
    if (f && ql->file && g_file_equal(f, ql->file)) {
      gtk_box_remove(GTK_BOX(ql->body), pic);
      gtk_box_append(GTK_BOX(ql->body), info_block(sel->data, f));
    }
    g_list_free_full(sel, g_object_unref);
  }
  g_object_unref(pic);
}

static GtkWidget *info_block(GFileInfo *i, GFile *f) {
  GtkWidget *b = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
  gtk_widget_set_vexpand(b, TRUE);
  GIcon *ic = xp_info_icon(i);
  GtkWidget *img = gtk_image_new_from_gicon(ic);
  g_object_unref(ic);
  gtk_image_set_pixel_size(GTK_IMAGE(img), 160);
  gtk_box_append(GTK_BOX(b), img);
  GtkWidget *n = gtk_label_new(g_file_info_get_display_name(i));
  gtk_widget_add_css_class(n, "xp-prev-title");
  gtk_label_set_wrap(GTK_LABEL(n), TRUE);
  gtk_box_append(GTK_BOX(b), n);
  GString *s = g_string_new(xp_type_desc(i));
  if (xp_info_is_dir(i)) {
    GFileEnumerator *en = g_file_enumerate_children(f, "standard::name", 0, NULL, NULL);
    guint c = 0;
    GFileInfo *x;
    while (en && c < 100000 && (x = g_file_enumerator_next_file(en, NULL, NULL))) { c++; g_object_unref(x); }
    if (en) g_object_unref(en);
    g_string_append_printf(s, "\n%u item%s", c, c == 1 ? "" : "s");
  } else {
    char *sz = xp_format_bytes_exact(g_file_info_get_size(i));
    g_string_append_printf(s, "\n%s", sz);
    g_free(sz);
  }
  char *mt = xp_format_time(g_file_info_get_attribute_uint64(i, "time::modified"));
  g_string_append_printf(s, "\nModified %s", mt);
  g_free(mt);
  GtkWidget *d = gtk_label_new(s->str);
  gtk_label_set_justify(GTK_LABEL(d), GTK_JUSTIFY_CENTER);
  gtk_widget_add_css_class(d, "dim-label");
  gtk_box_append(GTK_BOX(b), d);
  g_string_free(s, TRUE);
  return b;
}

static GtkWidget *text_view(GFile *f) {
  GFileInputStream *in = g_file_read(f, NULL, NULL);
  if (!in) return NULL;
  gsize cap = 1 << 20, len = 0;
  char *data = g_malloc(cap + 1);
  gssize r;
  while (len < cap && (r = g_input_stream_read(G_INPUT_STREAM(in), data + len, cap - len, NULL, NULL)) > 0) len += r;
  data[len] = 0;
  g_object_unref(in);
  const char *end;
  g_utf8_validate(data, len, &end);
  GtkWidget *tv = gtk_text_view_new();
  gtk_text_view_set_editable(GTK_TEXT_VIEW(tv), FALSE);
  gtk_text_view_set_monospace(GTK_TEXT_VIEW(tv), TRUE);
  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(tv), GTK_WRAP_WORD_CHAR);
  gtk_text_view_set_left_margin(GTK_TEXT_VIEW(tv), 12);
  gtk_text_view_set_top_margin(GTK_TEXT_VIEW(tv), 8);
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv)), data, end - data);
  g_free(data);
  GtkWidget *sw = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), tv);
  gtk_widget_set_vexpand(sw, TRUE);
  return sw;
}

static void ql_open(GtkWidget *b, QL *q) {
  if (!q->file || !g_list_find(xp_windows(), q->w)) return;
  GFile *f = g_object_ref(q->file);
  XpWindow *w = q->w;   /* closing frees q */
  gtk_window_close(GTK_WINDOW(q->win));
  xp_open_file(w, f, NULL);
  g_object_unref(f);
}

static void ql_load(QL *q) {
  if (q->cancel) { g_cancellable_cancel(q->cancel); g_clear_object(&q->cancel); }
  q->cancel = g_cancellable_new();
  GtkWidget *c;
  while ((c = gtk_widget_get_first_child(q->body))) gtk_box_remove(GTK_BOX(q->body), c);
  g_clear_object(&q->file);
  GList *sel = xp_tab_preview_infos(q->t);
  GFileInfo *i = sel ? sel->data : NULL;
  GFile *f = i ? xp_info_file(i) : NULL;
  if (!i || !f) {
    gtk_label_set_text(GTK_LABEL(q->title), "Nothing selected");
    gtk_window_set_title(GTK_WINDOW(q->win), "Quick Look");
    g_list_free_full(sel, g_object_unref);
    return;
  }
  q->file = g_object_ref(f);
  const char *name = g_file_info_get_display_name(i);
  gtk_label_set_text(GTK_LABEL(q->title), name);
  gtk_window_set_title(GTK_WINDOW(q->win), name);
  const char *ct = xp_info_content_type(i);
  GtkWidget *w = NULL;
  if (!xp_info_is_dir(i)) {
    if (ct && g_content_type_is_mime_type(ct, "image/*") && g_file_info_get_size(i) < (guint64)300 << 20) {
      w = gtk_picture_new();
      gtk_picture_set_content_fit(GTK_PICTURE(w), GTK_CONTENT_FIT_SCALE_DOWN);
      gtk_picture_set_can_shrink(GTK_PICTURE(w), TRUE);
      gtk_widget_set_vexpand(w, TRUE);
      xp_thumb_load_preview(f, 2048, q->cancel, ql_image_done, g_object_ref(w));
    } else if ((w = xp_media_preview_new(f, ct, TRUE))) {
    } else if (xp_is_text_type(ct) && g_file_info_get_size(i) > 0) w = text_view(f);
  }
  if (!w) w = info_block(i, f);
  gtk_box_append(GTK_BOX(q->body), w);
  /* "Open with Foo" like the Windows Quick Look tools */
  GAppInfo *app = ct && !xp_info_is_dir(i) ? g_app_info_get_default_for_type(ct, FALSE) : NULL;
  char *bl = app ? g_strdup_printf("Open with %s", g_app_info_get_display_name(app)) : g_strdup("Open");
  gtk_button_set_label(GTK_BUTTON(q->openbtn), bl);
  g_free(bl);
  if (app) g_object_unref(app);
  g_list_free_full(sel, g_object_unref);
}

static void ql_destroy(GtkWidget *w, QL *q) {
  if (q->cancel) { g_cancellable_cancel(q->cancel); g_object_unref(q->cancel); }
  g_clear_object(&q->file);
  if (ql == q) ql = NULL;
  g_free(q);
}

/* close and give the keyboard back to the file list, so Space opens it again */
static void ql_close(QL *q) {
  XpWindow *w = q->w;
  XpTab *t = q->t;
  gtk_window_close(GTK_WINDOW(q->win));
  if (!g_list_find(xp_windows(), w)) return;
  gtk_window_present(GTK_WINDOW(w->win));
  if (xp_tab_alive(t)) xp_tab_focus(t);
}

/* full screen: F11, the button at the top or a double click on the picture or video */
static void ql_fullscreen(GtkWidget *b, QL *q) {
  if (gtk_window_is_fullscreen(GTK_WINDOW(q->win))) gtk_window_unfullscreen(GTK_WINDOW(q->win));
  else gtk_window_fullscreen(GTK_WINDOW(q->win));
}

static void ql_fs_changed(GtkWindow *win, GParamSpec *ps, QL *q) {
  gboolean fs = gtk_window_is_fullscreen(win);
  gtk_button_set_icon_name(GTK_BUTTON(q->fsbtn), fs ? "xp-fullscreen-exit-symbolic" : "xp-fullscreen-symbolic");
  gtk_widget_set_tooltip_text(q->fsbtn, fs ? "Leave full screen (F11 or Esc)" : "Full screen (F11)");
}

static void ql_body_click(GtkGestureClick *g, int n, double x, double y, QL *q) {
  if (n != 2) return;
  const char *k = xp_quicklook_kind();
  if (!strcmp(k, "image") || !strcmp(k, "media")) ql_fullscreen(NULL, q);
}

static gboolean ql_key(GtkEventControllerKey *k, guint kv, guint code, GdkModifierType m, QL *q) {
  if (m & (GDK_CONTROL_MASK | GDK_ALT_MASK)) return FALSE;
  /* typing a volume: the digits, arrows and Enter belong to the box */
  GtkWidget *foc = gtk_root_get_focus(GTK_ROOT(q->win));
  if (foc && gtk_widget_get_ancestor(foc, GTK_TYPE_SPIN_BUTTON) && kv != GDK_KEY_Escape && kv != GDK_KEY_F11) return FALSE;
  switch (kv) {
  case GDK_KEY_F11:
    ql_fullscreen(NULL, q); return TRUE;
  case GDK_KEY_Escape:
    if (gtk_window_is_fullscreen(GTK_WINDOW(q->win))) { gtk_window_unfullscreen(GTK_WINDOW(q->win)); return TRUE; }
    ql_close(q); return TRUE;
  case GDK_KEY_space:
    ql_close(q); return TRUE;
  case GDK_KEY_Left: case GDK_KEY_Up: case GDK_KEY_Right: case GDK_KEY_Down:
    if (!xp_tab_alive(q->t)) return TRUE;
    xp_tab_preview_step(q->t, kv == GDK_KEY_Left || kv == GDK_KEY_Up ? -1 : 1);
    ql_load(q);
    return TRUE;
  case GDK_KEY_Page_Up: case GDK_KEY_Page_Down: {
    GtkWidget *b = gtk_widget_get_first_child(q->body);
    Pdf *p = pdf_of(b);
    if (!p) return FALSE;   /* a text preview scrolls by itself */
    { if (kv == GDK_KEY_Page_Up) pdf_prev(NULL, p); else pdf_next(NULL, p); }
    return TRUE;
  }
  case GDK_KEY_Return: case GDK_KEY_KP_Enter:
    ql_open(NULL, q); return TRUE;
  }
  return FALSE;
}

gboolean xp_quicklook_open(void) { return ql != NULL; }

void xp_quicklook_toggle(XpWindow *w) {
  if (ql) { ql_close(ql); return; }
  if (!w->cur) return;
  GList *sel = xp_tab_preview_infos(w->cur);
  if (!sel) return;
  g_list_free_full(sel, g_object_unref);
  QL *q = ql = g_new0(QL, 1);
  q->w = w; q->t = w->cur;
  q->win = gtk_window_new();
  gtk_widget_add_css_class(q->win, "xp-dialog");
  gtk_widget_add_css_class(q->win, "xp-quicklook");
  gtk_window_set_transient_for(GTK_WINDOW(q->win), GTK_WINDOW(w->win));
  gtk_window_set_default_size(GTK_WINDOW(q->win), 980, 700);
  GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_add_css_class(top, "xp-ql-top");
  q->title = gtk_label_new("");
  gtk_label_set_ellipsize(GTK_LABEL(q->title), PANGO_ELLIPSIZE_MIDDLE);
  gtk_label_set_xalign(GTK_LABEL(q->title), 0);
  gtk_widget_set_hexpand(q->title, TRUE);
  gtk_widget_add_css_class(q->title, "xp-big");
  q->openbtn = gtk_button_new_with_label("Open");
  g_signal_connect(q->openbtn, "clicked", G_CALLBACK(ql_open), q);
  q->fsbtn = gtk_button_new_from_icon_name("xp-fullscreen-symbolic");
  gtk_widget_set_tooltip_text(q->fsbtn, "Full screen (F11)");
  g_signal_connect(q->fsbtn, "clicked", G_CALLBACK(ql_fullscreen), q);
  g_signal_connect(q->win, "notify::fullscreened", G_CALLBACK(ql_fs_changed), q);
  gtk_box_append(GTK_BOX(top), q->title);
  gtk_box_append(GTK_BOX(top), q->fsbtn);
  gtk_box_append(GTK_BOX(top), q->openbtn);
  q->body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_vexpand(q->body, TRUE);
  gtk_widget_add_css_class(q->body, "xp-ql-body");
  GtkGesture *dc = gtk_gesture_click_new();
  g_signal_connect(dc, "pressed", G_CALLBACK(ql_body_click), q);
  gtk_widget_add_controller(q->body, GTK_EVENT_CONTROLLER(dc));
  gtk_box_append(GTK_BOX(v), top);
  gtk_box_append(GTK_BOX(v), q->body);
  gtk_window_set_child(GTK_WINDOW(q->win), v);
  GtkEventController *kc = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(kc, GTK_PHASE_CAPTURE);
  g_signal_connect(kc, "key-pressed", G_CALLBACK(ql_key), q);
  gtk_widget_add_controller(q->win, kc);
  g_signal_connect(q->win, "destroy", G_CALLBACK(ql_destroy), q);
  ql_load(q);
  gtk_window_present(GTK_WINDOW(q->win));
}

/* test hook */
gboolean xp_quicklook_fullscreen(void) { return ql && gtk_window_is_fullscreen(GTK_WINDOW(ql->win)); }
const char *xp_quicklook_title(void) { return ql ? gtk_label_get_text(GTK_LABEL(ql->title)) : "-"; }
const char *xp_quicklook_kind(void) {
  if (!ql) return "-";
  GtkWidget *c = gtk_widget_get_first_child(ql->body);
  if (!c) return "none";
  if (GTK_IS_PICTURE(c)) return "image";
  if (pdf_of(c)) return "pdf";
  if (GTK_IS_SCROLLED_WINDOW(c)) return "text";
  for (GtkWidget *x = gtk_widget_get_first_child(c); x; x = gtk_widget_get_next_sibling(x)) if (GTK_IS_VIDEO(x)) return "media";
  return "info";
}

/* test hook: is the video or song really playing? "-" when Quick Look shows
 * no media, else backend:state (state = error, wait, or v<has video>a<has audio>t<ms played>) */
char *xp_quicklook_media_state(void) {
  if (!ql) return g_strdup("-");
  GtkWidget *c = gtk_widget_get_first_child(ql->body);
  Pdf *pdf = pdf_of(c);
  if (pdf) return g_strdup(gtk_picture_get_paintable(GTK_PICTURE(pdf->pic)) ? "pdf:page" : "pdf:wait");
  GtkWidget *v = NULL;
  for (GtkWidget *x = c ? gtk_widget_get_first_child(c) : NULL; x; x = gtk_widget_get_next_sibling(x))
    if (GTK_IS_VIDEO(x)) v = x;
  GtkMediaStream *ms = v ? gtk_video_get_media_stream(GTK_VIDEO(v)) : NULL;
  if (!ms) return g_strdup(skipped_mp3 ? "gst-1.28-mp3-bug" : "-");
  const char *be = G_OBJECT_TYPE_NAME(ms);
  const GError *e = gtk_media_stream_get_error(ms);
  if (e) return g_strdup_printf("%s:error", be);
  if (!gtk_media_stream_is_prepared(ms)) return g_strdup_printf("%s:wait", be);
  return g_strdup_printf("%s:v%da%dt%" G_GINT64_FORMAT, be, gtk_media_stream_has_video(ms), gtk_media_stream_has_audio(ms),
                         gtk_media_stream_get_timestamp(ms) / 1000);
}
