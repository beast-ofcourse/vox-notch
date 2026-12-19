#include <gtk/gtk.h>
#include <cstdio>
#include <string>

namespace {

struct EvalState {
    std::string base;
};

void append_line(const std::string& path, const std::string& line) {
    FILE* f = std::fopen(path.c_str(), "a");
    if (!f) return;
    std::fputs(line.c_str(), f);
    std::fputc('\n', f);
    std::fclose(f);
}

void write_text(const std::string& path, const std::string& text) {
    FILE* f = std::fopen(path.c_str(), "w");
    if (!f) return;
    std::fputs(text.c_str(), f);
    std::fclose(f);
}

void on_button_clicked(GtkButton* button, gpointer data) {
    auto* state = static_cast<EvalState*>(data);
    const char* label = gtk_button_get_label(button);
    append_line(state->base + ".click", label ? label : "?");
}

void on_entry_changed(GtkEditable* editable, gpointer data) {
    auto* state = static_cast<EvalState*>(data);
    write_text(state->base + ".entry", gtk_editable_get_text(editable));
}

void on_entry_activate(GtkEntry* entry, gpointer data) {
    auto* state = static_cast<EvalState*>(data);
    append_line(state->base + ".activate", gtk_editable_get_text(GTK_EDITABLE(entry)));
}

gboolean on_key_pressed(GtkEventControllerKey*, guint keyval, guint, GdkModifierType modifiers,
                        gpointer data) {
    auto* state = static_cast<EvalState*>(data);
    if ((modifiers & GDK_CONTROL_MASK) && (keyval == GDK_KEY_s || keyval == GDK_KEY_S)) {
        append_line(state->base + ".shortcut", "ctrl+s");
        return TRUE;
    }
    return FALSE;
}

void on_map(GtkWidget*, gpointer data) {
    gtk_widget_grab_focus(GTK_WIDGET(data));
}

void install_css() {
    GtkCssProvider* css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(
        css,
        "window { background: #ffffff; color: #000000; }"
        "label { font-size: 24px; font-weight: bold; color: #000000; }"
        "button { font-size: 28px; font-weight: bold; color: #000000; background: #e8e8e8; }"
        "entry { font-size: 26px; color: #000000; background: #ffffff; }");
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
                                                GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);
}

void on_activate(GtkApplication* app, gpointer data) {
    install_css();
    auto* state = static_cast<EvalState*>(data);
    GtkWidget* window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(window), "VoxNotch Eval");
    gtk_window_set_default_size(GTK_WINDOW(window), 960, 620);
    gtk_window_fullscreen(GTK_WINDOW(window));

    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_set_margin_top(box, 80);
    gtk_widget_set_margin_bottom(box, 80);
    gtk_widget_set_margin_start(box, 160);
    gtk_widget_set_margin_end(box, 160);
    gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(box), gtk_label_new("VoxNotch local evaluation"));

    GtkWidget* entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Type here");
    g_signal_connect(entry, "changed", G_CALLBACK(on_entry_changed), state);
    g_signal_connect(entry, "activate", G_CALLBACK(on_entry_activate), state);
    gtk_box_append(GTK_BOX(box), entry);

    GtkWidget* buttons = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    for (const char* label : {"ALPHA", "BETA", "GAMMA"}) {
        GtkWidget* button = gtk_button_new_with_label(label);
        gtk_widget_set_size_request(button, 380, 72);
        gtk_widget_set_halign(button, GTK_ALIGN_CENTER);
        g_signal_connect(button, "clicked", G_CALLBACK(on_button_clicked), state);
        gtk_box_append(GTK_BOX(buttons), button);
    }
    gtk_box_append(GTK_BOX(box), buttons);

    GtkWidget* submit = gtk_button_new_with_label("SUBMIT");
    gtk_widget_set_size_request(submit, 380, 72);
    gtk_widget_set_halign(submit, GTK_ALIGN_CENTER);
    g_signal_connect(submit, "clicked", G_CALLBACK(on_button_clicked), state);
    gtk_box_append(GTK_BOX(box), submit);

    GtkEventController* keys = gtk_event_controller_key_new();
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key_pressed), state);
    gtk_widget_add_controller(window, keys);

    gtk_window_set_child(GTK_WINDOW(window), box);
    g_signal_connect(window, "map", G_CALLBACK(on_map), entry);
    gtk_window_present(GTK_WINDOW(window));
}

}  // namespace

int main(int argc, char** argv) {
    static EvalState state;
    state.base = argc > 1 ? argv[1] : "/tmp/vox-eval";
    GtkApplication* app = gtk_application_new("dev.voxnotch.evaltest", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), &state);
    int status = g_application_run(G_APPLICATION(app), 1, argv);
    g_object_unref(app);
    return status;
}
