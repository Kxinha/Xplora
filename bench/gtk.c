#include <gtk/gtk.h>
static void setup(GtkSignalListItemFactory *f, GtkListItem *li, gpointer u){
  GtkWidget *b=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6);
  gtk_box_append(GTK_BOX(b),gtk_image_new()); gtk_box_append(GTK_BOX(b),gtk_label_new(""));
  gtk_list_item_set_child(li,b);}
static void bind(GtkSignalListItemFactory *f, GtkListItem *li, gpointer u){
  GFileInfo *fi=gtk_list_item_get_item(li); GtkWidget *b=gtk_list_item_get_child(li);
  gtk_image_set_from_gicon(GTK_IMAGE(gtk_widget_get_first_child(b)),g_file_info_get_icon(fi));
  gtk_label_set_text(GTK_LABEL(gtk_widget_get_last_child(b)),g_file_info_get_display_name(fi));}
static void act(GtkApplication *a, gpointer u){
  GtkWidget *w=gtk_application_window_new(a); gtk_window_set_default_size(GTK_WINDOW(w),900,600);
  GtkDirectoryList *dl=gtk_directory_list_new("standard::*",g_file_new_for_path("/usr/bin"));
  GtkListItemFactory *f=gtk_signal_list_item_factory_new();
  g_signal_connect(f,"setup",G_CALLBACK(setup),0); g_signal_connect(f,"bind",G_CALLBACK(bind),0);
  GtkWidget *lv=gtk_list_view_new(GTK_SELECTION_MODEL(gtk_multi_selection_new(G_LIST_MODEL(dl))),f);
  GtkWidget *sw=gtk_scrolled_window_new(); gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw),lv);
  gtk_window_set_child(GTK_WINDOW(w),sw); gtk_window_present(GTK_WINDOW(w));}
int main(int c,char**v){GtkApplication*a=gtk_application_new("x.b.gtk",0);g_signal_connect(a,"activate",G_CALLBACK(act),0);return g_application_run(G_APPLICATION(a),c,v);}
