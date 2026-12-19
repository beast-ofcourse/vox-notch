#include <gtk/gtk.h>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

std::string marker_path(int argc, char** argv) {
    return argc > 1 ? argv[1] : "/tmp/vox-ocr-test-clicked";
}

void on_clicked(GtkButton* button, gpointer data) {
    const char* path = static_cast<const char*>(data);
    FILE* f = std::fopen(path, "w");
    if (f) {
        std::fputs("clicked\n", f);
        std::fclose(f);
    }
    gtk_button_set_label(button, "PRESSED");
}

void on_activate(GtkApplication* app, gpointer data) {
    const char* path = static_cast<const char*>(data);
    GtkWidget* window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(window), "Kilo OCR Test");
    gtk_window_set_default_size(GTK_WINDOW(window), 520, 300);

    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
    GtkWidget* heading = gtk_label_new("OCR clicking fixture");
    GtkWidget* button = gtk_button_new_with_label("PRESS ME");
    gtk_widget_set_size_request(button, 240, 64);
    g_signal_connect(button, "clicked", G_CALLBACK(on_clicked), const_cast<char*>(path));
    gtk_box_append(GTK_BOX(box), heading);
    gtk_box_append(GTK_BOX(box), button);
    gtk_window_set_child(GTK_WINDOW(window), box);
    gtk_window_present(GTK_WINDOW(window));
}

}  // namespace

int main(int argc, char** argv) {
    static std::string path = marker_path(argc, argv);
    GtkApplication* app = gtk_application_new("dev.voxnotch.ocrtest", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), const_cast<char*>(path.c_str()));
    int status = g_application_run(G_APPLICATION(app), 1, argv);
    g_object_unref(app);
    return status;
}
