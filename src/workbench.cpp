#include "command_target.h"
#include "document_content.h"
#include "workbench.h"
#include "workbench_metrics.h"
#include "top_bar.h"
#include "../plugin-sdk/freeide_top_bar.h"
#include <cmath>
#include "source_save.h"
#include "source_highlight.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <cstdio>
#include <exception>
#include <chrono>
#include <cstdint>
#include <limits>
#include <set>
#include <utility>
#include <variant>

#include "app_resources.h"
#include "appearance.h"
#include "browser.h"
#include "command_palette.h"
#include "desktop_drop.h"
#if defined(_WIN32)
#include "tab_drag_preview_windows.h"
#endif
#include "drop_copy.h"
#include "drop_feedback.h"
#include "file_open.h"
#include "file_plugins.h"
#include "editor_plugins.h"
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
#include <freeide_preview_actions.h>
#endif
#include "project_panel_layout.h"
#ifdef FREEIDE_HAS_BUILTIN_TERMINAL
#include "../plugins/terminal/terminal_plugin.h"
#include <freeide_tool_focus.h>
#endif
#ifdef FREEIDE_HAS_BUILTIN_LSP
#include "../plugins/lsp/builtin.h"
#endif
#ifdef FREEIDE_HAS_PLUGINKIT
#include <array>
#include <random>
#include "panel_file_targets.h"
#include "plugin_install_ui.h"
#include "web_url.h"
#include <freeide_file_handler.h>
#endif
#include "labels.h"
#include "notification_bubble.h"
#include "settings.h"
#include "workspace_store.h"

using namespace huxerui;
using namespace std::chrono_literals;
namespace ce = huxerui::codeeditor;

View App();

namespace l10n = app::strings;

namespace folio {
namespace {

using DocumentId = std::uint64_t;

std::string UniqueName(std::string_view prefix) {
  static std::atomic<unsigned> serial{0};
  return std::string(prefix) + std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) +
      "-" + std::to_string(serial.fetch_add(1, std::memory_order_relaxed));
}

std::string LowerAscii(std::string_view text) {
  std::string lower(text);
  for (auto& c : lower) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
  }
  return lower;
}

bool IsPluginArchiveName(std::string_view name) {
  const auto lower = LowerAscii(name);
  return lower.ends_with(".hpk") || lower.ends_with(".zip");
}

std::string_view SourceLanguageFor(std::string_view name) {
  static constexpr std::pair<std::string_view, std::string_view> languages[]{
      {"c", "c"}, {"h", "c"}, {"cc", "cpp"}, {"cpp", "cpp"}, {"cxx", "cpp"}, {"hpp", "cpp"},
      {"cs", "csharp"}, {"css", "css"}, {"go", "go"}, {"html", "html"}, {"java", "java"},
      {"js", "javascript"}, {"ts", "typescript"}, {"kt", "kotlin"}, {"py", "python"}, {"rs", "rust"},
      {"sh", "shell"}, {"sql", "sql"}, {"swift", "swift"}, {"yaml", "yaml"}, {"yml", "yaml"}, {"lua", "lua"},
      {"json", "json"}, {"svg", "xml"}, {"md", "markdown"}, {"markdown", "markdown"},
  };
  const auto dot = name.rfind('.');
  if (dot == name.npos) return {};
  const auto extension = LowerAscii(name.substr(dot + 1));
  for (const auto& [suffix, language] : languages) {
    if (extension == suffix) return language;
  }
  return {};
}

Task<std::optional<File>> LocalIdentity(FileSource source) {
  const auto local = source.AsFile();
  if (!local) co_return std::nullopt;
  co_return co_await RunWorker([](File file) {
    const auto path = file.Path();
    std::error_code error;
    const auto resolved = std::filesystem::canonical(std::filesystem::path(std::u8string_view(
        reinterpret_cast<const char8_t*>(path.data()), path.size())), error);
    return error ? file : File(resolved.generic_u8string());
  }, *local);
}

Task<IoResult<FileSource>> FindChild(FileSource directory, std::string name, FileType type) {
  auto children = co_await directory.ListChildrenAsync();
  if (!children.Succeeded()) co_return IoResult<FileSource>::Failure(children.Error());
  for (auto& child : children.Value()) {
    if (child.Type() == type && child.Name() == name) co_return IoResult<FileSource>::Success(std::move(child));
  }
  co_return IoResult<FileSource>::Failure({IoErrorCode::NotFound, "Missing " + name});
}

struct FolderFile {
  FileSource file;
  FileSource parent;
};

Task<IoResult<FolderFile>> FindFolderFile(FileSource directory, std::vector<std::string> path) {
  const auto root = co_await LocalIdentity(directory);
  for (std::size_t index = 0; index < path.size(); ++index) {
    const bool last = index + 1 == path.size();
    auto child = co_await FindChild(directory, path[index], last ? FileType::File : FileType::Directory);
    if (!child.Succeeded()) co_return IoResult<FolderFile>::Failure(child.Error());
    if (root) {
      auto local = co_await LocalIdentity(child.Value());
      if (local) {
        for (local = local->Parent(); local && local != root; local = local->Parent()) {}
        if (!local) co_return IoResult<FolderFile>::Failure({IoErrorCode::Unsupported, "The path leaves its folder"});
      }
    }
    if (last) co_return IoResult<FolderFile>::Success({std::move(child.Value()), std::move(directory)});
    directory = std::move(child.Value());
  }
  co_return IoResult<FolderFile>::Failure({IoErrorCode::NotFound, "No file was specified"});
}

struct DocumentFile {
  FileSource reference;
  std::optional<FileSource> directory;
  std::optional<File> identity;

  std::string Name() const { return reference.Name(); }
};

using Target = std::shared_ptr<DocumentFile>;

bool SameFile(const Target& first, const Target& second) {
  return first == second || (first->identity && first->identity == second->identity);
}

std::string LocationLabel(const DocumentFile& file) {
  if (const auto local = file.reference.AsFile()) {
    return local->Path();
  }
  return file.directory ? file.directory->Name() + "/" + file.reference.Name() : file.reference.Name();
}

struct SavedDocument {
  Target target;
  TextSnapshot::Ptr content;
  bool plugin_preview = false;
};

struct FolderEntry;
using Entry = std::shared_ptr<FolderEntry>;

struct PreviewMount;
struct DocumentTab {
  DocumentId id;
  std::string draft_name;
  DocumentContent content;
  State<std::shared_ptr<const Comparison>> comparison{std::shared_ptr<const Comparison>{}};
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
  State<std::string> preview_provider{std::string{}};
  State<std::weak_ptr<PreviewMount>> preview_mount{std::weak_ptr<PreviewMount>{}};
#endif
  State<std::shared_ptr<const SavedDocument>> saved;
  State<Entry> source_folder{Entry{}};
  State<bool> loading{false};
  State<bool> saving{false};
  State<FindPanelState> find{FindPanelState{}};
  State<std::string> status{std::string{}};
  std::shared_ptr<EditorStatusSource> status_source = std::make_shared<EditorStatusSource>();
  State<std::optional<WorkspaceTabRecord>> unresolved{std::nullopt};
  std::vector<std::string> source_relative;
  DocumentTab(DocumentId id, std::string name, std::string text, std::shared_ptr<const SavedDocument> original)
      : id(id), draft_name(std::move(name)),
        content(original ? original->content : TextSnapshot::Create(std::move(text))),
        saved(std::move(original)) {}

  std::string Name() const {
    if (const auto& diff = comparison.Get()) return std::filesystem::path(diff->filename).filename().string();
    const auto& original = saved.Get();
    return original ? original->target->Name() : draft_name;
  }

  bool Dirty() const {
    if (const auto& diff = comparison.Get()) return content.Dirty(diff->initial);
    const auto& original = saved.Get();
    return content.Dirty(original ? original->content : nullptr);
  }

  bool Busy() const { return loading.Get() || saving.Get(); }
  bool IsReadOnly() const { return comparison.Get() || (saved.Get() && saved.Get()->plugin_preview); }
};

using Tab = std::shared_ptr<DocumentTab>;

enum class FolderLoad { Unloaded, Loading, Loaded, Failed };

struct FolderEntry {
  std::uint64_t id;
  std::string name;
  std::optional<FileSource> directory;
  Target file;
  std::optional<File> identity;
  State<bool> expanded{false};
  State<FolderLoad> load{FolderLoad::Unloaded};
  State<std::vector<Entry>> children{std::vector<Entry>{}};
  State<std::string> error{std::string{}};
  std::uint64_t load_generation = 0;
  std::weak_ptr<FolderEntry> parent;
  State<std::optional<WorkspaceFolderRecord>> unresolved{std::nullopt};
  State<bool> mounted{true};
  std::string recent_id;
};

struct FolderDocumentLocation {
  Entry root;
  std::vector<std::string> path;
};

FolderDocumentLocation FolderLocation(Entry folder, std::string name) {
  std::vector<std::string> path{std::move(name)};
  if (folder) {
    while (auto parent = folder->parent.lock()) {
      path.push_back(folder->name);
      folder = std::move(parent);
    }
    std::ranges::reverse(path);
  }
  return {std::move(folder), std::move(path)};
}

FolderDocumentLocation TabFolderLocation(const Tab& tab, const Target& target) {
  auto location = FolderLocation(tab->source_folder.Get(), target->reference.Name());
  if (location.root && !tab->source_relative.empty()) {
    location.path = tab->source_relative;
  }
  return location;
}

struct RecentItem {
  WorkspaceRecentRecord record;
  Target target;
  std::optional<FileSource> directory;
};

using Recent = std::shared_ptr<RecentItem>;

struct CloseRequest {
  Tab tab;
  bool waiting = true;
};

constexpr float default_sidebar_width = 260.0F;

struct PaneSizes {
  Frame sidebar{.width = default_sidebar_width, .min_width = 180.0F, .max_width = 420.0F};
  Grow sidebar_grow{0.0F};
  Frame right_panel{.width = default_sidebar_width, .min_width = 180.0F, .max_width = 280.0F};
  Grow right_panel_grow{0.0F};
  Frame bottom_panel{.height = default_bottom_panel_height, .min_height = min_bottom_panel_height,
                     .max_height = max_bottom_panel_height};
  Frame documents{.min_width = 160.0F};
  Grow documents_grow{1.0F};
  bool operator==(const PaneSizes&) const = default;
};

std::string PanelId(DocumentId id) { return std::to_string(id); }

std::string FirstSelectedPanel(const DockTree& tree) {
  if (!tree.Selected().empty()) return std::string(tree.Selected());
  return tree.Children().empty() ? std::string{} : FirstSelectedPanel(tree.Children().front());
}

const DockTree* PanelGroup(const DockTree& tree, std::string_view id) {
  if (std::ranges::find(tree.Panels(), id) != tree.Panels().end()) return &tree;
  for (const auto& child : tree.Children()) {
    if (const auto* result = PanelGroup(child, id)) return result;
  }
  return nullptr;
}

#ifdef FREEIDE_HAS_BUILTIN_TERMINAL
constexpr std::string_view builtin_terminal_panel_id = "freeide.builtin-terminal";

// A window owns its built-in tool independently of the panel's mounted view.
struct TerminalWindowService {
  std::shared_ptr<freeide::plugins::ToolWindow> tool;
  View content;
  State<bool> visible{false};
  bool close_requested = false;
  bool focused = false;
  bool closing = false;

  void Show() {
    if (close_requested || closing) return;
    if (!tool) {
      auto created = freeide::plugins::CreateTerminalTool();
      auto view = created->Content();
      tool = std::move(created);
      content = std::move(view);
    }
    if (!visible.Get()) visible = true;
  }

  Task<void> CloseAsync() {
    if (std::exchange(closing, true)) co_return;
    visible = false;
    std::exception_ptr failure;
    try {
      if (tool) co_await tool->CloseAsync();
    } catch (...) {
      failure = std::current_exception();
    }
    content = {};
    tool.reset();
    if (failure) std::rethrow_exception(failure);
  }
};
#endif

struct Workspace {
  std::string id = UniqueName("window-");
  std::optional<WindowHandle> window;
  State<std::vector<Tab>> tabs{std::vector<Tab>{}};
  State<DocumentId> selected{0};
  State<DockTree> editors{DockTree{}};
  State<std::vector<Entry>> folders{std::vector<Entry>{}};
  State<std::uint64_t> active_project{0};
  State<bool> files_open{true};
  State<bool> recents_open{true};
  State<bool> sidebar_visible{true};
  State<bool> drawer_open{false};
  State<PaneSizes> pane_sizes{PaneSizes{}};
  State<std::string> left_panel{std::string{}};
  State<std::string> right_panel{std::string{}};
  State<std::string> bottom_panel{std::string{}};
#ifdef FREEIDE_HAS_PLUGINKIT
  State<PanelFileTargets> panel_files{PanelFileTargets{}};
#endif
  State<bool> prefer_right_panel{false};
  State<bool> picking{false};
  State<bool> showing_open_issues{false};
  State<std::shared_ptr<CloseRequest>> closing{std::shared_ptr<CloseRequest>{}};
  State<std::string> status{std::string{}};
  std::shared_ptr<DropLayout> drop_layout = std::make_shared<DropLayout>();
  State<std::optional<DropFeedback>> drop_feedback{std::nullopt};
  bool detached = false;
  std::vector<File> startup_paths;
  bool allow_close = false;
  bool palette_open = false;
  State<bool> restoring{false};
  std::uint64_t next_entry = 0;

  Tab Selected() const {
    const auto id = selected.Get();
    const auto& open = tabs.Get();
    const auto found = std::ranges::find_if(open, [id](const Tab& tab) { return tab->id == id; });
    return found == open.end() ? nullptr : *found;
  }

  Tab Panel(std::string_view panel) const {
    const auto& open = tabs.Get();
    const auto it = std::ranges::find_if(open, [panel](const Tab& tab) { return PanelId(tab->id) == panel; });
    return it == open.end() ? Tab{} : *it;
  }

  void SelectTab(const Tab& tab) const {
    const auto panel = PanelId(tab->id);
    if (editors->Contains(panel)) editors = editors->Select(panel);
    selected = tab->id;
    auto root = tab->source_folder.Get();
    while (root && !root->parent.expired()) root = root->parent.lock();
    if (root && root->mounted.Get()) active_project = root->id;
  }

  void DockTab(const Tab& tab, DocumentId anchor, DockPlacement placement) const {
    const auto panel = PanelId(tab->id);
    auto target = PanelId(anchor);
    const auto& tree = editors.Get();
    if (!tree.Contains(target)) target = FirstSelectedPanel(tree);
    editors = target.empty() ? DockTree::Tabs({panel}) : tree.Dock(panel, target, placement);
    SelectTab(tab);
  }

  void PruneFolders() const {
    folders.Update([&](auto& roots) {
      std::erase_if(roots, [&](const Entry& root) {
        return !root->mounted.Get() && std::ranges::none_of(tabs.Get(), [&](const Tab& tab) {
          if (const auto& pending = tab->unresolved.Get()) {
            return pending->folder == root->id;
          }
          auto folder = tab->source_folder.Get();
          while (folder && folder != root) {
            folder = folder->parent.lock();
          }
          return folder == root;
        });
      });
    });
  }
};

struct EditorTabDrag {
  std::weak_ptr<Workspace> source;
  DocumentId document;
};

struct FolioState {
  std::shared_ptr<SettingsStore> settings;
#ifdef FREEIDE_HAS_PLUGINKIT
  std::shared_ptr<FilePlugins> file_plugins;
  std::string file_plugins_error;
  State<PluginInstallStatus> plugin_install_status{PluginInstallStatus{}};
#endif
  std::shared_ptr<WorkspaceStore> store;
  std::optional<File> temporary_directory;
  std::vector<WorkspaceWindowRecord> restore_windows;
  std::optional<WorkspaceWindowRecord> installing;
  std::shared_ptr<Workspace> installing_workspace;
  State<std::optional<DocumentId>> dragging_tab{std::nullopt};
  std::optional<EditorTabDrag> tab_drag;
  std::optional<std::pair<std::weak_ptr<Workspace>, DropHit>> tab_destination;
  std::function<void()> close_tab_preview;
  State<std::size_t> restoring{0};
  State<std::vector<Recent>> recent{std::vector<Recent>{}};
  State<std::vector<File>> pending_paths{std::vector<File>{}};
  State<std::vector<Target>> pending_files{std::vector<Target>{}};
  std::vector<std::weak_ptr<Workspace>> windows;
  State<std::uint64_t> window_revision{0};
  DocumentId next_document = 0;
  unsigned next_draft = 0;

  WorkspaceLocation Location(const FileSource& source) const {
    const auto file = source.AsFile();
    for (auto parent = file; parent; parent = parent->Parent()) {
      if (parent == temporary_directory) {
        return {};
      }
    }
    return {file ? file->Path() : std::string{}, source.CanWrite()};
  }

  void Persist(const Workspace& workspace, bool activate = false) const {
    WorkspaceWindowRecord window{
        .id = workspace.id, .selected = workspace.selected.Get(),
        .sidebar_width = workspace.pane_sizes->sidebar.width.value_or(default_sidebar_width),
        .sidebar_visible = workspace.sidebar_visible.Get(),
        .files_open = workspace.files_open.Get(), .recents_open = workspace.recents_open.Get(),
        .left_panel = workspace.left_panel.Get(), .right_panel = workspace.right_panel.Get(),
        .right_panel_width = workspace.pane_sizes->right_panel.width.value_or(default_sidebar_width),
        .bottom_panel = workspace.bottom_panel.Get(),
        .bottom_panel_height = workspace.pane_sizes->bottom_panel.height.value_or(default_bottom_panel_height),
    };
    for (const auto& folder : workspace.folders.Get()) {
      if (const auto& unresolved = folder->unresolved.Get()) {
        window.folders.push_back(*unresolved);
      } else if (folder->directory) {
        window.folders.push_back({folder->id, folder->name, Location(*folder->directory), folder->recent_id});
      }
    }
    for (const auto& tab : workspace.tabs.Get()) {
      if (const auto& unresolved = tab->unresolved.Get()) {
        window.tabs.push_back(*unresolved);
        continue;
      }
      const auto& original = tab->saved.Get();
      if (!original) {
        continue;
      }
      WorkspaceTabRecord record{.id = tab->id, .name = tab->Name(), .location = Location(original->target->reference)};
      auto location = TabFolderLocation(tab, original->target);
      if (location.root) {
        if (std::ranges::find(window.folders, location.root->id, &WorkspaceFolderRecord::id) != window.folders.end()) {
          record.folder = location.root->id;
          record.relative = std::move(location.path);
        }
      }
      window.tabs.push_back(std::move(record));
    }
    std::erase_if(window.folders, [&](const WorkspaceFolderRecord& folder) {
      return std::ranges::none_of(window.tabs, [&](const WorkspaceTabRecord& tab) { return tab.folder == folder.id; });
    });
    if (std::ranges::find(window.tabs, window.selected, &WorkspaceTabRecord::id) == window.tabs.end()) {
      window.selected = window.tabs.empty() ? 0 : window.tabs.front().id;
    }
    auto record = store->Get();
    const auto saved = std::ranges::find(record.windows, window.id, &WorkspaceWindowRecord::id);
    if (saved == record.windows.end()) {
      record.windows.push_back(std::move(window));
    } else {
      *saved = std::move(window);
    }
    if (activate || record.active_window.empty()) {
      record.active_window = workspace.id;
    }
    store->Set(std::move(record));
  }

  void Forget(const Workspace& workspace) const {
    auto record = store->Get();
    std::erase_if(record.windows, [&](const WorkspaceWindowRecord& window) { return window.id == workspace.id; });
    if (record.active_window == workspace.id) {
      record.active_window = record.windows.empty() ? std::string{} : record.windows.back().id;
    }
    store->Set(std::move(record));
  }

  void QueueActivation(const ApplicationActivation& activation) {
    if (const auto* files = std::get_if<FileActivation>(&activation)) {
      pending_files.Update([&](auto& pending) {
        for (const auto& file : files->files) {
          if (file.Type() == FileType::File) {
            pending.push_back(std::make_shared<DocumentFile>(DocumentFile{file, {}, {}}));
          }
        }
      });
    }
  }

  std::shared_ptr<Workspace> ActivationWindow() const {
    std::shared_ptr<Workspace> first;
    for (const auto& weak : windows) {
      const auto owner = weak.lock();
      if (!owner || !owner->window || !owner->window->IsOpen()) {
        continue;
      }
      if (owner->window->LifecycleState() == WindowLifecycleState::Active) {
        return owner;
      }
      if (!first) {
        first = owner;
      }
    }
    return first;
  }

  void PersistRecent() const {
    auto saved = store->Get();
    saved.recent.clear();
    for (const auto& item : recent.Get()) {
      saved.recent.push_back(item->record);
    }
    store->Set(std::move(saved));
  }

  std::string Remember(RecentItem item) const {
    recent.Update([&](auto& entries) {
      std::erase_if(entries, [&](const Recent& existing) {
        const auto& prior = existing->record;
        const auto& current = item.record;
        const bool same = (!current.id.empty() && current.id == prior.id) ||
            (current.kind == prior.kind && !current.location.path.empty() && current.location.path == prior.location.path) ||
            (item.target && existing->target && SameFile(item.target, existing->target));
        if (same && item.record.id.empty()) {
          item.record.id = prior.id;
        }
        return same;
      });
      if (item.record.id.empty()) {
        item.record.id = UniqueName("recent-");
      }
      entries.insert(entries.begin(), std::make_shared<RecentItem>(item));
      constexpr std::size_t recent_limit = 24;
      if (entries.size() > recent_limit) {
        entries.resize(recent_limit);
      }
    });
    PersistRecent();
    return item.record.id;
  }

  void RemoveRecent(std::string_view id) const {
    recent.Update([&](auto& entries) {
      std::erase_if(entries, [&](const Recent& entry) { return entry->record.id == id; });
    });
    PersistRecent();
  }

};

enum class OpenKind { File, Folder };
struct OpenRequest {
  OpenKind kind;
  std::string recent_id;
  std::optional<bool> folder_writable;
};
enum class WriteKind { Save, SaveAs };
enum class ChildKind { File, Folder };

struct SaveRequest {
  Tab tab;
  TextSnapshot::Ptr snapshot;
  std::function<void(bool)> complete;
};

using Save = std::shared_ptr<SaveRequest>;

enum class ChoiceTone { Cancel, Secondary, Primary, Destructive };

struct Choice {
  StringVariant label;
  std::function<void()> action;
  ChoiceTone tone = ChoiceTone::Cancel;
};

struct OpenFailure {
  Target target;
  std::string message;
  bool system_open = false;
};

struct OpenedDocument {
  std::shared_ptr<Workspace> owner;
  Tab tab;
  bool placed = false;
};

using OpenResult = std::variant<OpenedDocument, OpenFailure>;
using LoadedDocument = std::variant<std::shared_ptr<const SavedDocument>, OpenFailure>;

Target CommandResource(const Tab& tab) {
  return tab && tab->saved.Get() ? tab->saved.Get()->target : nullptr;
}

CommandTarget CaptureTarget(const Workspace& workspace) {
  const auto tab = workspace.Selected();
  return {tab, CommandResource(tab)};
}

bool StillCurrent(const Workspace& workspace, const CommandTarget& target) {
  const auto tab = workspace.Selected();
  return target.Matches(tab, CommandResource(tab));
}

#ifdef FREEIDE_HAS_PLUGINKIT
struct PluginSourceSnapshot;
#endif

class WorkbenchActions {
public:
  std::shared_ptr<FolioState> folio;
  std::shared_ptr<Workspace> workspace;
  ApplicationHandle application;
  WindowHandle window;
  std::shared_ptr<FilePicker> picker;
  std::shared_ptr<Resources> resources;
  TaskScope tasks;
  TaskScope application_tasks;
  DialogHandle dialog;
  ViewHandle file_menu_focus;
  ViewHandle palette_focus;
  State<bool> sidebar_open;
  bool modal_sidebar;
#ifdef FREEIDE_HAS_BUILTIN_TERMINAL
  std::shared_ptr<TerminalWindowService> terminal;
#endif

  Locale LocaleForSettings() const {
    return Locale::FromLanguageTag(folio->settings->Get().locale);
  }

  std::string GetString(const StringVariant& key) const {
    auto configuration = resources->Configuration();
    configuration.locale = LocaleForSettings();
    return resources->GetString(key, configuration);
  }

  bool Available() const {
    return !workspace->picking.Get() && !workspace->closing.Get() &&
        !workspace->showing_open_issues.Get();
  }
  bool CanExecute(FolioCommand command, const CommandTarget& target) const;
  bool CanExecute(FolioCommand command) const {
    return CanExecute(command, CaptureTarget(*workspace));
  }
  void Execute(FolioCommand command, const CommandTarget& target, bool keyboard = false) const;
  void Execute(FolioCommand command, bool keyboard = false) const {
    Execute(command, CaptureTarget(*workspace), keyboard);
  }
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
  bool OpenWithPreview(File file, std::string provider) const;
  void ReportCommandResult(const freeide::plugins::CommandResult& result) const;
#endif
  void NewDocument(bool sample = false) const;
  void ShowComparison(std::string filename, std::string title, ce::Document before, ce::Document after) const;
  void NewWindow() const;
  void ShowSettings(std::string page = "appearance-options") const;
#ifdef FREEIDE_HAS_PLUGINKIT
  void ShowPlugins() const;
  void PickPlugin() const;
  void InstallDroppedPlugin(File file) const;
  Task<void> ConfirmPluginSource(std::shared_ptr<const PluginSourceSnapshot> source, std::string filename) const;
  void ConfirmRemovePlugin(std::shared_ptr<FilePlugins> plugins, std::string id, std::string digest) const;
#endif
  void DetachTab(const EditorTabDrag& drag) const;
  void MoveTab(const EditorTabDrag& drag, const std::shared_ptr<Workspace>& destination, const DropHit& hit) const;
  std::optional<bool> HoverTabDrop(Point point) const;
  bool DropTabAt(const EditorTabDrag& drag, Point point) const;
  void FinishTabDrag(const EditorTabDrag& drag, bool detach) const;
  void PickOpen(OpenKind kind) const { PickOpen(OpenRequest{kind}); }
  void PickOpen(OpenRequest request) const;
  void OpenRecent(Recent item) const;
  void ShowPathFolder(FileSource folder) const;
  void RemoveExternalFolder(const Entry& folder) const;
  void OpenKnown(Target target, Entry source_folder = {}) const;
  void OpenLocation(File file, ce::TextRange range) const;
  void OpenActivated() const;
  bool CanDrop() const;
  bool HoverDrop(const DesktopDropPreview& preview) const;
  bool DropPaths(Point point, std::vector<File> paths) const;
  void InspectDroppedPaths(std::vector<File> paths, DropHit hit) const;
  void OpenDroppedPaths(std::vector<File> paths, std::optional<DropHit> hit, bool replace = false) const;
  void OpenDroppedInNewWindow(std::vector<File> paths) const;
  void RestoreWorkspace() const;
  void RestoreWindows() const;
  void RelocateTab(Tab tab) const;
  void RelocateFolder(Entry folder) const;
  void SetExpanded(const Entry& entry, bool expanded) const;
  void RequestNewChild(Entry folder, ChildKind kind) const;
  void Select(const Tab& tab) const;
  void SplitEditor(DockPlacement placement) const;
  void ApplyEditorLayout(DockTree tree) const;

  void RequestSave(Tab tab, WriteKind kind) const;
  void RequestClose(Tab tab = {}) const;
  bool OnCloseRequest() const;

private:
  void ShowCommandPalette(bool keyboard) const;
  void Status(const Tab& tab, StringVariant message) const;
  void Launch(bool uses_picker, std::function<Task<void>()> action, std::function<void(std::string)> failed = {}) const;
  Tab AddTab(std::string name, std::string text, std::shared_ptr<const SavedDocument> saved = {}, Entry source_folder = {}) const;
  std::optional<OpenedDocument> ActivateExisting(const Target& target, const Entry& source_folder) const;
  Task<OpenResult> OpenTarget(Target target, const Entry& source_folder, std::optional<DropHit> drop) const;
  Task<void> OpenTargets(std::vector<Target> targets, Entry source_folder = {}, std::string recent_id = {},
                         std::optional<DropHit> editor_drop = {}, bool allow_system = true) const;
  Task<void> OpenPicked(OpenRequest request) const;
  Task<void> OpenDirectory(FileSource directory, std::string recent_id) const;
  Task<void> RestoreTab(Tab tab, std::optional<FileSource> directory = {}) const;
  Task<void> RestoreFolderTabs(Entry folder) const;
  Task<void> FillRestoredTab(Tab tab, Target target, Entry folder) const;
  void FinishRestore() const;
  void ShowOpenFailures(std::vector<OpenFailure> failures) const;
  Task<Entry> AddFolder(FileSource directory, std::string recent_id = {}) const;
  void LoadFolder(Entry entry) const;
  void PromptNewChild(Entry folder, ChildKind kind, std::string name = {}, std::string message = {}) const;
  void CreateChild(Entry folder, ChildKind kind, std::string name) const;

  void StartSave(Tab tab, WriteKind kind, std::function<void(bool)> complete = {}) const;
  void FinishSave(const Save& request, bool saved) const;
  void MarkSaved(const Save& request, Target target) const;
  void ChooseOutput(Save request, std::string message = {}) const;
  void WriteNew(Save request, std::string name) const;
  void SaveOriginal(Save request) const;
  void ChooseOriginalFolder(Save request, std::shared_ptr<const SavedDocument> original) const;
  Task<void> WriteOriginalFile(Save request, std::shared_ptr<const SavedDocument> original, Target target) const;
  void OfferSaveAs(Save request, std::string message) const;

  void ShowChoices(StringVariant title, StringVariant message, std::vector<Choice> choices,
                   bool dismiss_on_cancel = false) const;
  void ContinueClose() const;
  void SaveBeforeClose(std::shared_ptr<const std::vector<Tab>> dirty, std::size_t index) const;
  void FinishClose() const;
  void CancelClose() const;
};

bool WorkbenchActions::CanExecute(FolioCommand command, const CommandTarget& target) const {
  if (!window.IsOpen() || !Available()) {
    return false;
  }
  const auto tab = workspace->Selected();
  const auto ready = [&] { return tab && target.Matches(tab, CommandResource(tab)) && !tab->unresolved.Get(); };
  switch (command) {
  case FolioCommand::OpenFile:
    return picker->CanOpenFiles();
  case FolioCommand::Save:
    return ready() && (!tab->IsReadOnly() || tab->comparison.Get()) && !tab->Busy() &&
        (tab->saved.Get() || picker->CanOpenDirectories(true) || picker->CanSaveFiles());
  case FolioCommand::SaveAs:
    return ready() && !tab->Busy() &&
        (picker->CanOpenDirectories(true) || picker->CanSaveFiles());
  case FolioCommand::Find:
    return ready() && !tab->comparison.Get();
  case FolioCommand::FindReplace:
    return ready() && !tab->IsReadOnly();
  case FolioCommand::OpenCommandPalette:
    return !workspace->palette_open;
  case FolioCommand::NewDocument:
  case FolioCommand::ToggleSidebar:
  case FolioCommand::Settings:
    return true;
  }
  return false;
}

void WorkbenchActions::Execute(FolioCommand command, const CommandTarget& target, bool keyboard) const {
  if (!CanExecute(command, target)) {
    return;
  }
  switch (command) {
  case FolioCommand::NewDocument:
    NewDocument();
    break;
  case FolioCommand::OpenFile:
    PickOpen(OpenKind::File);
    break;
  case FolioCommand::Save:
    RequestSave(workspace->Selected(), WriteKind::Save);
    break;
  case FolioCommand::SaveAs:
    RequestSave(workspace->Selected(), WriteKind::SaveAs);
    break;
  case FolioCommand::Find:
  case FolioCommand::FindReplace:
    workspace->Selected()->find.Update([command](FindPanelState& find) {
      find.open = true;
      if (command == FolioCommand::FindReplace) {
        find.replace_open = true;
      }
      ++find.focus_request;
    });
    break;
  case FolioCommand::ToggleSidebar:
    sidebar_open = !sidebar_open.Get();
    if (sidebar_open.Get()) workspace->prefer_right_panel = false;
    if (!modal_sidebar) {
      folio->Persist(*workspace);
    }
    break;
  case FolioCommand::Settings:
    if (modal_sidebar) {
      sidebar_open = false;
    }
    ShowSettings();
    break;
  case FolioCommand::OpenCommandPalette:
    ShowCommandPalette(keyboard);
    break;
  }
}

#ifdef FREEIDE_HAS_PLUGINKIT
freeide::plugins::ProjectContext ProjectForRoot(const Workspace& workspace, const Entry& root);

FolderDocumentLocation FileLocation(const Tab& tab) {
  const auto file = CommandResource(tab);
  return file && !tab->unresolved.Get() ? TabFolderLocation(tab, file) : FolderDocumentLocation{};
}

std::string PanelPath(const std::vector<std::string>& components) {
  std::string path;
  for (const auto& component : components) {
    if (component.empty() || component == "." || component == ".." ||
        component.find_first_of("/\\") != component.npos || component.find('\0') != component.npos) return {};
    if (!path.empty()) path += '/';
    path += component;
  }
  return path;
}

void SelectPanel(const WorkbenchActions& actions, freeide::plugins::SidePanelSide side,
                 const std::string& id, PanelSelection selection = {}) {
  using freeide::plugins::SidePanelSide;
  const auto& workspace = actions.workspace;
  workspace->panel_files.Update([&](PanelFileTargets& files) { files.Select(side, std::move(selection)); });
  switch (side) {
    case SidePanelSide::Bottom: workspace->bottom_panel = id; break;
    case SidePanelSide::Left:
      workspace->left_panel = id;
      actions.sidebar_open = !id.empty();
      workspace->prefer_right_panel = false;
      break;
    case SidePanelSide::Right:
      workspace->right_panel = id;
      workspace->prefer_right_panel = !id.empty();
      break;
  }
  actions.folio->Persist(*workspace);
}

using freeide::plugins::CommandOrigin;

#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
void WorkbenchActions::ReportCommandResult(const freeide::plugins::CommandResult& result) const {
  using freeide::plugins::CommandOutcome;
  if (!window.IsOpen() || result.outcome == CommandOutcome::Cancelled) return;
  if (!result.message.empty()) Status({}, result.message);
  else if (result.outcome == CommandOutcome::Failed) Status({}, l10n::plugin_command_failed);
  else if (result.outcome == CommandOutcome::Unavailable) Status({}, l10n::unavailable_here);
}

void AppendPluginCommands(std::vector<PaletteAction>& commands, const WorkbenchActions& actions,
                          CommandOrigin origin, const std::function<bool()>& valid,
                          freeide::plugins::ProjectContext project = {}, std::string path = {}) {
  const auto plugins = actions.folio->file_plugins;
  if (!plugins) return;
  const auto revision = plugins->revision.Get();
  const auto locale = actions.LocaleForSettings();
  const bool chinese = locale.LanguageTag().starts_with("zh");
  for (const auto& info : plugins->CommandsFor(origin, !path.empty())) {
    freeide::plugins::CommandRequest request{info.id, actions.workspace->id, origin, project, path};
    const auto enabled = [actions, plugins, valid, revision] {
      const auto work = plugins->package_work.Get();
      return actions.window.IsOpen() && actions.Available() && plugins->ready.Get() &&
          plugins->revision.Get() == revision &&
          (work == FilePlugins::PackageWork::Idle || work == FilePlugins::PackageWork::Inspecting) && valid();
    };
    const auto execute = [actions, plugins, enabled, revision, request = std::move(request)] {
      if (!enabled()) return;
      actions.ReportCommandResult(plugins->ExecuteCommand(request, revision));
    };
    const bool translated = chinese && !info.title_zh.empty();
    commands.push_back({info.id, plugins->Label(info.id, "command", locale, translated ? info.title_zh : info.title),
                        translated ? info.title : info.title_zh, enabled, execute,
                        [plugins, settings = actions.folio->settings, id = info.id] {
                          return plugins->ShortcutFor(id, *settings->Bindings());
                        }, plugins->Label(info.id, "menu", locale, chinese && !info.menu_zh.empty() ? info.menu_zh : info.menu),
                        info.icon});
  }
}
#endif

// Capture immutable host metadata only. Search and menu construction must not
// instantiate a panel or run a plugin callback. Recheck grants on dispatch.
std::vector<PaletteAction> FileActions(const WorkbenchActions& actions, const FolderDocumentLocation& location,
                                       std::function<bool()> source_valid, CommandOrigin origin = CommandOrigin::Tree) {
  const auto plugins = actions.folio->file_plugins;
  const auto& root = location.root;
  if (!plugins || !root || !root->mounted.Get() || !root->directory || !plugins->ready.Get()) return {};
  const auto project = ProjectForRoot(*actions.workspace, root);
  const auto path = PanelPath(location.path);
  if (project.id.empty() || path.empty()) return {};
  const auto locale = actions.LocaleForSettings();
  const bool chinese = locale.LanguageTag().starts_with("zh");
  const auto revision = plugins->revision.Get();
  const auto available = [actions, plugins, revision, source_valid = std::move(source_valid),
                          weak_root = std::weak_ptr(root), project_id = project.id] {
    const auto root = weak_root.lock();
    const auto work = plugins->package_work.Get();
    return actions.window.IsOpen() && actions.Available() && plugins->ready.Get() &&
        (work == FilePlugins::PackageWork::Idle || work == FilePlugins::PackageWork::Inspecting) &&
        plugins->revision.Get() == revision && root && root->mounted.Get() && root->directory &&
        std::ranges::find(actions.workspace->folders.Get(), root) != actions.workspace->folders->end() &&
        ProjectForRoot(*actions.workspace, root).id == project_id && source_valid();
  };
  std::vector<PaletteAction> commands;
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
  AppendPluginCommands(commands, actions, origin, available, project, path);
  if (origin == CommandOrigin::TopMenu || origin == CommandOrigin::TopButton ||
      (origin == CommandOrigin::FileMenu && actions.application.SupportsMultipleWindows())) return commands;
#endif
  for (const auto& panel : plugins->SidePanels()) {
    if (!panel.file_command || (actions.modal_sidebar && panel.side != freeide::plugins::SidePanelSide::Bottom)) continue;
    const auto& label = *panel.file_command;
    PanelSelection selection{panel.id, project.id, path, revision};
    commands.push_back({panel.id + ":file", plugins->Label(panel.id, "file", locale, label.Label(chinese)), label.Label(!chinese), available,
        [actions, available, selection = std::move(selection), side = panel.side, root_id = root->id] {
          if (!available()) return;
          actions.workspace->active_project = root_id;
          SelectPanel(actions, side, selection.panel_id, selection);
        }});
  }
  return commands;
}

std::vector<PaletteAction> TabFileActions(const WorkbenchActions& actions, const Tab& tab, CommandOrigin origin) {
  if (!tab) return {};
  const auto location = FileLocation(tab);
  const CommandTarget original(tab, CommandResource(tab));
  return FileActions(actions, location, [workspace = actions.workspace, original, id = tab->id, origin,
                                         root = std::weak_ptr(location.root), path = location.path] {
    const auto current = workspace->Panel(PanelId(id));
    if (!current || (origin != CommandOrigin::Tab && workspace->Selected() != current) ||
        !original.Matches(current, CommandResource(current))) return false;
    const auto next = FileLocation(current);
    return next.root == root.lock() && next.path == path;
  }, origin);
}

#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
std::vector<PaletteAction> PreviewActions(const WorkbenchActions& actions, const Tab& tab, bool require_active) {
  const auto plugins = actions.folio->file_plugins;
  if (!plugins || !tab || tab->IsReadOnly() || tab->unresolved.Get()) return {};
  const auto revision = plugins->revision.Get();
  const CommandTarget target(tab, CommandResource(tab));
  std::vector<PaletteAction> commands;
  for (const auto& provider : plugins->ProvidersFor(tab->Name())) {
    const auto enabled = [actions, plugins, revision, target, require_active, id = tab->id] {
      const auto current = actions.workspace->Panel(PanelId(id));
      const auto work = plugins->package_work.Get();
      return current && actions.window.IsOpen() && actions.Available() &&
          (!require_active || actions.workspace->Selected() == current) &&
          target.Matches(current, CommandResource(current)) && !current->IsReadOnly() && !current->unresolved.Get() &&
          plugins->ready.Get() && plugins->revision.Get() == revision &&
          (work == FilePlugins::PackageWork::Idle || work == FilePlugins::PackageWork::Inspecting);
    };
    commands.push_back({provider.id + ":preview",
        plugins->Label(provider.id, "preview", actions.LocaleForSettings(), provider.title), provider.id, enabled,
        [actions, enabled, id = tab->id, provider_id = provider.id] {
          if (!enabled()) return;
          const auto current = actions.workspace->Panel(PanelId(id));
          if (actions.workspace->Selected() != current) actions.Select(current);
          current->preview_provider = provider_id;
        }});
  }
  return commands;
}
#endif

std::vector<PaletteAction> DocumentActions(const WorkbenchActions& actions, const Tab& tab, CommandOrigin origin) {
  auto commands = TabFileActions(actions, tab, origin);
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
  if (origin == CommandOrigin::Palette || origin == CommandOrigin::FileMenu ||
      origin == CommandOrigin::TopMenu || origin == CommandOrigin::TopButton) {
    AppendPluginCommands(commands, actions, origin, [] { return true; });
  }
  if (origin == CommandOrigin::TopMenu || origin == CommandOrigin::TopButton ||
      (origin == CommandOrigin::FileMenu && actions.application.SupportsMultipleWindows())) return commands;
  auto previews = PreviewActions(actions, tab, origin != CommandOrigin::Tab);
  commands.insert(commands.end(), std::make_move_iterator(previews.begin()), std::make_move_iterator(previews.end()));
#endif
  return commands;
}

#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
// Enter via the focused editor's key route, never from an unrelated text field.
bool ExecuteCommandShortcut(const WorkbenchActions& actions, const Tab& tab, const KeyEvent& event) {
  const auto& plugins = actions.folio->file_plugins;
  if (!plugins || actions.workspace->palette_open || actions.workspace->Selected() != tab) return false;
  const auto& bindings = actions.folio->settings->Bindings();
  const auto id = plugins->ShortcutOwner({event.key, event.modifiers}, *bindings);
  if (id.empty()) return false;

  // Use the same validated target as a palette invocation. Never re-route a
  // missing file target to a different document or use a stale plugin handle.
  const auto commands = DocumentActions(actions, tab, CommandOrigin::Palette);
  const auto found = std::ranges::find(commands, id, &PaletteAction::id);
  if (found == commands.end() || !found->enabled()) return false;
  if (!event.repeat) found->execute();
  return true;
}
#endif

void AppendFileActions(std::vector<MenuEntry>& entries, std::vector<PaletteAction> commands) {
  if (commands.empty()) return;
  entries.emplace_back(MenuSection{});
  for (auto& command : commands) {
    entries.emplace_back(MenuItem(command.label, std::move(command.execute)).Enabled(command.enabled()));
  }
}
#endif

void WorkbenchActions::ShowCommandPalette(bool keyboard) const {
  const auto target = CaptureTarget(*workspace);
  const auto current = [workspace = workspace, window = window, target] {
    return window.IsOpen() && StillCurrent(*workspace, target);
  };
  const auto state = [self = *this, target](const ShortcutCommand& entry) -> CommandState {
    return {self.CanExecute(entry.command, target)};
  };
  const auto invoke = [self = *this, state, target](const ShortcutCommand& entry) -> std::function<void()> {
    if (!state(entry).enabled) {
      return {};
    }
    return [self, target, command = entry.command] { self.Execute(command, target); };
  };
  const CommandPaletteOptions options{
      .initial_focus = palette_focus,
      .window_tasks = tasks,
      .state = state,
      .invoke = invoke,
      .on_closed = [workspace = workspace, opener = file_menu_focus, keyboard, current](bool invoked) {
        workspace->palette_open = false;
        if (!invoked && !keyboard && current()) {
          opener.RequestFocus();
        }
      },
#ifdef FREEIDE_HAS_PLUGINKIT
      .actions = DocumentActions(*this, workspace->Selected(), CommandOrigin::Palette),
#endif
  };
  dialog.Show([options](DialogContext context) { return CommandPalette(context, options); },
              {.initial_focus = palette_focus});
  workspace->palette_open = true;
}

void WorkbenchActions::Status(const Tab& tab, StringVariant message) const {
  if (tab) {
    tab->status = GetString(message);
  } else {
    workspace->status = GetString(message);
  }
}

void WorkbenchActions::Launch(bool uses_picker, std::function<Task<void>()> action,
                              std::function<void(std::string)> failed) const {
  if (uses_picker) {
    workspace->picking = true;
  }
  tasks.Launch([self = *this, uses_picker, action = std::move(action), failed = std::move(failed)]() -> Task<void> {
    std::string error;
    try {
      co_await action();
    } catch (const std::exception& exception) {
      error = exception.what();
    }
    if (uses_picker) {
      self.workspace->picking = false;
    }
    if (!error.empty()) {
      if (failed) {
        failed(std::move(error));
      } else {
        self.Status({}, std::move(error));
      }
    }
    self.ContinueClose();
  });
}

Tab WorkbenchActions::AddTab(std::string name, std::string text, std::shared_ptr<const SavedDocument> saved,
                             Entry source_folder) const {
  auto tab = std::make_shared<DocumentTab>(++folio->next_document, std::move(name), std::move(text), std::move(saved));
  tab->source_folder = std::move(source_folder);
  workspace->tabs.Update([&](auto& open) { open.push_back(tab); });
  workspace->DockTab(tab, workspace->selected.Get(), DockPlacement::TabAfter);
  Select(tab);
  return tab;
}

void WorkbenchActions::ShowComparison(std::string filename, std::string title,
                                      ce::Document before, ce::Document after) const {
  if (!window.IsOpen() || !Available()) return;
  // Reuse clean previews only. An edited right pane is a separate unsaved document.
  const auto& tabs = workspace->tabs.Get();
  const auto found = std::ranges::find_if(tabs, [](const Tab& tab) {
    return tab->comparison.Get() && !tab->Busy() && !tab->Dirty();
  });
  const auto tab = found == tabs.end() ? AddTab(filename, {}) : *found;
  const auto revision = tab->comparison.Get() ? tab->comparison.Get()->revision + 1 : 1;
  const auto initial = TextSnapshot::Capture(after.CreateSnapshot());
  tab->content = DocumentContent(initial);
  tab->comparison = std::make_shared<const Comparison>(Comparison{
      std::move(filename), std::move(title), std::move(before), std::move(after), initial, revision});
  Select(tab);
}

void WorkbenchActions::NewDocument(bool sample) const {
  if (!Available()) {
    return;
  }
  Status({}, {});
  if (sample) {
    AddTab("hello.cpp", R"cpp(#include <iostream>

int main() {
  std::cout << "Hello, OmniFile!\n";
  return 0;
}
)cpp");
    return;
  }
  const auto number = ++folio->next_draft;
  auto name = GetString(l10n::untitled);
  if (number != 1) {
    name += " " + std::to_string(number);
  }
  AddTab(std::move(name), {});
}

void WorkbenchActions::NewWindow() const {
  if (Available() && application.SupportsMultipleWindows()) {
    try {
      application.OpenWindow(App, FolioWindowOptions());
    } catch (const std::exception& error) {
      Status({}, error.what());
    }
  }
}

bool CanTransferTab(const Workspace& workspace) {
  return !workspace.restoring.Get() && !workspace.picking.Get() && !workspace.closing.Get() &&
      !workspace.showing_open_issues.Get() && !workspace.palette_open;
}

void WorkbenchActions::DetachTab(const EditorTabDrag& drag) const {
  const auto source = drag.source.lock();
  const auto tab = source ? source->Panel(PanelId(drag.document)) : Tab{};
  if (!Available() || !source || !CanTransferTab(*source) || !tab || tab->Busy() ||
      tab->unresolved.Get() || !application.SupportsMultipleWindows()) return;
  auto destination = std::make_shared<Workspace>();
  destination->detached = true;
  destination->sidebar_visible = false;
  folio->installing_workspace = destination;
  try {
    destination->window = application.OpenWindow(App, FolioWindowOptions());
    MoveTab(drag, destination, {{DropArea::Kind::Editor}, {}});
  } catch (const std::exception& error) {
    folio->installing_workspace.reset();
    Status({}, error.what());
  }
}

void WorkbenchActions::MoveTab(const EditorTabDrag& drag, const std::shared_ptr<Workspace>& destination,
                              const DropHit& hit) const {
  const auto source = drag.source.lock();
  const auto panel = PanelId(drag.document);
  const auto tab = source ? source->Panel(panel) : Tab{};
  if (!tab || !CanTransferTab(*source) || !CanTransferTab(*destination) || !destination->window ||
      !destination->window->IsOpen() || tab->Busy() || tab->unresolved.Get()) return;
  if (source == destination) {
    destination->DockTab(tab, hit.area.editor, hit.placement);
    Select(tab);
    return;
  }

  tab->find.Update([](FindPanelState& find) { find.focused = FindField::None; });
  if (const auto& original = tab->saved.Get()) {
    auto location = TabFolderLocation(tab, original->target);
    if (location.root && location.root->directory) {
      Entry matching_root;
      for (const auto& root : destination->folders.Get()) {
        if (root->directory && ((root->identity && root->identity == location.root->identity) ||
            (!root->recent_id.empty() && root->recent_id == location.root->recent_id))) {
          matching_root = root;
          break;
        }
      }
      if (!matching_root) {
        matching_root = std::make_shared<FolderEntry>(FolderEntry{++destination->next_entry, location.root->name,
            location.root->directory, {}, location.root->identity});
        matching_root->mounted = false;
        matching_root->recent_id = location.root->recent_id;
        destination->folders.Update([&](auto& roots) { roots.push_back(matching_root); });
      }
      tab->source_folder = matching_root;
      tab->source_relative = std::move(location.path);
    }
  }
  const auto before = source->editors.Get();
  const auto* group = PanelGroup(before, panel);
  const auto group_selection = group ? FirstSelectedPanel(group->Remove(panel)) : std::string{};
  source->editors = before.Remove(panel);
  source->tabs.Update([&](auto& tabs) { std::erase(tabs, tab); });
  if (source->selected.Get() == tab->id) {
    const auto next = source->Panel(group_selection.empty() ? FirstSelectedPanel(source->editors.Get()) : group_selection);
    if (next) source->SelectTab(next);
    else source->selected = 0;
  }
  source->PruneFolders();
  destination->tabs.Update([&](auto& tabs) { tabs.push_back(tab); });
  destination->DockTab(tab, hit.area.editor, hit.placement);
  if (source->detached && source->tabs->empty() && source->window) {
    source->allow_close = true;
    folio->Forget(*source);
    source->window->Close();
  } else {
    folio->Persist(*source);
  }
  folio->Persist(*destination, true);
  destination->window->Activate();
}

std::optional<bool> WorkbenchActions::HoverTabDrop(Point point) const {
  if (!folio->tab_drag) return std::nullopt;
  const auto source = folio->tab_drag->source.lock();
  if (!source || !CanTransferTab(*source)) return false;
  const auto hit = Available() && CanTransferTab(*workspace) ? workspace->drop_layout->HitTab(point) : std::nullopt;
  // The native drag card owns pointer tracking. Tab feedback only paints the destination.
  const auto feedback = hit ? std::optional(DropFeedback{{{}, DesktopDropKind::File, 0}, hit}) : std::nullopt;
  if (workspace->drop_feedback.Get() != feedback) workspace->drop_feedback = feedback;
  return hit.has_value();
}

bool WorkbenchActions::DropTabAt(const EditorTabDrag& drag, Point point) const {
  workspace->drop_feedback = std::nullopt;
  if (!folio->tab_drag || folio->tab_drag->document != drag.document ||
      !Available() || !CanTransferTab(*workspace)) return false;
  const auto hit = workspace->drop_layout->HitTab(point);
  if (!hit) return false;
  folio->tab_destination = std::pair{std::weak_ptr(workspace), *hit};
  return true;
}

void WorkbenchActions::FinishTabDrag(const EditorTabDrag& drag, bool detach) const {
  if (!folio->tab_drag || folio->tab_drag->document != drag.document) return;
  folio->tab_drag.reset();
  folio->dragging_tab = std::nullopt;
  if (auto cleanup = std::exchange(folio->close_tab_preview, {})) cleanup();
  for (const auto& weak : folio->windows) {
    if (const auto owner = weak.lock()) owner->drop_feedback = std::nullopt;
  }
  auto destination = std::exchange(folio->tab_destination, std::nullopt);
  if (destination) {
    application_tasks.Post([self = *this, drag, destination = *destination] {
      if (const auto owner = destination.first.lock()) self.MoveTab(drag, owner, destination.second);
    });
  } else if (detach) {
    application_tasks.Post([self = *this, drag] { self.DetachTab(drag); });
  }
}

void WorkbenchActions::Select(const Tab& tab) const {
  workspace->SelectTab(tab);
  workspace->drawer_open = false;
  folio->Persist(*workspace, !workspace->restoring.Get() && folio->restoring.Get() == 0);
}

void WorkbenchActions::SplitEditor(DockPlacement placement) const {
  if (!Available()) return;
  const auto anchor = workspace->selected.Get();
  if (!anchor) return;
  const auto tab = AddTab(GetString(l10n::untitled), {});
  workspace->DockTab(tab, anchor, placement);
  Select(tab);
}

void WorkbenchActions::ApplyEditorLayout(DockTree tree) const {
  if (!Available()) return;
  const auto before = workspace->editors.Get();
  for (const auto& tab : workspace->tabs.Get()) {
    if (!tree.Contains(PanelId(tab->id))) {
      RequestClose(tab);
      return;
    }
  }
  if (tree == before) return;
  // Selection and docking both select the acted-on panel in their destination group.
  Tab changed;
  Tab newly_selected;
  for (const auto& tab : workspace->tabs.Get()) {
    const auto panel = PanelId(tab->id);
    const auto* group = PanelGroup(tree, panel);
    const auto* old = PanelGroup(before, panel);
    if (!group || group->Selected() != panel || !old) continue;
    if (!std::ranges::equal(group->Panels(), old->Panels())) changed = tab;
    if (old->Selected() != panel) newly_selected = tab;
  }
  workspace->editors = std::move(tree);
  if (newly_selected || changed) {
    const auto active = workspace->Selected();
    // Keep the active panel when relocation changes its group, even if another group exposes a new tab.
    const auto* active_now = active ? PanelGroup(workspace->editors.Get(), PanelId(active->id)) : nullptr;
    const auto* active_before = active ? PanelGroup(before, PanelId(active->id)) : nullptr;
    if (active_now && active_before && active_now->Selected() == PanelId(active->id) &&
        !std::ranges::equal(active_now->Panels(), active_before->Panels())) Select(active);
    else Select(newly_selected ? newly_selected : changed);
  }
}

std::optional<OpenedDocument> WorkbenchActions::ActivateExisting(
    const Target& target, const Entry& source_folder) const {
  const auto location = FolderLocation(source_folder, target->Name());
  for (const auto& weak : folio->windows) {
    const auto owner = weak.lock();
    if (!owner) {
      continue;
    }
    for (const auto& tab : owner->tabs.Get()) {
      const auto& original = tab->saved.Get();
      if (!original) {
        continue;
      }
      const auto same_location = [&] {
        if (!location.root) {
          return false;
        }
        const auto existing = TabFolderLocation(tab, original->target);
        return existing.root == location.root && existing.path == location.path;
      };
      if (SameFile(original->target, target) || same_location()) {
        if (owner == workspace) {
          if (source_folder) {
            tab->source_folder = source_folder;
            tab->source_relative.clear();
          }
          Select(tab);
        } else if (owner->window && owner->window->IsOpen()) {
          owner->SelectTab(tab);
          owner->drawer_open = false;
          owner->window->Activate();
          workspace->drawer_open = false;
          folio->Persist(*owner, true);
        } else {
          continue;
        }
        return OpenedDocument{owner, tab};
      }
    }
  }
  return {};
}

Task<LoadedDocument> LoadDocument(Target target, const FolioState& folio) {
  if (!target->identity) target->identity = co_await LocalIdentity(target->reference);
#ifdef FREEIDE_HAS_PLUGINKIT
  const auto name = LowerAscii(target->Name());
  if (const auto plugins = folio.file_plugins; plugins && !name.ends_with(".md") &&
      !name.ends_with(".markdown") && !name.ends_with(".json")) {
    try {
      while (!plugins->ready.Get()) co_await Delay(10ms);
      if (auto preview = co_await plugins->Open(target->reference)) {
        co_return std::make_shared<const SavedDocument>(SavedDocument{target, TextSnapshot::Create(std::move(*preview)), true});
      }
    } catch (const std::exception& error) {
      co_return OpenFailure{target, error.what()};
    }
  }
#endif
  auto resolved = co_await ResolveFileOpen(target->reference);
  if (!resolved.Succeeded()) co_return OpenFailure{target, resolved.Error().message};
  if (!resolved.Value()) co_return OpenFailure{.target = target, .system_open = true};
  co_return std::make_shared<const SavedDocument>(SavedDocument{target, TextSnapshot::Capture(std::move(*resolved.Value()))});
}

void SetLoadedDocument(const Tab& tab, std::shared_ptr<const SavedDocument> original, const Entry& folder) {
  tab->content = DocumentContent(original->content);
  tab->saved = std::move(original);
  tab->source_folder = folder;
  if (folder && tab->unresolved.Get()) tab->source_relative = tab->unresolved.Get()->relative;
  tab->status = std::string{};
  tab->unresolved = std::nullopt;
}

Task<OpenResult> WorkbenchActions::OpenTarget(Target target, const Entry& source_folder,
                                                 std::optional<DropHit> drop) const {
  if (!target->identity) target->identity = co_await LocalIdentity(target->reference);
  if (auto opened = ActivateExisting(target, source_folder)) co_return *opened;
  // Show the destination before file I/O. Keep the temporary tab out of session
  // storage and restore the exact selection and split layout on failure.
  const auto before = workspace->editors.Get();
  const auto selected = workspace->selected.Get();
  const auto tab = std::make_shared<DocumentTab>(++folio->next_document, target->Name(), std::string{}, nullptr);
  tab->loading = true;
  workspace->tabs.Update([&](auto& open) { open.push_back(tab); });
  workspace->DockTab(tab, drop ? drop->area.editor : selected, drop ? drop->placement : DockPlacement::TabAfter);
  const auto drawer = workspace->drawer_open.Get();
  workspace->drawer_open = false;
  const auto discard = [&] {
    workspace->tabs.Update([&](auto& open) { std::erase(open, tab); });
    workspace->editors = before;
    workspace->selected = selected;
    workspace->drawer_open = drawer;
  };
  LoadedDocument loaded;
  try {
    loaded = co_await LoadDocument(target, *folio);
  } catch (...) {
    discard();
    throw;
  }
  if (auto* failure = std::get_if<OpenFailure>(&loaded)) {
    discard();
    co_return std::move(*failure);
  }
  if (auto opened = ActivateExisting(target, source_folder)) {
    discard();
    if (opened->owner == workspace) Select(opened->tab);
    co_return *opened;
  }
  const auto original = std::get<std::shared_ptr<const SavedDocument>>(std::move(loaded));
  if (const auto path = target->reference.AsFile()) {
    for (const auto& weak : folio->windows) {
      const auto owner = weak.lock();
      if (!owner || !owner->window || !owner->window->IsOpen()) {
        continue;
      }
      const auto& tabs = owner->tabs.Get();
      const auto match = std::ranges::find_if(tabs, [&](const Tab& tab) {
        const auto& pending = tab->unresolved.Get();
        return pending &&
            (pending->location.path == path->Path() ||
            (target->identity && pending->location.path == target->identity->Path()));
      });
      if (match != tabs.end()) {
        const auto folder = owner == workspace ? source_folder : Entry{};
        const auto restored = *match;
        discard();
        SetLoadedDocument(restored, original, folder);
        if (folder) restored->source_relative.clear();
        owner->SelectTab(restored);
        owner->drawer_open = false;
        owner->window->Activate();
        folio->Persist(*owner, true);
        co_return OpenedDocument{owner, restored};
      }
    }
  }
  SetLoadedDocument(tab, original, source_folder);
  tab->loading = false;
  Select(tab);
  co_return OpenedDocument{workspace, tab, drop.has_value()};
}

Task<void> WorkbenchActions::OpenTargets(std::vector<Target> targets, Entry source_folder, std::string recent_id,
                                          std::optional<DropHit> editor_drop, bool allow_system) const {
  std::shared_ptr<Workspace> last_owner;
  std::vector<OpenFailure> failures;
  for (const auto& target : targets) {
    try {
      auto result = co_await OpenTarget(target, source_folder, editor_drop);
      if (auto* opened = std::get_if<OpenedDocument>(&result)) {
        last_owner = std::move(opened->owner);
        if (editor_drop && last_owner == workspace) {
          if (!opened->placed) {
            workspace->DockTab(opened->tab, editor_drop->area.editor, editor_drop->placement);
            Select(opened->tab);
          }
          editor_drop->area.editor = opened->tab->id;
          editor_drop->placement = DockPlacement::TabAfter;
        }
        folio->Remember({{recent_id, target->Name(), folio->Location(target->reference), RecentKind::File}, target, {}});
      } else {
        auto failure = std::get<OpenFailure>(std::move(result));
        if (failure.system_open) {
          const auto local = target->reference.AsFile();
          if (allow_system && local && OpenWithSystem(window, *local)) continue;
          failure.message = GetString(allow_system && local
              ? l10n::open_system_failed : l10n::open_unsupported_type);
        }
        failures.push_back(std::move(failure));
      }
    } catch (const std::exception& error) {
      failures.push_back({target, error.what()});
    }
  }
  if (!failures.empty()) {
    window.Activate();
    ShowOpenFailures(std::move(failures));
  } else if (last_owner && last_owner->window && last_owner->window->IsOpen()) {
    last_owner->window->Activate();
  }
}

#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
bool WorkbenchActions::OpenWithPreview(File file, std::string provider) const {
  const auto plugins = folio->file_plugins;
  if (!Available() || !window.IsOpen() || !plugins) return false;
  const auto matches = plugins->ProvidersFor(file.Name());
  if (std::ranges::find(matches, provider, &EditorProviderInfo::id) == matches.end()) return false;
  auto target = std::make_shared<DocumentFile>(DocumentFile{FileSource(file, FileType::File, true), {}, {}});
  Launch(true, [self = *this, target, plugins, revision = plugins->revision.Get(),
                provider = std::move(provider)]() -> Task<void> {
    auto result = co_await self.OpenTarget(target, {}, {});
    if (auto* opened = std::get_if<OpenedDocument>(&result)) {
      if (plugins->revision.Get() == revision && !opened->tab->IsReadOnly()) opened->tab->preview_provider = provider;
    } else {
      self.ShowOpenFailures({std::get<OpenFailure>(std::move(result))});
    }
  });
  return true;
}
#endif

void WorkbenchActions::OpenKnown(Target target, Entry source_folder) const {
  if (Available()) {
    Status({}, {});
    Launch(true, [self = *this, target = std::move(target), source_folder = std::move(source_folder)]() -> Task<void> {
      co_await self.OpenTargets(std::vector{target}, source_folder);
    });
  }
}

void WorkbenchActions::OpenLocation(File file, ce::TextRange range) const {
  if (!Available()) return;
  auto target = std::make_shared<DocumentFile>(DocumentFile{FileSource(file, FileType::File, true), {}, {}});
  Launch(true, [self = *this, target, range]() -> Task<void> {
    auto result = co_await self.OpenTarget(target, {}, {});
    if (auto* opened = std::get_if<OpenedDocument>(&result)) {
      opened->tab->status_source->navigation->target = range;
      if (opened->owner->window) opened->owner->window->Activate();
    } else {
      self.ShowOpenFailures({std::get<OpenFailure>(std::move(result))});
    }
  });
}

void WorkbenchActions::OpenActivated() const {
  if (folio->restoring.Get() || !Available() || folio->ActivationWindow() != workspace) {
    return;
  }
  if (!folio->pending_paths->empty()) {
    auto paths = folio->pending_paths.Get();
    folio->pending_paths = std::vector<File>{};
    window.Activate();
    OpenDroppedPaths(std::move(paths), std::nullopt);
    return;
  }
  if (folio->pending_files->empty()) return;
  auto files = folio->pending_files.Get();
  folio->pending_files = std::vector<Target>{};
  Status({}, {});
  Launch(true, [self = *this, files = std::move(files)]() mutable -> Task<void> {
    co_await self.OpenTargets(std::move(files), {}, {}, {}, false);
  });
}

Entry FindDropDirectory(const std::vector<Entry>& entries, std::uint64_t id) {
  for (const auto& entry : entries) {
    if (entry->id == id) return entry;
    if (auto found = FindDropDirectory(entry->children.Get(), id)) return found;
  }
  return {};
}

bool WorkbenchActions::CanDrop() const {
  return window.IsOpen() && !workspace->restoring.Get() && !workspace->palette_open && Available();
}

bool WorkbenchActions::HoverDrop(const DesktopDropPreview& preview) const {
  if (!CanDrop()) {
    workspace->drop_feedback = std::nullopt;
    return false;
  }
  auto hit = workspace->drop_layout->Hit(preview.point);
  if (hit && hit->area.kind == DropArea::Kind::Editor && preview.kind == DesktopDropKind::Folder) {
    hit = workspace->drop_layout->Hit(preview.point, false);
  }
  workspace->drop_feedback = DropFeedback{preview, hit};
  return hit.has_value();
}

bool WorkbenchActions::DropPaths(Point point, std::vector<File> paths) const {
  workspace->drop_feedback = std::nullopt;
  if (!CanDrop() || paths.empty()) return false;
  const auto hit = workspace->drop_layout->Hit(point);
  if (!hit) return false;
  if (hit->area.kind == DropArea::Kind::Editor) {
#ifdef FREEIDE_HAS_PLUGINKIT
    if (paths.size() == 1) {
      if (IsPluginArchiveName(paths.front().Name())) {
        tasks.Post([self = *this, file = std::move(paths.front())]() mutable {
          self.InstallDroppedPlugin(std::move(file));
        });
        return true;
      }
    }
#endif
    tasks.Post([self = *this, paths = std::move(paths), hit = *hit]() mutable {
      self.InspectDroppedPaths(std::move(paths), hit);
    });
    return true;
  }
  const auto folder = FindDropDirectory(workspace->folders.Get(), hit->area.directory);
  if (!folder || !folder->directory || !folder->directory->CanWrite()) return false;
  tasks.Post([self = *this, folder, paths = std::move(paths)]() mutable {
    if (!self.CanDrop() || !folder->directory || !folder->directory->CanWrite()) return;
    const auto destination = *folder->directory;
    self.Status({}, {});
    self.Launch(true, [self, folder, destination, paths = std::move(paths)]() -> Task<void> {
      std::size_t copied = 0;
      std::string error;
      for (const auto& path : paths) {
        const auto result = co_await CopyDroppedPath(destination, path);
        if (result.Succeeded()) {
          ++copied;
        } else if (error.empty()) {
          error = path.Name() + " — " + result.Error().message;
        }
      }
      folder->expanded = true;
      self.LoadFolder(folder);
      if (error.empty()) {
        self.Status({}, StringVariant::Format(l10n::drop_copy_done, copied));
      } else {
        self.Status({}, StringVariant::Format(l10n::drop_copy_partial, copied, error));
      }
    });
  });
  return true;
}

void WorkbenchActions::InspectDroppedPaths(std::vector<File> paths, DropHit hit) const {
  if (!CanDrop()) return;
  Launch(true, [self = *this, paths = std::move(paths), hit]() mutable -> Task<void> {
    bool contains_directory = false;
    for (const auto& path : paths) {
      const auto info = co_await path.StatAsync();
      if (info.Succeeded() && info.Value().type == FileType::Directory) {
        contains_directory = true;
        break;
      }
    }
    if (!contains_directory) {
      self.OpenDroppedPaths(std::move(paths), hit);
      co_return;
    }
    self.ShowChoices("打开文件夹", "选择如何打开此工作区。替换当前工作区会关闭当前打开的文档，未保存的修改也会丢失。",
        {{"取消", [] {}},
         {"在新窗口打开", [self, paths] { self.OpenDroppedInNewWindow(paths); }, ChoiceTone::Secondary},
         {"替换当前工作区", [self, paths = std::move(paths), hit]() mutable {
            self.OpenDroppedPaths(std::move(paths), hit, true);
          }, ChoiceTone::Destructive}});
  });
}

void WorkbenchActions::OpenDroppedPaths(std::vector<File> paths, std::optional<DropHit> hit, bool replace) const {
  if (hit && !CanDrop()) return;
  if (replace) {
    workspace->tabs = std::vector<Tab>{};
    workspace->selected = 0;
    workspace->editors = DockTree{};
    workspace->folders = std::vector<Entry>{};
    workspace->active_project = 0;
    folio->Persist(*workspace);
  }
  Status({}, {});
  Launch(true, [self = *this, paths = std::move(paths), hit]() -> Task<void> {
    std::vector<Target> files;
    for (const auto& path : paths) {
      const auto info = co_await path.StatAsync();
      if (!info.Succeeded()) {
        self.Status({}, path.Name() + " — " + info.Error().message);
        continue;
      }
      const auto type = info.Value().type;
      if (type != FileType::Directory && type != FileType::File) continue;
      const bool writable = co_await RunWorker(DesktopDropCanWrite, path, type);
      FileSource source(path, type, writable);
      if (type == FileType::Directory) {
        co_await self.OpenDirectory(std::move(source), {});
      } else {
        files.push_back(std::make_shared<DocumentFile>(DocumentFile{std::move(source), {}, {}}));
      }
    }
    if (!files.empty()) co_await self.OpenTargets(std::move(files), {}, {}, hit, hit.has_value());
  });
}

void WorkbenchActions::OpenDroppedInNewWindow(std::vector<File> paths) const {
  if (!Available() || !application.SupportsMultipleWindows()) return;
  auto destination = std::make_shared<Workspace>();
  // The destination owns the task scope, dialogs and sidebar for this workspace.
  destination->startup_paths = std::move(paths);
  folio->installing_workspace = destination;
  try {
    application.OpenWindow(App, FolioWindowOptions());
  } catch (const std::exception& error) {
    folio->installing_workspace.reset();
    Status({}, error.what());
  }
}

Task<std::optional<FileSource>> OpenWorkspacePath(WorkspaceLocation location, FileType type) {
  if (location.path.empty()) {
    co_return std::nullopt;
  }
  const File file(location.path);
  const auto info = co_await file.StatAsync();
  if (!info.Succeeded() || info.Value().type != type) {
    co_return std::nullopt;
  }
  co_return FileSource(file, type, location.writable);
}

Task<void> WorkbenchActions::FillRestoredTab(Tab tab, Target target, Entry folder) const {
  auto loaded = co_await LoadDocument(std::move(target), *folio);
  if (!tab->unresolved.Get() || std::ranges::find(workspace->tabs.Get(), tab) == workspace->tabs->end()) {
    co_return;
  }
  if (auto* original = std::get_if<std::shared_ptr<const SavedDocument>>(&loaded)) {
    SetLoadedDocument(tab, *original, folder);
    folio->Persist(*workspace);
  } else {
    const auto& failure = std::get<OpenFailure>(loaded);
    if (failure.system_open) Status(tab, l10n::open_unsupported_type);
    else Status(tab, failure.message);
  }
}

Task<void> WorkbenchActions::RestoreTab(Tab tab, std::optional<FileSource> directory) const {
  const auto pending = tab->unresolved.Get();
  if (!pending) {
    co_return;
  }
  const auto& roots = workspace->folders.Get();
  const auto root = std::ranges::find_if(roots, [&](const Entry& folder) { return folder->id == pending->folder; });
  const auto folder = root == roots.end() ? Entry{} : *root;
  if (!directory) {
    auto local = co_await OpenWorkspacePath(pending->location, FileType::File);
    if (local) {
      std::optional<FileSource> parent;
      if (const auto local_parent = local->AsFile()->Parent()) {
        parent = FileSource(*local_parent, FileType::Directory, folder && folder->directory && folder->directory->CanWrite());
      }
      co_await FillRestoredTab(tab, std::make_shared<DocumentFile>(DocumentFile{*local, std::move(parent), {}}), folder);
      co_return;
    }
    directory = folder ? folder->directory : std::nullopt;
  }
  if (!directory || pending->relative.empty()) {
    co_return;
  }
  auto entry = co_await FindFolderFile(*directory, pending->relative);
  if (!entry.Succeeded()) {
    Status(tab, entry.Error().message);
    co_return;
  }
  auto file = std::move(entry.Value());
  co_await FillRestoredTab(tab, std::make_shared<DocumentFile>(
      DocumentFile{std::move(file.file), std::move(file.parent), {}}), folder);
}

void WorkbenchActions::FinishRestore() const {
  if (!workspace->restoring.Get()) {
    return;
  }
  workspace->restoring = false;
  folio->Persist(*workspace);
  folio->restoring = folio->restoring.Get() - 1;
  if (folio->restoring.Get() == 0) {
    const auto& active = folio->store->Get().active_window;
    for (const auto& weak : folio->windows) {
      if (const auto owner = weak.lock(); owner && owner->id == active && owner->window && owner->window->IsOpen()) {
        owner->window->Activate();
        break;
      }
    }
  }
}

void WorkbenchActions::RestoreWorkspace() const {
  if (!workspace->restoring.Get()) {
    return;
  }
  Launch(false, [self = *this]() -> Task<void> {
    const auto folders = self.workspace->folders.Get();
    for (const auto& folder : folders) {
      const auto pending = folder->unresolved.Get();
      if (pending) {
        auto directory = co_await OpenWorkspacePath(pending->location, FileType::Directory);
        if (directory && (co_await directory->AsFile()->ListChildrenAsync()).Succeeded()) {
          folder->directory = std::move(directory);
          folder->identity = co_await LocalIdentity(*folder->directory);
          folder->unresolved = std::nullopt;
        }
      }
    }
    const auto tabs = self.workspace->tabs.Get();
    for (const auto& tab : tabs) {
      co_await self.RestoreTab(tab);
    }
    self.FinishRestore();
  }, [self = *this](std::string error) {
    self.Status({}, std::move(error));
    self.FinishRestore();
  });
}

void WorkbenchActions::RestoreWindows() const {
  auto pending = std::exchange(folio->restore_windows, {});
  for (auto& record : pending) {
    folio->installing = std::move(record);
    try {
      application.OpenWindow(App, FolioWindowOptions());
    } catch (const std::exception& error) {
      folio->installing.reset();
      folio->restoring = folio->restoring.Get() - 1;
      Status({}, error.what());
    }
  }
}

void WorkbenchActions::RelocateTab(Tab tab) const {
  const auto pending = tab->unresolved.Get();
  if (!Available() || !pending || workspace->restoring.Get()) {
    return;
  }
  const auto& roots = workspace->folders.Get();
  const auto root = std::ranges::find_if(roots, [&](const Entry& folder) { return folder->id == pending->folder; });
  if (root != roots.end() && (*root)->unresolved.Get()) {
    RelocateFolder(*root);
    return;
  }
  if (!picker->CanOpenFiles()) return;
  Launch(true, [self = *this, tab]() -> Task<void> {
    const auto file = co_await self.picker->OpenFileAsync({});
    if (file) {
      co_await self.FillRestoredTab(tab, std::make_shared<DocumentFile>(DocumentFile{*file, {}, {}}), {});
    }
  });
}

void WorkbenchActions::RelocateFolder(Entry folder) const {
  const auto pending = folder->unresolved.Get();
  if (!Available() || !pending || workspace->restoring.Get() || !picker->CanOpenDirectories()) {
    return;
  }
  Launch(true, [self = *this, folder, writable = pending->location.writable]() -> Task<void> {
    const auto reference = co_await self.picker->OpenDirectoryAsync(writable && self.picker->CanOpenDirectories(true));
    if (!reference) {
      co_return;
    }
    folder->directory = *reference;
    folder->name = reference->Name().empty() ? folder->name : reference->Name();
    folder->identity = co_await LocalIdentity(*folder->directory);
    folder->unresolved = std::nullopt;
    if (folder->mounted.Get()) {
      self.SetExpanded(folder, true);
    }
    co_await self.RestoreFolderTabs(folder);
  });
}

Task<void> WorkbenchActions::RestoreFolderTabs(Entry folder) const {
  const auto tabs = workspace->tabs.Get();
  for (const auto& tab : tabs) {
    const auto& record = tab->unresolved.Get();
    if (record && record->folder == folder->id) {
      co_await RestoreTab(tab, *folder->directory);
    }
  }
}

void WorkbenchActions::PickOpen(OpenRequest request) const {
  if (!Available()) {
    return;
  }
  Status({}, {});
  Launch(true, [self = *this, request = std::move(request)] { return self.OpenPicked(request); });
}

Task<void> WorkbenchActions::OpenPicked(OpenRequest request) const {
  if (request.kind == OpenKind::File) {
    if (const auto file = co_await picker->OpenFileAsync({})) {
      auto target = std::make_shared<DocumentFile>(DocumentFile{*file, {}, {}});
      co_await OpenTargets(std::vector{std::move(target)}, {}, std::move(request.recent_id));
    }
    co_return;
  }
  // Mount work folders with a reusable write grant when the platform supports it.
  const bool writable = picker->CanOpenDirectories(true) && request.folder_writable.value_or(true);
  if (const auto directory = co_await picker->OpenDirectoryAsync(writable)) {
    co_await OpenDirectory(*directory, std::move(request.recent_id));
  }
}

Task<void> WorkbenchActions::OpenDirectory(FileSource directory, std::string recent_id) const {
  const auto folder = co_await AddFolder(std::move(directory), std::move(recent_id));
  const auto& source = *folder->directory;
  folder->recent_id = folio->Remember({{folder->recent_id, folder->name, folio->Location(source), RecentKind::Folder},
                                      {}, source});
}

OpenKind RecentOpenKind(RecentKind kind) {
  return kind == RecentKind::Folder ? OpenKind::Folder : OpenKind::File;
}

void WorkbenchActions::ShowPathFolder(FileSource folder) const {
  if (!Available()) return;
  workspace->left_panel = std::string{};
  workspace->prefer_right_panel = false;
  Launch(false, [self = *this, folder = std::move(folder)] {
    return self.OpenDirectory(folder, {});
  });
}

void WorkbenchActions::OpenRecent(Recent item) const {
  if (!Available()) return;
  Status({}, {});
  Launch(true, [self = *this, item = std::move(item)]() -> Task<void> {
    const auto& record = item->record;
    const auto kind = RecentOpenKind(record.kind);
    if (item->target) {
      co_await self.OpenTargets(std::vector{item->target}, {}, record.id);
      co_return;
    }
    auto source = item->directory ? item->directory
        : co_await OpenWorkspacePath(record.location, kind == OpenKind::File ? FileType::File : FileType::Directory);
    if (source) {
      if (kind == OpenKind::File) {
        co_await self.OpenTargets(std::vector{std::make_shared<DocumentFile>(DocumentFile{*source, {}, {}})}, {}, record.id);
      } else {
        co_await self.OpenDirectory(*source, record.id);
      }
      co_return;
    }
    co_await self.OpenPicked({.kind = kind, .recent_id = record.id, .folder_writable = record.location.writable});
  });
}

void WorkbenchActions::RemoveExternalFolder(const Entry& folder) const {
  if (Available()) {
    folder->mounted = false;
    workspace->PruneFolders();
  }
}

Task<Entry> WorkbenchActions::AddFolder(FileSource directory, std::string recent_id) const {
  const auto identity = co_await LocalIdentity(directory);
  workspace->files_open = true;
  sidebar_open = true;
  for (const auto folder : workspace->folders.Get()) {
    if ((identity && identity == folder->identity) || (!recent_id.empty() && recent_id == folder->recent_id)) {
      folder->mounted = true;
      workspace->active_project = folder->id;
      if (!recent_id.empty()) {
        folder->recent_id = std::move(recent_id);
      }
      if (!folder->directory || !identity || (directory.CanWrite() && !folder->directory->CanWrite())) {
        if (auto name = directory.Name(); !name.empty()) {
          folder->name = std::move(name);
        }
        folder->directory = std::move(directory);
        folder->identity = identity;
        folder->unresolved = std::nullopt;
        folder->load = FolderLoad::Unloaded;
      }
      SetExpanded(folder, true);
      co_await RestoreFolderTabs(folder);
      co_return folder;
    }
  }
  auto name = directory.Name();
  if (name.empty()) {
    name = identity ? identity->Path() : GetString(l10n::folder);
  }
  auto folder = std::make_shared<FolderEntry>(FolderEntry{
      ++workspace->next_entry, std::move(name), std::move(directory), {}, identity,
  });
  folder->recent_id = std::move(recent_id);
  workspace->folders.Update([&](auto& roots) { roots.push_back(folder); });
  workspace->active_project = folder->id;
  SetExpanded(folder, true);
  co_return folder;
}

void WorkbenchActions::SetExpanded(const Entry& entry, bool expanded) const {
  if (entry->directory) {
    entry->expanded = expanded;
    if (expanded && entry->load.Get() != FolderLoad::Loading) {
      LoadFolder(entry);
    }
  }
}

void WorkbenchActions::LoadFolder(Entry entry) const {
  const auto generation = ++entry->load_generation;
  entry->load = FolderLoad::Loading;
  entry->error = std::string{};
  Launch(false, [self = *this, entry, generation]() -> Task<void> {
    auto children = co_await entry->directory->ListChildrenAsync();
    if (entry->load_generation != generation) {
      co_return;
    }
    if (!children.Succeeded()) {
      entry->error = children.Error().message;
      entry->load = FolderLoad::Failed;
      co_return;
    }
    const auto old_children = entry->children.Get();
    std::vector<Entry> rows;
    for (auto& child : children.Value()) {
      auto name = child.Name();
      if (name.empty() || (child.Type() != FileType::Directory && child.Type() != FileType::File)) {
        continue;
      }
      const auto existing = std::ranges::find_if(old_children, [&](const Entry& row) {
        return row->directory && child.Type() == FileType::Directory && row->name == name;
      });
      if (existing != old_children.end()) {
        auto& previous = *(*existing)->directory;
        const auto local = previous.AsFile();
        if (child.CanWrite() || !previous.CanWrite() || !local || child.AsFile() != local) {
          previous = std::move(child);
        }
        rows.push_back(*existing);
      } else {
        auto row = std::make_shared<FolderEntry>(FolderEntry{++self.workspace->next_entry, std::move(name), {}, {}, {}});
        row->parent = entry;
        if (child.Type() == FileType::Directory) {
          row->directory = std::move(child);
        } else {
          row->file = std::make_shared<DocumentFile>(DocumentFile{std::move(child), entry->directory, {}});
        }
        rows.push_back(std::move(row));
      }
    }
    std::ranges::sort(rows, [](const Entry& left, const Entry& right) {
      if (left->directory.has_value() != right->directory.has_value()) {
        return left->directory.has_value();
      }
      return left->name < right->name;
    });
    entry->children = std::move(rows);
    entry->load = FolderLoad::Loaded;
  }, [entry, generation](std::string error) {
    if (entry->load_generation == generation) {
      entry->error = std::move(error);
      entry->load = FolderLoad::Failed;
    }
  });
}

bool ValidChildName(std::string_view name) {
  return !name.empty() && !name.ends_with('.') && !name.ends_with(' ') &&
      name.find_first_of("\\/:*?\"<>|") == name.npos &&
      std::ranges::none_of(name, [](unsigned char ch) { return ch < 32; });
}

using DialogSubmission = std::function<void()>;

template <class Prepare>
auto SubmitDialog(Prepare prepare, std::optional<TaskScope> text_input_tasks = {}) {
  return [prepare, text_input_tasks] {
    if (auto submit = prepare()) {
      // Finish the text-input event before dismissing the dialog or opening another layer.
      if (text_input_tasks) {
        text_input_tasks->Post(std::move(submit));
      } else {
        submit();
      }
    }
  };
}

[[huxerui::composable]]
View OutputDialog(DialogContext context, std::string name, std::string message, StringVariant action_label,
                  std::function<void(std::string)> action, std::function<void()> cancel) {
  const auto& theme = UseTheme();
  const auto tasks = UseTaskScope();
  const auto filename = UseState(TextEditingValue::FromText(std::move(name)));
  const auto prepare = [context, filename, action]() -> DialogSubmission {
    const auto& field = filename.Get();
    if (field.composition || !ValidChildName(field.text)) return {};
    return [context, action, name = field.text] {
      if (context.Dismiss()) action(name);
    };
  };
  return DialogPanel(Column {
    Text(l10n::save_as, TextRole::Title),
    message.empty() ? View{} : Text(std::move(message)).With(Foreground(theme.colors.on_surface_variant)),
    TextField(filename).Label(l10n::file_name).Variant(TextFieldVariant::Outlined)
        .OnChanged([filename](const TextEditingValue& next) { filename = next; })
        .OnSubmitted(SubmitDialog(prepare, tasks)).Key("output-name"),
    DialogActions(theme,
      Button(l10n::cancel).OnClick([context, cancel] {
        context.Dismiss();
        cancel();
      }),
      Button(std::move(action_label)).OnClick(SubmitDialog(prepare))
          .With(Enabled(!filename->composition && ValidChildName(filename->text)))),
  }, theme, 420.0F);
}

[[huxerui::composable]]
View ChoiceDialog(DialogContext context, const StringVariant& title, const StringVariant& message,
                  const std::vector<Choice>& choices) {
  const auto& theme = UseTheme();
  const auto cancel_focus = UseViewHandle();
  Lifecycle([cancel_focus] { cancel_focus.RequestFocus(); });
  View cancel;
  View primary;
  View secondary;
  bool destructive = false;
  for (const auto& choice : choices) {
    auto button = Button(choice.label).OnClick([context, action = choice.action] {
      context.Dismiss();
      action();
    });
    switch (choice.tone) {
    case ChoiceTone::Cancel: cancel = std::move(button).With(cancel_focus); break;
    case ChoiceTone::Primary: primary = button; break;
    case ChoiceTone::Secondary:
    case ChoiceTone::Destructive:
      secondary = button;
      destructive = choice.tone == ChoiceTone::Destructive;
      break;
    }
  }
  return ScrollableDialogPanel(
    Text(title, TextRole::Title),
    ScrollView(Text(message).With(Foreground(theme.colors.on_surface_variant)))
        .With(Frame{.max_height = 168.0F}, ScrollBar()),
    Column {
      Divider(),
      DialogActions(theme, cancel, primary, secondary, destructive),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    theme, 440.0F);
}

void WorkbenchActions::ShowChoices(StringVariant title, StringVariant message, std::vector<Choice> choices,
                                   bool dismiss_on_cancel) const {
  dialog.Show(DialogFactory{[title = std::move(title), message = std::move(message),
                            choices = std::move(choices)](DialogContext context) {
    return ChoiceDialog(context, title, message, choices);
  }}, {.dismiss_on_outside_press = false, .dismiss_on_cancel = dismiss_on_cancel});
}

#ifdef FREEIDE_HAS_PLUGINKIT
[[huxerui::composable]]
View PluginsPage(DialogContext context, WorkbenchActions actions) {
  const auto& theme = UseTheme();
  const auto tasks = actions.application_tasks;
  const auto message = UseState(std::string{});
  const auto plugins = actions.folio->file_plugins;
  const bool ready = plugins && plugins->ready.Get();
  using Work = FilePlugins::PackageWork;
  const auto work = plugins ? plugins->package_work.Get() : Work::Idle;
  const bool busy = work != Work::Idle;
  Views notices;
  const auto& installation = actions.folio->plugin_install_status.Get();
  if (!installation.filename.empty() && installation.phase != PluginInstallPhase::Installed) {
    notices.Add(PluginInstallCard(installation).Key(installation.filename));
  }
  if (busy && work != Work::Installing) {
    notices.Add(Text(work == Work::Inspecting ? l10n::plugins_inspecting : l10n::working));
    notices.Add(ProgressBar());
  }
  std::vector<InstalledPluginEntry> entries;
#ifdef FREEIDE_HAS_BUILTIN_LSP
  entries.push_back({.id = language::builtin_id, .enabled = true, .extensions = {"freeide.editor-extensions"},
      .configure = [context, actions] {
        if (context.Dismiss()) actions.tasks.Post([actions] { actions.ShowSettings("language-servers"); });
      }});
#endif
  if (ready) {
    for (const auto& entry : plugins->Catalog()) {
      const auto id = entry.package.id;
#ifdef FREEIDE_HAS_BUILTIN_LSP
      if (id == language::builtin_id) continue;
#endif
      const auto digest = entry.package.digest;
      InstalledPluginEntry item{.id = id, .version = entry.package.version, .enabled = entry.enabled};
      for (const auto& extension : entry.package.extensions) item.extensions.push_back(extension.Point());
      item.toggle = [tasks, plugins, message, id, enabled = entry.enabled] {
        if (plugins->package_work.Get() != Work::Idle) return;
        plugins->package_work = Work::Changing;
        message = std::string{};
        tasks.Launch([plugins, message, id, enabled]() -> Task<void> {
          try {
            co_await plugins->SetEnabled(id, !enabled);
          } catch (const std::exception& error) {
            message = error.what();
          }
          plugins->package_work = Work::Idle;
        });
      };
      item.remove = [context, actions, plugins, id, digest] {
        if (!context.Dismiss()) return;
        actions.tasks.Post([actions, plugins, id, digest] {
          actions.ConfirmRemovePlugin(plugins, id, digest);
        });
      };
      entries.push_back(std::move(item));
    }
  }
  const auto error = message->empty() ? (plugins ? (ready ? plugins->startup_error : std::string{})
                                               : actions.folio->file_plugins_error) : message.Get();
  if (!error.empty()) notices.Add(Text(error).With(Foreground(theme.colors.error)));
  else if (!ready) notices.Add(Text(plugins ? l10n::working : l10n::plugins_unavailable));
  auto import_action = Button(l10n::plugins_install).OnClick([context, actions] {
    if (context.Dismiss()) actions.tasks.Post([actions] { actions.PickPlugin(); });
  }).With(Enabled(ready && !busy && actions.picker->CanOpenFiles()));
  const auto toast = UseToast();
  auto browse_action = Button(l10n::plugins_organization).OnClick([toast] {
    if (const auto url = ParseWebUrl("https://github.com/Free-IDE")) OpenBrowser(*url, toast);
  }).Key("plugin-organization");
  import_action = Flow{std::move(import_action), std::move(browse_action)}.With(Spacing(8.0F));
  View status = notices.Size() ? View(Column{std::move(notices)}.With(Spacing(8.0F),
      CrossAlign(CrossAxisAlignment::Stretch))) : View{};
  return PluginManagerPage(std::move(entries), std::move(status), std::move(import_action), busy);
}

void WorkbenchActions::ShowPlugins() const {
  ShowSettings("plugins-options");
}

struct PluginSourceSnapshot {
  File directory;
  File bundle;

  explicit PluginSourceSnapshot(File owned_directory)
      : directory(std::move(owned_directory)), bundle(directory.Child("package.hpk")) {}
  PluginSourceSnapshot(const PluginSourceSnapshot&) = delete;
  PluginSourceSnapshot& operator=(const PluginSourceSnapshot&) = delete;
  ~PluginSourceSnapshot() { (void)directory.DeleteRecursively(); }
};

namespace {

std::shared_ptr<const PluginSourceSnapshot> CreatePluginSnapshot(const File& temporary) {
  // UUID v4 names plus exclusive creation prevent reuse of an existing directory.
  std::random_device random;
  std::array<unsigned char, 16> uuid{};
  for (auto& byte : uuid) byte = static_cast<unsigned char>(random());
  uuid[6] = (uuid[6] & 0x0f) | 0x40;
  uuid[8] = (uuid[8] & 0x3f) | 0x80;
  constexpr char hex[] = "0123456789abcdef";
  std::string name = "freeide-plugin-";
  for (std::size_t i = 0; i < uuid.size(); ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) name += '-';
    name += hex[uuid[i] >> 4];
    name += hex[uuid[i] & 15];
  }
  const auto directory = temporary.Child(name);
  const auto utf8 = directory.Path();
  const auto path = std::filesystem::path(std::u8string_view(
      reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
  if (!std::filesystem::create_directory(path)) throw std::runtime_error("Cannot create private plugin storage");
  auto snapshot = std::make_shared<const PluginSourceSnapshot>(directory);
  std::filesystem::permissions(path, std::filesystem::perms::owner_all, std::filesystem::perm_options::replace);
  return snapshot;
}

constexpr std::uint64_t max_plugin_bundle_bytes = 8ULL * 1024 * 1024 * 1024;

Task<std::shared_ptr<const PluginSourceSnapshot>> CopyPluginSource(
    AsyncInputStream input, File temporary) {
  const auto snapshot = co_await RunWorker(CreatePluginSnapshot, temporary);
  auto output = co_await RunWorker([](std::shared_ptr<const PluginSourceSnapshot> source) {
    auto opened = source->bundle.OpenRandomAccess(FileAccessMode::WriteOnly, FileOpenMode::CreateNew);
    if (!opened.Succeeded()) throw std::runtime_error(opened.Error().message);
    return std::make_shared<RandomAccessStream>(std::move(opened.Value()));
  }, snapshot);
  std::uint64_t written = 0;
  for (;;) {
    auto chunk = co_await input.ReadAsync(64 * 1024);
    if (!chunk.Succeeded()) throw std::runtime_error(chunk.Error().message);
    if (chunk.Value().empty()) break;
    if (chunk.Value().size() > max_plugin_bundle_bytes - written) {
      throw std::runtime_error("Plugin bundle exceeds 8 GiB");
    }
    const auto length = chunk.Value().size();
    co_await RunWorker([](std::shared_ptr<const PluginSourceSnapshot> source,
                         std::shared_ptr<RandomAccessStream> stream, std::uint64_t offset, Bytes bytes) {
      const auto result = stream->WriteAt(offset, bytes);
      if (!result.Succeeded()) throw std::runtime_error(result.Error().message);
    }, snapshot, output, written, std::move(chunk.Value()));
    written += length;
  }
  co_await RunWorker([](std::shared_ptr<const PluginSourceSnapshot> source,
                       std::shared_ptr<RandomAccessStream> stream) {
    const auto result = stream->Close();
    if (!result.Succeeded()) throw std::runtime_error(result.Error().message);
  }, snapshot, output);
  co_return snapshot;
}

Task<std::shared_ptr<const PluginSourceSnapshot>> SnapshotPluginSource(
    FileReference file, File temporary, std::string invalid_name) {
  if (file.Type() != FileType::File || !IsPluginArchiveName(file.Name())) {
    throw std::runtime_error(std::move(invalid_name));
  }
  if (const auto size = file.Size(); size && *size > max_plugin_bundle_bytes) {
    throw std::runtime_error("Plugin bundle exceeds 8 GiB");
  }
  auto input = co_await file.OpenReadAsync();
  if (!input.Succeeded()) throw std::runtime_error(input.Error().message);
  co_return co_await CopyPluginSource(std::move(input.Value()), std::move(temporary));
}

Task<std::shared_ptr<const PluginSourceSnapshot>> SnapshotPluginSource(
    File file, File temporary, std::string invalid_name) {
  if (!IsPluginArchiveName(file.Name())) throw std::runtime_error(std::move(invalid_name));
  const auto info = co_await file.StatAsync();
  if (!info.Succeeded()) throw std::runtime_error(info.Error().message);
  if (info.Value().type != FileType::File) throw std::runtime_error(std::move(invalid_name));
  if (info.Value().size > max_plugin_bundle_bytes) throw std::runtime_error("Plugin bundle exceeds 8 GiB");
  auto input = co_await file.OpenReadAsync();
  if (!input.Succeeded()) throw std::runtime_error(input.Error().message);
  co_return co_await CopyPluginSource(std::move(input.Value()), std::move(temporary));
}

PluginPackagePreview ReadPluginPreview(const huxerui::pluginkit::PackageInspection& inspection, std::string filename) {
  PluginPackagePreview preview{std::move(filename), inspection.package.id, inspection.package.version,
                               inspection.target, {}};
  for (const auto& extension : inspection.package.extensions) preview.extensions.push_back(extension.Point());
  preview.bundle_targets = inspection.bundle_targets;
  return preview;
}

void PluginInstallLog(const State<PluginInstallStatus>& status, PluginInstallPhase phase, std::string line) {
  status.Update([&](PluginInstallStatus& next) {
    next.phase = phase;
    if (next.log.size() == 50) next.log.erase(next.log.begin());
    next.log.push_back(std::move(line));
  });
}

void ShowNotificationDetails(DialogHandle dialog, StringVariant title, std::string log) {
  dialog.Show(DialogFactory{[title = std::move(title), log = std::move(log)](DialogContext context) {
    return ChoiceDialog(context, title, log, {{l10n::close, [] {}}});
  }}, {.dismiss_on_outside_press = false});
}

[[huxerui::composable]]
View PluginNotifications(std::string title, View content) {
  // Keep the service stable across editor snapshots and update the localized title in place.
  const auto current_title = UseState(title);
  Lifecycle([current_title, title] { current_title = title; }, title);
  using freeide::plugins::PanelNotifications;
  const auto notifications = UseState(PanelNotifications{std::make_shared<const PanelNotifications::Show>(
      [center = UseService<NotificationCenter>(), window = UseWindow(), dialog = UseDialog(), current_title](PanelNotifications::Tone tone, std::string message) {
        if (!window.IsOpen() || message.empty()) return;
        const auto title = current_title.Get();
        NotificationMessage bubble{.title = title, .text = std::move(message)};
        if (tone != PanelNotifications::Tone::Success) {
          const bool error = tone == PanelNotifications::Tone::Error;
          bubble.tone = error ? NotificationTone::Error : NotificationTone::Warning;
          bubble.duration = error ? 0.0 : 12.0;
          bubble.details = [dialog, title, log = bubble.text] { ShowNotificationDetails(dialog, title, log); };
        }
        center->Show(std::move(bubble));
      })});
  return ProvideEnvironment(notifications.Get(), std::move(content));
}

void ShowPluginInstallLog(DialogHandle dialog, const PluginInstallStatus& installation) {
  std::string log = installation.filename;
  for (const auto& line : installation.log) {
    log += '\n';
    log += line;
  }
  ShowNotificationDetails(dialog, l10n::plugins_install_log, std::move(log));
}

Task<void> InstallPluginSource(std::shared_ptr<FilePlugins> plugins,
                               std::shared_ptr<const PluginSourceSnapshot> source,
                               huxerui::pluginkit::PackageApproval approval,
                               std::optional<std::string> installed_digest,
                               State<PluginInstallStatus> status, std::shared_ptr<Resources> resources,
                               std::shared_ptr<NotificationCenter> notifications, DialogHandle dialog,
                               Locale locale) {
  auto configuration = resources->Configuration();
  configuration.locale = std::move(locale);
  const auto text = [&](StringVariant label) { return resources->GetString(label, configuration); };
  using Phase = PluginInstallPhase;
  plugins->startup_error.clear();
  auto title = l10n::plugins_installed;
  auto tone = NotificationTone::Success;
  std::string error_message;
  try {
    PluginInstallLog(status, Phase::Installing, text(l10n::plugins_installing));
    const auto result = co_await plugins->Install(source->bundle, std::move(approval), std::move(installed_digest));
    const bool restart = result == huxerui::pluginkit::UpgradeStatus::RestartRequired;
    if (restart) {
      title = l10n::plugins_restart_required;
      tone = NotificationTone::Warning;
    }
    PluginInstallLog(status, restart ? Phase::RestartRequired : Phase::Installed, text(title));
  } catch (const std::exception& error) {
    title = l10n::plugins_install_failed;
    tone = NotificationTone::Error;
    error_message = error.what();
    PluginInstallLog(status, Phase::Failed, text(title) + "\n" + error_message);
  }
  plugins->package_work = FilePlugins::PackageWork::Idle;
  const auto installation = status.Get();
  auto message = installation.filename;
  if (!error_message.empty()) message += "\n" + error_message;
  notifications->Show(NotificationMessage{
      .title = text(title), .text = std::move(message), .tone = tone,
      .details = [dialog, installation] { ShowPluginInstallLog(dialog, installation); },
      .duration = tone == NotificationTone::Error ? 0.0 : tone == NotificationTone::Warning ? 12.0 : 6.0,
  });
}

} // namespace

void WorkbenchActions::InstallDroppedPlugin(File file) const {
  const auto plugins = folio->file_plugins;
  if (!Available() || !plugins || !plugins->ready.Get() || plugins->package_work.Get() != FilePlugins::PackageWork::Idle) {
    ShowChoices(l10n::plugins_title, GetString(l10n::plugins_unavailable), {{l10n::close, [] {}}});
    return;
  }
  Launch(true, [self = *this, plugins, file = std::move(file)]() mutable -> Task<void> {
    using Work = FilePlugins::PackageWork;
    if (!self.folio->temporary_directory) throw std::runtime_error("Temporary plugin storage is unavailable");
    if (plugins->package_work.Get() != Work::Idle) co_return;
    plugins->package_work = Work::Inspecting;
    struct ResetInspection {
      std::shared_ptr<FilePlugins> plugins;
      ~ResetInspection() { plugins->package_work = Work::Idle; }
    } reset{plugins};
    const auto filename = file.Name();
    auto source = co_await SnapshotPluginSource(std::move(file), *self.folio->temporary_directory,
        self.GetString(l10n::plugins_choose_archive));
    co_await self.ConfirmPluginSource(std::move(source), filename);
  }, [self = *this](std::string error) {
    self.ShowChoices(l10n::plugins_title, std::move(error), {{l10n::close, [] {}}});
  });
}

void WorkbenchActions::PickPlugin() const {
  const auto plugins = folio->file_plugins;
  using Work = FilePlugins::PackageWork;
  if (!Available() || !plugins || !plugins->ready.Get() || plugins->package_work.Get() != Work::Idle) return;
  Launch(true, [self = *this, plugins]() -> Task<void> {
    FilePickerFilter filter{.name = self.GetString(l10n::plugins_archive_type), .extensions = {"hpk", "zip"}};
    auto file = co_await self.picker->OpenFileAsync(std::move(filter));
    if (!file) {
      self.tasks.Post([self] { self.ShowPlugins(); });
      co_return;
    }
    if (!self.folio->temporary_directory) throw std::runtime_error("Temporary plugin storage is unavailable");
    if (plugins->package_work.Get() != Work::Idle) co_return;
    plugins->package_work = Work::Inspecting;
    struct ResetInspection {
      std::shared_ptr<FilePlugins> plugins;
      ~ResetInspection() { plugins->package_work = Work::Idle; }
    } reset{plugins};
    auto filename = file->Name();
    auto source = co_await SnapshotPluginSource(std::move(*file), *self.folio->temporary_directory,
        self.GetString(l10n::plugins_choose_archive));
    co_await self.ConfirmPluginSource(std::move(source), std::move(filename));
  }, [self = *this](std::string error) {
    self.ShowChoices(l10n::plugins_title, std::move(error), {{l10n::close, [self] { self.ShowPlugins(); }}});
  });
}

Task<void> WorkbenchActions::ConfirmPluginSource(std::shared_ptr<const PluginSourceSnapshot> source,
                                                std::string filename) const {
  const auto self = *this;
  const auto notifications = UseService<NotificationCenter>();
  const auto plugins = folio->file_plugins;
  using Work = FilePlugins::PackageWork;
  auto inspection = co_await InspectFilePlugin(
      std::shared_ptr<huxerui::pluginkit::PluginManager>(plugins, &plugins->manager), source->bundle);
  if (!inspection.approval) {
    throw std::runtime_error(inspection.verification && !inspection.verification->message.empty()
        ? inspection.verification->message : "Plugin package was not approved by the host verifier");
  }
  auto preview = ReadPluginPreview(inspection, std::move(filename));
  std::optional<std::string> installed_digest;
  const auto& catalog = plugins->Catalog();
  const auto installed = std::ranges::find_if(catalog, [&](const auto& entry) { return entry.package.id == preview.id; });
  if (installed != catalog.end()) {
    if (installed->pending_upgrade) throw std::runtime_error(GetString(l10n::plugins_restart_required));
    if (installed->package.version == preview.version) {
      throw std::runtime_error(GetString(l10n::plugins_same_version));
    }
    preview.installed_version = installed->package.version;
    installed_digest = installed->package.digest;
  }
  const auto install = [self, plugins, notifications, source, approval = *inspection.approval, installed_digest,
                        filename = preview.filename] {
    if (plugins->package_work.Get() != Work::Idle) return;
    plugins->package_work = Work::Installing;
    self.folio->plugin_install_status = PluginInstallStatus{.filename = filename, .phase = PluginInstallPhase::Installing};
    self.application_tasks.Launch(InstallPluginSource(plugins, source, approval, installed_digest,
        self.folio->plugin_install_status, self.resources, notifications, self.dialog, self.LocaleForSettings()));
  };
  // Each callback retains the snapshot until the confirmation's UI callbacks are released.
  self.dialog.Show(PluginInstallConfirmation, std::move(preview),
                   std::function<void()>([self, source] { self.ShowPlugins(); }), std::function<void()>(install));
}

void WorkbenchActions::ConfirmRemovePlugin(std::shared_ptr<FilePlugins> plugins, std::string id,
                                           std::string digest) const {
  ShowChoices(l10n::plugins_remove, id, {
      {l10n::cancel, [self = *this] { self.ShowPlugins(); }},
      {l10n::plugins_remove, [self = *this, plugins, id, digest] {
        if (plugins->package_work.Get() != FilePlugins::PackageWork::Idle) return;
        plugins->package_work = FilePlugins::PackageWork::Changing;
        self.ShowPlugins();
        self.application_tasks.Launch([plugins, id, digest]() -> Task<void> {
          plugins->startup_error.clear();
          try {
            co_await plugins->Uninstall(id, digest);
          } catch (const std::exception& error) {
            plugins->startup_error = error.what();
          }
          plugins->package_work = FilePlugins::PackageWork::Idle;
        });
      }, ChoiceTone::Destructive},
  });
}
#endif

#ifdef FREEIDE_HAS_BUILTIN_LSP
[[huxerui::composable]]
View LanguageServersSettings(DialogContext context, WorkbenchActions actions) {
  const auto file = actions.folio->settings->LspConfigurationFile();
  const auto failed = UseState(false);
  if (!file) return Text(l10n::lsp_unavailable);
  const auto& colors = UseTheme().colors;
  const AttributedText link{TextSpan(UseString(l10n::lsp_edit))
      .Style({.foreground = colors.primary, .decoration = TextDecoration::Underline}).Link(file->ToUri())};
  return Column{
    Text(l10n::lsp_description),
    Text(link).On<TextEvents::LinkActivated>([context, actions, file = *file, failed](const TextLinkActivation&) {
      if (!language::EnsureBuiltinConfiguration(file.Path())) {
        failed = true;
        return;
      }
      if (context.Dismiss()) actions.tasks.Post([actions, file] {
        actions.OpenKnown(std::make_shared<DocumentFile>(DocumentFile{FileSource(file, FileType::File, true), {}, file}));
      });
    }).Key("open-lsp-configuration"),
    Text(file->Path(), TextRole::Label).With(Foreground(colors.on_surface_variant)),
    Text(l10n::lsp_hint, TextRole::Label),
    failed.Get() ? View(Text(l10n::lsp_unavailable).With(Foreground(colors.error))) : View{},
  }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch));
}
#endif

void WorkbenchActions::ShowSettings(std::string page) const {
  if (!Available()) return;
  std::vector<NavigationPage> extra;
#ifdef FREEIDE_HAS_BUILTIN_LSP
  extra.push_back({"language-servers", l10n::lsp_settings,
      {"LSP", "clangd", "C++", "JSON", "lsp.json", l10n::lsp_description},
      [actions = *this](DialogContext context) { return LanguageServersSettings(context, actions); }});
#endif
#ifdef FREEIDE_HAS_PLUGINKIT
  extra.push_back({"plugins-options", l10n::plugins_title, {l10n::plugins_install, "Material Icon Theme", "PluginKit"},
      [actions = *this](DialogContext context) { return PluginsPage(context, actions); }, true});
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
  if (const auto plugins = folio->file_plugins) {
    for (const auto& metadata : plugins->SettingsPages()) {
      std::vector<StringVariant> keywords;
      keywords.reserve(metadata.keywords.size());
      for (const auto& keyword : metadata.keywords) keywords.emplace_back(keyword);
      extra.push_back({metadata.id, plugins->Label(metadata.id, "settings", LocaleForSettings(), metadata.title),
          std::move(keywords),
          [plugins, id = metadata.id](DialogContext) { return PluginSettingsContent(plugins, id); }});
    }
  }
#endif
#endif
  dialog.Show(SettingsDialog, std::move(extra), std::move(page));
}

void WorkbenchActions::ShowOpenFailures(std::vector<OpenFailure> failures) const {
  std::string message;
  for (const auto& failure : failures) {
    if (!message.empty()) {
      message += "\n\n";
    }
    message += failure.target->reference.Name();
    message += '\n';
    message += failure.message;
  }
  ShowChoices(l10n::open_document_failed, std::move(message), {{l10n::cancel, [self = *this] {
    self.workspace->showing_open_issues = false;
    self.ContinueClose();
  }}});
  workspace->showing_open_issues = true;
}

[[huxerui::composable]]
View NewChildDialog(DialogContext context, ChildKind kind, std::string folder, std::string name, std::string message,
                    std::function<void(std::string)> create) {
  const auto& theme = UseTheme();
  const auto tasks = UseTaskScope();
  const bool file = kind == ChildKind::File;
  auto initial = TextEditingValue::FromText(name.empty()
      ? (file ? UseString(l10n::untitled) + ".txt" : UseString(l10n::new_folder)) : name);
  initial.selection.anchor = 0;
  const auto value = UseState(std::move(initial));
  const auto child_name = [](const TextEditingValue& field) -> std::optional<std::string> {
    if (field.composition || !ValidChildName(field.text)) {
      return {};
    }
    return field.text;
  };
  const auto prepare = [context, create, value, child_name]() -> DialogSubmission {
    auto candidate = child_name(value.Get());
    if (!candidate) {
      return {};
    }
    return [context, create, name = std::move(*candidate)] {
      if (context.Dismiss()) {
        create(name);
      }
    };
  };
  return DialogPanel(Column {
    Text(file ? l10n::new_file : l10n::new_folder, TextRole::Title),
    Text(StringVariant::Format(l10n::create_in, folder), TextRole::Label).With(Foreground(theme.colors.on_surface_variant)),
    message.empty() ? View{} : Text(std::move(message), TextRole::Label).With(Foreground(theme.colors.error)),
    TextField(value).Label(file ? l10n::file_name : l10n::folder_name).Variant(TextFieldVariant::Outlined)
        .OnChanged([value](const TextEditingValue& next) { value = next; })
        .OnSubmitted(SubmitDialog(prepare, tasks)).Key("name"),
    DialogActions(theme,
      Button(l10n::cancel).OnClick([context] { context.Dismiss(); }),
      Button(l10n::create).OnClick(SubmitDialog(prepare)).With(Enabled(child_name(value.Get()).has_value()))).Key("actions"),
  }, theme, 400.0F);
}

void WorkbenchActions::RequestNewChild(Entry folder, ChildKind kind) const {
  if (!Available() || !folder->directory) {
    return;
  }
  if (folder->directory->CanWrite()) {
    PromptNewChild(std::move(folder), kind);
    return;
  }
  if (!picker->CanOpenDirectories(true)) {
    return;
  }
  ShowChoices(l10n::allow_folder_changes, StringVariant::Format(l10n::choose_writable_folder, folder->name), {
      {l10n::cancel, [] {}},
      {l10n::choose_folder, [self = *this, folder, kind] {
        self.Launch(true, [self, folder, kind]() -> Task<void> {
          const auto granted = co_await self.picker->OpenDirectoryAsync(true);
          if (!granted) {
            co_return;
          }
          const auto expected = co_await LocalIdentity(*folder->directory);
          if (expected && (co_await LocalIdentity(*granted)) != expected) {
            self.Status({}, l10n::choose_sidebar_folder);
            co_return;
          }
          if (expected) {
            folder->directory = *granted;
            self.PromptNewChild(folder, kind);
          } else {
            self.PromptNewChild(co_await self.AddFolder(*granted), kind);
          }
        });
      }, ChoiceTone::Primary},
  });
}

void WorkbenchActions::PromptNewChild(Entry folder, ChildKind kind, std::string name, std::string message) const {
  const auto local = folder->directory->AsFile();
  const auto location = local ? local->Path() : folder->name;
  dialog.Show(DialogFactory{[self = *this, folder = std::move(folder), kind, location,
                            name = std::move(name), message = std::move(message)](DialogContext context) {
    return NewChildDialog(context, kind, location, name, message,
                          [self, folder, kind](std::string value) { self.CreateChild(folder, kind, std::move(value)); });
  }});
}

Task<IoResult<FileSource>> CreateNamedFolder(FileSource parent, const std::string& name) {
  const IoError exists{IoErrorCode::AlreadyExists, "A file or folder already uses that name"};
  if (const auto local = parent.AsFile()) {
    const auto info = co_await local->Child(name).StatAsync();
    if (info.Succeeded()) {
      co_return IoResult<FileSource>::Failure(exists);
    }
    if (info.Error().code != IoErrorCode::NotFound) {
      co_return IoResult<FileSource>::Failure(info.Error());
    }
  } else {
    auto children = co_await parent.ListChildrenAsync();
    if (!children.Succeeded()) {
      co_return IoResult<FileSource>::Failure(children.Error());
    }
    if (std::ranges::any_of(children.Value(), [&](const FileSource& child) { return child.Name() == name; })) {
      co_return IoResult<FileSource>::Failure(exists);
    }
  }
  co_return co_await parent.CreateDirectoryAsync(name);
}

Task<IoResult<FileSource>> CreateEmptyFile(FileSource parent, const std::string& name, std::optional<File> temporary) {
  // JSON starts as a regular empty object. All other new files start empty.
  const std::string text = LowerAscii(name).ends_with(".json") ? "{}\n" : "";
#if !defined(__EMSCRIPTEN__)
  if (!parent.Reference()) {
    co_return co_await RunWorker([](File file, const std::string& text) -> IoResult<FileSource> {
      auto output = file.OpenRandomAccess(FileAccessMode::WriteOnly, FileOpenMode::CreateNew);
      if (!output.Succeeded()) return IoResult<FileSource>::Failure(output.Error());
      if (!text.empty()) {
        const auto written = output.Value().WriteAt(0, std::as_bytes(std::span(text)));
        if (!written.Succeeded()) return IoResult<FileSource>::Failure(written.Error());
      }
      const auto closed = output.Value().Close();
      if (!closed.Succeeded()) return IoResult<FileSource>::Failure(closed.Error());
      return IoResult<FileSource>::Success(FileSource(std::move(file), FileType::File, true));
    }, parent.AsFile()->Child(name), text);
  }
#endif
  if (!temporary) {
    co_return IoResult<FileSource>::Failure({IoErrorCode::Io, "Temporary storage is unavailable"});
  }
  const auto staged = temporary->Child(UniqueName("folio-new-"));
  if (!(co_await temporary->CreateDirectoriesAsync()) || !(co_await staged.WriteStringAsync(text))) {
    (void)co_await staged.DeleteAsync();
    co_return IoResult<FileSource>::Failure({IoErrorCode::Io, "Could not prepare the new document"});
  }
  auto created = co_await parent.CopyFileFromAsync(staged, name);
  (void)co_await staged.DeleteAsync();
  co_return created;
}

void WorkbenchActions::CreateChild(Entry folder, ChildKind kind, std::string name) const {
  if (!Available() || !folder->directory || !folder->directory->CanWrite()) {
    return;
  }
  Status({}, {});
  Launch(true, [self = *this, folder = std::move(folder), kind, name = std::move(name)]() -> Task<void> {
    const auto directory = *folder->directory;
    auto created = kind == ChildKind::File
        ? co_await CreateEmptyFile(directory, name, self.folio->temporary_directory)
        : co_await CreateNamedFolder(directory, name);
    if (!created.Succeeded()) {
      if (created.Error().code == IoErrorCode::AlreadyExists) {
        self.PromptNewChild(folder, kind, name, self.GetString(l10n::name_already_used));
      } else {
        self.Status({}, created.Error().message);
      }
      co_return;
    }
    folder->expanded = true;
    self.LoadFolder(folder);
    if (kind == ChildKind::File) {
      co_await self.OpenTargets(std::vector{std::make_shared<DocumentFile>(
          DocumentFile{std::move(created.Value()), directory, {}})}, folder);
    }
  });
}

void WorkbenchActions::RequestSave(Tab tab, WriteKind kind) const {
  if (!tab || tab->unresolved.Get() || !Available() || tab->Busy()) {
    return;
  }
  file_menu_focus.RequestFocus();
  tasks.Post([self = *this, tab = std::move(tab), kind] {
    if (self.Available()) {
      self.StartSave(tab, kind);
    }
  });
}

void WorkbenchActions::StartSave(Tab tab, WriteKind kind, std::function<void(bool)> complete) const {
  if (tab->Busy()) {
    if (complete) {
      complete(false);
    }
    return;
  }
  // Authorization, retries and Save As all belong to the same user request.
  const auto snapshot = tab->content.Snapshot();
  auto request = std::make_shared<SaveRequest>(SaveRequest{std::move(tab), snapshot, std::move(complete)});
  request->tab->saving = true;
  Status({}, {});
  Status(request->tab, {});
  if (kind == WriteKind::Save) SaveOriginal(request);
  else ChooseOutput(request);
}

void WorkbenchActions::FinishSave(const Save& request, bool saved) const {
  request->tab->saving = false;
  if (auto complete = std::exchange(request->complete, {})) {
    tasks.Post([complete = std::move(complete), saved] { complete(saved); });
  }
  ContinueClose();
}

void WorkbenchActions::MarkSaved(const Save& request, Target target) const {
  const auto& original = request->tab->saved.Get();
  if (original && !SameFile(original->target, target)) {
    request->tab->source_folder = nullptr;
    request->tab->source_relative.clear();
  }
#ifdef FREEIDE_HAS_BUILTIN_LSP
  if (const auto config = folio->settings->LspConfigurationFile(); config && target->reference.AsFile() == config)
    ++folio->settings->lsp_revision;
#endif
  request->tab->comparison = nullptr;
  request->tab->saved = std::make_shared<const SavedDocument>(SavedDocument{target, request->snapshot});
  folio->Remember({{{}, target->Name(), folio->Location(target->reference), RecentKind::File}, target, {}});
  folio->Persist(*workspace);
  if (request->tab->Dirty()) Status(request->tab, l10n::new_changes_need_saving);
  else Status(request->tab, StringVariant::Format(l10n::saved_document, request->tab->Name()));
  FinishSave(request, true);
}

void WorkbenchActions::ChooseOutput(Save request, std::string message) const {
  const bool directory = picker->CanOpenDirectories(true);
  if (!directory && !picker->CanSaveFiles()) {
    Status(request->tab, l10n::writable_folder_required);
    FinishSave(request, false);
    return;
  }
  auto name = request->tab->Name();
  if (!request->tab->saved.Get() && name.find('.') == name.npos) name += ".txt";
  if (!directory) {
    if (!message.empty()) message += "\n\n";
    message += GetString(l10n::save_folder_required);
  }
  const auto action = directory ? l10n::choose_folder_and_save : l10n::save;
  dialog.Show(DialogFactory{[self = *this, request, message = std::move(message), action,
                             name = std::move(name)](DialogContext context) {
    return OutputDialog(context, name, message, action,
        [self, request](std::string name) { self.WriteNew(request, std::move(name)); },
        [self, request] { self.FinishSave(request, false); });
  }}, {.dismiss_on_outside_press = false, .dismiss_on_cancel = false});
}

void WorkbenchActions::WriteNew(Save request, std::string name) const {
  if (workspace->picking.Get()) {
    FinishSave(request, false);
    return;
  }
  if (!folio->temporary_directory) {
    Status(request->tab, l10n::temporary_storage_unavailable);
    FinishSave(request, false);
    return;
  }
  const auto temporary = *folio->temporary_directory;
  const auto extension = name.rfind('.');
  const auto suffix = extension == name.npos || extension == 0 ? std::string{} : name.substr(extension);
  const auto staged = temporary.Child(UniqueName("freeide-save-") + suffix);
  const auto failed = [self = *this, request, staged](std::string message) {
    (void)staged.Delete();
    self.Status(request->tab, std::move(message));
    self.FinishSave(request, false);
  };
  if (!picker->CanOpenDirectories(true)) {
    // Invoke the save picker during the original user gesture on the Web.
    if (!temporary.CreateDirectories() || !staged.WriteString(request->snapshot->document.GetText())) {
      failed(GetString(l10n::prepare_document_failed));
      return;
    }
    const SaveFileOptions options{
        .suggested_name = name,
        .filter = suffix.empty() ? FilePickerFilter{} : FilePickerFilter{.name = "Source", .extensions = {suffix.substr(1)}},
    };
    Launch(true, [self = *this, request, staged, options]() -> Task<void> {
      const bool saved = co_await self.picker->SaveFileAsync(staged, options);
      (void)co_await staged.DeleteAsync();
      self.Status(request->tab, saved ? l10n::exported_copy : l10n::export_unsuccessful);
      // The picker does not return a target to bind to this tab.
      self.FinishSave(request, false);
    }, failed);
    return;
  }
  Launch(true, [self = *this, request, temporary, staged, name = std::move(name)]() -> Task<void> {
    const auto reference = co_await self.picker->OpenDirectoryAsync(true);
    if (!reference) {
      self.FinishSave(request, false);
      co_return;
    }
    const FileSource parent(*reference);
    if (!(co_await temporary.CreateDirectoriesAsync()) || !(co_await staged.WriteStringAsync(request->snapshot->document.GetText()))) {
      (void)co_await staged.DeleteAsync();
      self.Status(request->tab, l10n::prepare_document_failed);
      self.FinishSave(request, false);
      co_return;
    }
    auto copied = co_await parent.CopyFileFromAsync(staged, name);
    (void)co_await staged.DeleteAsync();
    if (!copied.Succeeded()) {
      self.OfferSaveAs(request, copied.Error().message);
      co_return;
    }
    auto target = std::make_shared<DocumentFile>(DocumentFile{std::move(copied.Value()), parent, {}});
    target->identity = co_await LocalIdentity(target->reference);
    self.MarkSaved(request, std::move(target));
  }, failed);
}

void WorkbenchActions::SaveOriginal(Save request) const {
  const auto original = request->tab->saved.Get();
  if (!original) {
    ChooseOutput(request);
    return;
  }
  if (original->plugin_preview) {
    FinishSave(request, false);
    return;
  }
  if (!request->tab->Dirty()) {
    Status(request->tab, l10n::document_already_saved);
    FinishSave(request, true);
    return;
  }
  const auto& target = original->target;
  if (!target->reference.AsFile()) {
    OfferSaveAs(request, GetString(l10n::provider_cannot_replace));
    return;
  }
  if (!target->reference.CanWrite()) {
    ChooseOriginalFolder(request, original);
    return;
  }
  Launch(false, [self = *this, request, original]() -> Task<void> {
    co_await self.WriteOriginalFile(request, original, original->target);
  }, [self = *this, request](std::string error) { self.OfferSaveAs(request, std::move(error)); });
}

void WorkbenchActions::ChooseOriginalFolder(Save request, std::shared_ptr<const SavedDocument> original) const {
  if (!picker->CanOpenDirectories(true)) {
    OfferSaveAs(request, GetString(l10n::original_needs_folder));
    return;
  }
  ShowChoices(l10n::authorize_original_folder,
      StringVariant::Format(l10n::authorize_original_folder_hint, request->tab->Name()), {
      {l10n::cancel, [self = *this, request] { self.FinishSave(request, false); }},
      {l10n::save_as_menu, [self = *this, request] { self.OfferSaveAs(request, {}); }, ChoiceTone::Secondary},
      {l10n::choose_folder, [self = *this, request, original] {
        self.Launch(true, [self, request, original]() -> Task<void> {
          const auto folder = co_await self.picker->OpenDirectoryAsync(true);
          if (!folder) {
            self.FinishSave(request, false);
            co_return;
          }
          const auto identity = co_await LocalIdentity(*folder);
          if (!identity || !original->target->identity || original->target->identity->Parent() != identity) {
            self.OfferSaveAs(request, self.GetString(l10n::original_not_in_folder));
            co_return;
          }
          auto file = co_await FindChild(*folder, original->target->reference.Name(), FileType::File);
          if (!file.Succeeded()) {
            self.OfferSaveAs(request, file.Error().message);
            co_return;
          }
          auto target = std::make_shared<DocumentFile>(
              DocumentFile{std::move(file.Value()), folder, original->target->identity});
          co_await self.WriteOriginalFile(request, original, std::move(target));
        }, [self, request](std::string error) { self.OfferSaveAs(request, std::move(error)); });
      }, ChoiceTone::Primary},
  });
}


Task<void> WorkbenchActions::WriteOriginalFile(Save request, std::shared_ptr<const SavedDocument> original, Target target) const {
  const auto local = target->reference.AsFile();
  if (!local || !target->reference.CanWrite()) {
    OfferSaveAs(request, GetString(l10n::provider_cannot_replace));
    co_return;
  }
  const auto written = co_await RunWorker(CommitSourceFile, target->identity.value_or(*local),
                                          original->content->document, request->snapshot->document);
  if (!written.Succeeded()) {
    OfferSaveAs(request, written.Error().message);
    co_return;
  }
  MarkSaved(request, std::move(target));
}

void WorkbenchActions::OfferSaveAs(Save request, std::string message) const {
  ChooseOutput(std::move(request), std::move(message));
}

void WorkbenchActions::RequestClose(Tab tab) const {
  if (workspace->closing.Get()) {
    return;
  }
  if (!tab || workspace->selected.Get() == tab->id) {
    file_menu_focus.RequestFocus();
  }
  workspace->closing = std::make_shared<CloseRequest>(CloseRequest{std::move(tab)});
  tasks.Post([self = *this] { self.ContinueClose(); });
}

bool WorkbenchActions::OnCloseRequest() const {
  if (std::exchange(workspace->allow_close, false)) {
    return false;
  }
  RequestClose();
  return true;
}

void WorkbenchActions::ContinueClose() const {
  const auto request = workspace->closing.Get();
  if (!request || !request->waiting || workspace->picking.Get() || workspace->showing_open_issues.Get()) {
    return;
  }
  const auto tabs = request->tab ? std::vector<Tab>{request->tab} : workspace->tabs.Get();
  if (std::ranges::any_of(tabs, [](const Tab& tab) { return tab->Busy(); })) {
    return;
  }
  request->waiting = false;
  auto dirty = std::make_shared<std::vector<Tab>>();
  for (const auto& tab : tabs) {
    if (tab->Dirty()) {
      dirty->push_back(tab);
    }
  }
  if (dirty->empty()) {
    FinishClose();
    return;
  }
  const auto title = request->tab ? l10n::save_before_close : l10n::save_before_close_window;
  std::string message;
  for (const auto& tab : *dirty) {
    if (!message.empty()) {
      message += '\n';
    }
    message += tab->Name();
  }
  ShowChoices(title, std::move(message), {
      {l10n::cancel, [self = *this] { self.CancelClose(); }},
      {dirty->size() == 1 ? l10n::discard : l10n::discard_all, [self = *this] { self.FinishClose(); }, ChoiceTone::Destructive},
      {dirty->size() == 1 ? l10n::save : l10n::save_all, [self = *this, dirty] { self.SaveBeforeClose(dirty, 0); },
       ChoiceTone::Primary},
  });
}

void WorkbenchActions::SaveBeforeClose(std::shared_ptr<const std::vector<Tab>> dirty, std::size_t index) const {
  if (index == dirty->size()) {
    FinishClose();
    return;
  }
  const auto& tab = (*dirty)[index];
  StartSave(tab, WriteKind::Save, [self = *this, dirty, index](bool saved) {
    const auto& current = (*dirty)[index];
    if (!saved || current->Dirty()) {
      self.CancelClose();
      if (saved) {
        self.Status(current, l10n::new_changes_need_saving);
      } else if (!current->status->empty()) {
        self.Status({}, current->Name() + ": " + current->status.Get());
      }
      return;
    }
    self.SaveBeforeClose(dirty, index + 1);
  });
}

void WorkbenchActions::FinishClose() const {
  const auto request = workspace->closing.Get();
  if (const auto& tab = request->tab) {
    auto tabs = workspace->tabs.Get();
    const auto found = std::ranges::find(tabs, tab);
    const auto index = static_cast<std::size_t>(found - tabs.begin());
    if (found != tabs.end()) {
      tabs.erase(found);
      workspace->tabs = tabs;
      const auto panel = PanelId(tab->id);
      const auto before = workspace->editors.Get();
      const auto* group = PanelGroup(before, panel);
      auto next = before.Remove(panel);
      auto replacement = group ? FirstSelectedPanel(group->Remove(panel)) : std::string{};
      if (replacement.empty()) replacement = FirstSelectedPanel(next);
      workspace->editors = std::move(next);
      if (workspace->selected.Get() == tab->id) {
        if (tabs.empty()) {
          workspace->selected = 0;
        } else {
          const auto preferred = workspace->Panel(replacement);
          Select(preferred ? preferred : tabs[std::min(index, tabs.size() - 1)]);
        }
      }
    }
    workspace->closing = nullptr;
    workspace->PruneFolders();
    folio->Persist(*workspace);
  } else {
#ifdef FREEIDE_HAS_BUILTIN_TERMINAL
    if (std::exchange(terminal->close_requested, true)) return;
    application_tasks.Launch([self = *this]() -> Task<void> {
      try {
        co_await self.terminal->CloseAsync();
      } catch (const std::exception& failure) {
        self.Status({}, failure.what());
        std::fprintf(stderr, "OmniFile terminal shutdown: %s\n", failure.what());
      } catch (...) {
        std::fprintf(stderr, "OmniFile terminal shutdown failed\n");
      }
      self.folio->Forget(*self.workspace);
      self.workspace->allow_close = true;
      self.window.Close();
    });
#else
    folio->Forget(*workspace);
    workspace->allow_close = true;
    window.Close();
#endif
  }
}

void WorkbenchActions::CancelClose() const { workspace->closing = nullptr; }

#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
// CodeEditor uses logical lines and UTF-16 columns. XML parsers return byte offsets.
std::optional<ce::TextPosition> PreviewPosition(std::string_view text, std::size_t offset) {
  if (offset > text.size() || (offset < text.size() && (text[offset] & 0xc0) == 0x80) ||
      (offset && offset < text.size() && text[offset - 1] == '\r' && text[offset] == '\n')) return {};
  ce::TextPosition p{};
  for (std::size_t i = 0; i < offset; ++i) {
    const unsigned char c = text[i];
    if (c == '\n' || c == '\r') {
      if (c == '\r' && i + 1 < offset && text[i + 1] == '\n') ++i;
      ++p.line;
      p.column = 0;
    } else if ((c & 0xc0) != 0x80) {
      p.column += c >= 0xf0 ? 2 : 1;
    }
  }
  return p;
}

// Member order keeps plugin code loaded until its last view has been destroyed.
struct PreviewMount {
  std::shared_ptr<EditorProviderHandle> handle;
  View content;
  std::string id;
  std::uint64_t catalog_revision;

  freeide::plugins::PreviewRunMenu* Menu() const {
    return dynamic_cast<freeide::plugins::PreviewRunMenu*>(handle->operator->());
  }
};

[[huxerui::composable]]
View CompanionPreview(std::shared_ptr<FilePlugins> plugins, Tab tab, ce::EditorController editor, EditorProviderInfo provider,
                      std::uint64_t revision) {
  const auto& theme = UseTheme();
  const auto mounted = UseState(std::shared_ptr<PreviewMount>{});
  const auto error = UseState(std::string{});
  const auto name = tab->Name();
  Lifecycle([plugins, mounted, error, name, id = provider.id, revision, tab] {
    mounted = nullptr;
    error = std::string{};
    try {
      if (auto handle = plugins->CreateProvider(id, name, revision)) {
        auto content = (*handle)->Content();
        if (!content) throw std::runtime_error("Empty preview");
        mounted = std::make_shared<PreviewMount>(PreviewMount{std::move(handle), std::move(content), id, revision});
        if (mounted.Get()->Menu()) tab->preview_mount = std::weak_ptr(mounted.Get());
      }
    } catch (...) {
      error = id;
    }
    return [tab, owner = std::weak_ptr(mounted.Get())] {
      if (tab->preview_mount.Get().lock() == owner.lock()) tab->preview_mount = std::weak_ptr<PreviewMount>{};
    };
  }, provider.id, name, revision);
  const auto instance = mounted.Get();
  View body;
  if (instance) {
    const auto snapshot = tab->content.Snapshot();
    freeide::plugins::EditorPreview preview{tab->id, snapshot->revision, name,
        std::make_shared<const std::string>(snapshot->document.GetText())};
    freeide::plugins::EditorPreviewLocation location;
    if (const auto& saved = tab->saved.Get()) {
      if (const auto file = saved->target->reference.AsFile()) {
        if (const auto parent = file->Parent()) location.directory = parent->Path();
      }
    }
    using Highlighting = freeide::plugins::PreviewHighlighting;
    const Highlighting highlighting{[](std::string_view language, std::string_view code, bool dark) {
      std::vector<Highlighting::Token> result;
      for (const auto& token : HighlightCodeBlock(language, code, dark)) {
        result.push_back({token.offset, token.length, token.color});
      }
      return result;
    }};
    body = ProvideEnvironment(highlighting, ProvideEnvironment(std::move(location),
        ProvideEnvironment(std::move(preview), Scope([instance] { return instance->content; }).With(Grow()))));
    if (provider.editable) {
      using Edits = freeide::plugins::PreviewEdits;
      auto replace = [editor, owner = std::weak_ptr(tab), mount = std::weak_ptr(instance), id = provider.id](
          std::uint64_t expected, std::size_t offset, std::size_t length, std::string replacement) {
        const auto tab = owner.lock();
        if (!tab || mount.expired() || tab->preview_provider.Get() != id || tab->IsReadOnly() || tab->Busy() ||
            tab->content.Snapshot()->revision != expected || editor.IsComposing()) return false;
        const auto doc = editor.GetDocument();
        const auto handle = editor.GetSettings();
        const auto settings = handle ? handle->Get() : std::nullopt;
        if (!doc || !settings || settings->read_only ||
            !SameText(doc->CreateSnapshot(), tab->content.Snapshot()->document)) return false;
        const auto text = doc->GetText();
        if (offset > text.size() || length > text.size() - offset) return false;
        const auto start = PreviewPosition(text, offset);
        const auto end = PreviewPosition(text, offset + length);
        return start && end && editor.ReplaceText({*start, *end}, std::move(replacement));
      };
      body = ProvideEnvironment(Edits{std::make_shared<const Edits::Replace>(std::move(replace))}, std::move(body));
    }
    body = PluginNotifications(provider.title,
        ProvideEnvironment(plugins->Translations(provider.id, UseEnvironment<Locale>()), std::move(body)));
  } else if (!error->empty()) {
    body = Text(l10n::preview_failed).With(Padding(12.0F), Foreground(theme.colors.error));
  } else {
    body = ProgressBar();
  }
  return Column{
      Row{Text(provider.title, TextRole::Label).LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()),
          IconButton(app::images::close, l10n::close).OnClick([tab] { tab->preview_provider = std::string{}; })
              .With(Tooltip(l10n::close)).Key("close-editor-preview")}
          .With(Padding(EdgeInsets::Symmetric(8.0F, 2.0F)), CrossAlign(CrossAxisAlignment::Center)),
      Divider(), std::move(body),
  }.With(Grow(), ClipChildren(), Background(theme.colors.surface_container_low),
         CrossAlign(CrossAxisAlignment::Stretch)).Key("editor-preview");
}

[[huxerui::composable]]
View PreviewSlot(std::shared_ptr<FilePlugins> plugins, Tab tab, ce::EditorController editor) {
  const auto id = tab->preview_provider.Get();
  if (!plugins || id.empty() || tab->IsReadOnly()) return {};
  const auto matches = plugins->ProvidersFor(tab->Name());
  const auto it = std::ranges::find(matches, id, &EditorProviderInfo::id);
  if (it == matches.end()) {
    // Unmount during package changes, but retain the choice across unrelated installs.
    if (plugins->ready.Get() && plugins->package_work.Get() == FilePlugins::PackageWork::Idle) {
      Lifecycle([tab, id] {
        if (tab->preview_provider.Get() == id) tab->preview_provider = std::string{};
      }, id);
    }
    return {};
  }
  auto provider = *it;
  provider.title = plugins->Label(id, "preview", UseEnvironment<Locale>(), provider.title);
  return CompanionPreview(plugins, tab, editor, provider, plugins->revision.Get());
}
#endif

[[huxerui::composable]]
View CodeDocumentPage(WorkbenchActions actions, Tab tab, bool active) {
  const auto editor = ce::UseCodeEditor();
  const auto focus = UseViewHandle();
  const auto document_state = UseState(std::optional<ce::Document>{});
  if (!document_state.Get()) document_state = ce::Document::FromSnapshot(tab->content.Snapshot()->document);
  const bool available = active && !actions.workspace->closing.Get();
  // Several split panes can be visible, but only the selected tab owns typing.
  const bool selected = available && actions.workspace->selected.Get() == tab->id;
  Lifecycle([focus, selected, tab] {
    if (selected && !IsMobilePlatform() && !tab->IsReadOnly() && !tab->find->open) {
      focus.RequestFocus();
    }
  }, selected);
  const auto name = tab->Name();
  const auto language = tab->IsReadOnly() ? std::string_view{} : SourceLanguageFor(name);
  std::string local_path;
  if (const auto& saved = tab->saved.Get(); saved && !tab->IsReadOnly()) {
    if (const auto local = saved->target->reference.AsFile()) local_path = local->Path();
  }
  auto source = SourceEditorPane(editor, {
      .document = *document_state.Get(),
      .compare_saved = tab->saved.Get() && !tab->IsReadOnly() ? std::function<void()>([actions, tab] {
        const auto& saved = tab->saved.Get();
        if (!saved) return;
        actions.ShowComparison(tab->Name(), tab->Name() + "    " + actions.GetString(l10n::show_changes),
            ce::Document::FromSnapshot(saved->content->document),
            ce::Document::FromSnapshot(tab->content.Snapshot()->document));
      }) : std::function<void()>{},
      .language = language.empty() ? "text" : std::string(language),
      .filename = tab->IsReadOnly() ? std::string{} : name,
      .local_path = std::move(local_path),
      .find = tab->find,
      .focus = focus,
      .active = active,
      .available = available,
      .read_only = tab->IsReadOnly(),
      .changed = [tab](ce::DocumentSnapshot snapshot) { tab->content.Publish(std::move(snapshot)); },
      .status_source = tab->status_source,
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
      .command_shortcut = [actions, tab](const KeyEvent& event) {
        return ExecuteCommandShortcut(actions, tab, event);
      },
      .open_location = [actions](File file, ce::TextRange range) { actions.OpenLocation(std::move(file), range); },
#endif
  }).With(Grow());
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
  // Keep the source in the same slot across preview open, refresh and disable.
  // A different parent would recreate the controller and lose its undo history.
  return Row{std::move(source), PreviewSlot(actions.folio->file_plugins, tab, editor)}
      .With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
#else
  return source;
#endif
}

const ImageResource& FileIcon(const FolioState& folio, std::string_view name, bool code = false) {
#ifdef FREEIDE_HAS_PLUGINKIT
  if (const auto& plugins = folio.file_plugins) {
    const auto icon = plugins->Icon(name);
    if (icon == "text") return app::images::file_text;
    if (icon == "code") return app::images::code_block;
    if (icon == "image") return app::images::image_block;
    if (icon == "archive") return app::images::archive_file;
    if (icon == "data") return app::images::table_grid;
  }
#endif
  return code ? app::images::code_block : app::images::file_text;
}

View Glyph(const ImageResource& icon, Color color, float size = control_icon_size) {
  return Image(icon).Tint(color).With(Frame{.width = size, .height = size}, Semantics{.hidden = true});
}

// Preserve the theme's original colors. Only the built-in glyphs are tinted.
View NamedIcon(const FolioState& folio, const std::string& name, Color tint, bool light,
               float size = control_icon_size, std::string relative_path = {},
               std::string language = {}, bool folder = false, bool expanded = false, bool root = false) {
#ifdef FREEIDE_HAS_PLUGINKIT
  if (const auto& plugins = folio.file_plugins) {
    if (auto icon = plugins->ThemedIcon({name, std::move(relative_path), language, folder, expanded, root, light})) {
      return Image(std::move(*icon)).With(Frame{.width = size, .height = size}, Semantics{.hidden = true});
    }
  }
#endif
  const auto& fallback = folder ? (expanded ? app::images::folder_open : app::images::folder)
                                : FileIcon(folio, name, !language.empty());
  return Glyph(fallback, tint, size);
}

std::string IconPath(const std::vector<std::string>& components) {
  std::string path;
  for (const auto& component : components) {
    if (!path.empty()) path += '/';
    path += component;
  }
  return path;
}

std::string IconLanguage(std::string_view name, std::string code_language = {}) {
  if (!code_language.empty() && code_language != "text") return code_language;
  const auto language = SourceLanguageFor(name);
  if (language == "text") return code_language;
  return std::string(language);
}

View ClickableRow(View row, const ThemeSpec& theme, Semantics semantics, std::function<void()> activate) {
  semantics.descendants = SemanticDescendantPolicy::Exclude;
  return std::move(row).OnClick(std::move(activate)).With(
      Focusable{}, PointerCursor(PointerCursorKind::Hand), theme.interactions.indication,
      CornerRadius(theme.shapes.small), std::move(semantics));
}

View EmptyWorkspace(const WorkbenchActions& actions, const ThemeSpec& theme) {
  const auto& colors = theme.colors;
  const bool desktop = actions.application.SupportsMultipleWindows();
  const auto height = desktop ? desktop::TabStrip(theme) + 2.0F : 44.0F;
  auto action = [&](View glyph, StringVariant label, bool enabled, std::function<void()> invoke,
                    StringVariant hint = {}) {
    return ClickableRow(Row {
      std::move(glyph),
      Text(label, TextRole::Label).LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()),
    }.With(Frame{.min_height = height}, Padding(EdgeInsets::Symmetric(10.0F, 3.0F)),
           Spacing(9.0F), CrossAlign(CrossAxisAlignment::Center)),
        theme, {.role = SemanticRole::Button, .label = label, .hint = hint}, std::move(invoke))
        .With(Enabled(enabled), Opacity(enabled ? 1.0F : 0.48F));
  };
  const auto icon = colors.on_surface_variant;
  return Row {
    Spacer().With(Grow()),
    Column {
      Text(FREEIDE_APP_NAME, TextRole::Title).LineLimit(1),
      Text(l10n::welcome_tagline, TextRole::Label).With(Padding(EdgeInsets::Symmetric(0.0F, 5.0F))),
      action(Glyph(app::images::file_text, icon), l10n::open_file_menu, actions.CanExecute(FolioCommand::OpenFile),
             [actions] { actions.Execute(FolioCommand::OpenFile); }, l10n::open_file_description),
      action(Glyph(app::images::folder_open, icon), l10n::open_folder_menu,
             actions.Available() && actions.picker->CanOpenDirectories(),
             [actions] { actions.PickOpen(OpenKind::Folder); },
             actions.picker->CanOpenDirectories(true) ? StringVariant{l10n::browse_edit_folder}
                                                       : StringVariant{l10n::browse_folder}),
      action(Glyph(app::images::plus, icon), l10n::new_document, actions.CanExecute(FolioCommand::NewDocument),
             [actions] { actions.Execute(FolioCommand::NewDocument); }),
    }.With(Frame{.width = 190.0F}, Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    Spacer().With(Grow()),
  }.With(Grow(), MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center));
}

constexpr float file_tab_width = 176.0F;
constexpr float file_tab_gap = 2.0F;

[[huxerui::composable]]
View TabDragCard(std::string name, std::string parent, bool code, bool dirty) {
  const auto& theme = UseTheme();
  const auto& colors = theme.colors;
  const auto font = Font::FromFamily(theme.typography.family, theme.typography.body_small).WithWeight(FontWeight::Medium);
  return Column {
    Row{}.With(Frame{.height = 2.0F}, Background(colors.primary)),
    Row {
      Glyph(code ? app::images::code_block : app::images::file_text, code ? colors.primary : colors.on_surface, 14.0F),
      EllipsizedLabel(std::move(name), colors.on_surface, {}, font).With(Grow()),
      parent.empty() ? View{} : EllipsizedLabel(std::move(parent), colors.on_surface_variant, {}, font)
          .With(Frame{.width = 48.0F}),
      Stack {
        dirty ? Row{}.With(Frame{.width = 7.0F, .height = 7.0F}, CornerRadius(4.0F),
                          Background(PendingEditsColor(theme.brightness)))
              : Glyph(app::images::close, colors.on_surface_variant, 13.0F),
      }.With(Frame{.width = 24.0F, .height = 28.0F}, Align(HorizontalAlignment::Center, VerticalAlignment::Center)),
    }.With(Frame{.height = 32.0F}, Padding(EdgeInsets::Symmetric(6.0F, 0.0F)),
           Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(Frame{.width = file_tab_width}, Background(colors.surface), Border{colors.outline, 1.0F},
         CornerRadius(4.0F), ClipChildren(), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View FileTab(WorkbenchActions actions, Tab tab, bool selected, bool active_group, std::string parent_label) {
  const auto& theme = UseTheme();
  const auto& colors = theme.colors;
  const auto hovered = UseState(false);
  const auto name = tab->Name();
  const auto& saved = tab->saved.Get();
  const auto& comparison = tab->comparison.Get();
  const auto tooltip = comparison ? comparison->title : saved ? LocationLabel(*saved->target) : name;
  const bool dirty = tab->Dirty();
  const auto foreground = selected || hovered.Get() ? colors.on_surface : colors.on_surface_variant;
  const auto background = selected ? (active_group ? colors.primary_container : colors.surface)
      : hovered.Get() ? colors.surface_container_high : colors.surface_container;
  const auto font = Font::FromFamily(theme.typography.family, theme.typography.body_small)
      .WithWeight(selected ? FontWeight::Medium : FontWeight::Regular);
  const auto label = dirty ? StringVariant::Format(l10n::unsaved_document, name) : StringVariant{name};
  const auto close_label = StringVariant::Format(l10n::close_document, name);
  auto icon_style = UseEnvironment<IconButtonStyle>();
  icon_style.icon_size = 12.0F;
  icon_style.minimum_interactive_size = 22.0F;
  icon_style.state_layer_size = 22.0F;
  const bool dragging = actions.folio->dragging_tab.Get() == tab->id;
  const bool show_close = selected || hovered.Get();
  auto indication = theme.interactions.indication;
  indication.geometry = {};
  if (!indication.ripple) {
    auto color = colors.primary;
    color.alpha = 0.24F;
    indication.ripple = RippleEffect{.color = color};
  }
  auto select = Row {
    comparison ? Glyph(app::images::compare, colors.primary, desktop::file_icon) :
        NamedIcon(*actions.folio, name, colors.primary, theme.brightness == ThemeBrightness::Light,
              desktop::file_icon, saved ? IconPath(TabFolderLocation(tab, saved->target).path) : std::string{},
              IconLanguage(name)),
    EllipsizedLabel(name, foreground, {}, font).With(Grow()),
    parent_label.empty() ? View{} : EllipsizedLabel(std::move(parent_label), colors.on_surface_variant, {},
        Font::FromFamily(theme.typography.family, 11.0F * UiFontScale(theme)))
        .With(Frame{.width = 60.0F}),
  }.With(Grow(), Spacing(desktop::gap), CrossAlign(CrossAxisAlignment::Center));
  return Row {
      std::move(select),
      Stack {
        dirty && !hovered.Get() ? Row{}.With(Frame{.width = 7.0F, .height = 7.0F}, CornerRadius(4.0F),
                                             Background(PendingEditsColor(theme.brightness))) : View{},
        show_close && (!dirty || hovered.Get()) ? ProvideEnvironment(icon_style,
            IconButton(app::images::close, close_label)
                .OnClick([actions, tab] { actions.RequestClose(tab); }).With(Tooltip(close_label))) : View{},
      }.With(Frame{.width = 22.0F, .height = 22.0F}, Align(HorizontalAlignment::Center, VerticalAlignment::Center)),
  }.With(Frame{.height = desktop::TabStrip(theme) - desktop::gap},
         Padding(EdgeInsets::Symmetric(desktop::inset, 0.0F)), Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center),
         Background(dragging ? colors.surface_container_high : background), CornerRadius(theme.shapes.extra_small),
         ClipChildren(), Focusable{}, indication, Tooltip(tooltip),
         Semantics{.role = SemanticRole::Tab, .label = label, .identifier = "file-tab-" + PanelId(tab->id), .selected = selected})
      .OnClick([actions, tab] { if (actions.Available()) actions.Select(tab); })
      .On<ViewEvents::Hover>([hovered](const HoverEvent& event) {
        const bool inside = event.type != HoverEventType::Leave;
        if (hovered.Get() != inside) hovered = inside;
      });
}

[[huxerui::composable]]
View ScrollableFileTabs(std::vector<View> tabs, std::string selected, std::size_t selected_index,
                        float start, float end,
                        std::shared_ptr<DropLayout> drop_layout, DocumentId group_anchor) {
  const auto& theme = UseTheme();
  const auto scroll = UseScrollController();
  const auto tasks = UseTaskScope();
  const auto count = tabs.size();
  Lifecycle([tasks, scroll, start, end] {
    tasks.Post([scroll, start, end] {
      if (!scroll.IsConnected()) return;
      const auto metrics = scroll.Metrics();
      if (start < metrics.offset) scroll.ScrollTo(start);
      else if (end > metrics.offset + metrics.viewport_extent) scroll.ScrollTo(end - metrics.viewport_extent);
    });
  }, selected, selected_index, count, start, end);
  return ScrollView(Row(std::move(tabs)).With(Spacing(file_tab_gap)))
      .ScrollAxis(Axis::Horizontal).Controller(scroll)
      .With(Frame{.height = desktop::TabStrip(theme) - desktop::gap}, ClipChildren(),
            Semantics{.role = SemanticRole::TabList, .label = l10n::open_documents},
            TrackDropArea{std::move(drop_layout), {.kind = DropArea::Kind::EditorTabStrip, .editor = group_anchor}})
      .On<ViewEvents::ScrollInput>([scroll](const ScrollInputEvent& event) {
        return event.delta_x == 0.0F && event.delta_y != 0.0F && scroll.MaxOffset() > 0.0F && scroll.ScrollBy(event.delta_y);
      });
}

IconButtonStyle DesktopIcons(IconButtonStyle style) {
  style.icon_size = desktop::icon;
  style.minimum_interactive_size = desktop::button;
  style.state_layer_size = desktop::button - 2.0F;
  style.corner_radius = 5.0F;
  return style;
}

[[huxerui::composable]]
View TabTools(std::shared_ptr<EditorStatusSource> source) {
  const auto style = DesktopIcons(UseEnvironment<IconButtonStyle>());
  const auto tools = source->tools.Get();
  return tools ? ProvideEnvironment(style, (*tools)()) : View{};
}

// DockTabBarContext is borrowed. Bind the tabs during the factory call, before composing the scroll view.
View FileTabBar(WorkbenchActions actions, const DockTabBarContext& group, MenuHandle menu, ThemeSpec theme,
                const std::function<float(const std::string&)>& measure_name) {
  const auto selected = std::string(group.Selected());
  const auto active = actions.workspace->selected.Get();
  const bool active_group = selected == PanelId(active);
  const auto anchor = actions.workspace->Panel(selected);
  const auto group_anchor = anchor ? anchor->id : 0;
  std::vector<View> tabs;
  std::size_t selected_index = 0;
  float offset = 0.0F, start = 0.0F, end = 0.0F;
  for (const auto& item : group.Items()) {
    const auto panel = std::string(item.id);
    const auto tab = actions.workspace->Panel(panel);
    if (!tab) continue;
    const auto name = tab->Name();
    const auto same_name = std::ranges::count_if(actions.workspace->tabs.Get(), [&](const Tab& other) {
      return other->Name() == name;
    });
    std::string parent_label;
    if (tab->comparison.Get()) {
      parent_label = "Diff";
    } else if (same_name > 1) {
      if (const auto& saved = tab->saved.Get()) {
        if (const auto local = saved->target->reference.AsFile(); local && local->Parent()) {
          parent_label = local->Parent()->Name();
        } else if (saved->target->directory) {
          parent_label = saved->target->directory->Name();
        }
      }
      if (parent_label.empty()) parent_label = "#" + panel;
    }
    const float width = std::clamp(measure_name(name) + 56.0F, 84.0F, 220.0F)
        + (parent_label.empty() ? 0.0F : 65.0F);
    if (panel == selected) {
      selected_index = tabs.size();
      start = offset;
      end = offset + width;
    }
    offset += width + file_tab_gap;
    const EditorTabDrag drag{actions.workspace, tab->id};
    const bool code = !tab->unresolved.Get().has_value();
    const bool dirty = tab->Dirty();
    auto row = FileTab(actions, tab, panel == selected, active_group, parent_label);
    row = std::move(row).With(DragSource(drag, [name, parent_label, code, dirty] {
      return TabDragCard(name, parent_label, code, dirty);
    }).Scope(DragDropScope::Application))
        .On<DragSourceEvents::Started>([actions, drag, name, parent_label, code, dirty, theme](const DragEvent& event) {
          const auto tab = actions.workspace->Panel(PanelId(drag.document));
          if (!tab || tab->Busy() || tab->unresolved.Get() || !actions.Available() ||
              !CanTransferTab(*actions.workspace) || actions.folio->tab_drag) return;
          actions.folio->tab_drag = drag;
          actions.folio->dragging_tab = drag.document;
#if defined(_WIN32)
          if (event.device_kind == PointerDeviceKind::Mouse) {
            const auto utf8 = [](const std::string& s) {
              return std::u8string(s.begin(), s.end());
            };
            const auto& colors = theme.colors;
            actions.folio->close_tab_preview = StartWindowsTabDragPreview(actions.window,
                {utf8(name), utf8(parent_label), code, dirty, colors.surface, colors.outline, colors.on_surface,
                 colors.on_surface_variant, colors.primary});
          }
#endif
        })
        .On<DragSourceEvents::Ended>([actions, drag](const DragDropResult& event) {
          std::vector<WindowHandle> windows;
          for (const auto& weak : actions.folio->windows) {
            const auto owner = weak.lock();
            if (owner && owner->window && owner->window->IsOpen()) windows.push_back(*owner->window);
          }
          actions.FinishTabDrag(drag, ShouldDetachTab(event, actions.window, windows));
        })
        .On<DragSourceEvents::Canceled>([actions, drag](const DragEvent&) {
          actions.FinishTabDrag(drag, false);
        });
    tabs.push_back(std::move(row).With(Frame{.width = width},
        TrackDropArea{actions.workspace->drop_layout,
            {.kind = DropArea::Kind::EditorTab, .editor = tab->id, .group_anchor = group_anchor}})
        .On<ViewEvents::ContextMenuRequested>([actions, tab, panel, menu](Point point) {
          const auto& current = actions.workspace->editors.Get();
          const auto* source_group = PanelGroup(current, panel);
          if (!source_group || !actions.Available()) return;
          const auto move = [actions, tab, panel](std::string target, DockPlacement placement) {
            const auto& layout = actions.workspace->editors.Get();
            if (!actions.Available() || !layout.Contains(panel) || !layout.Contains(target)) return;
            actions.workspace->editors = layout.Dock(panel, target, placement);
            actions.Select(tab);
          };
          std::vector<MenuEntry> entries{MenuItem(StringVariant::Format(l10n::close_document, tab->Name()),
              [actions, tab] { actions.RequestClose(tab); })};
          if (source_group->Panels().size() > 1) {
            entries.emplace_back(MenuItem(l10n::split_editor_right, [move, panel] { move(panel, DockPlacement::Right); }));
            entries.emplace_back(MenuItem(l10n::split_editor_down, [move, panel] { move(panel, DockPlacement::Bottom); }));
          }
#ifdef FREEIDE_HAS_PLUGINKIT
          AppendFileActions(entries, DocumentActions(actions, tab, CommandOrigin::Tab));
#endif
          menu.ShowAt(point, std::move(entries));
        }).Key(panel));
  }
  auto strip = ScrollableFileTabs(std::move(tabs), selected, selected_index, start, end,
                                  actions.workspace->drop_layout, group_anchor);
  return Row {
    std::move(strip).With(Grow()),
    anchor ? TabTools(anchor->status_source) : View{},
  }.With(Frame{.height = desktop::TabStrip(theme)}, Padding(EdgeInsets::Symmetric(desktop::gap, 2.0F)),
         CrossAlign(CrossAxisAlignment::Center), Background(theme.colors.surface_container));
}

[[huxerui::composable]]
View DocumentArea(WorkbenchActions actions) {
  const auto tab_menu = UseMenu();
  auto& tab_measurer = UseTextMeasurer();
  const auto tabs = actions.workspace->tabs.Get();
  const auto selected = actions.workspace->selected.Get();
  const auto& theme = UseTheme();
  const bool desktop = actions.application.SupportsMultipleWindows();
  const auto tree = actions.workspace->editors.Get();
  View content;
  if (tabs.empty()) {
    content = EmptyWorkspace(actions, theme);
    if (desktop) {
      content = std::move(content).With(TrackDropArea{actions.workspace->drop_layout, {DropArea::Kind::Editor}});
    }
  } else {
    std::vector<View> pages;
    std::vector<DockItem> panels;
    std::size_t index = 0;
    for (const auto& tab : tabs) {
      const auto panel = PanelId(tab->id);
      const auto* group = desktop ? PanelGroup(tree, panel) : nullptr;
      const bool visible = desktop ? group && group->Selected() == panel : tab->id == selected;
      View page;
      if (tab->loading.Get() || (tab->unresolved.Get() && actions.workspace->restoring.Get())) {
        page = Column{
          Text(tab->Name(), TextRole::Title).LineLimit(1).Overflow(TextOverflow::Ellipsis),
          ProgressBar().With(Frame{.width = 220.0F}).Key("document-loading-progress"),
          Text(tab->loading.Get() ? l10n::file_loading : l10n::workspace_loading, TextRole::Label)
              .With(Foreground(theme.colors.on_surface_variant)),
        }.With(Grow(), Padding(18.0F), Spacing(12.0F), MainAlign(MainAxisAlignment::Center),
               CrossAlign(CrossAxisAlignment::Center), ClipChildren()).Key("document-loading");
      } else if (const auto& pending = tab->unresolved.Get()) {
        const bool needs_folder = std::ranges::any_of(
            actions.workspace->folders.Get(), [&](const Entry& folder) {
              return folder->id == pending->folder && folder->unresolved.Get();
            });
        page = Column {
          Text(l10n::workspace_reconnect_file),
          Button(l10n::workspace_relocate)
              .OnClick([actions, tab] { actions.RelocateTab(tab); })
              .With(Enabled(actions.Available() && (needs_folder ? actions.picker->CanOpenDirectories()
                                                                : actions.picker->CanOpenFiles())),
                    Semantics{.identifier = "restore-document"}),
        }.With(Grow(), Padding(18.0F), Spacing(12.0F), MainAlign(MainAxisAlignment::Center),
               CrossAlign(CrossAxisAlignment::Center));
      } else if (const auto& diff = tab->comparison.Get()) {
        page = ComparisonPane(diff, std::string(SourceLanguageFor(diff->filename)),
            [tab, diff](ce::DocumentSnapshot snapshot) {
              if (tab->comparison.Get() == diff) tab->content.Publish(std::move(snapshot));
            })
            .With(Grow()).Key("comparison-" + std::to_string(diff->revision));
      } else {
        page = CodeDocumentPage(actions, tab, visible);
      }
      if (desktop) {
        if (visible) {
          page = std::move(page).With(TrackDropArea{actions.workspace->drop_layout,
              {.kind = DropArea::Kind::Editor, .editor = tab->id}});
        }
        page = std::move(page).On<ViewEvents::PointerIntercept>([actions, tab](const PointerEvent& event) {
          if (event.type == PointerEventType::Down && actions.Available() && actions.workspace->Selected() != tab) {
            actions.Select(tab);
          }
          return false;
        });
        auto title = tab->Name();
        if (tab->Dirty()) title += "  •";
        panels.emplace_back(panel, std::move(title), std::move(page));
      } else {
        if (visible) index = pages.size();
        pages.push_back(std::move(page).Key(tab->id));
      }
    }
    if (desktop) {
      content = DockLayout(std::move(panels), tree)
          .TabBar([actions, tab_menu, theme, &tab_measurer](const DockTabBarContext& group) {
            const auto font = Font::FromFamily(theme.typography.family, theme.typography.body_small).WithWeight(FontWeight::Medium);
            return FileTabBar(actions, group, tab_menu, theme, [&](const std::string& name) {
              return tab_measurer.MeasureText(name, TextStyle{font, theme.colors.on_surface},
                  std::numeric_limits<float>::infinity(), TextLayoutOptions{.wrap = TextWrap::NoWrap}).size.width;
            });
          })
          .OnChanged([actions](DockTree next) { actions.ApplyEditorLayout(std::move(next)); })
          .With(Grow());
    } else {
      content = IndexedPages(std::move(pages), index).With(Grow());
    }
  }
  return Column{std::move(content).Key("document-content")}
      .With(CrossAlign(CrossAxisAlignment::Stretch), Background(theme.colors.background));
}

[[huxerui::composable]]
View WorkbenchFooter(WorkbenchActions actions) {
  const auto active = actions.workspace->Selected();
  auto status = actions.workspace->status.Get();
#ifdef FREEIDE_HAS_PLUGINKIT
  const auto& plugins = actions.folio->file_plugins;
  const auto plugin_work = plugins ? plugins->package_work.Get() : FilePlugins::PackageWork::Idle;
  if (plugin_work == FilePlugins::PackageWork::Inspecting) {
    status = UseString(l10n::plugins_inspecting);
  } else if (plugin_work == FilePlugins::PackageWork::Installing) {
    status = UseString(l10n::plugins_installing);
  } else
#endif
  if (actions.workspace->picking.Get()) {
    status = UseString(l10n::working);
  } else if (active) {
    if (active->saving.Get()) status = UseString(l10n::saving);
    else if (status.empty()) status = active->status.Get();
  }
  if (status.empty() && actions.folio->store->WriteFailed()) {
    status = UseString(l10n::workspace_write_failed);
  }
  const auto source = active && !active->unresolved.Get() ? active->status_source : nullptr;
  View trail;
  const bool show_navigation = source && !active->comparison.Get() && actions.application.SupportsMultipleWindows();
  UseSourceOutline(show_navigation ? source->navigation : nullptr,
                   show_navigation ? active->content.Snapshot() : nullptr,
                   show_navigation ? std::string(SourceLanguageFor(active->Name())) : std::string{});
  if (show_navigation) {
    std::vector<PathSegment> path;
    const auto& saved = active->saved.Get();
    if (saved) {
      // Restored tabs may only have a root grant and the saved relative names.
      auto folder = active->source_folder.Get();
      if (folder && active->source_relative.size() > 1) {
        auto parent = saved->target->reference.AsFile();
        for (auto i = active->source_relative.size() - 1; i > 0; --i) {
          if (parent) parent = parent->Parent();
          path.push_back({active->source_relative[i - 1], [actions, folder, parent] {
            if (parent) actions.ShowPathFolder({*parent, FileType::Directory, false});
            else {
              actions.sidebar_open = true;
              actions.workspace->files_open = true;
              actions.SetExpanded(folder, true);
            }
          }});
        }
      }
      for (; folder; folder = folder->parent.lock()) {
        path.push_back({folder->name, [actions, folder] {
          if (!actions.Available()) return;
          actions.sidebar_open = true;
          actions.workspace->left_panel = std::string{};
          actions.workspace->prefer_right_panel = false;
          actions.workspace->files_open = true;
          for (auto node = folder; node; node = node->parent.lock()) {
            if (!node->expanded.Get() || node->load.Get() != FolderLoad::Loaded) actions.SetExpanded(node, true);
          }
        }});
      }
      if (path.empty()) {
        if (const auto file = saved->target->reference.AsFile()) {
          auto parent = file->Parent();
          if (parent && !parent->Name().empty()) {
            path.push_back({parent->Name(), [actions, parent = *parent] {
              actions.ShowPathFolder({parent, FileType::Directory, false});
            }});
          }
        }
      }
      std::ranges::reverse(path);
    }
    path.push_back({active->Name(), [nav = source->navigation] {
      if (nav->jump) nav->jump(0);
    }});
    trail = SourceTrail(source->navigation, std::move(path)).Key(active->id);
  }
  return WindowStatusBar(source, std::move(status), std::move(trail));
}

View SidebarLabel(View icon, std::string label, Color color, bool desktop) {
  return Row {
    std::move(icon),
    EllipsizedLabel(std::move(label), color).With(Grow()),
  }.With(Spacing(desktop ? desktop::gap : 7.0F), CrossAlign(CrossAxisAlignment::Center));
}

enum class SidebarSection { External, Recent, EmptyWorkspace, NoRecent };
using SidebarItem = std::variant<SidebarSection, Entry, Recent>;

StringResource SidebarSectionLabel(SidebarSection section) {
  switch (section) {
  case SidebarSection::External: return l10n::external_locations;
  case SidebarSection::Recent: return l10n::recent_opened;
  case SidebarSection::EmptyWorkspace: return l10n::no_files_or_folders;
  case SidebarSection::NoRecent: return l10n::no_recent_documents;
  }
  return l10n::files;
}

bool IsListed(const Entry& entry, const Workspace& workspace) {
  const auto parent = entry->parent.lock();
  const auto& siblings = parent ? parent->children.Get() : workspace.folders.Get();
  return std::ranges::find(siblings, entry) != siblings.end() && (parent ? IsListed(parent, workspace) : entry->mounted.Get());
}

Entry FolderFileRow(const Tab& tab, const Workspace& workspace) {
  const auto& saved = tab->saved.Get();
  const auto& folder = tab->source_folder.Get();
  if (!saved || !folder || !IsListed(folder, workspace)) {
    return {};
  }
  const auto local = saved->target->reference.AsFile();
  const auto& children = folder->children.Get();
  const auto found = std::ranges::find_if(children, [&](const Entry& entry) {
    return entry->file && (SameFile(entry->file, saved->target) || (local && entry->file->reference.AsFile() == local));
  });
  return found == children.end() ? Entry{} : *found;
}

std::vector<MenuEntry> FolderMenu(WorkbenchActions actions, const Entry& folder) {
  const bool available = actions.Available();
  const bool can_create = available && (folder->directory->CanWrite() || actions.picker->CanOpenDirectories(true));
  std::vector<MenuEntry> menu{
      MenuItem(l10n::new_file_menu, [actions, folder] { actions.RequestNewChild(folder, ChildKind::File); }).Enabled(can_create),
      MenuItem(l10n::new_folder_menu, [actions, folder] { actions.RequestNewChild(folder, ChildKind::Folder); })
          .Enabled(can_create),
      MenuItem(l10n::refresh, [actions, folder] { actions.SetExpanded(folder, true); })
          .Enabled(available && folder->load.Get() != FolderLoad::Loading),
  };
  if (folder->parent.expired()) {
    menu.emplace_back(MenuSection{});
    menu.emplace_back(MenuItem(l10n::remove_external_folder, [actions, folder] { actions.RemoveExternalFolder(folder); }));
  }
  return menu;
}

enum class SidebarRowFeedback { Hover, Press, ContextPress };

Color SidebarRowFill(const ColorScheme& colors, SidebarRowFeedback feedback) {
  auto fill = feedback == SidebarRowFeedback::Hover ? colors.on_surface : colors.primary;
  switch (feedback) {
  case SidebarRowFeedback::Hover: fill.alpha = 0.09F; break;
  case SidebarRowFeedback::Press: fill.alpha = 0.20F; break;
  case SidebarRowFeedback::ContextPress: fill.alpha = 0.26F; break;
  }
  return fill;
}

// A virtualized TreeView may mount a scroll/layout wrapper before its rows.
struct FileTreeFeedbackRow { using Value = bool; };

// Descendant tooltips and disclosure controls own their own hover targets.
// Observe the whole tree route and paint one band using the realized row bounds.
struct TreePointerFeedback {
  class Extension;
  std::optional<Point> position;
  PointerButton button = PointerButton::None;
  Color fill;
  bool operator==(const TreePointerFeedback&) const = default;
};

class TreePointerFeedback::Extension final : public NodeExtension {
 public:
  Extension(ViewNode&, const TreePointerFeedback& value) : value_(value) {}
  void Update(ViewNode&, const TreePointerFeedback& value) {
    if (value_ == value) return;
    value_ = value;
    InvalidatePaint();
  }
  PaintInvalidation PrepareGeometry(ViewNode& node, TextMeasurer&) override {
    const auto next = HitBand(node);
    if (next == band_) return PaintInvalidation::None;
    band_ = next;
    return PaintInvalidation::Foreground;
  }
  void PaintAboveContent(const ViewNode&, PaintContext& paint) const override {
    if (!band_.IsEmpty()) paint.DrawRect(band_, value_.fill);
  }
 private:
  static std::optional<Rect> RowAt(ViewNode& node, float window_y) {
    if (!node.IsEnabled()) return std::nullopt;
    const auto bounds = node.PresentationBounds();
    if (window_y < bounds.y || window_y >= bounds.y + bounds.height) return std::nullopt;
    // Check only y: the disclosure and indentation are left of the row content.
    if (node.LayoutValueOr<FileTreeFeedbackRow>(false)) return bounds;
    for (auto& child : node.Children()) {
      if (auto row = RowAt(child, window_y)) return row;
    }
    return std::nullopt;
  }
  Rect HitBand(ViewNode& node) const {
    if (!value_.position) return {};
    const auto point = node.WindowToLocal(*value_.position);
    if (!point || !node.Bounds().Contains(*point)) return {};
    const auto row = RowAt(node, value_.position->y);
    if (!row) return {};
    const auto top = node.WindowToLocal({row->x, row->y});
    const auto bottom = node.WindowToLocal({row->x, row->y + row->height});
    if (!top || !bottom) return {};
    return Rect{node.Bounds().x, top->y, node.Bounds().width, bottom->y - top->y}.Intersection(node.Bounds());
  }
  Rect band_{};
  TreePointerFeedback value_;
};

struct TreePointer {
  std::optional<Point> position;
  PointerButton button = PointerButton::None;
  bool operator==(const TreePointer&) const = default;
};

[[huxerui::composable]]
View SidebarActionRow(View label, std::string name, bool desktop, float row_height, bool enabled,
                      std::function<std::vector<MenuEntry>()> entries, bool root = false,
                      std::optional<Color> drop_fill = std::nullopt) {
  const auto menu = UseMenu();
  const auto anchor = UseViewHandle();
  const auto background = drop_fill.value_or(Color::Transparent());
  const auto open_menu = [enabled, entries, menu](Point point) {
    if (enabled) {
      menu.ShowAt(point, entries());
    }
  };
  auto row = Row {
    View(label).With(Grow()),
    desktop && !root ? View{} : IconButton(root ? app::images::plus : app::images::more,
                                             StringVariant::Format(l10n::actions_for, name))
        .OnClick([menu, anchor, entries] { menu.Show(anchor, entries()); })
        .With(anchor, Frame{.width = row_height, .height = row_height}, Enabled(enabled)),
  }.With(Frame{.height = row_height}, CrossAlign(CrossAxisAlignment::Center),
         Background(background))
      // Keep the context menu hit target without adding a second click gesture.
      .On<ViewEvents::Pointer>([](const PointerEvent&) {})
      .On<ViewEvents::ContextMenuRequested>(open_menu);
  if (!desktop) {
    return std::move(row).With(LongPressGesture{}).On<LongPressEvents::Ended>([open_menu](const LongPressEvent& event) {
      open_menu(event.window_position);
    });
  }
  return row;
}

[[huxerui::composable]]
View FolderTreeRow(WorkbenchActions actions, Entry entry, bool desktop, float row_height) {
  const auto& theme = UseTheme();
  const auto& colors = theme.colors;
  const bool expanded = entry->expanded.Get();
  std::string label = entry->name;
  if (expanded && entry->load.Get() == FolderLoad::Loading) {
    label += " — loading…";
  } else if (expanded && entry->load.Get() == FolderLoad::Failed) {
    label += " — couldn’t load";
  }
  const auto parent = entry->parent.lock();
  auto icon = NamedIcon(*actions.folio, entry->name, colors.on_surface, theme.brightness == ThemeBrightness::Light,
                        desktop ? desktop::file_icon : control_icon_size, IconPath(FolderLocation(parent, entry->name).path), {}, true, expanded, !parent);
  auto content = SidebarLabel(std::move(icon), std::move(label), colors.on_surface, desktop);
  if (desktop) {
    content = std::move(content).With(Tooltip(entry->error->empty() ? entry->name : entry->error.Get()));
  }
  auto row = SidebarActionRow(std::move(content), entry->name, desktop, row_height, actions.Available(),
                              [actions, entry] { return FolderMenu(actions, entry); });
  if (desktop) {
    row = std::move(row).With(TrackDropArea{actions.workspace->drop_layout,
        {DropArea::Kind::Directory, entry->id, entry->directory->CanWrite()}});
  }
  return row;
}


[[huxerui::composable]]
View RecentTreeRow(WorkbenchActions actions, Recent item, bool desktop, float row_height) {
  const auto& theme = UseTheme();
  const auto& colors = theme.colors;
  const auto name = item->record.name;
  auto label = SidebarLabel(NamedIcon(*actions.folio, name, colors.on_surface_variant,
                                     theme.brightness == ThemeBrightness::Light, desktop ? desktop::file_icon : control_icon_size, {}, {},
                                     item->record.kind != RecentKind::File), name, colors.on_surface_variant, desktop);
  if (desktop) {
    label = std::move(label).With(Tooltip(item->record.location.path.empty() ? name : item->record.location.path));
  }
  return SidebarActionRow(std::move(label), name, desktop, row_height, actions.Available(), [actions, item] {
    const auto& record = item->record;
    std::vector<MenuEntry> menu;
    {
      const auto kind = RecentOpenKind(record.kind);
      const bool can_locate = kind == OpenKind::File ? actions.picker->CanOpenFiles() : actions.picker->CanOpenDirectories();
      menu.emplace_back(MenuItem(l10n::workspace_relocate, [actions, kind, id = record.id] {
        actions.PickOpen({.kind = kind, .recent_id = id});
      }).Enabled(can_locate));
    }
    menu.emplace_back(MenuItem(l10n::remove_recent, [actions, id = record.id] { actions.folio->RemoveRecent(id); }));
    return menu;
  });
}

[[huxerui::composable]]
View ExternalFileTreeRow(WorkbenchActions actions, Entry entry, bool desktop, float row_height,
                         bool selected, std::function<void()> open) {
  const auto& theme = UseTheme();
  const auto tint = selected ? theme.colors.on_primary_container : theme.colors.on_surface;
  const auto parent = entry->parent.lock();
  const auto relative = FolderLocation(parent, entry->name);
  auto label = SidebarLabel(NamedIcon(*actions.folio, entry->name, tint, theme.brightness == ThemeBrightness::Light,
                                     desktop ? desktop::file_icon : control_icon_size, IconPath(relative.path), IconLanguage(entry->name)),
                            entry->name, tint, desktop).With(Tooltip(LocationLabel(*entry->file)));
  auto row = SidebarActionRow(std::move(label), entry->name, desktop, row_height, actions.Available(), [open, actions, entry] {
    std::vector<MenuEntry> entries{MenuItem(l10n::open_file, open)};
#ifdef FREEIDE_HAS_PLUGINKIT
    const auto location = FolderLocation(entry->parent.lock(), entry->name);
    AppendFileActions(entries, FileActions(actions, location, [weak = std::weak_ptr(entry)] {
      auto current = weak.lock();
      if (!current || !current->file) return false;
      while (auto parent = current->parent.lock()) {
        if (std::ranges::find(parent->children.Get(), current) == parent->children->end()) return false;
        current = std::move(parent);
      }
      return true;
    }));
#endif
    return entries;
  });
  if (desktop && parent && parent->directory) {
    row = std::move(row).With(TrackDropArea{actions.workspace->drop_layout,
        {DropArea::Kind::FileRow, parent->id, parent->directory->CanWrite()}});
  }
  return row;
}

// The vertical virtual layout needs a finite cross-axis extent for growing row children.
class FileTreeContent final : public Layout<FileTreeContent> {
public:
  using Layout::Layout;

  static LayoutResult Measure(LayoutContext& context, ViewNode& node, Constraints constraints) {
    auto& tree = node.ChildAt(0);
    const auto size = context.Measure(tree, constraints.TightWidth(constraints.min_width));
    return LayoutResult{}.Place(tree, {}).SetSize(size);
  }
};

[[huxerui::composable]]
View FilesSidebar(WorkbenchActions actions, bool desktop, float row_height) {
  const auto& theme = UseTheme();
  const auto& colors = theme.colors;
  auto tree_style = UseEnvironment<TreeViewStyle>();
  if (desktop) {
    tree_style.indentation = 14.0F;
    tree_style.indicator_size = 12.0F;
  }
  tree_style.selected_background = colors.primary_container;
  tree_style.item_padding = 0.0F;
  tree_style.indication = Indication{};
  const auto pointer = UseState(TreePointer{});
  const auto feedback = pointer->button == PointerButton::Secondary ? SidebarRowFeedback::ContextPress :
      pointer->button == PointerButton::Primary ? SidebarRowFeedback::Press : SidebarRowFeedback::Hover;
  const auto highlight = TreePointerFeedback{pointer->position, pointer->button, SidebarRowFill(colors, feedback)};
  const auto workspace = actions.workspace;
  const auto selected = workspace->Selected();
  const auto selected_entry = selected ? FolderFileRow(selected, *workspace) : Entry{};
  std::vector<SidebarItem> roots{SidebarSection::External, SidebarSection::Recent};
  const auto open = [actions](const SidebarItem& item) {
    if (const auto* entry = std::get_if<Entry>(&item); entry && (*entry)->file) {
      actions.OpenKnown((*entry)->file, (*entry)->parent.lock());
    } else if (const auto* recent = std::get_if<Recent>(&item)) {
      actions.OpenRecent(*recent);
    }
  };
  const auto item_info = [workspace, selected_entry](const SidebarItem& item) {
    if (const auto* node = std::get_if<Entry>(&item)) {
      const auto& entry = *node;
      return TreeItemInfo{.label = entry->name, .expandable = entry->directory.has_value(),
                          .expanded = entry->expanded.Get(),
                          .selected = entry->file ? std::optional(entry == selected_entry) : std::nullopt};
    }
    if (const auto* recent = std::get_if<Recent>(&item)) {
      return TreeItemInfo{.label = (*recent)->record.name, .selected = false};
    }
    const auto section = std::get<SidebarSection>(item);
    const auto label = SidebarSectionLabel(section);
    switch (section) {
    case SidebarSection::External:
      return TreeItemInfo{.label = label, .expandable = true, .expanded = workspace->files_open.Get()};
    case SidebarSection::Recent:
      return TreeItemInfo{.label = label, .expandable = true, .expanded = workspace->recents_open.Get()};
    default:
      return TreeItemInfo{.label = label, .enabled = false};
    }
  };
  const auto children = [actions, workspace](const SidebarItem& item) -> std::vector<SidebarItem> {
    if (const auto* node = std::get_if<Entry>(&item)) {
      const auto& children = (*node)->children.Get();
      return {children.begin(), children.end()};
    }
    if (const auto* section = std::get_if<SidebarSection>(&item)) {
      switch (*section) {
      case SidebarSection::External: {
        std::vector<SidebarItem> children;
        for (const auto& folder : workspace->folders.Get()) {
          if (folder->mounted.Get()) {
            children.emplace_back(folder);
          }
        }
        return children.empty() ? std::vector<SidebarItem>{SidebarSection::EmptyWorkspace} : std::move(children);
      }
      case SidebarSection::Recent: {
        const auto& recent = actions.folio->recent.Get();
        return recent.empty() ? std::vector<SidebarItem>{SidebarSection::NoRecent}
                              : std::vector<SidebarItem>{recent.begin(), recent.end()};
      }
      default:
        break;
      }
    }
    return {};
  };
  // TreeView virtualizes vertically. Set a common content width from the expanded branches
  // so the horizontal range stays stable as rows enter and leave the vertical viewport.
  const auto horizontal = UseScrollController();
  auto& measurer = UseTextMeasurer();
  const TextStyle label_style{Font::FromFamily(theme.typography.family, theme.typography.label_large), colors.on_surface};
  const TextLayoutOptions text_options{
      .shaping = {.locale = std::string(UseEnvironment<Locale>().LanguageTag())}, .wrap = TextWrap::NoWrap};
  const auto resources = UseService<Resources>();
  auto resource_configuration = resources->Configuration();
  resource_configuration.locale = UseEnvironment<Locale>();
  const float tree_gutter = 2.0F * tree_style.item_padding + std::max(24.0F, tree_style.indicator_size + 8.0F);
  const float row_controls = (desktop ? desktop::file_icon + desktop::gap : control_icon_size + 7.0F) + 8.0F;
  float content_width = 0.0F;
  const auto measure_rows = [&](auto&& self, const std::vector<SidebarItem>& items, std::size_t depth) -> void {
    for (const auto& item : items) {
      const auto info = item_info(item);
      const auto name = resources->GetString(info.label, resource_configuration);
      const float label_width = measurer.MeasureText(name, label_style,
          std::numeric_limits<float>::infinity(), text_options).size.width;
      const bool has_action = !desktop && !std::holds_alternative<SidebarSection>(item);
      content_width = std::max(content_width, tree_gutter + static_cast<float>(depth) * tree_style.indentation +
          row_controls + label_width + (has_action ? row_height : 0.0F));
      if (info.expanded) self(self, children(item), depth + 1);
    }
  };
  measure_rows(measure_rows, roots, 0);

  // TreeView measures its factory result directly. Keep a layout outside each stateful row scope.
  const auto tree_row = [row_height](View content) -> View {
    return Row{std::move(content).With(Grow())}.With(Frame{.height = row_height}, CrossAlign(CrossAxisAlignment::Center))
        .LayoutValue<FileTreeFeedbackRow>(true);
  };
  auto tree = TreeView<SidebarItem>(std::move(roots),
      [actions, theme, colors, desktop, row_height, selected_entry, open, tree_row]
      (const SidebarItem& item) -> View {
        if (const auto* node = std::get_if<Entry>(&item)) {
          const auto& entry = *node;
          if (entry->directory) {
            return tree_row(FolderTreeRow(actions, entry, desktop, row_height)).Key("folder-" + std::to_string(entry->id));
          }
          return tree_row(ExternalFileTreeRow(actions, entry, desktop, row_height, entry == selected_entry,
              [open, entry] { open(entry); })).Key(entry->id);
        }
        if (const auto* recent = std::get_if<Recent>(&item)) {
          return tree_row(RecentTreeRow(actions, *recent, desktop, row_height)).Key((*recent)->record.id);
        }
        const auto section = std::get<SidebarSection>(item);
        const bool heading = section == SidebarSection::External || section == SidebarSection::Recent;
        View label = Text(SidebarSectionLabel(section), TextRole::Label)
            .With(FontSize((heading ? 12.0F : 11.0F) * UiFontScale(theme)),
                  Foreground(heading ? colors.on_surface : colors.on_surface_variant));
        if (heading) label = tree_row(std::move(label));
        return std::move(label).Key("sidebar-section-" + std::to_string(static_cast<int>(section)));
      }, item_info).Children(children).OnExpandedChanged([actions, workspace](const SidebarItem& item, bool expanded) {
        if (const auto* entry = std::get_if<Entry>(&item)) {
          actions.SetExpanded(*entry, expanded);
        } else if (const auto* section = std::get_if<SidebarSection>(&item)) {
          if (*section == SidebarSection::External) {
            workspace->files_open = expanded;
          } else {
            workspace->recents_open = expanded;
          }
          actions.folio->Persist(*workspace);
        }
      }).OnSelectionChanged([open](const SidebarItem& item, bool selected) {
        if (selected) {
          open(item);
        }
      }).OnActivated(open)
      .Style(tree_style).DisclosureIcon(app::images::chevron_right).ItemExtent(row_height).Label(l10n::files)
      .With(ScrollBar(), highlight)
      .On<ViewEvents::Hover>([pointer](const HoverEvent& event) {
        if (pointer->button != PointerButton::None) return;
        if (event.type == HoverEventType::Leave) pointer = TreePointer{};
        else pointer = TreePointer{event.window_position};
      })
      .On<ViewEvents::PointerIntercept>([pointer](const PointerEvent& event) {
        if (event.type == PointerEventType::Down) {
          pointer = TreePointer{event.position, event.changed_button};
        } else if (event.type == PointerEventType::Cancel || event.type == PointerEventType::Move) {
          if (pointer->button != PointerButton::None) pointer = TreePointer{};
        } else if (event.type == PointerEventType::Up) {
          pointer = event.device_kind == PointerDeviceKind::Touch ? TreePointer{} : TreePointer{event.position};
        }
        return false;
      });
  auto content = FileTreeContent{std::move(tree)}.With(Frame{.min_width = content_width});
  auto viewport = ScrollView(std::move(content)).ScrollAxis(Axis::Horizontal).FillViewport().Controller(horizontal)
      .With(Grow(), ScrollBar()).Key("file-tree-viewport")
      .On<ViewEvents::ScrollInput>([horizontal](const ScrollInputEvent& event) {
        return event.modifiers.shift && event.delta_x == 0.0F && event.delta_y != 0.0F &&
            horizontal.MaxOffset() > 0.0F && horizontal.ScrollBy(event.delta_y);
      });
  if (desktop) {
    viewport = std::move(viewport).With(TrackDropArea{workspace->drop_layout, {DropArea::Kind::TreeViewport}});
  }
  return viewport;
}

[[huxerui::composable]]
View Sidebar(WorkbenchActions actions, bool desktop) {
  const auto& theme = UseTheme();
  const auto& colors = theme.colors;
  const float row_height = desktop ? desktop::FileRow(theme) : 44.0F * std::max(1.0F, UiFontScale(theme));
  auto icons = UseEnvironment<IconButtonStyle>();
  if (desktop) icons = DesktopIcons(icons);
  return Column {
    ProvideEnvironment(icons, Row {
      Text(l10n::files, TextRole::Label).With(Grow()),
      IconButton(app::images::panel_left, l10n::hide_sidebar)
          .OnClick([actions] { actions.Execute(FolioCommand::ToggleSidebar); })
          .With(Frame{.min_width = row_height, .min_height = row_height}, Tooltip(l10n::hide_sidebar),
                Enabled(actions.CanExecute(FolioCommand::ToggleSidebar)),
                Semantics{.identifier = "hide-sidebar", .expanded = true}),
    }.With(Frame{.min_height = desktop ? desktop::TabStrip(theme) - 1.0F : row_height},
          Padding(EdgeInsets::Symmetric(8.0F, desktop ? 0.0F : 2.0F)), Spacing(desktop::gap), CrossAlign(CrossAxisAlignment::Center))),
    Divider(),
    FilesSidebar(actions, desktop, row_height),
    desktop && actions.workspace->Selected() && !actions.workspace->Selected()->unresolved.Get()
        ? SourceOutline(actions.workspace->Selected()->status_source->navigation).Key(actions.workspace->Selected()->id)
        : View{},
  }.With(CrossAlign(CrossAxisAlignment::Stretch), Background(colors.surface_container_low));
}

#if defined(FREEIDE_HAS_PLUGINKIT) || defined(FREEIDE_HAS_BUILTIN_TERMINAL)
freeide::plugins::ProjectContext ProjectForRoot(const Workspace& workspace, const Entry& root) {
  if (!root || !root->directory || !root->mounted.Get()) return {};
  // Observe grant replacement as well as mount and selection changes.
  (void)root->load.Get();
  (void)root->unresolved.Get();
  const auto reference = root->directory->SharedReference();
  const auto local = root->directory->AsFile();
  auto id = workspace.id + ":" + std::to_string(root->id);
  if (reference) id += ":" + std::to_string(reinterpret_cast<std::uintptr_t>(reference.get()));
  else if (local) id += ":" + local->Path();
  return {std::move(id), root->name, reference, local};
}

freeide::plugins::ProjectContext ActiveProject(const Workspace& workspace) {
  const auto active = workspace.active_project.Get();
  Entry root;
  for (const auto& folder : workspace.folders.Get()) {
    if (!folder->mounted.Get() || !folder->directory) continue;
    root = folder;
    if (folder->id == active) break;
  }
  return ProjectForRoot(workspace, root);
}

#endif

[[huxerui::composable]]
View WorkbenchRailButton(const ImageResource& icon, StringVariant label, std::string id,
                         bool selected, std::function<void()> activate) {
  const auto& theme = UseTheme();
  const bool desktop = UseApplication().SupportsMultipleWindows();
  const float size = desktop ? desktop::rail_button : 36.0F;
  const float layer = desktop ? desktop::button - 2.0F : 30.0F;
  auto style = UseEnvironment<IconButtonStyle>();
  style.icon_size = desktop ? desktop::icon : style.icon_size;
  style.minimum_interactive_size = layer;
  style.state_layer_size = layer;
  style.corner_radius = 5.0F;
  auto button = IconButton(icon, label).OnClick(std::move(activate))
      .With(Frame{.width = layer, .height = layer}, CornerRadius(style.corner_radius), Tooltip(label),
            Background(selected ? theme.colors.primary_container : Color::Transparent()),
            Semantics{.identifier = std::move(id), .selected = selected, .expanded = selected});
  return Row{ProvideEnvironment(style, std::move(button))}
      .With(Frame{.width = size, .height = size}, MainAlign(MainAxisAlignment::Center),
            CrossAlign(CrossAxisAlignment::Center));
}

#ifdef FREEIDE_HAS_BUILTIN_TERMINAL
[[huxerui::composable]]
View BuiltinTerminalPanel(WorkbenchActions actions) {
  const auto terminal = actions.terminal;
  const auto workspace = actions.workspace;
  const auto& colors = UseTheme().colors;
  const float size = UseApplication().SupportsMultipleWindows() ? desktop::button : 44.0F;
  const Frame action_frame{.width = size, .height = size};
  return Column{
      Row{Text(l10n::terminal, TextRole::Label).LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()),
          IconButton(app::images::settings, l10n::settings)
              .OnClick([actions] { actions.ShowSettings("terminal-options"); })
              .With(action_frame, Tooltip(l10n::settings), Enabled(actions.CanExecute(FolioCommand::Settings)),
                    Semantics{.identifier = "terminal-open-settings"}),
          IconButton(app::images::close, l10n::close).OnClick([actions, terminal, workspace] {
            workspace->bottom_panel = std::string{};
            terminal->visible = false;
            terminal->focused = false;
            actions.folio->Persist(*workspace);
          }).With(action_frame, Tooltip(l10n::close), Semantics{.identifier = "hide-terminal"})}
          .With(Padding(EdgeInsets::Symmetric(6.0F, 2.0F)), Spacing(2.0F),
                CrossAlign(CrossAxisAlignment::Center)),
      Divider(),
      ProvideEnvironment(freeide::plugins::TerminalLabels{
          UseString(l10n::terminal), UseString(l10n::terminal_new), UseString(l10n::close)},
        ProvideEnvironment(actions.folio->settings->Get().terminal,
          ProvideEnvironment(freeide::plugins::ToolFocusContext{[terminal, workspace](bool focused) {
            terminal->focused = focused && terminal->visible.Get() &&
                workspace->bottom_panel.Get() == builtin_terminal_panel_id;
          }, terminal.get()}, ProjectPanelBody(ActiveProject(*workspace),
              Scope([terminal] { return terminal->content; }))))),
  }.With(CrossAlign(CrossAxisAlignment::Stretch), Background(colors.surface_container_low))
      .Key("terminal-panel");
}
#endif

#ifdef FREEIDE_HAS_PLUGINKIT
using freeide::plugins::SidePanelSide;

struct MountedSidePanel {
  std::shared_ptr<SidePanelHandle> handle;
  View content;
};

[[huxerui::composable]]
View PluginSidePanel(WorkbenchActions actions, std::shared_ptr<FilePlugins> plugins, SidePanelInfo panel,
                     freeide::plugins::ProjectContext project, freeide::plugins::PanelFileContext file,
                     std::function<void()> close) {
  using freeide::plugins::DiffViewer;
  const auto viewer = UseState(DiffViewer{std::make_shared<const DiffViewer::Open>(
      [actions](std::string filename, std::string title, std::string before, std::string after) {
        actions.ShowComparison(std::move(filename), std::move(title),
                               ce::Document(std::move(before)), ce::Document(std::move(after)));
      })});
  const auto mounted = UseState(std::shared_ptr<MountedSidePanel>{});
  const auto error = UseState(std::string{});
  const auto& colors = UseTheme().colors;
  Lifecycle([plugins, panel, mounted, error] {
    try {
      if (auto handle = plugins->CreateSidePanel(panel.id)) {
        auto content = (*handle)->Content();
        mounted = std::make_shared<MountedSidePanel>(MountedSidePanel{std::move(handle), std::move(content)});
      }
    } catch (const std::exception& failure) {
      error = failure.what();
    }
  }, panel.id);
  const auto instance = mounted.Get();
  auto body = instance ? ProvideEnvironment(plugins->Translations(panel.id, UseEnvironment<Locale>()),
      View(Scope([instance] { return instance->content; })))
      : View(Text(error->empty() ? StringVariant(l10n::working) : StringVariant(error.Get())));
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
  using Documents = freeide::plugins::PanelDocuments;
  const auto documents = UseState(Documents{std::make_shared<const Documents::Open>(
      [actions, package = panel.id.substr(0, panel.id.find(':'))](File file, std::string local) {
        return freeide::plugins::detail::IsIdentity(local) &&
            actions.OpenWithPreview(std::move(file), package + ":" + local);
      })});
  body = ProvideEnvironment(documents.Get(), std::move(body));
#ifdef FREEIDE_HAS_BUILTIN_TERMINAL
  using Terminal = freeide::plugins::PanelTerminal;
  const auto terminal = UseState(Terminal{std::make_shared<const Terminal::Show>([actions] {
    if (actions.window.IsOpen() && actions.Available() && !actions.terminal->closing &&
        !actions.terminal->close_requested) {
      SelectPanel(actions, SidePanelSide::Bottom, std::string(builtin_terminal_panel_id));
    }
  })});
  body = ProvideEnvironment(terminal.Get(), std::move(body));
#endif
#endif
  return Column{
      Row{Text(panel.title, TextRole::Label).With(Grow()),
          IconButton(app::images::close, l10n::close).OnClick(close)}
          .With(Padding(EdgeInsets::Symmetric(8.0F, 2.0F)), CrossAlign(CrossAxisAlignment::Center)),
      Divider(),
      ProjectPanelBody(std::move(project), PluginNotifications(panel.title,
          ProvideEnvironment(viewer.Get(), std::move(body))), std::move(file)),
  }.With(Background(colors.surface_container_low), CrossAlign(CrossAxisAlignment::Stretch));
}

const ImageResource& SidePanelIcon(std::string_view icon) {
  if (icon == "git") return app::images::git_branch;
  if (icon == "outline") return app::images::heading;
  if (icon == "search") return app::images::search;
  if (icon == "folder") return app::images::folder;
  if (icon == "code") return app::images::code_block;
  return app::images::panel_left;
}

[[huxerui::composable]]
View SidePanelRail(WorkbenchActions actions, std::vector<SidePanelInfo> panels, SidePanelSide side,
                   std::string active, bool files_visible) {
  const auto& theme = UseTheme();
  const bool left = side == SidePanelSide::Left;
  const bool bottom = side == SidePanelSide::Bottom;
  if (panels.empty() && !left) return {};
  Views buttons;
  if (left) {
    buttons.Add(WorkbenchRailButton(app::images::folder, l10n::files, "side-panel-files",
        files_visible, [actions] {
          actions.workspace->left_panel = std::string{};
          actions.workspace->prefer_right_panel = false;
          actions.sidebar_open = true;
          actions.folio->Persist(*actions.workspace);
        }));
  }
  for (const auto& panel : panels) {
    const bool selected = panel.id == active;
    buttons.Add(WorkbenchRailButton(SidePanelIcon(panel.icon), panel.title, "side-panel-" + panel.id, selected,
        [actions, side, id = panel.id, selected] {
          SelectPanel(actions, side, selected ? std::string{} : id);
        }).Key(panel.id));
  }
  return ScrollView(Column{std::move(buttons)}.With(Padding(2.0F), Spacing(4.0F)))
      .With(Frame{.width = UseApplication().SupportsMultipleWindows() ? desktop::rail : 40.0F, .max_height = bottom ? std::optional(156.0F) : std::nullopt},
            Background(theme.colors.surface_container), ScrollBar(),
            Semantics{.identifier = bottom ? "side-panel-rail-bottom" : left ? "side-panel-rail-left" : "side-panel-rail-right"});
}
#endif

[[huxerui::composable]]
View WorkbenchPanes(WorkbenchActions actions, bool desktop, ViewportClass viewport) {
  const auto workspace = actions.workspace;
  const auto sizes = workspace->pane_sizes.Get();
  bool left_visible = !actions.modal_sidebar && actions.sidebar_open.Get();
  View bottom_content;
  View bottom_rail;
  View left_content;
  View right_content;
  View left_rail;
  View right_rail;
#ifdef FREEIDE_HAS_PLUGINKIT
  if (auto plugins = actions.folio->file_plugins; plugins && plugins->ready.Get() &&
      plugins->package_work.Get() != FilePlugins::PackageWork::Changing &&
      plugins->package_work.Get() != FilePlugins::PackageWork::Installing) {
    const bool expanded = viewport == ViewportClass::Expanded;
    std::vector<SidePanelInfo> left;
    std::vector<SidePanelInfo> right;
    std::vector<SidePanelInfo> bottom;
    for (auto panel : plugins->SidePanels()) {
      panel.title = plugins->Label(panel.id, "panel", UseEnvironment<Locale>(), panel.title);
      if (panel.side == SidePanelSide::Bottom) bottom.push_back(panel);
      else if (viewport != ViewportClass::Compact) {
        (panel.side == SidePanelSide::Left ? left : right).push_back(panel);
      }
    }
    const auto make_panel = [actions, plugins](const std::vector<SidePanelInfo>& panels,
                            State<std::string> selected, bool visible, View& content) -> std::string {
      const auto it = std::ranges::find(panels, selected.Get(), &SidePanelInfo::id);
      if (visible && it != panels.end()) {
        auto project = ActiveProject(*actions.workspace);
        auto file = actions.workspace->panel_files->Resolve(it->side, it->id, project.id, plugins->revision.Get());
        const auto close = [actions, selected, side = it->side, id = it->id] {
          if (selected.Get() != id) return;
          actions.workspace->panel_files.Update([side](PanelFileTargets& files) { files.Select(side); });
          selected = std::string{};
          actions.folio->Persist(*actions.workspace);
        };
        content = PluginSidePanel(actions, plugins, *it, std::move(project), std::move(file), close).Key(it->id);
        return it->id;
      }
      return {};
    };
    const bool right_requested = std::ranges::find(right, workspace->right_panel.Get(), &SidePanelInfo::id) != right.end();
    if (!expanded && right_requested && workspace->prefer_right_panel.Get()) left_visible = false;
    auto active_left = make_panel(left, workspace->left_panel, left_visible, left_content);
    auto active_right = make_panel(right, workspace->right_panel, expanded || !left_visible, right_content);
    const bool files_visible = left_visible && active_left.empty();
    if (!bottom.empty()) {
      auto active_bottom = make_panel(bottom, workspace->bottom_panel, true, bottom_content);
      bottom_rail = SidePanelRail(actions, std::move(bottom), SidePanelSide::Bottom, std::move(active_bottom), false);
    }
    if (viewport != ViewportClass::Compact) {
      left_rail = SidePanelRail(actions, std::move(left), SidePanelSide::Left, std::move(active_left), files_visible);
    }
    if (!right.empty()) {
      right_rail = SidePanelRail(actions, std::move(right), SidePanelSide::Right, std::move(active_right), false);
    }
  }
#endif
#ifdef FREEIDE_HAS_BUILTIN_TERMINAL
  const auto terminal = actions.terminal;
  const bool terminal_selected = workspace->bottom_panel.Get() == builtin_terminal_panel_id;
  const bool terminal_visible = terminal->visible.Get();
  Lifecycle([actions, workspace, terminal] {
    // Restored selections initialize the tool outside composition, like a rail click.
    actions.tasks.Post([workspace, terminal] {
      if (workspace->bottom_panel.Get() == builtin_terminal_panel_id) terminal->Show();
      else {
        terminal->visible = false;
        terminal->focused = false;
      }
    });
  }, terminal_selected);
  if (terminal_selected && terminal_visible && terminal->tool) bottom_content = BuiltinTerminalPanel(actions);
  auto terminal_button = WorkbenchRailButton(app::images::code_block, l10n::terminal, "toggle-terminal",
      terminal_selected, [actions, workspace, terminal] {
        if (!actions.Available() || terminal->close_requested || terminal->closing) return;
        const bool selected = workspace->bottom_panel.Get() == builtin_terminal_panel_id;
        workspace->bottom_panel = selected ? std::string{} : std::string(builtin_terminal_panel_id);
        if (selected) {
          terminal->visible = false;
          terminal->focused = false;
        } else {
          terminal->Show();
        }
        actions.folio->Persist(*workspace);
      }).With(Enabled(actions.Available()));
  bottom_rail = Column{std::move(bottom_rail), std::move(terminal_button)}
      .With(CrossAlign(CrossAxisAlignment::Center));
#endif
  const auto& theme = UseTheme();
  if (!left_rail && viewport != ViewportClass::Compact) {
    // The rail grows to fill the window. Keep the standalone button at its intrinsic height.
    left_rail = Column{WorkbenchRailButton(app::images::folder, l10n::files, "side-panel-files", left_visible,
        [actions, workspace] {
          workspace->left_panel = std::string{};
          workspace->prefer_right_panel = false;
          actions.sidebar_open = !actions.sidebar_open.Get();
          actions.folio->Persist(*workspace);
        })}.With(CrossAlign(CrossAxisAlignment::Center));
  }
  auto settings = WorkbenchRailButton(app::images::settings, l10n::settings, "open-settings", false,
      [actions] { actions.Execute(FolioCommand::Settings); })
      .With(Enabled(actions.CanExecute(FolioCommand::Settings)));
  auto rail = LeftWorkbenchRail(std::move(left_rail), std::move(bottom_rail), std::move(settings))
      .With(Frame{.width = desktop ? desktop::rail : 40.0F}, Background(theme.colors.surface_container));
  // Keep this split present even while a selected contribution is temporarily unavailable.
  auto center = EditorWithBottomPanel(DocumentArea(actions), true, std::move(bottom_content), sizes.bottom_panel,
      [actions, workspace](float height) {
        workspace->pane_sizes.Update([height](PaneSizes& next) {
          next.bottom_panel.height = std::clamp(height, min_bottom_panel_height, max_bottom_panel_height);
        });
        actions.folio->Persist(*workspace);
      });
  if (actions.modal_sidebar || (!desktop && viewport == ViewportClass::Compact)) {
    return Row{std::move(rail), std::move(center).With(Grow())}
        .With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
  }
  const bool right_visible = static_cast<bool>(right_content);
  if (left_visible && !left_content) left_content = Sidebar(actions, desktop);
  const bool split = left_visible || right_visible;
  auto panes = SplitLayout{
      left_visible ? Column{std::move(left_content).With(Grow())}
          .With(sizes.sidebar, sizes.sidebar_grow, CrossAlign(CrossAxisAlignment::Stretch)).Key("sidebar") : View{},
      std::move(center).With(split ? sizes.documents : Frame{}, split ? sizes.documents_grow : Grow{})
          .Key("documents"),
      right_visible ? Column{std::move(right_content).With(Grow())}
          .With(sizes.right_panel, sizes.right_panel_grow, CrossAlign(CrossAxisAlignment::Stretch)).Key("right-panel") : View{},
  }.OnChanged([actions, workspace, left_visible, right_visible](const std::vector<SplitChange>& changes) {
    const std::size_t documents_index = left_visible ? 1 : 0;
    workspace->pane_sizes.Update([&](PaneSizes& next) {
      for (const auto& change : changes) {
        if (change.index < documents_index) {
          next.sidebar = change.frame;
          next.sidebar_grow = change.grow;
        } else if (change.index == documents_index) {
          next.documents = change.frame;
          next.documents_grow = change.grow;
        } else if (right_visible) {
          next.right_panel = change.frame;
          next.right_panel_grow = change.grow;
        }
      }
    });
    actions.folio->Persist(*workspace);
  }).With(Grow());
  return Row{std::move(rail), std::move(panes), std::move(right_rail)}
      .With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
}

View DirtyDot(const ThemeSpec& theme, bool dirty) {
  return dirty ? Row{}.With(Frame{.width = 6.0F, .height = 6.0F},
      Background(PendingEditsColor(theme.brightness)), CornerRadius(3.0F), Semantics{.hidden = true}) : View{};
}

[[huxerui::composable]]
View DocumentSwitcher(DialogContext context, WorkbenchActions actions) {
  const auto& theme = UseTheme();
  const auto& colors = theme.colors;
  Views rows;
  for (const auto& tab : actions.workspace->tabs.Get()) {
    const auto name = tab->Name();
    const bool selected = actions.workspace->selected.Get() == tab->id;
    const bool dirty = tab->Dirty();
    const auto foreground = selected ? colors.on_primary_container : colors.on_surface;
    auto row = ClickableRow(Row {
      Glyph(app::images::file_text, foreground),
      EllipsizedLabel(name, foreground).With(Grow(), Tooltip(name)),
      DirtyDot(theme, dirty),
    }.With(Frame{.min_height = 44.0F}, Padding(EdgeInsets::Symmetric(9.0F, 4.0F)), Spacing(7.0F),
           CrossAlign(CrossAxisAlignment::Center)),
        theme, {.role = SemanticRole::Button, .label = dirty ? StringVariant::Format(l10n::unsaved_document, name) : StringVariant{name}, .selected = selected},
        [context, actions, tab] {
          context.Dismiss();
          actions.Select(tab);
        }).With(Grow(), Background(selected ? colors.primary_container : Color::Transparent()));
    rows.Add(Row {
      row,
      IconButton(app::images::close, StringVariant::Format(l10n::close_document, name)).OnClick([context, actions, tab] {
        context.Dismiss();
        actions.RequestClose(tab);
      }).With(Frame{.min_width = 44.0F, .min_height = 44.0F}),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)).Key(tab->id));
  }
  return ScrollableDialogPanel(
    Text(l10n::open_documents, TextRole::Title),
    ScrollView(Column {std::move(rows)}.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)))
        .With(Frame{.max_height = 280.0F}, ScrollBar()),
    DialogActions(theme,
      Button(l10n::done).OnClick([context] { context.Dismiss(); }),
      Button(l10n::new_document).OnClick([context, actions] {
        context.Dismiss();
        actions.Execute(FolioCommand::NewDocument);
      }).With(Enabled(actions.CanExecute(FolioCommand::NewDocument)))),
    theme, 360.0F);
}

struct TopMenuGroup {
  std::string label;
  std::vector<MenuEntry> entries;
  float width;
};

[[huxerui::composable]]
View TopMenuButton(TopMenuGroup group) {
  const auto anchor = UseViewHandle();
  const auto menu = UseMenu();
  const auto& theme = UseTheme();
  return ClickableRow(Row{Text(group.label, TextRole::Label).LineLimit(1)}
      .With(Frame{.width = group.width, .height = desktop::button},
            MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center)),
      theme, {.role = SemanticRole::Button, .label = group.label},
      [menu, anchor, group] { menu.Show(anchor, group.entries); }).With(anchor);
}

const ImageResource& TopIcon(std::string_view name) {
  if (name == "run") return app::images::run;
  if (name == "preview") return app::images::preview;
  if (name == "compare") return app::images::compare;
  if (name == "settings") return app::images::settings;
  return app::images::code_block;
}

#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
std::vector<MenuEntry> PreviewRunEntries(const WorkbenchActions& actions, const Tab& tab,
                                         std::string_view language_tag) {
  const auto plugins = actions.folio->file_plugins;
  if (!tab || !plugins || !actions.Available() || tab->Busy() || tab->IsReadOnly() ||
      tab->unresolved.Get() || !plugins->ready.Get()) return {};
  const auto weak = tab->preview_mount.Get();
  const auto mount = weak.lock();
  if (!mount || mount->id != tab->preview_provider.Get() || mount->catalog_revision != plugins->revision.Get() ||
      !mount->Menu()) return {};
  const CommandTarget target(tab, CommandResource(tab));
  std::vector<MenuEntry> entries;
  try {
    for (const auto& item : mount->Menu()->RunActions(language_tag)) {
      if (entries.size() == 16 || !freeide::plugins::detail::IsIdentity(item.id) || item.title.empty() ||
          item.title.size() > 128 || item.title.find_first_of("\r\n") != std::string::npos) return {};
      entries.emplace_back(MenuItem(item.title, [actions, plugins, weak, target, id = item.id] {
        const auto current = actions.workspace->Selected();
        const auto owner = weak.lock();
        if (!current || !owner || !actions.window.IsOpen() || !actions.Available() || current->Busy() ||
            current->IsReadOnly() || current->unresolved.Get() || !plugins->ready.Get() ||
            !target.Matches(current, CommandResource(current)) ||
            current->preview_provider.Get() != owner->id || current->preview_mount.Get().lock() != owner ||
            owner->catalog_revision != plugins->revision.Get() ||
            plugins->package_work.Get() != FilePlugins::PackageWork::Idle) return;
        try { owner->Menu()->Invoke(id, current->content.Snapshot()->revision); }
        catch (...) { actions.ReportCommandResult({freeide::plugins::CommandOutcome::Failed, {}}); }
      }));
    }
  } catch (...) { return {}; }
  return entries;
}
#endif

[[huxerui::composable]]
View DesktopCommands(WorkbenchActions actions, bool sidebar_toggle, std::function<void()> edit) {
  const auto& theme = UseTheme();
  const auto menu = UseMenu();
  const auto overflow = UseViewHandle();
  const auto run_anchor = UseViewHandle();
  std::vector<MenuEntry> run_entries;
  std::string run_label;
  auto& measurer = UseTextMeasurer();
  const auto font = Font::FromFamily(theme.typography.family, theme.typography.body_medium);
  auto width = [&](const std::string& text) {
    return std::ceil(measurer.MeasureText(text, TextStyle{font, theme.colors.on_surface},
        std::numeric_limits<float>::infinity(), {.wrap = TextWrap::NoWrap}).size.width) + 18.0F;
  };
  const auto label = UseString(l10n::toolbar_edit);
  std::vector<TopMenuGroup> groups;
  std::vector<PaletteAction> buttons;
  auto add_menu = [&](const PaletteAction& action) {
    auto found = std::ranges::find(groups, action.menu, &TopMenuGroup::label);
    if (found == groups.end()) {
      groups.push_back({action.menu, {}, width(action.menu)});
      found = groups.end() - 1;
    }
    found->entries.emplace_back(MenuItem(action.label, action.execute).Enabled(action.enabled()));
  };
  const auto bundled = UseEnvironment<freeide::plugins::TopBar>();
  if (bundled.commands) {
    for (const auto& command : *bundled.commands) {
      if (!command.execute || command.id.empty() || command.label.empty()) continue;
      auto enabled = [actions, check = command.enabled] {
        return actions.window.IsOpen() && actions.Available() && (!check || check());
      };
      PaletteAction action{command.id, command.label, {}, enabled,
          [enabled, invoke = command.execute] { if (enabled()) invoke(); }, {}, command.menu, command.icon};
      if (!command.menu.empty()) add_menu(action);
      if (!command.icon.empty()) buttons.push_back(std::move(action));
    }
  }
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
  const auto active = actions.workspace->Selected();
  for (const auto& action : DocumentActions(actions, active, CommandOrigin::TopMenu)) add_menu(action);
  for (auto action : DocumentActions(actions, active, CommandOrigin::TopButton)) buttons.push_back(std::move(action));
  const auto locale = UseEnvironment<Locale>();
  run_entries = PreviewRunEntries(actions, active, locale.LanguageTag());
  run_label = locale.LanguageTag().starts_with("zh") ? "运行选项" : "Run options";
  for (auto preview : PreviewActions(actions, active, true)) {
    if (!run_entries.empty() && preview.id == active->preview_provider.Get() + ":preview") continue;
    preview.icon = "preview";
    buttons.push_back(std::move(preview));
  }
#endif
  constexpr float step = desktop::button + 3.0F;
  const auto edit_width = width(label);
  const auto title_width = width(FREEIDE_APP_NAME);
  // Reserve the caption buttons, insets, and a draggable region on the title bar.
  const float available = actions.window.ClientSize().width - 170.0F - (sidebar_toggle ? step : 0.0F);
  const bool brand = available >= title_width + edit_width + 2 * step;
  const auto budget = available - edit_width - 3.0F - (brand ? title_width + 3.0F : 0.0F);
  std::vector<float> widths;
  for (const auto& group : groups) widths.push_back(group.width + 3.0F);
  const auto fit = FitTopBar(budget, widths, buttons.size() + !run_entries.empty(), step);
  std::vector<View> controls;
  if (brand) controls.push_back(Text(FREEIDE_APP_NAME, TextRole::Label)
      .With(Frame{.width = title_width}, Foreground(theme.colors.on_surface_variant)));
  controls.push_back(ClickableRow(Row{Text(label, TextRole::Label).LineLimit(1)}
      .With(Frame{.width = edit_width, .height = desktop::button}, MainAlign(MainAxisAlignment::Center),
            CrossAlign(CrossAxisAlignment::Center)), theme, {.role = SemanticRole::Button, .label = label}, edit)
      .With(actions.file_menu_focus, Enabled(!actions.workspace->closing.Get())).Key("file-menu"));
  std::vector<MenuEntry> hidden;
  for (std::size_t i = 0; i < groups.size(); ++i) {
    const auto& group = groups[i];
    if (i < fit.menus) controls.push_back(TopMenuButton(group).Key("top-menu-" + group.label));
    else hidden.emplace_back(MenuItem(group.label, group.entries));
  }
  controls.push_back(Spacer().With(Grow()));
  for (std::size_t i = 0; i < buttons.size(); ++i) {
    const auto& action = buttons[i];
    const auto& icon = TopIcon(action.icon);
    if (i < fit.buttons) {
      controls.push_back(IconButton(icon, action.label).OnClick(action.execute)
          .With(Frame{.width = desktop::button, .height = desktop::button},
                Tooltip(action.label), Enabled(action.enabled())).Key("top-button-" + action.id));
    } else {
      hidden.emplace_back(MenuItem(icon, action.label, action.execute).Enabled(action.enabled()));
    }
  }
  if (!run_entries.empty()) {
    const auto& label = run_label;
    if (fit.buttons > buttons.size()) {
      controls.push_back(IconButton(app::images::run, label)
          .OnClick([menu, run_anchor, run_entries] { menu.Show(run_anchor, run_entries); })
          .With(run_anchor, Frame{.width = desktop::button, .height = desktop::button}, Tooltip(label))
          .Key("preview-run-menu"));
    } else hidden.emplace_back(MenuItem(app::images::run, label, run_entries));
  }
  if (!hidden.empty()) {
    controls.push_back(IconButton(app::images::more, l10n::toolbar_more)
        .OnClick([menu, overflow, hidden] { menu.Show(overflow, hidden); })
        .With(overflow, Frame{.width = desktop::button, .height = desktop::button},
              Tooltip(l10n::toolbar_more)).Key("top-more"));
  }
  return Row(std::move(controls)).With(Grow(), Spacing(3.0F), CrossAlign(CrossAxisAlignment::Center));
}

[[huxerui::composable]]
View WorkbenchBar(WorkbenchActions actions, bool desktop) {
  const auto& theme = UseTheme();
  const auto file_menu = UseMenu();
  const auto workspace = actions.workspace;
  const auto active = workspace->Selected();
  const bool available = actions.Available();
  const bool document_actions = available && active && !active->unresolved.Get() && !active->Busy();
  const auto viewport = UseViewportClass();
  const bool compact_mobile = !desktop && viewport == ViewportClass::Compact;
  const float control_size = desktop ? desktop::button : 44.0F;
  const auto icon_frame = Frame{.min_width = control_size, .min_height = control_size};
  const auto& colors = theme.colors;
  View title;
  if (!desktop && active) {
    const auto name = active->Name();
    const bool dirty = active->Dirty();
    const auto font = Font::FromFamily(theme.typography.family, theme.typography.body_large)
        .WithWeight(FontWeight::SemiBold);
    constexpr float padding = 8.0F;
    constexpr float spacing = 6.0F;
    constexpr float chevron_size = 12.0F;
    const auto name_width = UseTextMeasurer().MeasureText(name, TextStyle{font, colors.on_surface},
        std::numeric_limits<float>::infinity(), {.wrap = TextWrap::NoWrap}).size.width;
    const float switcher_width = std::max(control_size,
        name_width + 2 * padding + chevron_size + spacing + (dirty ? 6.0F + spacing : 0.0F));
    const auto switcher = ClickableRow(Row {
      EllipsizedLabel(name, colors.on_surface, {}, font).With(Grow()),
      DirtyDot(theme, dirty),
      Glyph(app::images::chevron_down, colors.on_surface_variant, chevron_size),
    }.With(Frame{.min_width = control_size, .max_width = switcher_width, .min_height = control_size},
           Padding(EdgeInsets::Symmetric(padding, 0.0F)), Spacing(spacing), CrossAlign(CrossAxisAlignment::Center)),
        theme, {.role = SemanticRole::Button,
                .label = StringVariant::Format(dirty ? l10n::switch_unsaved_document : l10n::switch_document, name),
                .identifier = "document-switcher"},
        [actions] { actions.dialog.Show(DocumentSwitcher, actions); })
        .With(CornerRadius(control_size / 2.0F), Enabled(!workspace->closing.Get()), Tooltip(name));
    title = Row {switcher}.With(Grow(), CrossAlign(CrossAxisAlignment::Center));
  } else {
    title = Spacer().With(Grow());
  }
  const auto menu = [actions, file_menu, active, available, document_actions,
                     desktop] {
    const auto target = CaptureTarget(*actions.workspace);
    const auto item = [&actions, &target](StringVariant label, FolioCommand command) {
      return MenuItem(label, [actions, command, target] { actions.Execute(command, target); })
          .Enabled(actions.CanExecute(command, target));
    };
    std::vector<MenuEntry> entries{
        item(l10n::new_document, FolioCommand::NewDocument),
    };
    if (desktop) {
      entries.emplace_back(item(l10n::find_in_document, FolioCommand::Find));
      entries.emplace_back(item(l10n::find_and_replace, FolioCommand::FindReplace));
    }
    entries.insert(entries.end(), {
        item(l10n::open_file_menu, FolioCommand::OpenFile),
        MenuItem(l10n::open_folder_menu, [actions] { actions.PickOpen(OpenKind::Folder); })
            .Enabled(available && actions.picker->CanOpenDirectories()),
        MenuItem(l10n::open_folder_read_only, [actions] {
          actions.PickOpen({.kind = OpenKind::Folder, .folder_writable = false});
        }).Enabled(available && actions.picker->CanOpenDirectories()),
        MenuSection{},
        item(l10n::save, FolioCommand::Save),
        item(l10n::save_as_menu, FolioCommand::SaveAs),
        MenuSection{},
        MenuItem(l10n::load_sample, [actions] { actions.NewDocument(true); }).Enabled(available),
    });
    if (!IsMobilePlatform()) {
      entries.insert(entries.begin(), {item(l10n::command_palette_menu, FolioCommand::OpenCommandPalette), MenuSection{}});
    }

#ifdef FREEIDE_HAS_PLUGINKIT
    // Desktop panels and previews already have a tab menu. Explicit menu.file
    // contributions are independent of the presence of that tab strip.
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
    AppendFileActions(entries, DocumentActions(actions, active, CommandOrigin::FileMenu));
#else
    if (!desktop) AppendFileActions(entries, DocumentActions(actions, active, CommandOrigin::FileMenu));
#endif
#endif
    if (desktop) {
      const auto split = [actions, target](DockPlacement placement) {
        if (actions.window.IsOpen() && actions.Available() && StillCurrent(*actions.workspace, target)) {
          actions.SplitEditor(placement);
        }
      };
      entries.emplace_back(MenuItem(l10n::split_editor_right, [split] { split(DockPlacement::Right); }).Enabled(document_actions));
      entries.emplace_back(MenuItem(l10n::split_editor_down, [split] { split(DockPlacement::Bottom); }).Enabled(document_actions));
      entries.emplace_back(MenuItem(l10n::new_window, [actions] { actions.NewWindow(); }).Enabled(available));
    }
    entries.emplace_back(MenuSection{});
#ifdef FREEIDE_HAS_PLUGINKIT
    entries.emplace_back(MenuItem(l10n::plugins_title, [actions] { actions.ShowPlugins(); }).Enabled(available));
#endif
    entries.emplace_back(item(l10n::settings_menu, FolioCommand::Settings));
    file_menu.Show(actions.file_menu_focus, std::move(entries));
  };
  const bool sidebar_visible = actions.sidebar_open.Get();
  const auto sidebar_label = sidebar_visible ? l10n::hide_sidebar : l10n::show_sidebar;
  std::vector<View> controls{
    actions.modal_sidebar || !sidebar_visible ? IconButton(app::images::panel_left, sidebar_label)
        .OnClick([actions] { actions.Execute(FolioCommand::ToggleSidebar); })
        .With(icon_frame, Tooltip(sidebar_label), Enabled(actions.CanExecute(FolioCommand::ToggleSidebar)),
              Semantics{.identifier = "show-sidebar", .expanded = sidebar_visible})
        : View{},
    desktop ? DesktopCommands(actions, actions.modal_sidebar || !sidebar_visible, menu) : std::move(title).Key("title"),
    active && !desktop ? IconButton(app::images::search, l10n::find_in_document)
        .OnClick([actions] { actions.Execute(FolioCommand::Find); })
        .With(icon_frame, Tooltip(l10n::find_in_document), Enabled(actions.CanExecute(FolioCommand::Find)))
        .Key("find") : View{},
    active && !desktop && !compact_mobile ? IconButton(app::images::save, l10n::save)
        .OnClick([actions] { actions.Execute(FolioCommand::Save); })
        .With(icon_frame, Tooltip(l10n::save), Enabled(actions.CanExecute(FolioCommand::Save))).Key("save") : View{},
    desktop ? View{} : IconButton(app::images::more, l10n::file_actions).OnClick(menu)
        .With(actions.file_menu_focus, icon_frame, Tooltip(l10n::file_actions), Enabled(!workspace->closing.Get()))
        .Key("file-menu"),
  };
  auto bar = desktop ? View(WindowTitleBar(std::move(controls))) : View(Row(std::move(controls)));
  bar = std::move(bar).With(Frame{.min_height = desktop ? desktop::title_bar : 54.0F},
      Padding(EdgeInsets::Symmetric(8.0F, desktop ? 0.0F : 2.0F)), Spacing(3.0F), CrossAlign(CrossAxisAlignment::Center));
  auto icons = UseEnvironment<IconButtonStyle>();
  if (desktop) {
    icons = DesktopIcons(icons);
  } else {
    icons.minimum_interactive_size = control_size;
    icons.state_layer_size = 36.0F;
    icons.corner_radius = 18.0F;
  }
  return Column {
    ProvideEnvironment(icons, bar),
    Divider(),
  }.With(CrossAlign(CrossAxisAlignment::Stretch), Background(colors.surface_container));
}

} // namespace

void InstallFolio(ApplicationContext& context) {
  InstallFolioWithWorkspace(context, nullptr);
}

void InstallFolioWithWorkspace(ApplicationContext& context, std::shared_ptr<WorkspaceStore> store,
                               std::optional<File> data_directory) {
  RegisterBrowser(context);
  const auto folio = std::make_shared<FolioState>();
  context.Provide(folio);
  const auto application = UseApplication();
  try {
    if (!data_directory) {
      data_directory = application.Directories().data_directory;
    }
    folio->temporary_directory = application.Directories().temporary_directory;
  } catch (const std::logic_error&) {
    // Settings remain available for the session on hosts without application storage.
  }
  if (data_directory) {
#ifdef FREEIDE_HAS_PLUGINKIT
    try {
      const auto tasks = UseApplicationTaskScope();
      folio->file_plugins = std::make_shared<FilePlugins>(data_directory->Child("plugins"), tasks);
      tasks.Launch([plugins = folio->file_plugins] { return plugins->Initialize(); });
    } catch (const std::exception& error) {
      folio->file_plugins_error = error.what();
    }
#endif
  }
  folio->store = store ? std::move(store) : std::make_shared<WorkspaceStore>(data_directory);
  const auto& saved = folio->store->Get();
  std::vector<Recent> recent;
  for (const auto& item : saved.recent) {
    recent.push_back(std::make_shared<RecentItem>(RecentItem{item, {}, {}}));
  }
  folio->recent = std::move(recent);
  if (!saved.windows.empty()) {
    const auto active = std::ranges::find(saved.windows, saved.active_window, &WorkspaceWindowRecord::id);
    const auto& initial = active == saved.windows.end() ? saved.windows.front() : *active;
    folio->installing = initial;
    for (const auto& window : saved.windows) {
      if (window.id != initial.id && application.SupportsMultipleWindows()) {
        folio->restore_windows.push_back(window);
      }
      for (const auto& tab : window.tabs) {
        folio->next_document = std::max(folio->next_document, tab.id);
      }
    }
    folio->restoring = 1 + folio->restore_windows.size();
  }
  folio->settings = std::make_shared<SettingsStore>(std::move(data_directory));
#ifdef FREEIDE_HAS_PLUGINKIT
  folio->settings->plugins = folio->file_plugins;
#endif
  context.Provide(folio->settings);
  OnDesktopOpen([weak = std::weak_ptr(folio), application, tasks = UseApplicationTaskScope()](std::vector<File> paths) {
    if (auto state = weak.lock()) {
      if (paths.empty()) {
        // A second launcher invocation without files requests a separate workspace.
        // Defer until the current GTK signal and any window installation have finished.
        tasks.Post([weak, application] {
          const auto state = weak.lock();
          if (!state) return;
          if (application.SupportsMultipleWindows()) {
            try {
              application.OpenWindow(App, FolioWindowOptions());
              return;
            } catch (const std::exception& error) {
              std::fprintf(stderr, "OmniFile: cannot open window: %s\n", error.what());
            }
          }
          if (auto owner = state->ActivationWindow()) owner->window->Activate();
        });
        return;
      }
      state->pending_paths.Update([&](auto& pending) {
        pending.insert(pending.end(), paths.begin(), paths.end());
      });
    }
  });
  if (const auto& startup = application.StartupActivation()) folio->QueueActivation(*startup);
  context.OnActivation([folio](ApplicationActivation activation) { folio->QueueActivation(activation); });
}

[[huxerui::composable]]
View NotificationTheme(View content) {
  const auto settings = UseService<SettingsStore>();
  return Theme(FolioTheme(settings->CurrentTheme(UseSystemThemeBrightness()), settings->Get().ui_font_percent), View(content));
}

void InstallWorkbench(WindowContext& context) {
  InstallBrowser(context);
  InstallThemedNotifications(context, NotificationTheme);
  const auto folio = UseService<FolioState>();
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
  std::string lsp_configuration;
#ifdef FREEIDE_HAS_BUILTIN_LSP
  if (const auto file = folio->settings->LspConfigurationFile()) lsp_configuration = file->Path();
#endif
  context.Provide(std::make_shared<EditorPluginService>(
      EditorPluginService{folio->file_plugins, {}, std::move(lsp_configuration)}));
#endif
  auto workspace = std::exchange(folio->installing_workspace, {});
  if (!workspace) workspace = std::make_shared<Workspace>();
  if (auto record = std::exchange(folio->installing, std::nullopt)) {
    workspace->id = record->id;
    workspace->restoring = true;
    workspace->files_open = record->files_open;
    workspace->recents_open = record->recents_open;
    workspace->sidebar_visible = record->sidebar_visible;
    workspace->left_panel = std::move(record->left_panel);
    workspace->right_panel = std::move(record->right_panel);
    workspace->bottom_panel = std::move(record->bottom_panel);
    workspace->pane_sizes.Update([&](PaneSizes& sizes) {
      sizes.sidebar.width = std::clamp(record->sidebar_width, *sizes.sidebar.min_width, *sizes.sidebar.max_width);
      sizes.bottom_panel.height = std::clamp(record->bottom_panel_height, min_bottom_panel_height, max_bottom_panel_height);
      sizes.right_panel.width = std::clamp(record->right_panel_width, *sizes.right_panel.min_width,
                                          *sizes.right_panel.max_width);
    });
    std::vector<Entry> folders;
    for (auto& root : record->folders) {
      if (std::ranges::none_of(record->tabs, [&](const WorkspaceTabRecord& tab) { return tab.folder == root.id; })) {
        continue;
      }
      auto folder = std::make_shared<FolderEntry>(FolderEntry{root.id, root.name, {}, {}, {}});
      workspace->next_entry = std::max(workspace->next_entry, root.id);
      folder->mounted = false;
      folder->recent_id = root.recent_id;
      folder->unresolved = std::move(root);
      folders.push_back(std::move(folder));
    }
    workspace->folders = std::move(folders);
    std::vector<Tab> tabs;
    for (auto& item : record->tabs) {
      auto tab = std::make_shared<DocumentTab>(item.id, item.name, std::string{}, nullptr);
      tab->unresolved = std::move(item);
      tabs.push_back(std::move(tab));
    }
    if (!tabs.empty()) {
      const auto selected = std::ranges::find_if(tabs, [&](const Tab& tab) { return tab->id == record->selected; });
      workspace->selected = selected == tabs.end() ? tabs.front()->id : (*selected)->id;
      std::vector<std::string> panels;
      for (const auto& tab : tabs) panels.push_back(PanelId(tab->id));
      workspace->editors = DockTree::Tabs(std::move(panels), PanelId(workspace->selected.Get()));
    }
    workspace->tabs = std::move(tabs);
  }
#ifdef FREEIDE_HAS_BUILTIN_TERMINAL
  context.Provide(std::make_shared<TerminalWindowService>());
#endif
  context.Provide(std::move(workspace));
}

WindowOptions FolioWindowOptions() {
  return {.title = FREEIDE_APP_NAME, .initial_size = {920.0F, 720.0F}, .minimum_size = Size{360.0F, 360.0F},
          .content_mode = WindowContentMode::EdgeToEdge,
          .chrome_mode = WindowChromeMode::Custom};
}

[[huxerui::composable]]
View Workbench(State<WorkbenchKeyHandler> dispatch) {
  const auto folio = UseService<FolioState>();
  const auto workspace = UseService<Workspace>();
  const auto window = UseWindow();
  const auto application = UseApplication();
  const auto application_tasks = UseApplicationTaskScope();
  const auto& theme = UseTheme();
  const auto settings = UseService<SettingsStore>();
  const bool desktop = application.SupportsMultipleWindows();
  const auto viewport = UseViewportClass();
  const bool compact = viewport == ViewportClass::Compact;
  const bool modal_sidebar = !desktop && compact;
  // A narrow desktop window may temporarily show the tree without changing
  // the saved split visibility for a full-size window.
  const auto sidebar_open = compact ? workspace->drawer_open : workspace->sidebar_visible;
  const WorkbenchActions actions{
      folio, workspace, application, window, UseService<FilePicker>(), UseService<Resources>(),
      UseTaskScope(), application_tasks, UseDialog(), UseViewHandle(),
      UseViewHandle(), sidebar_open, modal_sidebar,
#ifdef FREEIDE_HAS_BUILTIN_TERMINAL
      UseService<TerminalWindowService>(),
#endif
  };
#ifdef FREEIDE_HAS_BUILTIN_TERMINAL
  Lifecycle([terminal = actions.terminal, application_tasks] {
    return [terminal, application_tasks] {
      // Forced platform teardown still retains the tool until shutdown settles.
      if (!std::exchange(terminal->close_requested, true)) {
        application_tasks.Launch([terminal]() -> Task<void> {
          try {
            co_await terminal->CloseAsync();
          } catch (const std::exception& failure) {
            std::fprintf(stderr, "OmniFile terminal shutdown: %s\n", failure.what());
          } catch (...) {
            std::fprintf(stderr, "OmniFile terminal shutdown failed\n");
          }
        });
      }
    };
  }, workspace);
#endif
  Lifecycle([folio, workspace, window] {
    workspace->window = window;
    folio->windows.push_back(workspace);
    folio->window_revision = folio->window_revision.Get() + 1;
    if (!workspace->restoring.Get()) {
      folio->Persist(*workspace);
    }
    return [folio, workspace] {
      if (folio->tab_drag && folio->tab_drag->source.lock() == workspace) {
        folio->tab_drag.reset();
        folio->tab_destination.reset();
        folio->dragging_tab = std::nullopt;
        if (auto cleanup = std::exchange(folio->close_tab_preview, {})) cleanup();
        for (const auto& weak : folio->windows) {
          if (const auto owner = weak.lock()) owner->drop_feedback = std::nullopt;
        }
      }
      if (workspace->restoring.Get()) {
        workspace->restoring = false;
        folio->restoring = folio->restoring.Get() - 1;
      }
      workspace->window.reset();
      std::erase_if(folio->windows, [workspace](const auto& weak) {
        const auto owner = weak.lock();
        return !owner || owner == workspace;
      });
      folio->window_revision = folio->window_revision.Get() + 1;
    };
  }, workspace);
  Lifecycle([actions] {
    actions.tasks.Post([actions] {
      actions.RestoreWindows();
      actions.RestoreWorkspace();
      if (!actions.workspace->startup_paths.empty()) {
        actions.OpenDroppedPaths(std::exchange(actions.workspace->startup_paths, {}), std::nullopt);
      }
    });
  }, workspace);
  const auto window_state = window.LifecycleState();
  Lifecycle([folio, workspace, window_state] {
    if (window_state == WindowLifecycleState::Active && folio->restoring.Get() == 0) {
      folio->Persist(*workspace, true);
    }
  }, window_state);
  const bool can_open_activated = (!folio->pending_files->empty() || !folio->pending_paths->empty()) &&
      folio->restoring.Get() == 0 && actions.Available();
  Lifecycle([actions, can_open_activated] {
    if (can_open_activated) {
      actions.tasks.Post([actions] { actions.OpenActivated(); });
    }
  }, can_open_activated, folio->window_revision.Get(), window_state);
  window.OnCloseRequest([actions] { return actions.OnCloseRequest(); }, workspace);
  Lifecycle([actions] {
    const auto install = [actions] {
      DesktopDropCallbacks callbacks{
          [actions](const DesktopDropPreview& preview) { return actions.HoverDrop(preview); },
          [workspace = actions.workspace] { workspace->drop_feedback = std::nullopt; },
          [actions](Point point, std::vector<File> paths) { return actions.DropPaths(point, std::move(paths)); },
          [actions](Point point) { return actions.HoverTabDrop(point); },
          [actions](Point point) {
            const auto drag = actions.folio->tab_drag;
            return drag && actions.DropTabAt(*drag, point);
          },
      };
      return InstallDesktopDrop(actions.window, std::move(callbacks));
    };
    auto cleanup = std::make_shared<std::function<void()>>(install());
    if (!*cleanup) {
      actions.tasks.Post([install, pending = std::weak_ptr(cleanup)] {
        if (const auto active = pending.lock()) *active = install();
      });
    }
    return [cleanup] { if (*cleanup) (*cleanup)(); };
  }, workspace);

  const auto on_key = [actions, settings](const KeyEvent& event) {
#ifdef FREEIDE_HAS_BUILTIN_TERMINAL
    // Terminal control chords belong to the terminal, not document commands.
    if (actions.workspace->bottom_panel.Get() == builtin_terminal_panel_id &&
        actions.terminal->visible.Get() && actions.terminal->focused) return false;
#endif
    if (event.type != KeyEventType::Down) {
      return false;
    }
    const auto& bindings = settings->Bindings();
    const auto binding = std::ranges::find(bindings->window, folio::KeyCombination{event.key, event.modifiers},
                                          &WindowKeyBinding::keys);
    if (binding == bindings->window.end()) {
      return false;
    }
    const auto tab = actions.workspace->Selected();
    // The active find or replacement field owns its editing history.
    if (tab && tab->find->open && tab->find->focused != FindField::None &&
        (event.key == Key::Z || (event.key == Key::Y && !event.modifiers.shift))) {
      return false;
    }
    if (!event.repeat) {
      actions.Execute(binding->command, true);
    }
    return true;
  };
  Lifecycle([dispatch, on_key] { dispatch = on_key; }, theme, modal_sidebar, compact);

  const auto file_icon = UseVectorImage(app::images::file_text);
  const auto folder_icon = UseVectorImage(app::images::folder);
  auto footer = WorkbenchFooter(actions);
  if (desktop) {
    return Column {
      WorkbenchBar(actions, true),
      WorkbenchPanes(actions, true, viewport),
      std::move(footer),
    }.With(CrossAlign(CrossAxisAlignment::Stretch), SafeAreaPadding(), Background(theme.colors.background),
        PaintDropFeedback{workspace->drop_feedback.Get(), theme.colors.primary, theme.colors.surface,
                          theme.colors.on_surface_variant, file_icon, folder_icon},
        DropTarget::Accepts<EditorTabDrag>([actions](const EditorTabDrag&) {
          return actions.Available() && CanTransferTab(*actions.workspace);
        }).Scope(DragDropScope::Application))
        .On<DropEvents<EditorTabDrag>::Entered>([actions](const EditorTabDrag&, const DropEvent& event) {
          actions.HoverTabDrop(event.window_position);
        })
        .On<DropEvents<EditorTabDrag>::Moved>([actions](const EditorTabDrag&, const DropEvent& event) {
          actions.HoverTabDrop(event.window_position);
        })
        .On<DropEvents<EditorTabDrag>::Exited>([workspace](const EditorTabDrag&, const DropEvent&) {
          workspace->drop_feedback = std::nullopt;
        })
        .On<DropEvents<EditorTabDrag>::Dropped>([actions](const EditorTabDrag& drag, const DropEvent& event) {
          actions.DropTabAt(drag, event.window_position);
        });
  }
  // Single-window shells may also opt into the registered command bar.
  const bool registered_bar = static_cast<bool>(UseEnvironment<freeide::plugins::TopBar>().commands);
  if (!modal_sidebar && viewport != ViewportClass::Compact) {
    return Column{WorkbenchBar(actions, registered_bar), WorkbenchPanes(actions, false, viewport), std::move(footer)}
        .With(SafeAreaPadding(), CrossAlign(CrossAxisAlignment::Stretch), Background(theme.colors.background));
  }
  const auto content = Column {
    WorkbenchBar(actions, registered_bar),
    WorkbenchPanes(actions, false, viewport),
    std::move(footer),
  }.With(CrossAlign(CrossAxisAlignment::Stretch)).Key("workspace-content");
  auto layout = modal_sidebar || sidebar_open.Get()
      ? DrawerLayout(content, StartDrawer(Sidebar(actions, false)).Open(sidebar_open)
            .OnOpenChanged([actions, sidebar_open, modal_sidebar](bool open) {
              sidebar_open = open;
              if (!modal_sidebar) {
                actions.folio->Persist(*actions.workspace);
              }
            }))
      : DrawerLayout(content);
  auto drawer_style = UseEnvironment<DrawerStyle>();
  // Keep the drawer's edge gesture clear of file actions and horizontal scrolling.
  drawer_style.edge_drag_width = 8.0F;
  return ProvideEnvironment(drawer_style,
      std::move(layout).With(SafeAreaPadding(), Background(theme.colors.background)));
}

} // namespace folio
