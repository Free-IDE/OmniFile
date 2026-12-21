#include "desktop_drop_linux.h"
#include "desktop_drop.h"

#if defined(__linux__)

#include <fcntl.h>
#include <huxerui/app.h>
#include <gtk/gtk.h>
#include <memory>
#include <optional>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

// GNU C++ mode defines `linux` as a macro, which clashes with the SDK namespace.
#ifdef linux
#undef linux
#endif
#include <huxerui/linux/platform_registry.h>

namespace folio {
namespace {

using huxerui::File;
using huxerui::FileType;
using huxerui::Point;

struct DesktopLaunch {
  std::vector<File> startup;
  std::function<void(std::vector<File>)> handler;

  void Open(GFile** files, int count) {
    std::vector<File> paths;
    for (int i = 0; i < count; ++i) {
      if (auto* path = g_file_get_path(files[i])) {
        paths.emplace_back(path);
        g_free(path);
      }
    }
    // An empty activation requests a window. Unsupported URIs are not activations.
    if (paths.empty()) return;
    if (handler) handler(std::move(paths));
    else startup = std::move(paths);
  }
};

DesktopLaunch* launch = nullptr;

struct DropBatch {
  std::vector<File> files;
  DesktopDropKind kind = DesktopDropKind::File;
};

DropBatch ReadFileList(const GValue* value) {
  DropBatch batch;
  if (!value || !G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST)) return batch;
  auto* list = static_cast<GdkFileList*>(g_value_get_boxed(value));
  if (!list) return batch;

  bool has_file = false;
  bool has_directory = false;
  for (auto* item = gdk_file_list_get_files(list); item; item = item->next) {
    const std::unique_ptr<char, decltype(&g_free)> path(g_file_get_path(G_FILE(item->data)), g_free);
    if (!path || path.get()[0] != '/' || !g_utf8_validate(path.get(), -1, nullptr)) continue;
    struct stat info {};
    if (stat(path.get(), &info) != 0) continue;
    const bool directory = S_ISDIR(info.st_mode);
    if (!directory && !S_ISREG(info.st_mode)) continue;
    try {
      batch.files.emplace_back(path.get());
    } catch (const std::invalid_argument&) {
      continue;
    }
    has_file |= !directory;
    has_directory |= directory;
  }
  if (has_directory) batch.kind = has_file ? DesktopDropKind::Mixed : DesktopDropKind::Folder;
  return batch;
}

struct DropState {
  explicit DropState(DesktopDropCallbacks handlers) : callbacks(std::move(handlers)) {
    g_weak_ref_init(&target, nullptr);
  }
  ~DropState() { g_weak_ref_clear(&target); }

  void Leave() noexcept {
    if (!std::exchange(preview_shown, false) || !callbacks.leave) return;
    try {
      callbacks.leave();
    } catch (...) {
      // Never let exceptions cross the GTK signal boundary.
    }
  }

  void Reset() noexcept {
    point.reset();
    batch.reset();
    Leave();
  }

  GdkDragAction Hover(GtkDropTarget* controller) {
    const auto* value = gtk_drop_target_get_value(controller);
    auto* drop = gtk_drop_target_get_current_drop(controller);
    if (!installed || !point || !drop || !(gdk_drop_get_actions(drop) & GDK_ACTION_COPY)) {
      Leave();
      return {};
    }
    // GTK reads external drag data asynchronously. Advertise possible Copy while it loads.
    if (!value) return GDK_ACTION_COPY;
    if (!batch) batch = ReadFileList(value);
    if (batch->files.empty()) return {};
    if (!callbacks.hover) return GDK_ACTION_COPY;
    preview_shown = true;
    const bool accepted = callbacks.hover({*point, batch->kind, batch->files.size()});
    return accepted && installed ? GDK_ACTION_COPY : GdkDragAction{};
  }

  GWeakRef target;
  DesktopDropCallbacks callbacks;
  std::optional<Point> point;
  std::optional<DropBatch> batch;
  bool preview_shown = false;
  bool installed = true;
};

using StatePtr = std::shared_ptr<DropState>;

StatePtr SignalState(gpointer data) { return *static_cast<StatePtr*>(data); }

Point Position(double x, double y) { return {static_cast<float>(x), static_cast<float>(y)}; }

gboolean Accept(GtkDropTarget* target, GdkDrop* drop, gpointer data) noexcept {
  return SignalState(data)->installed && !gdk_drop_get_drag(drop) &&
         (gdk_drop_get_actions(drop) & GDK_ACTION_COPY) &&
         gdk_content_formats_match_gtype(gtk_drop_target_get_formats(target), gdk_drop_get_formats(drop)) ==
             GDK_TYPE_FILE_LIST;
}

GdkDragAction Hover(GtkDropTarget* target, double x, double y, gpointer data) noexcept {
  const auto state = SignalState(data);
  try {
    state->point = Position(x, y);
    return state->Hover(target);
  } catch (...) {
    state->Leave();
    return {};
  }
}

void ValueChanged(GtkDropTarget* target, GParamSpec*, gpointer data) noexcept {
  const auto state = SignalState(data);
  if (!gtk_drop_target_get_value(target)) {
    state->Reset();
    return;
  }
  auto* drop = gtk_drop_target_get_current_drop(target);
  if (!drop || !state->installed || !state->point) return;
  GdkDragAction action{};
  try {
    action = state->Hover(target);
  } catch (...) {
    state->Leave();
  }
  // Also update a stationary drag when GTK finishes preloading its data.
  if (state->installed && gtk_drop_target_get_current_drop(target) == drop) {
    gdk_drop_status(drop, action, action);
  }
}

void Leave(GtkDropTarget*, gpointer data) noexcept { SignalState(data)->Reset(); }

gboolean Drop(GtkDropTarget*, const GValue* value, double x, double y, gpointer data) noexcept {
  const auto state = SignalState(data);
  if (!state->installed) return FALSE;
  try {
    auto batch = ReadFileList(value);
    state->Reset();
    return state->installed && !batch.files.empty() && state->callbacks.drop(Position(x, y), std::move(batch.files));
  } catch (...) {
    state->Reset();
    return FALSE;
  }
}

gboolean RemoveController(gpointer data) noexcept {
  auto* controller = GTK_EVENT_CONTROLLER(data);
  if (auto* widget = gtk_event_controller_get_widget(controller)) {
    gtk_drop_target_reject(GTK_DROP_TARGET(controller));
    gtk_widget_remove_controller(widget, controller);
  }
  return G_SOURCE_REMOVE;
}

} // namespace

std::function<void()> InstallDesktopDrop(huxerui::WindowHandle window, DesktopDropCallbacks callbacks) {
  auto* native = huxerui::linux::GetPlatformWindow(window);
  auto* content = native ? gtk_window_get_child(native) : nullptr;
  if (!content || !callbacks.drop) return {};

  auto state = std::make_shared<DropState>(std::move(callbacks));
  auto signal_state = std::make_unique<StatePtr>(state);
  std::function<void()> cleanup = [state] {
    if (!std::exchange(state->installed, false)) return;
    state->Reset();
    if (auto* controller = g_weak_ref_get(&state->target)) {
      // Cleanup may run inside a callback. Let GTK finish processing the current signal first.
      g_idle_add_full(G_PRIORITY_HIGH_IDLE, RemoveController, controller, g_object_unref);
    }
  };

  // GTK's content-widget coordinates match HuxerUI window DIPs, including on HiDPI displays.
  auto* target = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
  g_weak_ref_set(&state->target, G_OBJECT(target));
  gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(target), GTK_PHASE_CAPTURE);
  gtk_drop_target_set_preload(target, TRUE);
  auto* data = signal_state.release();
  g_object_set_data_full(G_OBJECT(target), "folio-linux-drop-state", data,
                         +[](gpointer ptr) { delete static_cast<StatePtr*>(ptr); });
  g_signal_connect(target, "accept", G_CALLBACK(Accept), data);
  g_signal_connect(target, "enter", G_CALLBACK(Hover), data);
  g_signal_connect(target, "motion", G_CALLBACK(Hover), data);
  g_signal_connect(target, "notify::value", G_CALLBACK(ValueChanged), data);
  g_signal_connect(target, "leave", G_CALLBACK(Leave), data);
  g_signal_connect(target, "drop", G_CALLBACK(Drop), data);
  gtk_widget_add_controller(content, GTK_EVENT_CONTROLLER(target));
  return cleanup;
}

void OnDesktopOpen(std::function<void(std::vector<File>)> handler) {
  if (!launch) return;
  launch->handler = std::move(handler);
  if (!launch->startup.empty()) launch->handler(std::move(launch->startup));
}

int RunLinuxDesktop(int argc, char* argv[]) {
  // HuxerUI's Linux entry point takes no argv. Use GIO for local paths and URI
  // conversion, and forward subsequent icon drops to the same desktop session.
  DesktopLaunch state;
  auto* app = g_application_new("org.omnifile.Viewer", G_APPLICATION_HANDLES_OPEN);
  g_signal_connect(app, "open", G_CALLBACK(+[](GApplication*, GFile** files, int n, const char*, gpointer data) {
    static_cast<DesktopLaunch*>(data)->Open(files, n);
  }), &state);
  g_signal_connect(app, "activate", G_CALLBACK(+[](GApplication*, gpointer data) {
    auto& current = *static_cast<DesktopLaunch*>(data);
    if (current.handler) current.handler({});
  }), &state);
  const bool registered = g_application_register(app, nullptr, nullptr);
  const bool remote = registered && g_application_get_is_remote(app);
  std::vector<GFile*> files;
  for (int i = 1; i < argc; ++i) files.push_back(g_file_new_for_commandline_arg(argv[i]));
  if (!files.empty()) {
    if (remote) g_application_open(app, files.data(), files.size(), "");
    else state.Open(files.data(), files.size());
  } else if (remote) {
    g_application_activate(app);
  }
  for (auto* file : files) g_object_unref(file);
  int result = 0;
  if (remote) {
    g_dbus_connection_flush_sync(g_application_get_dbus_connection(app), nullptr, nullptr);
  } else {
    launch = &state;
    result = huxerui::RunApplication();
    launch = nullptr;
  }
  g_object_unref(app);
  return result;
}

bool DesktopDropCanWrite(const File& file, FileType type) {
  if (type != FileType::File && type != FileType::Directory) return false;
  const auto path = file.Path();
  const bool directory = type == FileType::Directory;
  return faccessat(AT_FDCWD, path.c_str(), directory ? W_OK | X_OK : W_OK, AT_EACCESS) == 0;
}

std::optional<bool> PointerOutsideDesktopWindows(const std::vector<huxerui::WindowHandle>& windows) {
  auto* display = gdk_display_get_default();
  auto* seat = display ? gdk_display_get_default_seat(display) : nullptr;
  auto* pointer = seat ? gdk_seat_get_pointer(seat) : nullptr;
  if (!pointer) return std::nullopt;

  // A drag grab can still report the source surface after crossing its edge.
  // Query the device in each mapped window's own logical coordinates.
  bool checked = false;
  for (const auto& handle : windows) {
    auto* window = huxerui::linux::GetPlatformWindow(handle);
    if (!window || !gtk_widget_get_mapped(GTK_WIDGET(window))) continue;
    auto* surface = gtk_native_get_surface(GTK_NATIVE(window));
    if (!surface) continue;
    checked = true;
    double x = 0, y = 0;
    if (gdk_surface_get_device_position(surface, pointer, &x, &y, nullptr) &&
        x >= 0 && y >= 0 && x < gdk_surface_get_width(surface) && y < gdk_surface_get_height(surface)) {
      return false;
    }
  }
  if (!checked) return std::nullopt;
  return true;
}

} // namespace folio
#endif
