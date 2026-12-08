// vstbridge: a Wine VST/CLAP plugin bridge
// Copyright (C) 2020-2024 Robbert van der Helm
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#include "app_window.h"

#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <functional>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "../actions.h"
#include "../actions/blacklist.h"
#include "../config.h"
#include "../plugin_config.h"
#include "../util.h"

namespace fs = std::filesystem;

// ─── Output capture ───────────────────────────────────────────────────────────

struct RunCtx {
    AppWindow*            win;
    GtkWidget*            textview;
    GtkTextMark*          end_mark;
    GtkWidget*            spinner;
    GtkWidget*            btn;
    int                   saved_stdout;
    int                   saved_stderr;
    int                   read_fd;
    guint                 watch_id;
    std::function<void()> on_done;
    std::thread           worker;
    std::string           error_msg;
};

static void buf_append(RunCtx* ctx, const char* data, ssize_t len) {
    GtkTextBuffer* buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(ctx->textview));
    GtkTextIter it;
    gtk_text_buffer_get_end_iter(buf, &it);
    gtk_text_buffer_insert(buf, &it, data, (gint)len);
    gtk_text_buffer_get_end_iter(buf, &it);
    gtk_text_buffer_move_mark(buf, ctx->end_mark, &it);
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(ctx->textview), ctx->end_mark,
                                 0.0, FALSE, 0.0, 1.0);
}

static gboolean io_read_cb(GIOChannel*, GIOCondition, gpointer data) {
    auto* ctx = static_cast<RunCtx*>(data);
    char tmp[4096];
    ssize_t n = ::read(ctx->read_fd, tmp, sizeof(tmp));
    if (n > 0)
        buf_append(ctx, tmp, n);
    return TRUE;
}

static gboolean worker_done_cb(gpointer data) {
    auto* ctx = static_cast<RunCtx*>(data);

    // Restore stdout/stderr — this removes all write-end references to the pipe
    dup2(ctx->saved_stdout, STDOUT_FILENO);
    dup2(ctx->saved_stderr, STDERR_FILENO);
    close(ctx->saved_stdout);
    close(ctx->saved_stderr);

    // Remove the GIO watch and drain any remaining pipe data
    g_source_remove(ctx->watch_id);
    char tmp[4096];
    ssize_t n;
    while ((n = ::read(ctx->read_fd, tmp, sizeof(tmp))) > 0)
        buf_append(ctx, tmp, n);
    close(ctx->read_fd);

    ctx->worker.join();

    if (!ctx->error_msg.empty()) {
        GtkWidget* dlg = gtk_message_dialog_new(
            GTK_WINDOW(ctx->win->window),
            GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
            "Error: %s", ctx->error_msg.c_str());
        gtk_dialog_run(GTK_DIALOG(dlg));
        gtk_widget_destroy(dlg);
    }

    gtk_spinner_stop(GTK_SPINNER(ctx->spinner));
    gtk_widget_hide(ctx->spinner);
    gtk_widget_set_sensitive(ctx->btn, TRUE);
    ctx->win->busy = false;

    if (ctx->on_done)
        ctx->on_done();

    delete ctx;
    return FALSE;
}

void AppWindow::run_with_output(GtkWidget* spinner, GtkWidget* btn, GtkWidget* textview,
                                std::function<void()> action_fn,
                                std::function<void()> on_done) {
    if (busy) return;
    busy = true;

    GtkTextBuffer* buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(textview));
    gtk_text_buffer_set_text(buf, "", 0);
    gtk_widget_show(spinner);
    gtk_spinner_start(GTK_SPINNER(spinner));
    gtk_widget_set_sensitive(btn, FALSE);

    GtkTextIter end_it;
    gtk_text_buffer_get_end_iter(buf, &end_it);
    GtkTextMark* mark = gtk_text_buffer_create_mark(buf, nullptr, &end_it, FALSE);

    int pipefd[2];
    pipe(pipefd);

    int sout = dup(STDOUT_FILENO);
    int serr = dup(STDERR_FILENO);
    dup2(pipefd[1], STDOUT_FILENO);
    dup2(pipefd[1], STDERR_FILENO);
    close(pipefd[1]);

    // Create a GIO channel for the watch; unref immediately since the watch
    // holds its own reference.
    GIOChannel* chan = g_io_channel_unix_new(pipefd[0]);
    g_io_channel_set_encoding(chan, nullptr, nullptr);
    g_io_channel_set_buffered(chan, FALSE);

    auto* ctx         = new RunCtx{};
    ctx->win          = this;
    ctx->textview     = textview;
    ctx->end_mark     = mark;
    ctx->spinner      = spinner;
    ctx->btn          = btn;
    ctx->saved_stdout = sout;
    ctx->saved_stderr = serr;
    ctx->read_fd      = pipefd[0];
    ctx->on_done      = std::move(on_done);
    ctx->watch_id     = g_io_add_watch(chan, G_IO_IN, io_read_cb, ctx);
    g_io_channel_unref(chan);

    ctx->worker = std::thread([ctx, fn = std::move(action_fn)]() mutable {
        try {
            fn();
        } catch (const std::exception& e) {
            ctx->error_msg = e.what();
        }
        fflush(stdout);
        fflush(stderr);
        g_idle_add(worker_done_cb, ctx);
    });
}

// ─── Shared helpers ───────────────────────────────────────────────────────────

// Replace the leading $HOME prefix with ~ for display purposes.
static std::string pretty_path(const fs::path& p) {
    const char* home = std::getenv("HOME");
    if (!home) return p.string();
    std::string s = p.string();
    std::string h = home;
    if (s.size() >= h.size() && s.compare(0, h.size(), h) == 0)
        return "~" + s.substr(h.size());
    return s;
}

static void show_error(GtkWidget* parent, const std::string& msg) {
    GtkWidget* dlg = gtk_message_dialog_new(
        GTK_WINDOW(parent),
        GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
        "Error: %s", msg.c_str());
    gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
}

static void show_info(GtkWidget* parent, const std::string& msg) {
    GtkWidget* dlg = gtk_message_dialog_new(
        GTK_WINDOW(parent),
        GTK_DIALOG_MODAL, GTK_MESSAGE_INFO, GTK_BUTTONS_CLOSE,
        "%s", msg.c_str());
    gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
}

// Sync and Status run on a copy of the config in the background, and a sync
// writes the config when it's done. Changing it in the meantime would be
// overwritten, so that waits until they're finished.
static bool refuse_while_busy(AppWindow* win) {
    if (!win->busy)
        return false;
    show_info(win->window,
              "Wait for the sync or status check to finish before changing settings.");
    return true;
}

static GtkWidget* make_output_textview() {
    GtkWidget* tv = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(tv), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(tv), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(tv), TRUE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(tv), GTK_WRAP_WORD_CHAR);
    return tv;
}

static GtkWidget* wrap_in_scroll(GtkWidget* child) {
    GtkWidget* scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(scroll), GTK_SHADOW_IN);
    gtk_container_add(GTK_CONTAINER(scroll), child);
    return scroll;
}

// ─── Typed and pasted paths ───────────────────────────────────────────────────

// Turn text typed or pasted into a path entry into paths: one per line, with
// surrounding whitespace and quotes removed, `file://` URIs (what file
// managers put on the clipboard) converted, and a leading `~` expanded.
// Relative paths are refused, since there's no working directory that would
// make sense for them in the GUI. Every path is checked with `check`, the
// same check the CLI makes. Returns the paths, or an error message for the
// first one that's no good.
static std::variant<std::vector<fs::path>, std::string> parse_entered_paths(
    const std::string& text,
    std::string (*check)(const fs::path&)) {
    std::vector<fs::path> paths;
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        const auto first = line.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) continue;
        line = line.substr(first, line.find_last_not_of(" \t\r\n") - first + 1);
        if (line.size() >= 2 && (line.front() == '\'' || line.front() == '"') &&
            line.back() == line.front())
            line = line.substr(1, line.size() - 2);

        std::string path_str = line;
        if (line.rfind("file://", 0) == 0) {
            GError* err = nullptr;
            gchar* filename = g_filename_from_uri(line.c_str(), nullptr, &err);
            if (!filename) {
                std::string msg = "'" + line + "' is not a valid file URI";
                if (err) {
                    msg += ": " + std::string(err->message);
                    g_error_free(err);
                }
                return msg;
            }
            path_str = filename;
            g_free(filename);
        } else if (line == "~" || line.rfind("~/", 0) == 0) {
            path_str = std::string(g_get_home_dir()) + line.substr(1);
        }

        fs::path path(path_str);
        if (!path.is_absolute())
            return "'" + line + "' is not an absolute path. Paths start with / or ~/.";
        if (std::string err = check(path); !err.empty())
            return "'" + path.string() + "': " + err;
        paths.push_back(path.lexically_normal());
    }
    return paths;
}

// The stored path of a row in the Directories or Blacklist list. It's kept on
// the row itself, so that what the label shows doesn't matter.
static const char* row_path(GtkListBoxRow* row) {
    return static_cast<const char*>(g_object_get_data(G_OBJECT(row), "vstbridge-path"));
}

static void copy_to_clipboard(GtkWidget* widget, const char* text) {
    GtkClipboard* clipboard =
        gtk_widget_get_clipboard(widget, GDK_SELECTION_CLIPBOARD);
    gtk_clipboard_set_text(clipboard, text, -1);
}

static void copy_selected_path(GtkListBox* list) {
    GtkListBoxRow* row = gtk_list_box_get_selected_row(list);
    if (row && row_path(row))
        copy_to_clipboard(GTK_WIDGET(list), row_path(row));
}

static void on_copy_path_activate(GtkMenuItem*, gpointer data) {
    copy_selected_path(GTK_LIST_BOX(data));
}

static void popup_path_menu(GtkListBox* list, const GdkEvent* event) {
    GtkWidget* menu = gtk_menu_new();
    GtkWidget* item = gtk_menu_item_new_with_mnemonic("_Copy Path");
    g_signal_connect(item, "activate", G_CALLBACK(on_copy_path_activate), list);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    gtk_widget_show_all(menu);
    // The menu is destroyed when the list is, or replaced by the next one
    gtk_menu_attach_to_widget(GTK_MENU(menu), GTK_WIDGET(list),
                              [](GtkWidget* attached_menu, GtkMenu*) {
                                  (void)attached_menu;
                              });
    g_signal_connect(menu, "deactivate",
                     G_CALLBACK(+[](GtkMenuShell* shell, gpointer) {
                         g_idle_add(
                             +[](gpointer m) -> gboolean {
                                 gtk_widget_destroy(GTK_WIDGET(m));
                                 return G_SOURCE_REMOVE;
                             },
                             shell);
                     }),
                     nullptr);
    if (event) {
        gtk_menu_popup_at_pointer(GTK_MENU(menu), event);
    } else {
        GtkListBoxRow* row = gtk_list_box_get_selected_row(list);
        gtk_menu_popup_at_widget(GTK_MENU(menu),
                                 row ? GTK_WIDGET(row) : GTK_WIDGET(list),
                                 GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST,
                                 nullptr);
    }
}

// Right click on a row selects it and offers to copy its path
static gboolean on_path_list_button_press(GtkWidget* widget, GdkEventButton* event,
                                          gpointer) {
    if (!gdk_event_triggers_context_menu(reinterpret_cast<GdkEvent*>(event)))
        return FALSE;
    GtkListBox* list = GTK_LIST_BOX(widget);
    GtkListBoxRow* row = gtk_list_box_get_row_at_y(list, static_cast<gint>(event->y));
    if (!row) return FALSE;
    gtk_list_box_select_row(list, row);
    gtk_widget_grab_focus(GTK_WIDGET(row));
    popup_path_menu(list, reinterpret_cast<GdkEvent*>(event));
    return TRUE;
}

// The Menu key and Shift+F10. GTK sends these to the focused row.
static gboolean on_path_row_popup_menu(GtkWidget* row, gpointer) {
    GtkWidget* list = gtk_widget_get_parent(row);
    if (!GTK_IS_LIST_BOX(list)) return FALSE;
    gtk_list_box_select_row(GTK_LIST_BOX(list), GTK_LIST_BOX_ROW(row));
    popup_path_menu(GTK_LIST_BOX(list), nullptr);
    return TRUE;
}

// Ctrl+C copies the selected row's path
static gboolean on_path_list_key_press(GtkWidget* widget, GdkEventKey* event, gpointer) {
    if ((event->state & gtk_accelerator_get_default_mod_mask()) == GDK_CONTROL_MASK &&
        (event->keyval == GDK_KEY_c || event->keyval == GDK_KEY_C ||
         event->keyval == GDK_KEY_Insert)) {
        copy_selected_path(GTK_LIST_BOX(widget));
        return TRUE;
    }
    return FALSE;
}

static GtkWidget* make_path_list() {
    GtkWidget* list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_SINGLE);
    g_signal_connect(list, "button-press-event", G_CALLBACK(on_path_list_button_press),
                     nullptr);
    g_signal_connect(list, "key-press-event", G_CALLBACK(on_path_list_key_press), nullptr);
    return list;
}

static void fill_path_list(GtkWidget* list, const std::set<fs::path>& paths) {
    GList* kids = gtk_container_get_children(GTK_CONTAINER(list));
    for (GList* l = kids; l; l = l->next)
        gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(kids);

    for (const auto& path : paths) {
        GtkWidget* lbl = gtk_label_new(path.c_str());
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_widget_set_margin_start(lbl, 8);
        gtk_widget_set_margin_end(lbl, 8);
        gtk_widget_set_margin_top(lbl, 5);
        gtk_widget_set_margin_bottom(lbl, 5);
        GtkWidget* row = gtk_list_box_row_new();
        g_object_set_data_full(G_OBJECT(row), "vstbridge-path", g_strdup(path.c_str()),
                               g_free);
        gtk_widget_set_tooltip_text(row, "Right click or Ctrl+C to copy the path");
        g_signal_connect(row, "popup-menu", G_CALLBACK(on_path_row_popup_menu), nullptr);
        gtk_container_add(GTK_CONTAINER(row), lbl);
        gtk_list_box_insert(GTK_LIST_BOX(list), row, -1);
    }
    gtk_widget_show_all(list);
}

// The file chooser's text field for typing or pasting a location is normally
// only shown after pressing Ctrl+L. Show it right away. GTK fills it in with
// the folder the dialog shows, and if it's already shown (the user's GTK
// settings can ask for that), this only focuses it.
static void on_chooser_map(GtkWidget* dlg, gpointer) {
    std::function<GtkWidget*(GtkWidget*)> find_chooser_widget =
        [&](GtkWidget* w) -> GtkWidget* {
        if (GTK_IS_FILE_CHOOSER_WIDGET(w)) return w;
        if (!GTK_IS_CONTAINER(w)) return nullptr;
        GtkWidget* found = nullptr;
        GList* kids = gtk_container_get_children(GTK_CONTAINER(w));
        for (GList* l = kids; l && !found; l = l->next)
            found = find_chooser_widget(GTK_WIDGET(l->data));
        g_list_free(kids);
        return found;
    };
    if (GtkWidget* chooser = find_chooser_widget(dlg))
        g_signal_emit_by_name(chooser, "location-toggle-popup");
}

// A file chooser dialog with the location field shown, opened in `start` if
// that's an existing directory
static GtkWidget* new_path_chooser(AppWindow* win, const char* title,
                                   GtkFileChooserAction action, const char* accept_label,
                                   const std::string& start) {
    GtkWidget* dlg = gtk_file_chooser_dialog_new(
        title, GTK_WINDOW(win->window), action,
        "_Cancel", GTK_RESPONSE_CANCEL,
        accept_label, GTK_RESPONSE_ACCEPT, nullptr);
    gtk_file_chooser_set_show_hidden(GTK_FILE_CHOOSER(dlg), TRUE);
    if (!start.empty()) {
        std::error_code ec;
        fs::path dir(start);
        if (!fs::is_directory(dir, ec)) dir = dir.parent_path();
        if (dir.is_absolute() && fs::is_directory(dir, ec))
            gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dlg), dir.c_str());
    }
    g_signal_connect(dlg, "map", G_CALLBACK(on_chooser_map), nullptr);
    return dlg;
}

// The first path in a path entry, for opening a file chooser there
static std::string entry_start_path(GtkWidget* entry) {
    const std::string text = gtk_entry_get_text(GTK_ENTRY(entry));
    auto parsed = parse_entered_paths(text, [](const fs::path&) { return std::string(); });
    if (auto* paths = std::get_if<std::vector<fs::path>>(&parsed); paths && !paths->empty())
        return paths->front().string();
    return {};
}

// ─── List refresh ─────────────────────────────────────────────────────────────

void AppWindow::refresh_dir_list() {
    fill_path_list(dir_list, config.plugin_dirs);
}

void AppWindow::refresh_bl_list() {
    fill_path_list(bl_list, config.blacklist);
}

void AppWindow::refresh_settings() {
    gtk_entry_set_text(GTK_ENTRY(settings_path_entry),
                       config.vstbridge_home ? config.vstbridge_home->c_str() : "");
    // Inline VST2 mode is only set with `vstbridgectl set --vst2-location`
    gtk_label_set_text(GTK_LABEL(settings_vst2_loc_lbl),
                       config.vst2_location == Vst2InstallationLocation::Inline
                           ? "Inline, next to each plugin's .dll file"
                           : pretty_path(vstbridge_vst2_home()).c_str());

    gtk_label_set_text(GTK_LABEL(settings_vst3_loc_lbl),
                       pretty_path(vstbridge_vst3_home()).c_str());
    gtk_label_set_text(GTK_LABEL(settings_clap_loc_lbl),
                       pretty_path(vstbridge_clap_home()).c_str());
}

// ─── Signal callbacks ─────────────────────────────────────────────────────────

static void on_dir_add(GtkButton*, gpointer data) {
    auto* win = static_cast<AppWindow*>(data);
    if (refuse_while_busy(win)) return;
    GtkWidget* dlg = new_path_chooser(win, "Select VST2, VST3 or CLAP Plugin Directory",
                                      GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER, "_Add",
                                      entry_start_path(win->dir_entry));
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        char* path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
        try {
            add_directory(win->config, resolve_added_path(fs::path(path)));
            win->config = Config::read();
            win->refresh_dir_list();
        } catch (const std::exception& e) {
            show_error(win->window, e.what());
        }
        g_free(path);
    }
    gtk_widget_destroy(dlg);
}

static void on_dir_rm(GtkButton*, gpointer data) {
    auto* win = static_cast<AppWindow*>(data);
    if (refuse_while_busy(win)) return;
    GtkListBoxRow* row = gtk_list_box_get_selected_row(GTK_LIST_BOX(win->dir_list));
    if (!row || !row_path(row)) return;
    fs::path path(row_path(row));
    try {
        forget_directory(win->config, path);
        win->config = Config::read();
        win->refresh_dir_list();
    } catch (const std::exception& e) {
        show_error(win->window, e.what());
        return;
    }

    // Like `vstbridgectl rm`, offer to remove the .so files vstbridgectl may
    // have left in the directory
    const auto leftovers = leftover_so_files(path);
    if (leftovers.empty()) return;

    std::string list;
    for (const auto& f : leftovers)
        list += "\n" + f.path.string();
    GtkWidget* dlg = gtk_message_dialog_new(
        GTK_WINDOW(win->window), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION,
        GTK_BUTTONS_NONE, "Remove the leftover .so files in this directory?");
    gtk_message_dialog_format_secondary_text(
        GTK_MESSAGE_DIALOG(dlg), "%zu .so files are still in '%s':\n%s",
        leftovers.size(), path.c_str(), list.c_str());
    gtk_dialog_add_buttons(GTK_DIALOG(dlg), "_Keep Them", GTK_RESPONSE_NO,
                           "_Remove Them", GTK_RESPONSE_YES, nullptr);
    gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_NO);
    const gint resp = gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
    if (resp != GTK_RESPONSE_YES) return;

    try {
        for (const auto& f : leftovers)
            remove_file_or_dir(f.path);
        show_info(win->window, "Removed " + std::to_string(leftovers.size()) + " files.");
    } catch (const std::exception& e) {
        show_error(win->window, e.what());
    }
}

static void on_sync_clicked(GtkButton*, gpointer data) {
    auto* win = static_cast<AppWindow*>(data);
    SyncOptions opts{};
    opts.force     = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(win->sync_force_cb));
    opts.prune     = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(win->sync_prune_cb));
    opts.verbose   = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(win->sync_verbose_cb));
    opts.no_verify = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(win->sync_noverify_cb));
    win->run_with_output(
        win->sync_spinner, win->sync_btn, win->sync_textview,
        [config = win->config, opts]() mutable { do_sync(config, opts); },
        [win]() { win->config = Config::read(); });
}

static void on_status_refresh(GtkButton*, gpointer data) {
    auto* win = static_cast<AppWindow*>(data);
    win->run_with_output(
        win->status_spinner, win->status_btn, win->status_textview,
        [config = win->config]() { show_status(config); });
}

static void on_settings_browse(GtkButton*, gpointer data) {
    auto* win = static_cast<AppWindow*>(data);
    GtkWidget* dlg = new_path_chooser(win, "Select vstbridge Directory",
                                      GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER, "_Select",
                                      entry_start_path(win->settings_path_entry));
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        char* path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
        gtk_entry_set_text(GTK_ENTRY(win->settings_path_entry), path);
        g_free(path);
    }
    gtk_widget_destroy(dlg);
}

static void on_settings_auto(GtkButton*, gpointer data) {
    auto* win = static_cast<AppWindow*>(data);
    if (refuse_while_busy(win)) return;
    SetOptions opts{};
    opts.path_auto = true;
    try {
        set_settings(win->config, opts);
        win->config = Config::read();
        win->refresh_settings();
    } catch (const std::exception& e) {
        show_error(win->window, e.what());
    }
}

static void on_settings_apply(GtkButton*, gpointer data) {
    auto* win = static_cast<AppWindow*>(data);
    if (refuse_while_busy(win)) return;
    SetOptions opts{};
    // Like `vstbridgectl set --path`, the path has to be an existing directory.
    // An empty path means searching the standard locations again.
    const std::string txt = gtk_entry_get_text(GTK_ENTRY(win->settings_path_entry));
    if (txt.empty()) {
        opts.path_auto = true;
    } else {
        std::error_code ec;
        if (!fs::is_directory(fs::path(txt), ec)) {
            show_error(win->window, "'" + txt + "' is not a directory.");
            return;
        }
        opts.path = resolve_added_path(fs::path(txt));
    }
    try {
        set_settings(win->config, opts);
        win->config = Config::read();
        win->refresh_settings();
    } catch (const std::exception& e) {
        show_error(win->window, e.what());
    }
}

static void add_blacklist_entry(AppWindow* win, GtkFileChooserAction action) {
    if (refuse_while_busy(win)) return;
    GtkWidget* dlg = new_path_chooser(
        win,
        action == GTK_FILE_CHOOSER_ACTION_OPEN ? "Select File to Blacklist"
                                               : "Select Folder to Blacklist",
        action, "_Add", entry_start_path(win->bl_entry));
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        char* path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
        try {
            blacklist::add_path(win->config, resolve_added_path(fs::path(path)));
            win->config = Config::read();
            win->refresh_bl_list();
        } catch (const std::exception& e) {
            show_error(win->window, e.what());
        }
        g_free(path);
    }
    gtk_widget_destroy(dlg);
}

static void on_bl_add_folder(GtkButton*, gpointer data) {
    add_blacklist_entry(static_cast<AppWindow*>(data), GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER);
}

static void on_bl_add_file(GtkButton*, gpointer data) {
    add_blacklist_entry(static_cast<AppWindow*>(data), GTK_FILE_CHOOSER_ACTION_OPEN);
}

static void on_bl_rm(GtkButton*, gpointer data) {
    auto* win = static_cast<AppWindow*>(data);
    if (refuse_while_busy(win)) return;
    GtkListBoxRow* row = gtk_list_box_get_selected_row(GTK_LIST_BOX(win->bl_list));
    if (!row || !row_path(row)) return;
    fs::path path(row_path(row));
    try {
        blacklist::remove_path(win->config, path);
        win->config = Config::read();
        win->refresh_bl_list();
    } catch (const std::exception& e) {
        show_error(win->window, e.what());
    }
}

static void on_bl_clear(GtkButton*, gpointer data) {
    auto* win = static_cast<AppWindow*>(data);
    if (refuse_while_busy(win)) return;
    GtkWidget* confirm = gtk_message_dialog_new(
        GTK_WINDOW(win->window),
        GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_YES_NO,
        "Clear the entire blacklist?");
    gint resp = gtk_dialog_run(GTK_DIALOG(confirm));
    gtk_widget_destroy(confirm);
    if (resp == GTK_RESPONSE_YES) {
        try {
            blacklist::clear(win->config);
            win->config = Config::read();
            win->refresh_bl_list();
        } catch (const std::exception& e) {
            show_error(win->window, e.what());
        }
    }
}

// Add the paths typed or pasted into a Directories or Blacklist entry. Nothing
// is added unless every path is fine, so a typo can be fixed and added again.
static void add_entered_paths(AppWindow* win, GtkWidget* entry, bool directories) {
    if (refuse_while_busy(win)) return;
    const std::string text = gtk_entry_get_text(GTK_ENTRY(entry));
    auto parsed =
        parse_entered_paths(text, directories ? check_directory : check_path_exists);
    if (auto* err = std::get_if<std::string>(&parsed)) {
        show_error(win->window, *err);
        return;
    }
    const auto& paths = std::get<std::vector<fs::path>>(parsed);
    if (paths.empty()) {
        gtk_widget_grab_focus(entry);
        return;
    }

    try {
        for (const auto& path : paths) {
            if (directories)
                add_directory(win->config, resolve_added_path(path));
            else
                blacklist::add_path(win->config, resolve_added_path(path));
        }
    } catch (const std::exception& e) {
        show_error(win->window, e.what());
    }
    try {
        win->config = Config::read();
    } catch (const std::exception& e) {
        show_error(win->window, e.what());
        return;
    }
    if (directories)
        win->refresh_dir_list();
    else
        win->refresh_bl_list();
    gtk_entry_set_text(GTK_ENTRY(entry), "");
}

static void on_dir_entry_add(GtkWidget*, gpointer data) {
    auto* win = static_cast<AppWindow*>(data);
    add_entered_paths(win, win->dir_entry, true);
}

static void on_bl_entry_add(GtkWidget*, gpointer data) {
    auto* win = static_cast<AppWindow*>(data);
    add_entered_paths(win, win->bl_entry, false);
}

// A row with a text field for typing or pasting paths and an Add button
static GtkWidget* make_path_entry_row(GtkWidget** entry_out, const char* placeholder,
                                      GCallback on_add, AppWindow* win) {
    GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_margin_bottom(row, 6);
    GtkWidget* entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), placeholder);
    gtk_widget_set_tooltip_text(
        entry,
        "Type or paste a path, a file:// link or several paths on separate lines, "
        "then press Enter");
    g_signal_connect(entry, "activate", on_add, win);
    gtk_box_pack_start(GTK_BOX(row), entry, TRUE, TRUE, 0);
    GtkWidget* add_btn = gtk_button_new_with_label("Add");
    g_signal_connect(add_btn, "clicked", on_add, win);
    gtk_box_pack_start(GTK_BOX(row), add_btn, FALSE, FALSE, 0);
    *entry_out = entry;
    return row;
}

// ─── Tab builders ─────────────────────────────────────────────────────────────

GtkWidget* AppWindow::build_directories_tab() {
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_margin_top(box, 8);
    gtk_widget_set_margin_bottom(box, 8);
    gtk_widget_set_margin_start(box, 8);
    gtk_widget_set_margin_end(box, 8);

    GtkWidget* hint = gtk_label_new(
        "Directories to search for Windows VST2, VST3 and CLAP plugins.");
    gtk_label_set_xalign(GTK_LABEL(hint), 0.0f);
    gtk_widget_set_margin_bottom(hint, 6);
    gtk_box_pack_start(GTK_BOX(box), hint, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(box),
                       make_path_entry_row(&dir_entry, "Type or paste a directory path",
                                           G_CALLBACK(on_dir_entry_add), this),
                       FALSE, FALSE, 0);

    dir_list = make_path_list();
    gtk_box_pack_start(GTK_BOX(box), wrap_in_scroll(dir_list), TRUE, TRUE, 0);

    GtkWidget* btn_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_margin_top(btn_row, 6);

    GtkWidget* add_btn = gtk_button_new_with_label("+ Add Directory");
    g_signal_connect(add_btn, "clicked", G_CALLBACK(on_dir_add), this);
    gtk_box_pack_start(GTK_BOX(btn_row), add_btn, FALSE, FALSE, 0);

    GtkWidget* rm_btn = gtk_button_new_with_label("− Remove");
    g_signal_connect(rm_btn, "clicked", G_CALLBACK(on_dir_rm), this);
    gtk_box_pack_start(GTK_BOX(btn_row), rm_btn, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(box), btn_row, FALSE, FALSE, 0);
    return box;
}

GtkWidget* AppWindow::build_sync_tab() {
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_margin_top(box, 8);
    gtk_widget_set_margin_bottom(box, 8);
    gtk_widget_set_margin_start(box, 8);
    gtk_widget_set_margin_end(box, 8);

    // Options row
    GtkWidget* opts_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    sync_force_cb    = gtk_check_button_new_with_label("Force");
    sync_prune_cb    = gtk_check_button_new_with_label("Prune");
    sync_verbose_cb  = gtk_check_button_new_with_label("Verbose");
    sync_noverify_cb = gtk_check_button_new_with_label("Skip verify");
    gtk_box_pack_start(GTK_BOX(opts_row), sync_force_cb, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(opts_row), sync_prune_cb, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(opts_row), sync_verbose_cb, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(opts_row), sync_noverify_cb, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), opts_row, FALSE, FALSE, 0);

    // Action row
    GtkWidget* action_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    sync_btn = gtk_button_new_with_label("Sync Now");
    g_signal_connect(sync_btn, "clicked", G_CALLBACK(on_sync_clicked), this);
    gtk_box_pack_start(GTK_BOX(action_row), sync_btn, FALSE, FALSE, 0);
    sync_spinner = gtk_spinner_new();
    gtk_widget_set_no_show_all(sync_spinner, TRUE);
    gtk_box_pack_start(GTK_BOX(action_row), sync_spinner, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), action_row, FALSE, FALSE, 0);

    // Output
    sync_textview = make_output_textview();
    gtk_box_pack_start(GTK_BOX(box), wrap_in_scroll(sync_textview), TRUE, TRUE, 0);

    return box;
}

GtkWidget* AppWindow::build_status_tab() {
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_margin_top(box, 8);
    gtk_widget_set_margin_bottom(box, 8);
    gtk_widget_set_margin_start(box, 8);
    gtk_widget_set_margin_end(box, 8);

    GtkWidget* action_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    status_btn = gtk_button_new_with_label("Refresh");
    g_signal_connect(status_btn, "clicked", G_CALLBACK(on_status_refresh), this);
    gtk_box_pack_start(GTK_BOX(action_row), status_btn, FALSE, FALSE, 0);
    status_spinner = gtk_spinner_new();
    gtk_widget_set_no_show_all(status_spinner, TRUE);
    gtk_box_pack_start(GTK_BOX(action_row), status_spinner, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), action_row, FALSE, FALSE, 0);

    status_textview = make_output_textview();
    gtk_box_pack_start(GTK_BOX(box), wrap_in_scroll(status_textview), TRUE, TRUE, 0);

    return box;
}

GtkWidget* AppWindow::build_settings_tab() {
    GtkWidget* grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 10);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
    gtk_widget_set_margin_top(grid, 14);
    gtk_widget_set_margin_bottom(grid, 14);
    gtk_widget_set_margin_start(grid, 14);
    gtk_widget_set_margin_end(grid, 14);

    int row = 0;

    // vstbridge path
    GtkWidget* path_lbl = gtk_label_new("vstbridge path:");
    gtk_label_set_xalign(GTK_LABEL(path_lbl), 0.0f);
    gtk_grid_attach(GTK_GRID(grid), path_lbl, 0, row, 1, 1);

    settings_path_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(settings_path_entry), "(auto-detected)");
    gtk_widget_set_hexpand(settings_path_entry, TRUE);
    gtk_grid_attach(GTK_GRID(grid), settings_path_entry, 1, row, 1, 1);

    GtkWidget* browse_btn = gtk_button_new_with_label("Browse...");
    g_signal_connect(browse_btn, "clicked", G_CALLBACK(on_settings_browse), this);
    gtk_grid_attach(GTK_GRID(grid), browse_btn, 2, row, 1, 1);

    GtkWidget* auto_btn = gtk_button_new_with_label("Auto");
    gtk_widget_set_tooltip_text(auto_btn, "Search standard locations for vstbridge files");
    g_signal_connect(auto_btn, "clicked", G_CALLBACK(on_settings_auto), this);
    gtk_grid_attach(GTK_GRID(grid), auto_btn, 3, row, 1, 1);
    ++row;

    // Apply
    GtkWidget* apply_btn = gtk_button_new_with_label("Apply");
    gtk_widget_set_halign(apply_btn, GTK_ALIGN_START);
    gtk_widget_set_margin_top(apply_btn, 6);
    g_signal_connect(apply_btn, "clicked", G_CALLBACK(on_settings_apply), this);
    gtk_grid_attach(GTK_GRID(grid), apply_btn, 0, row, 4, 1);
    ++row;

    // ── Install locations (read-only) ────────────────────────────────────────

    GtkWidget* sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_widget_set_margin_top(sep, 8);
    gtk_widget_set_margin_bottom(sep, 4);
    gtk_grid_attach(GTK_GRID(grid), sep, 0, row, 4, 1);
    ++row;

    GtkWidget* loc_heading = gtk_label_new("Install locations");
    gtk_label_set_xalign(GTK_LABEL(loc_heading), 0.0f);
    gtk_widget_set_margin_bottom(loc_heading, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(loc_heading), "dim-label");
    gtk_grid_attach(GTK_GRID(grid), loc_heading, 0, row, 4, 1);
    ++row;

    auto make_loc_row = [&](const char* label_text, GtkWidget** label_out) {
        GtkWidget* lbl = gtk_label_new(label_text);
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_grid_attach(GTK_GRID(grid), lbl, 0, row, 1, 1);

        GtkWidget* val = gtk_label_new("");
        gtk_label_set_xalign(GTK_LABEL(val), 0.0f);
        gtk_label_set_selectable(GTK_LABEL(val), TRUE);
        gtk_label_set_ellipsize(GTK_LABEL(val), PANGO_ELLIPSIZE_MIDDLE);
        gtk_widget_set_hexpand(val, TRUE);
        gtk_grid_attach(GTK_GRID(grid), val, 1, row, 3, 1);

        *label_out = val;
        ++row;
    };

    make_loc_row("VST2:", &settings_vst2_loc_lbl);
    make_loc_row("VST3:", &settings_vst3_loc_lbl);
    make_loc_row("CLAP:", &settings_clap_loc_lbl);

    return grid;
}

GtkWidget* AppWindow::build_blacklist_tab() {
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_margin_top(box, 8);
    gtk_widget_set_margin_bottom(box, 8);
    gtk_widget_set_margin_start(box, 8);
    gtk_widget_set_margin_end(box, 8);

    gtk_box_pack_start(GTK_BOX(box),
                       make_path_entry_row(&bl_entry, "Type or paste a file or folder path",
                                           G_CALLBACK(on_bl_entry_add), this),
                       FALSE, FALSE, 0);

    bl_list = make_path_list();
    gtk_box_pack_start(GTK_BOX(box), wrap_in_scroll(bl_list), TRUE, TRUE, 0);

    GtkWidget* btn_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_margin_top(btn_row, 6);

    GtkWidget* add_btn = gtk_button_new_with_label("+ Add Folder");
    g_signal_connect(add_btn, "clicked", G_CALLBACK(on_bl_add_folder), this);
    gtk_box_pack_start(GTK_BOX(btn_row), add_btn, FALSE, FALSE, 0);

    GtkWidget* add_file_btn = gtk_button_new_with_label("+ Add File");
    g_signal_connect(add_file_btn, "clicked", G_CALLBACK(on_bl_add_file), this);
    gtk_box_pack_start(GTK_BOX(btn_row), add_file_btn, FALSE, FALSE, 0);

    GtkWidget* rm_btn = gtk_button_new_with_label("− Remove");
    g_signal_connect(rm_btn, "clicked", G_CALLBACK(on_bl_rm), this);
    gtk_box_pack_start(GTK_BOX(btn_row), rm_btn, FALSE, FALSE, 0);

    GtkWidget* clear_btn = gtk_button_new_with_label("Clear All");
    g_signal_connect(clear_btn, "clicked", G_CALLBACK(on_bl_clear), this);
    gtk_box_pack_start(GTK_BOX(btn_row), clear_btn, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(box), btn_row, FALSE, FALSE, 0);
    return box;
}

// ─── Plugins tab ──────────────────────────────────────────────────────────────

struct PluginRow {
    Plugin      plugin;
    std::string name;
    std::string location;
    bool        customized;
};

struct PluginScanResult {
    AppWindow*             win;
    std::vector<PluginRow> rows;
    std::string            error_msg;
};

static const VstbridgeFiles* try_get_files(const Config& config,
                                           std::optional<VstbridgeFiles>& storage) {
    try {
        storage = config.files();
        return &*storage;
    } catch (const std::exception&) {
        return nullptr;
    }
}

static bool has_custom_settings(const Plugin& plugin, const Config& config,
                                const VstbridgeFiles* files) {
    try {
        return locate_plugin_config(plugin, config, files).has_own_section;
    } catch (const std::exception&) {
        return false;
    }
}

static gboolean plugin_scan_done_cb(gpointer data) {
    auto* result = static_cast<PluginScanResult*>(data);
    AppWindow* win = result->win;

    GList* kids = gtk_container_get_children(GTK_CONTAINER(win->plugins_list));
    for (GList* l = kids; l; l = l->next)
        gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(kids);
    win->plugins.clear();
    win->plugin_status_lbls.clear();

    for (size_t i = 0; i < result->rows.size(); ++i) {
        const auto& row_data = result->rows[i];

        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        gtk_widget_set_margin_start(box, 8);
        gtk_widget_set_margin_end(box, 8);
        gtk_widget_set_margin_top(box, 5);
        gtk_widget_set_margin_bottom(box, 5);

        GtkWidget* format_lbl = gtk_label_new(plugin_format_name(row_data.plugin));
        gtk_style_context_add_class(gtk_widget_get_style_context(format_lbl), "dim-label");
        gtk_label_set_width_chars(GTK_LABEL(format_lbl), 5);
        gtk_label_set_xalign(GTK_LABEL(format_lbl), 0.0f);
        gtk_box_pack_start(GTK_BOX(box), format_lbl, FALSE, FALSE, 0);

        GtkWidget* name_lbl = gtk_label_new(row_data.name.c_str());
        gtk_label_set_xalign(GTK_LABEL(name_lbl), 0.0f);
        gtk_box_pack_start(GTK_BOX(box), name_lbl, FALSE, FALSE, 0);

        GtkWidget* loc_lbl = gtk_label_new(row_data.location.c_str());
        gtk_style_context_add_class(gtk_widget_get_style_context(loc_lbl), "dim-label");
        gtk_label_set_xalign(GTK_LABEL(loc_lbl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(loc_lbl), PANGO_ELLIPSIZE_MIDDLE);
        gtk_box_pack_start(GTK_BOX(box), loc_lbl, TRUE, TRUE, 0);

        GtkWidget* status_lbl = gtk_label_new("custom settings");
        gtk_widget_set_no_show_all(status_lbl, TRUE);
        gtk_widget_set_visible(status_lbl, row_data.customized);
        gtk_box_pack_end(GTK_BOX(box), status_lbl, FALSE, FALSE, 0);

        GtkWidget* row = gtk_list_box_row_new();
        gtk_container_add(GTK_CONTAINER(row), box);
        g_object_set_data(G_OBJECT(row), "plugin-index", GSIZE_TO_POINTER(i));
        gtk_list_box_insert(GTK_LIST_BOX(win->plugins_list), row, -1);

        win->plugins.push_back(row_data.plugin);
        win->plugin_status_lbls.push_back(status_lbl);
    }
    gtk_widget_show_all(win->plugins_list);

    gtk_spinner_stop(GTK_SPINNER(win->plugins_spinner));
    gtk_widget_hide(win->plugins_spinner);
    gtk_widget_set_sensitive(win->plugins_refresh_btn, TRUE);
    win->scanning = false;

    if (!result->error_msg.empty())
        show_error(win->window, result->error_msg);

    delete result;
    return FALSE;
}

void AppWindow::refresh_plugin_list() {
    if (!gtk_widget_get_sensitive(plugins_refresh_btn)) return;
    plugins_loaded = true;
    scanning = true;
    gtk_widget_set_sensitive(plugins_refresh_btn, FALSE);
    gtk_widget_show(plugins_spinner);
    gtk_spinner_start(GTK_SPINNER(plugins_spinner));

    // Scanning reads every plugin file, so it runs on a copy of the config in
    // the background
    std::thread([win = this, config = config]() {
        auto* result = new PluginScanResult{win, {}, {}};
        try {
            std::optional<VstbridgeFiles> files_storage;
            const VstbridgeFiles* files = try_get_files(config, files_storage);

            for (const auto& [dir, search_results] : config.search_directories()) {
                for (const auto& plugin : search_results.plugins) {
                    const fs::path original = std::visit(
                        [](const auto& p) -> fs::path {
                            if constexpr (std::is_same_v<std::decay_t<decltype(p)>,
                                                         Vst3Module>)
                                return p.original_path();
                            else
                                return p.path;
                        },
                        plugin);
                    result->rows.push_back(PluginRow{
                        plugin, plugin_display_name(plugin),
                        pretty_path(original.parent_path()),
                        has_custom_settings(plugin, config, files)});
                }
            }
            std::sort(result->rows.begin(), result->rows.end(),
                      [](const PluginRow& a, const PluginRow& b) {
                          return g_utf8_collate(a.name.c_str(), b.name.c_str()) < 0;
                      });
        } catch (const std::exception& e) {
            result->error_msg = e.what();
        }
        g_idle_add(plugin_scan_done_cb, result);
    }).detach();
}

static GtkWidget* make_option_check(GtkWidget* grid, int& row, const char* label,
                                    const char* tooltip, bool active) {
    GtkWidget* cb = gtk_check_button_new_with_label(label);
    gtk_widget_set_tooltip_text(cb, tooltip);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(cb), active);
    gtk_grid_attach(GTK_GRID(grid), cb, 0, row++, 2, 1);
    return cb;
}

static GtkWidget* make_dim_label(const std::string& text) {
    GtkWidget* lbl = gtk_label_new(text.c_str());
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(lbl), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(lbl), 70);
    gtk_style_context_add_class(gtk_widget_get_style_context(lbl), "dim-label");
    return lbl;
}

static void on_frame_rate_toggled(GtkToggleButton* cb, gpointer spin) {
    gtk_widget_set_sensitive(GTK_WIDGET(spin), gtk_toggle_button_get_active(cb));
}

enum { RESPONSE_RESET = 1 };

void AppWindow::configure_plugin(size_t index) {
    // A background scan may replace `plugins` while the dialog is open
    const Plugin plugin = plugins.at(index);
    const std::vector<GtkWidget*> status_lbls = plugin_status_lbls;
    std::optional<VstbridgeFiles> files_storage;
    const VstbridgeFiles* files = try_get_files(config, files_storage);

    PluginConfigTarget target;
    PluginOptions opts;
    try {
        target = locate_plugin_config(plugin, config, files);
        opts   = read_plugin_options(target);
    } catch (const std::exception& e) {
        show_error(window, e.what());
        return;
    }

    const std::string title = plugin_display_name(plugin) + " Settings";
    GtkWidget* dlg = gtk_dialog_new_with_buttons(
        title.c_str(), GTK_WINDOW(window),
        static_cast<GtkDialogFlags>(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
        "Reset to Defaults", RESPONSE_RESET,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Save", GTK_RESPONSE_ACCEPT, nullptr);
    gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT);
    gtk_dialog_set_response_sensitive(GTK_DIALOG(dlg), RESPONSE_RESET,
                                      target.has_own_section);
    gtk_window_set_default_size(GTK_WINDOW(dlg), 560, -1);

    GtkWidget* grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dlg))),
                       grid, TRUE, TRUE, 0);
    int row = 0;

    // Where the settings are stored, and what currently applies
    std::string where = "Saved to section [\"" + target.section_key + "\"] in " +
                        pretty_path(target.toml_file) + ".";
    const bool shadowed = target.matching_section &&
                          *target.matching_section != target.section_key;
    if (shadowed) {
        where += target.has_own_section
                     ? " That section is currently overridden by the earlier [\""
                     : " This plugin currently uses the [\"";
        where += *target.matching_section + "\"] section";
        where += target.has_own_section
                     ? ". Saving moves this plugin's section to the top of the file."
                     : ". The values below start from that section.";
    }
    gtk_grid_attach(GTK_GRID(grid), make_dim_label(where), 0, row++, 2, 1);

    // Plugin group
    GtkWidget* group_lbl = gtk_label_new("Plugin group:");
    gtk_label_set_xalign(GTK_LABEL(group_lbl), 0.0f);
    gtk_grid_attach(GTK_GRID(grid), group_lbl, 0, row, 1, 1);
    GtkWidget* group_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(group_entry), "(hosted individually)");
    gtk_widget_set_tooltip_text(group_entry,
        "Plugins with the same group name are hosted in a single process, so "
        "they can communicate with each other. They also share that process's "
        "environment variables.");
    gtk_widget_set_hexpand(group_entry, TRUE);
    if (opts.group) gtk_entry_set_text(GTK_ENTRY(group_entry), opts.group->c_str());
    gtk_grid_attach(GTK_GRID(grid), group_entry, 1, row++, 1, 1);

    // Editor and compatibility options
    GtkWidget* xembed_cb = make_option_check(grid, row,
        "Embed the editor using XEmbed",
        "Uncheck this to use the reparenting method instead. Try this if a "
        "plugin's editor doesn't show up, renders incorrectly or doesn't resize.",
        opts.editor_xembed);
    GtkWidget* popup_cb = make_option_check(grid, row,
        "Fix popup menus that close immediately",
        "For JUCE plugins whose menus open and close again right away with "
        "Wine 10 and later, such as Superior Drummer 3, EZdrummer 3 and Hofa "
        "plugins. Leave this off unless a plugin needs it: it also affects the "
        "plugin's other windows without a title bar, such as prompts with a "
        "text field.",
        opts.editor_popup_fix);
    GtkWidget* coord_cb = make_option_check(grid, row,
        "Editor coordinate hack",
        "Move the Wine window back to (0, 0) after every resize. Helps plugins "
        "that draw their GUI offset by the window's position on screen.",
        opts.editor_coordinate_hack);
    GtkWidget* dnd_cb = make_option_check(grid, row,
        "Force drag-and-drop support (REAPER)",
        "REAPER's FX window intercepts files dropped onto plugin editors. This "
        "strips drag-and-drop support from that window so the plugin gets them.",
        opts.editor_force_dnd);
    GtkWidget* scaling_cb = make_option_check(grid, row,
        "Disable host HiDPI scaling (VST3 and CLAP)",
        "Wine doesn't support fractional HiDPI scaling. Try this if the editor "
        "has black borders on a HiDPI display.",
        opts.editor_disable_host_scaling);
    GtkWidget* hide_daw_cb = make_option_check(grid, row,
        "Hide the DAW's name from the plugin",
        "Report a different host name to the plugin. Some plugins behave "
        "differently in specific DAWs.",
        opts.hide_daw);
    GtkWidget* prefer32_cb = nullptr;
    if (std::holds_alternative<Vst3Module>(plugin)) {
        prefer32_cb = make_option_check(grid, row,
            "Prefer the 32-bit version",
            "Use the 32-bit version of this VST3 plugin when the bundle "
            "contains both a 32-bit and a 64-bit version.",
            opts.vst3_prefer_32bit);
    }

    // Frame rate
    GtkWidget* fps_cb = gtk_check_button_new_with_label("Editor frame rate:");
    gtk_widget_set_tooltip_text(fps_cb,
        "How often Win32 events are handled, which is usually also the editor's "
        "refresh rate. Defaults to 60.");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(fps_cb), opts.frame_rate.has_value());
    gtk_grid_attach(GTK_GRID(grid), fps_cb, 0, row, 1, 1);
    GtkWidget* fps_spin = gtk_spin_button_new_with_range(1, 240, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(fps_spin), opts.frame_rate.value_or(60));
    gtk_widget_set_sensitive(fps_spin, opts.frame_rate.has_value());
    gtk_widget_set_halign(fps_spin, GTK_ALIGN_START);
    g_signal_connect(fps_cb, "toggled", G_CALLBACK(on_frame_rate_toggled), fps_spin);
    gtk_grid_attach(GTK_GRID(grid), fps_spin, 1, row++, 1, 1);

    // Environment variables
    GtkWidget* env_lbl = gtk_label_new("Wine environment variables:");
    gtk_label_set_xalign(GTK_LABEL(env_lbl), 0.0f);
    gtk_widget_set_margin_top(env_lbl, 6);
    gtk_grid_attach(GTK_GRID(grid), env_lbl, 0, row++, 2, 1);

    GtkWidget* env_tv = gtk_text_view_new();
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(env_tv), TRUE);
    std::string env_text;
    for (const auto& entry : opts.environment)
        env_text += entry + "\n";
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(env_tv)),
                             env_text.c_str(), -1);
    GtkWidget* env_scroll = wrap_in_scroll(env_tv);
    gtk_widget_set_size_request(env_scroll, -1, 90);
    gtk_widget_set_vexpand(env_scroll, TRUE);
    gtk_grid_attach(GTK_GRID(grid), env_scroll, 0, row++, 2, 1);
    gtk_grid_attach(GTK_GRID(grid),
        make_dim_label("One KEY=VALUE per line, for example "
                       "WINEDLLOVERRIDES=d3d11,dxgi=n,b"),
        0, row++, 2, 1);

    if (!opts.other.empty()) {
        std::string kept = "Other options in this section are kept as they are:";
        for (const auto& [key, value] : opts.other)
            kept += " " + key;
        gtk_grid_attach(GTK_GRID(grid), make_dim_label(kept), 0, row++, 2, 1);
    }

    GtkWidget* note = make_dim_label("Changes apply the next time the plugin is loaded.");
    gtk_widget_set_margin_top(note, 6);
    gtk_grid_attach(GTK_GRID(grid), note, 0, row++, 2, 1);

    gtk_widget_show_all(dlg);

    auto toggle = [](GtkWidget* cb) {
        return gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(cb)) == TRUE;
    };

    while (true) {
        const gint resp = gtk_dialog_run(GTK_DIALOG(dlg));
        try {
            if (resp == RESPONSE_RESET) {
                remove_plugin_options(target);
            } else if (resp == GTK_RESPONSE_ACCEPT) {
                const std::string group = gtk_entry_get_text(GTK_ENTRY(group_entry));
                opts.group = group.empty() ? std::nullopt
                                           : std::optional<std::string>(group);
                opts.editor_xembed               = toggle(xembed_cb);
                opts.editor_popup_fix            = toggle(popup_cb);
                opts.editor_coordinate_hack      = toggle(coord_cb);
                opts.editor_force_dnd            = toggle(dnd_cb);
                opts.editor_disable_host_scaling = toggle(scaling_cb);
                opts.hide_daw                    = toggle(hide_daw_cb);
                if (prefer32_cb)
                    opts.vst3_prefer_32bit = toggle(prefer32_cb);
                opts.frame_rate = toggle(fps_cb)
                    ? std::optional<double>(
                          gtk_spin_button_get_value(GTK_SPIN_BUTTON(fps_spin)))
                    : std::nullopt;

                GtkTextBuffer* buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(env_tv));
                GtkTextIter start, end;
                gtk_text_buffer_get_bounds(buf, &start, &end);
                gchar* text = gtk_text_buffer_get_text(buf, &start, &end, FALSE);
                std::istringstream lines(text);
                g_free(text);
                opts.environment.clear();
                for (std::string line; std::getline(lines, line);) {
                    const size_t first = line.find_first_not_of(" \t");
                    if (first == std::string::npos) continue;
                    line = line.substr(first, line.find_last_not_of(" \t") - first + 1);
                    if (const auto error = validate_environment_entry(line))
                        throw std::runtime_error(*error);
                    opts.environment.push_back(line);
                }

                write_plugin_options(target, opts);
            }
        } catch (const std::exception& e) {
            show_error(dlg, e.what());
            continue;
        }
        break;
    }
    gtk_widget_destroy(dlg);

    if (plugin_status_lbls == status_lbls)
        gtk_widget_set_visible(plugin_status_lbls.at(index),
                               has_custom_settings(plugin, config, files));
}

static void on_plugins_refresh(GtkButton*, gpointer data) {
    static_cast<AppWindow*>(data)->refresh_plugin_list();
}

static void on_plugin_configure(GtkButton*, gpointer data) {
    auto* win = static_cast<AppWindow*>(data);
    GtkListBoxRow* row = gtk_list_box_get_selected_row(GTK_LIST_BOX(win->plugins_list));
    if (!row) return;
    win->configure_plugin(GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(row), "plugin-index")));
}

static void on_plugin_row_activated(GtkListBox*, GtkListBoxRow* row, gpointer data) {
    auto* win = static_cast<AppWindow*>(data);
    win->configure_plugin(GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(row), "plugin-index")));
}

static void on_plugin_row_selected(GtkListBox*, GtkListBoxRow* row, gpointer data) {
    auto* win = static_cast<AppWindow*>(data);
    gtk_widget_set_sensitive(win->plugins_configure_btn, row != nullptr);
}

static void on_notebook_switch_page(GtkNotebook*, GtkWidget* page, guint, gpointer data) {
    auto* win = static_cast<AppWindow*>(data);
    if (page == win->plugins_tab && !win->plugins_loaded)
        win->refresh_plugin_list();
}

GtkWidget* AppWindow::build_plugins_tab() {
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_margin_top(box, 8);
    gtk_widget_set_margin_bottom(box, 8);
    gtk_widget_set_margin_start(box, 8);
    gtk_widget_set_margin_end(box, 8);

    GtkWidget* hint = gtk_label_new(
        "Per-plugin settings, such as Wine DLL overrides. These are stored in "
        "vstbridge.toml.");
    gtk_label_set_xalign(GTK_LABEL(hint), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
    gtk_widget_set_margin_bottom(hint, 6);
    gtk_box_pack_start(GTK_BOX(box), hint, FALSE, FALSE, 0);

    plugins_list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(plugins_list), GTK_SELECTION_SINGLE);
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(plugins_list), FALSE);
    g_signal_connect(plugins_list, "row-activated", G_CALLBACK(on_plugin_row_activated), this);
    g_signal_connect(plugins_list, "row-selected", G_CALLBACK(on_plugin_row_selected), this);
    gtk_box_pack_start(GTK_BOX(box), wrap_in_scroll(plugins_list), TRUE, TRUE, 0);

    GtkWidget* btn_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_margin_top(btn_row, 6);

    plugins_configure_btn = gtk_button_new_with_label("Configure...");
    gtk_widget_set_sensitive(plugins_configure_btn, FALSE);
    g_signal_connect(plugins_configure_btn, "clicked", G_CALLBACK(on_plugin_configure), this);
    gtk_box_pack_start(GTK_BOX(btn_row), plugins_configure_btn, FALSE, FALSE, 0);

    plugins_refresh_btn = gtk_button_new_with_label("Refresh");
    g_signal_connect(plugins_refresh_btn, "clicked", G_CALLBACK(on_plugins_refresh), this);
    gtk_box_pack_start(GTK_BOX(btn_row), plugins_refresh_btn, FALSE, FALSE, 0);

    plugins_spinner = gtk_spinner_new();
    gtk_widget_set_no_show_all(plugins_spinner, TRUE);
    gtk_box_pack_start(GTK_BOX(btn_row), plugins_spinner, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(box), btn_row, FALSE, FALSE, 0);
    plugins_tab = box;
    return box;
}

// ─── AppWindow::create / show_all ────────────────────────────────────────────

// The sync, status check and plugin scan run on threads that use the window,
// so quitting while one runs ends the process right away instead of tearing
// the window down underneath them
static gboolean on_window_delete(GtkWidget*, GdkEvent*, gpointer data) {
    auto* win = static_cast<AppWindow*>(data);
    if (!win->busy && !win->scanning)
        return FALSE;

    GtkWidget* dlg = gtk_message_dialog_new(
        GTK_WINDOW(win->window), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION,
        GTK_BUTTONS_YES_NO, "vstbridgectl is still working. Quit anyway?");
    gtk_message_dialog_format_secondary_text(
        GTK_MESSAGE_DIALOG(dlg),
        "A sync that's stopped partway is completed by the next sync.");
    const gint resp = gtk_dialog_run(GTK_DIALOG(dlg));
    gtk_widget_destroy(dlg);
    if (resp == GTK_RESPONSE_YES)
        _exit(0);
    return TRUE;
}

AppWindow* AppWindow::create() {
    auto* win = new AppWindow{};

    // Don't start with an empty config when it can't be read, since the next
    // change would then overwrite the user's file
    try {
        win->config = Config::read();
    } catch (const std::exception& e) {
        show_error(nullptr, std::string("Could not read vstbridgectl's configuration.\n\n") +
                                e.what());
        delete win;
        return nullptr;
    }

    win->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(win->window), "vstbridgectl");
    gtk_window_set_default_size(GTK_WINDOW(win->window), 720, 520);
    g_signal_connect(win->window, "destroy", G_CALLBACK(gtk_main_quit), nullptr);
    g_signal_connect(win->window, "delete-event", G_CALLBACK(on_window_delete), win);

    GtkWidget* notebook = gtk_notebook_new();

    auto add_tab = [&](const char* label, GtkWidget* content) {
        gtk_notebook_append_page(GTK_NOTEBOOK(notebook), content, gtk_label_new(label));
    };

    add_tab("Directories", win->build_directories_tab());
    add_tab("Sync",        win->build_sync_tab());
    add_tab("Status",      win->build_status_tab());
    add_tab("Settings",    win->build_settings_tab());
    add_tab("Blacklist",   win->build_blacklist_tab());
    add_tab("Plugins",     win->build_plugins_tab());
    // The plugin list needs a full scan, so it's only loaded once it's shown
    g_signal_connect(notebook, "switch-page", G_CALLBACK(on_notebook_switch_page), win);

    gtk_container_add(GTK_CONTAINER(win->window), notebook);

    win->refresh_dir_list();
    win->refresh_bl_list();
    win->refresh_settings();

    return win;
}

void AppWindow::show_all() {
    gtk_widget_show_all(window);
    // Spinners start hidden; show_all would have made them visible
    gtk_widget_hide(sync_spinner);
    gtk_widget_hide(status_spinner);
    gtk_widget_hide(plugins_spinner);
}
