#include <gtk/gtk.h>

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

#include "app_common.h"
#include "async_job.h"
#include "inject_flow.h"
#include "update_flow.h"
#include "x3d_icon.h"
#include "x3d_logo.h"

namespace {

struct Ui {
    x3d::AppState state;
    GtkWidget* window = nullptr;
    GtkWidget* status_label = nullptr;
    GtkWidget* meta_label = nullptr;
    GtkWidget* log_label = nullptr;
    GtkWidget* progress_label = nullptr;
    GtkWidget* inject_button = nullptr;
    GtkWidget* update_button = nullptr;
    GtkWidget* cursor = nullptr;
    guint anim_timer = 0;
    guint cursor_timer = 0;
    guint restart_timer = 0;
    bool restart_pending = false;
    bool auto_update_attempted = false;
    std::string local_cheat_version;
    std::shared_ptr<x3d::AsyncJob<updater::MenuUpdateResult>> update_job;
    std::shared_ptr<x3d::AsyncJob<x3d::InjectResult>> inject_job;
    std::shared_ptr<x3d::AsyncJob<x3d::StartupCheckResult>> check_job;
};

int g_argc = 0;
char** g_argv = nullptr;

void install_icon(GtkWindow* window);
void refresh_linux_icon_caches();

const char* kCss = R"CSS(
/* Override the desktop theme accent (MaterialYou/Breeze can be yellow/orange)
   so every derived GTK colour stays in the red/black palette. */
@define-color accent_color #ff1c1c;
@define-color accent_bg_color #ff1c1c;
@define-color accent_fg_color #040404;
@define-color theme_selected_bg_color #ff1c1c;
@define-color theme_selected_fg_color #ffffff;
@define-color theme_unfocused_selected_bg_color #b81414;
@define-color theme_unfocused_selected_fg_color #ffffff;

window#main-window {
    background-color: #040404;
    background-image: repeating-linear-gradient(
        to bottom,
        rgba(255, 255, 255, 0.020) 0px,
        rgba(255, 255, 255, 0.020) 1px,
        transparent 1px,
        transparent 3px
    );
    border: 1px solid #ff2424;
    box-shadow: inset 0 0 70px rgba(255, 0, 0, 0.10);
}

/* Client-side decorations must never inherit the system theme's rounded
   corners, shadows or accent-coloured frame. */
window#main-window.csd,
window#main-window.solid-csd {
    padding: 0;
    margin: 0;
    border-radius: 0;
    box-shadow: inset 0 0 70px rgba(255, 0, 0, 0.10);
}

/* No invisible compositor/CSD shadow margins: the red frame must touch the
   window edges on both X11 and Wayland. */
window#main-window decoration,
window#main-window.csd > decoration,
window#main-window.solid-csd > decoration {
    margin: 0;
    padding: 0;
    border: none;
    border-width: 0;
    border-radius: 0;
    box-shadow: none;
}

.titlebar {
    background-color: transparent;
    background-image: none;
    border: none;
    border-radius: 0;
    box-shadow: none;
    padding: 0;
    margin: 0;
    min-height: 0;
    color: #b33a3a;
}

window, label, button {
    font-family: "JetBrains Mono", "DejaVu Sans Mono", "Noto Sans Mono", monospace;
}

.titlebar-label {
    color: #b33a3a;
    font-size: 11px;
    font-weight: 600;
}

.win-btn {
    background-color: transparent;
    background-image: none;
    border: none;
    border-radius: 0;
    box-shadow: none;
    color: #b33a3a;
    font-size: 13px;
    font-weight: 700;
    padding: 0;
    margin: 0;
    min-width: 34px;
    min-height: 30px;
    text-shadow: none;
}

.win-btn:hover {
    background-color: #8f1414;
    color: #ffffff;
}

.win-btn:focus {
    outline: none;
    box-shadow: none;
}

.win-btn:active {
    background-color: #b81414;
    color: #ffffff;
}

.win-btn.close:hover {
    background-color: #ff2424;
    color: #050505;
}

.brand {
    color: #ff2424;
    font-size: 72px;
    font-weight: 800;
    text-shadow: 0 0 22px rgba(255, 32, 32, 0.75);
    margin-top: 0;
    margin-bottom: 0;
}

.subtitle {
    color: #c23a3a;
    font-size: 12px;
    font-weight: 500;
}

.cursor {
    color: #ff3030;
    font-size: 12px;
    font-weight: 700;
}

.host {
    font-size: 11px;
    font-weight: 700;
    text-shadow: 0 0 9px rgba(255, 32, 32, 0.40);
}

.sep {
    background-color: #5e0f0f;
    min-height: 1px;
    border: none;
    box-shadow: 0 0 8px rgba(255, 32, 32, 0.35);
}

.status-caption {
    color: #8a2a2a;
    font-size: 11px;
    font-weight: 600;
}

.status-ready {
    color: #ff3838;
    font-size: 11px;
    font-weight: 700;
}

.status-busy {
    color: #ffd0d0;
    font-size: 11px;
    font-weight: 700;
}

.meta {
    color: #7a2424;
    font-size: 11px;
    font-weight: 500;
}

.meta-alert {
    color: #ffffff;
    font-size: 11px;
    font-weight: 700;
    text-shadow: 0 0 8px rgba(255, 36, 36, 0.65);
}

.log-panel {
    background-color: #0b0505;
    border: 1px solid #4a0c0c;
    border-left: 3px solid #ff2424;
    box-shadow: inset 0 0 24px rgba(255, 0, 0, 0.06);
}

.log-label {
    color: #d43b3b;
    font-size: 12px;
}

.progress {
    color: #ff3030;
    font-size: 14px;
    font-weight: 700;
    text-shadow: 0 0 10px rgba(255, 32, 32, 0.5);
}

.action-btn {
    background-color: #0a0404;
    background-image: none;
    border: 2px solid #ff2424;
    border-radius: 0;
    box-shadow: none;
    color: #ff3030;
    font-size: 16px;
    font-weight: 800;
    padding: 12px 10px;
    text-shadow: none;
}

.action-btn:hover {
    background-color: #ff2424;
    border-color: #ff6a6a;
    color: #050505;
    box-shadow: 0 0 18px rgba(255, 36, 36, 0.45);
}

.action-btn:focus {
    outline: 1px solid #ff2424;
    outline-offset: -5px;
    box-shadow: none;
}

.action-btn:active {
    background-color: #b81414;
    border-color: #ff2424;
    color: #050505;
    box-shadow: none;
}

.action-btn:disabled {
    background-color: #0a0404;
    border-color: #5a1414;
    color: #6e2020;
    box-shadow: none;
}

.action-btn:backdrop {
    background-color: #0a0404;
    background-image: none;
    border-color: #ff2424;
    color: #ff3030;
}

.action-btn.running:disabled {
    border-color: #ff2424;
    color: #ff3838;
}

.action-btn.secondary {
    border-color: #a32222;
    color: #d43b3b;
}

.action-btn.secondary:hover {
    background-color: #d43b3b;
    border-color: #ff2424;
    color: #050505;
}

.footer {
    color: #6f2222;
    font-size: 10px;
    font-weight: 500;
}
)CSS";

void add_class(GtkWidget* widget, const char* name) {
    gtk_style_context_add_class(gtk_widget_get_style_context(widget), name);
}

void set_letter_spacing(GtkWidget* label, int spacing_px) {
    PangoAttrList* attrs = pango_attr_list_new();
    pango_attr_list_insert(attrs, pango_attr_letter_spacing_new(spacing_px * PANGO_SCALE));
    gtk_label_set_attributes(GTK_LABEL(label), attrs);
    pango_attr_list_unref(attrs);
}

std::string escape_markup(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (char c : in) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            default: out += c; break;
        }
    }
    return out;
}

const char* log_color(x3d::LogKind kind) {
    switch (kind) {
        case x3d::LogKind::Ok: return "#ff4a4a";
        case x3d::LogKind::Info: return "#c23a3a";
        case x3d::LogKind::Warn: return "#ffd0d0";
        case x3d::LogKind::Error: return "#ffffff";
    }
    return "#ff4a4a";
}

void set_button_text(GtkWidget* button, const char* text) {
    GtkWidget* label = gtk_bin_get_child(GTK_BIN(button));
    if (label && GTK_IS_LABEL(label)) {
        gtk_label_set_text(GTK_LABEL(label), text);
    }
}

void update_ui(Ui* ui) {
    const x3d::AppState& st = ui->state;

    std::string markup;
    for (std::size_t i = 0; i < st.logs.size(); ++i) {
        const x3d::LogLine& line = st.logs[i];
        markup += "<span foreground=\"";
        markup += log_color(line.kind);
        markup += "\">[";
        markup += escape_markup(line.tag);
        markup += "] ";
        markup += escape_markup(line.text);
        markup += "</span>";
        if (i + 1 < st.logs.size()) markup += "\n";
    }
    gtk_label_set_markup(GTK_LABEL(ui->log_label), markup.c_str());

    gtk_label_set_text(GTK_LABEL(ui->progress_label), st.progress_bar().c_str());

    const bool busy = st.busy() || ui->restart_pending;
    gtk_label_set_text(GTK_LABEL(ui->status_label),
                       ui->restart_pending ? "RESTARTING" : st.status_text().c_str());
    GtkStyleContext* status_css = gtk_widget_get_style_context(ui->status_label);
    gtk_style_context_remove_class(status_css, "status-ready");
    gtk_style_context_remove_class(status_css, "status-busy");
    gtk_style_context_add_class(status_css, busy ? "status-busy" : "status-ready");

    set_button_text(ui->inject_button, st.op == x3d::Op::Inject ? "INJECTING..." : "INJECT");
    set_button_text(ui->update_button, st.op == x3d::Op::Update ? "UPDATING..." : "UPDATE");

    GtkStyleContext* inject_css = gtk_widget_get_style_context(ui->inject_button);
    GtkStyleContext* update_css = gtk_widget_get_style_context(ui->update_button);
    gtk_style_context_remove_class(inject_css, "running");
    gtk_style_context_remove_class(update_css, "running");
    if (st.op == x3d::Op::Inject) gtk_style_context_add_class(inject_css, "running");
    if (st.op == x3d::Op::Update) gtk_style_context_add_class(update_css, "running");

    gtk_label_set_text(GTK_LABEL(ui->meta_label), st.meta_text().c_str());
    GtkStyleContext* meta_css = gtk_widget_get_style_context(ui->meta_label);
    gtk_style_context_remove_class(meta_css, "meta-alert");
    if (st.outdated) {
        gtk_style_context_add_class(meta_css, "meta-alert");
        gtk_widget_set_tooltip_text(ui->meta_label,
                                    "Cheat version differs from the latest GitHub release. Syncing cheat files (injector stays unchanged)...");
    } else {
        gtk_widget_set_tooltip_text(ui->meta_label, nullptr);
    }

    gtk_widget_set_sensitive(ui->inject_button, !busy);
    gtk_widget_set_sensitive(ui->update_button, !busy);

    gtk_widget_queue_draw(ui->window);
}

void restart_now(Ui* ui) {
    // Full restart: spawn a fresh detached process and exit this instance
    // completely (new PID, new GTK connection, updated binary + icon loaded).
    const std::string exe = updater::app_binary_path();
    if (exe.empty() || g_argc <= 0 || !g_argv || !g_argv[0]) {
        ui->restart_pending = false;
        ui->state.add_log(" !! ", x3d::LogKind::Error, "restart failed: invalid path");
        update_ui(ui);
        return;
    }

    int pipefd[2];
    if (::pipe(pipefd) != 0) {
        ui->restart_pending = false;
        ui->state.add_log(" !! ", x3d::LogKind::Error, "restart failed: pipe");
        update_ui(ui);
        return;
    }
    ::fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);

    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        ui->restart_pending = false;
        ui->state.add_log(" !! ", x3d::LogKind::Error, "restart failed: fork");
        update_ui(ui);
        return;
    }
    if (pid == 0) {
        ::close(pipefd[0]);
        ::setsid();
        ::execv(exe.c_str(), g_argv);
        ::execv(g_argv[0], g_argv);
        const int err = errno;
        (void)!::write(pipefd[1], &err, sizeof(err));
        ::_exit(127);
    }

    ::close(pipefd[1]);
    int child_errno = 0;
    ssize_t n = 0;
    do {
        n = ::read(pipefd[0], &child_errno, sizeof(child_errno));
    } while (n < 0 && errno == EINTR);
    ::close(pipefd[0]);

    if (n == 0) {
        // exec succeeded: the new process is running; leave GTK and exit.
        ui->restart_pending = false;
        gtk_main_quit();
        return;
    }

    ui->restart_pending = false;
    ui->state.add_log(" !! ", x3d::LogKind::Error, "restart failed: launch x3d");
    update_ui(ui);
}

void schedule_restart(Ui* ui) {
    if (ui->restart_pending) return;
    ui->restart_pending = true;
    update_ui(ui);
    if (ui->restart_timer == 0) {
        ui->restart_timer = g_timeout_add(700, [](gpointer data) -> gboolean {
            Ui* self = static_cast<Ui*>(data);
            self->restart_timer = 0;
            restart_now(self);
            return G_SOURCE_REMOVE;
        }, ui);
    }
}

void start_operation(Ui* ui, x3d::Op op, bool auto_mode = false) {
    if (ui->state.busy() || ui->restart_pending) return;
    ui->state.start(op);
    if (op == x3d::Op::Update) {
        const std::string local_app_version = ui->state.local_app_version;
        const std::string local_cheat_version = ui->local_cheat_version;
        ui->update_job = x3d::start_job<updater::MenuUpdateResult>(
            [local_app_version, local_cheat_version, auto_mode]() {
                return updater::update_everything(local_app_version, local_cheat_version,
                                                  !auto_mode);
            });
    } else if (op == x3d::Op::Inject) {
        ui->inject_job = x3d::start_job<x3d::InjectResult>([]() {
            return x3d::run_inject();
        });
    }
    update_ui(ui);
    if (ui->anim_timer == 0) {
        ui->anim_timer = g_timeout_add(28, [](gpointer data) -> gboolean {
            Ui* self = static_cast<Ui*>(data);
            bool restart = false;
            bool icon_updated = false;
            if (self->update_job) {
                updater::MenuUpdateResult result;
                if (x3d::poll_job(self->update_job, result)) {
                    self->update_job.reset();
                    if (result.cheat.ok) self->local_cheat_version = result.cheat.version;
                    icon_updated = result.icon.ok && result.icon.updated;
                    restart = x3d::apply_update_result(self->state, result);
                    if (icon_updated) {
                        install_icon(GTK_WINDOW(self->window));
                        refresh_linux_icon_caches();
                    }
                    if (restart) schedule_restart(self);
                }
            }
            if (self->inject_job) {
                x3d::InjectResult result;
                if (x3d::poll_job(self->inject_job, result)) {
                    self->inject_job.reset();
                    x3d::apply_inject_result(self->state, result);
                }
            }
            const bool still_running = self->state.tick();
            update_ui(self);
            if (!still_running) {
                self->anim_timer = 0;
                return G_SOURCE_REMOVE;
            }
            return G_SOURCE_CONTINUE;
        }, ui);
    }
}

void on_inject_clicked(GtkButton*, gpointer data) {
    start_operation(static_cast<Ui*>(data), x3d::Op::Inject);
}

void on_update_clicked(GtkButton*, gpointer data) {
    start_operation(static_cast<Ui*>(data), x3d::Op::Update);
}

gboolean on_titlebar_draw(GtkWidget* widget, cairo_t* cr, gpointer) {
    const int width = gtk_widget_get_allocated_width(widget);
    const int height = gtk_widget_get_allocated_height(widget);
    cairo_set_source_rgb(cr, 12.0 / 255.0, 4.0 / 255.0, 4.0 / 255.0);
    cairo_rectangle(cr, 0, 0, width, height - 1);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, 94.0 / 255.0, 15.0 / 255.0, 15.0 / 255.0);
    cairo_rectangle(cr, 0, height - 1, width, 1);
    cairo_fill(cr);
    return FALSE;
}

gboolean on_titlebar_press(GtkWidget*, GdkEventButton* event, gpointer data) {
    if (event->type == GDK_BUTTON_PRESS && event->button == 1) {
        gtk_window_begin_move_drag(GTK_WINDOW(data), static_cast<gint>(event->button),
                                   static_cast<gint>(event->x_root), static_cast<gint>(event->y_root),
                                   event->time);
        return TRUE;
    }
    return FALSE;
}

void on_minimize_clicked(GtkButton*, gpointer data) {
    gtk_window_iconify(GTK_WINDOW(data));
}

void on_close_clicked(GtkButton*, gpointer) {
    gtk_main_quit();
}

gboolean on_delete_event(GtkWidget*, GdkEvent*, gpointer) {
    gtk_main_quit();
    return FALSE;
}

gboolean on_cursor_tick(gpointer data) {
    Ui* ui = static_cast<Ui*>(data);
    if (ui->check_job) {
        x3d::StartupCheckResult result;
        if (x3d::poll_job(ui->check_job, result)) {
            ui->check_job.reset();
            const bool release_differs = result.update.ok && result.update.cheat_outdated;
            x3d::apply_startup_check(ui->state, result);
            if (!ui->auto_update_attempted && release_differs && !ui->state.busy() &&
                !ui->restart_pending) {
                ui->auto_update_attempted = true;
                start_operation(ui, x3d::Op::Update, true);
            }
            update_ui(ui);
        }
    }
    ui->state.cursor_on = !ui->state.cursor_on;
    gtk_widget_set_opacity(ui->cursor, ui->state.cursor_on ? 1.0 : 0.0);
    return G_SOURCE_CONTINUE;
}

GdkPixbuf* load_png_pixbuf(const unsigned char* data, unsigned int len) {
    GdkPixbufLoader* loader = gdk_pixbuf_loader_new();
    if (!loader) return nullptr;
    if (!gdk_pixbuf_loader_write(loader, data, len, nullptr)) {
        g_object_unref(loader);
        return nullptr;
    }
    gdk_pixbuf_loader_close(loader, nullptr);
    GdkPixbuf* pixbuf = gdk_pixbuf_loader_get_pixbuf(loader);
    if (pixbuf) g_object_ref(pixbuf);
    g_object_unref(loader);
    return pixbuf;
}

void install_icon(GtkWindow* window) {
    // Prefer the installed icon file so icon updates take effect, and fall
    // back to the emblem embedded in the binary (portable / fresh install).
    GdkPixbuf* pixbuf = gdk_pixbuf_new_from_file(updater::icon_path().c_str(), nullptr);
    if (!pixbuf) pixbuf = load_png_pixbuf(x3d_icon_png, x3d_icon_png_len);
    if (pixbuf) {
        gtk_window_set_default_icon(pixbuf);
        if (window) gtk_window_set_icon(window, pixbuf);
        g_object_unref(pixbuf);
    }
}

bool spawn_quiet(std::vector<std::string> args) {
    if (args.empty()) return false;
    gchar* exe = g_find_program_in_path(args[0].c_str());
    if (!exe) return false;
    std::vector<gchar*> argv;
    argv.reserve(args.size() + 1);
    argv.push_back(exe);
    for (std::size_t i = 1; i < args.size(); ++i) argv.push_back(args[i].data());
    argv.push_back(nullptr);
    GError* error = nullptr;
    const gboolean ok = g_spawn_async(nullptr, argv.data(), nullptr,
                                       static_cast<GSpawnFlags>(G_SPAWN_STDOUT_TO_DEV_NULL |
                                                                G_SPAWN_STDERR_TO_DEV_NULL),
                                       nullptr, nullptr, nullptr, &error);
    if (error) g_error_free(error);
    g_free(exe);
    return ok != FALSE;
}

std::string xdg_data_home_dir() {
    const char* xdg = std::getenv("XDG_DATA_HOME");
    std::string base = (xdg && *xdg) ? std::string(xdg) : std::string();
    if (base.empty()) {
        const char* home = std::getenv("HOME");
        base = (home && *home) ? (std::string(home) + "/.local/share") : ".";
    }
    while (base.size() > 1 && base.back() == '/') base.pop_back();
    return base;
}

void touch_file(const std::string& path) {
    ::utimensat(AT_FDCWD, path.c_str(), nullptr, 0);
}

void refresh_linux_icon_caches() {
    // Refresh desktop/menu icon caches so the updated x3d.png is picked up
    // everywhere (KDE Plasma, GNOME, XFCE, etc.).
    const std::string icon = updater::icon_path();
    const std::string suffix = "/256x256/apps/x3d.png";
    std::string hicolor;
    if (icon.size() > suffix.size() &&
        icon.compare(icon.size() - suffix.size(), suffix.size(), suffix) == 0) {
        hicolor = icon.substr(0, icon.size() - suffix.size());
    }
    if (!hicolor.empty()) {
        spawn_quiet({"gtk-update-icon-cache", "-f", "-t", hicolor});
    }
    const std::string data = xdg_data_home_dir();
    spawn_quiet({"update-desktop-database", data + "/applications"});
    touch_file(data + "/applications/x3d.desktop");
    if (const char* home = std::getenv("HOME")) {
        if (*home) touch_file(std::string(home) + "/Desktop/x3d.desktop");
    }
    gchar* sycoca6 = g_find_program_in_path("kbuildsycoca6");
    if (sycoca6) {
        g_free(sycoca6);
        spawn_quiet({"kbuildsycoca6"});
    } else {
        gchar* sycoca5 = g_find_program_in_path("kbuildsycoca5");
        if (sycoca5) {
            g_free(sycoca5);
            spawn_quiet({"kbuildsycoca5"});
        }
    }
}

GtkWidget* make_logo_image() {
    GtkWidget* fallback = gtk_label_new("x3d");
    add_class(fallback, "brand");
    if (GdkPixbuf* source = load_png_pixbuf(x3d_logo_png, x3d_logo_png_len)) {
        if (GdkPixbuf* scaled = gdk_pixbuf_scale_simple(source, x3d_logo_w, x3d_logo_h,
                                                        GDK_INTERP_BILINEAR)) {
            GtkWidget* image = gtk_image_new_from_pixbuf(scaled);
            g_object_unref(scaled);
            g_object_unref(source);
            gtk_widget_set_halign(image, GTK_ALIGN_CENTER);
            gtk_widget_set_size_request(image, x3d_logo_w, x3d_logo_h);
            return image;
        }
        g_object_unref(source);
    }
    gtk_widget_set_halign(fallback, GTK_ALIGN_CENTER);
    return fallback;
}

} // namespace

int main(int argc, char** argv) {
    g_set_prgname("x3d");
    g_set_application_name("x3d");
    gtk_init(&argc, &argv);
    g_argc = argc;
    g_argv = argv;

    // Ignore the system GTK theme variant; the app is always dark red/black.
    if (GtkSettings* settings = gtk_settings_get_default()) {
        g_object_set(settings, "gtk-application-prefer-dark-theme", TRUE, nullptr);
    }

    GtkCssProvider* css = gtk_css_provider_new();
    GError* css_error = nullptr;
    gtk_css_provider_load_from_data(css, kCss, -1, &css_error);
    if (css_error) {
        g_printerr("x3d css warning: %s\n", css_error->message);
        g_error_free(css_error);
    }
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(),
                                              GTK_STYLE_PROVIDER(css),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    Ui ui;

    // --- Window -----------------------------------------------------------
    ui.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_widget_set_name(ui.window, "main-window");
    gtk_window_set_title(GTK_WINDOW(ui.window), "x3d");
    gtk_window_set_resizable(GTK_WINDOW(ui.window), FALSE);
    gtk_window_set_default_size(GTK_WINDOW(ui.window), x3d::kWindowW, x3d::kWindowH);
    gtk_widget_set_size_request(ui.window, x3d::kWindowW, x3d::kWindowH);
    gtk_window_set_position(GTK_WINDOW(ui.window), GTK_WIN_POS_CENTER);
    gtk_window_set_role(GTK_WINDOW(ui.window), "x3d");
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(ui.window), FALSE);
    g_signal_connect(ui.window, "delete-event", G_CALLBACK(on_delete_event), nullptr);
    install_icon(GTK_WINDOW(ui.window));

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(ui.window), root);

    // --- Custom title bar --------------------------------------------------
    GtkWidget* titlebar = gtk_overlay_new();
    gtk_widget_set_size_request(titlebar, -1, 30);
    GtkWidget* title_bg = gtk_drawing_area_new();
    gtk_widget_set_size_request(title_bg, -1, 30);
    gtk_widget_add_events(title_bg, GDK_BUTTON_PRESS_MASK);
    g_signal_connect(title_bg, "draw", G_CALLBACK(on_titlebar_draw), nullptr);
    g_signal_connect(title_bg, "button-press-event", G_CALLBACK(on_titlebar_press), ui.window);
    gtk_container_add(GTK_CONTAINER(titlebar), title_bg);

    GtkWidget* title_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_halign(title_row, GTK_ALIGN_FILL);
    gtk_widget_set_valign(title_row, GTK_ALIGN_FILL);
    gtk_widget_set_hexpand(title_row, TRUE);
    gtk_overlay_add_overlay(GTK_OVERLAY(titlebar), title_row);
    // Make this our client-side title bar: GTK draws it itself on both X11 and
    // Wayland, so KWin/GNOME never adds a second, theme-coloured system bar.
    gtk_window_set_titlebar(GTK_WINDOW(ui.window), titlebar);

    GtkWidget* title_label = gtk_label_new("x3d://cs2  //  injector");
    add_class(title_label, "titlebar-label");
    gtk_widget_set_margin_start(title_label, 12);
    gtk_box_pack_start(GTK_BOX(title_row), title_label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(title_row), gtk_label_new(""), TRUE, TRUE, 0);

    GtkWidget* close_btn = gtk_button_new_with_label("X");
    add_class(close_btn, "win-btn");
    add_class(close_btn, "close");
    gtk_widget_set_valign(close_btn, GTK_ALIGN_FILL);
    gtk_widget_set_focus_on_click(close_btn, FALSE);
    g_signal_connect(close_btn, "clicked", G_CALLBACK(on_close_clicked), nullptr);
    gtk_box_pack_end(GTK_BOX(title_row), close_btn, FALSE, FALSE, 0);

    GtkWidget* min_btn = gtk_button_new_with_label("_");
    add_class(min_btn, "win-btn");
    gtk_widget_set_valign(min_btn, GTK_ALIGN_FILL);
    gtk_widget_set_focus_on_click(min_btn, FALSE);
    g_signal_connect(min_btn, "clicked", G_CALLBACK(on_minimize_clicked), ui.window);
    gtk_box_pack_end(GTK_BOX(title_row), min_btn, FALSE, FALSE, 0);

    // --- Content -----------------------------------------------------------
    GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_margin_start(content, 28);
    gtk_widget_set_margin_end(content, 28);
    gtk_widget_set_margin_top(content, 8);
    gtk_widget_set_margin_bottom(content, 12);
    gtk_box_pack_start(GTK_BOX(root), content, TRUE, TRUE, 0);

    GtkWidget* brand = make_logo_image();
    gtk_box_pack_start(GTK_BOX(content), brand, FALSE, FALSE, 0);

    GtkWidget* subtitle_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_widget_set_halign(subtitle_row, GTK_ALIGN_CENTER);
    GtkWidget* subtitle = gtk_label_new("root@x3d:~# cs2 injector");
    add_class(subtitle, "subtitle");
    gtk_box_pack_start(GTK_BOX(subtitle_row), subtitle, FALSE, FALSE, 0);
    ui.cursor = gtk_label_new("\xE2\x96\x88"); // U+2588 full block
    add_class(ui.cursor, "cursor");
    gtk_box_pack_start(GTK_BOX(subtitle_row), ui.cursor, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), subtitle_row, FALSE, FALSE, 0);

    const x3d::PlatformInfo& pinfo = x3d::platform_info();
    GtkWidget* host_label = gtk_label_new(nullptr);
    const std::string host_markup =
        "<span foreground=\"#9c2c2c\">HOST</span>"
        "<span foreground=\"#ff6a6a\"> // " + escape_markup(pinfo.host_line) + "</span>";
    gtk_label_set_markup(GTK_LABEL(host_label), host_markup.c_str());
    add_class(host_label, "host");
    gtk_widget_set_halign(host_label, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_top(host_label, 4);
    gtk_box_pack_start(GTK_BOX(content), host_label, FALSE, FALSE, 0);

    GtkWidget* sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    add_class(sep, "sep");
    gtk_widget_set_margin_top(sep, 6);
    gtk_widget_set_margin_bottom(sep, 0);
    gtk_box_pack_start(GTK_BOX(content), sep, FALSE, FALSE, 0);

    GtkWidget* status_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_margin_top(status_row, 6);
    gtk_widget_set_margin_bottom(status_row, 6);
    GtkWidget* status_caption = gtk_label_new("STATUS");
    add_class(status_caption, "status-caption");
    gtk_box_pack_start(GTK_BOX(status_row), status_caption, FALSE, FALSE, 0);
    ui.status_label = gtk_label_new("READY");
    add_class(ui.status_label, "status-ready");
    gtk_box_pack_start(GTK_BOX(status_row), ui.status_label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(status_row), gtk_label_new(""), TRUE, TRUE, 0);
    ui.meta_label = gtk_label_new(ui.state.meta_text().c_str());
    add_class(ui.meta_label, "meta");
    gtk_box_pack_end(GTK_BOX(status_row), ui.meta_label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), status_row, FALSE, FALSE, 0);

    GtkWidget* log_panel = gtk_event_box_new();
    add_class(log_panel, "log-panel");
    gtk_widget_set_size_request(log_panel, -1, 116);
    ui.log_label = gtk_label_new("");
    add_class(ui.log_label, "log-label");
    gtk_label_set_xalign(GTK_LABEL(ui.log_label), 0.0f);
    gtk_label_set_yalign(GTK_LABEL(ui.log_label), 0.0f);
    gtk_widget_set_margin_start(ui.log_label, 12);
    gtk_widget_set_margin_end(ui.log_label, 10);
    gtk_widget_set_margin_top(ui.log_label, 10);
    gtk_widget_set_margin_bottom(ui.log_label, 8);
    gtk_container_add(GTK_CONTAINER(log_panel), ui.log_label);
    gtk_box_pack_start(GTK_BOX(content), log_panel, FALSE, FALSE, 0);

    ui.progress_label = gtk_label_new("");
    add_class(ui.progress_label, "progress");
    gtk_widget_set_halign(ui.progress_label, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_top(ui.progress_label, 10);
    gtk_widget_set_margin_bottom(ui.progress_label, 8);
    gtk_box_pack_start(GTK_BOX(content), ui.progress_label, FALSE, FALSE, 0);

    GtkWidget* button_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
    ui.inject_button = gtk_button_new_with_label("INJECT");
    add_class(ui.inject_button, "action-btn");
    set_letter_spacing(gtk_bin_get_child(GTK_BIN(ui.inject_button)), 2);
    gtk_widget_set_size_request(ui.inject_button, -1, 52);
    g_signal_connect(ui.inject_button, "clicked", G_CALLBACK(on_inject_clicked), &ui);
    gtk_box_pack_start(GTK_BOX(button_row), ui.inject_button, TRUE, TRUE, 0);

    ui.update_button = gtk_button_new_with_label("UPDATE");
    add_class(ui.update_button, "action-btn");
    add_class(ui.update_button, "secondary");
    set_letter_spacing(gtk_bin_get_child(GTK_BIN(ui.update_button)), 2);
    gtk_widget_set_size_request(ui.update_button, 190, 52);
    g_signal_connect(ui.update_button, "clicked", G_CALLBACK(on_update_clicked), &ui);
    gtk_box_pack_start(GTK_BOX(button_row), ui.update_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), button_row, FALSE, FALSE, 0);

    GtkWidget* footer_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_margin_top(footer_row, 12);
    const std::string foot_left_text = std::string(x3d::kVersion) + " // offsets + inject";
    GtkWidget* foot_left = gtk_label_new(foot_left_text.c_str());
    add_class(foot_left, "footer");
    gtk_box_pack_start(GTK_BOX(footer_row), foot_left, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(footer_row), gtk_label_new(""), TRUE, TRUE, 0);
    const std::string foot_right_text = std::string("backend // ") + x3d::runtime_backend_label();
    GtkWidget* foot_right = gtk_label_new(foot_right_text.c_str());
    add_class(foot_right, "footer");
    gtk_box_pack_end(GTK_BOX(footer_row), foot_right, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), footer_row, FALSE, FALSE, 0);

    ui.state.local_app_version = x3d::kVersion;
    ui.local_cheat_version = updater::local_cheat_version(x3d::kCheatVersion);
    ui.check_job = x3d::start_job<x3d::StartupCheckResult>(
        [app_version = std::string(x3d::kVersion), local_version = ui.local_cheat_version]() {
            return x3d::run_startup_check(app_version, local_version);
        });
    update_ui(&ui);

    ui.cursor_timer = g_timeout_add(530, on_cursor_tick, &ui);
    g_signal_connect(ui.window, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer data) {
        Ui* self = static_cast<Ui*>(data);
        if (self->anim_timer != 0) {
            g_source_remove(self->anim_timer);
            self->anim_timer = 0;
        }
        if (self->cursor_timer != 0) {
            g_source_remove(self->cursor_timer);
            self->cursor_timer = 0;
        }
        if (self->restart_timer != 0) {
            g_source_remove(self->restart_timer);
            self->restart_timer = 0;
        }
        self->update_job.reset();
        self->check_job.reset();
        gtk_main_quit();
    }), &ui);

    gtk_widget_show_all(ui.window);
    gtk_main();
    return 0;
}
