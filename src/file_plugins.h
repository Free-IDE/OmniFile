#pragma once

#ifdef FREEIDE_HAS_PLUGINKIT
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

#include <freeide_command.h>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#if defined(_WIN32) || defined(__linux__) || \
    defined(__APPLE__)
#define FREEIDE_HAS_DESKTOP_PLUGINS 1
#include <freeide_editor.h>
#include <freeide_editor_provider.h>
#include <freeide_settings_page.h>
#include "shortcuts.h"
#endif

#include <freeide_icon_theme.h>
#include <freeide_i18n.h>
#include <freeide_theme.h>
#include "appearance.h"
#include <freeide_side_panel.h>
#include <huxerui/pluginkit.h>
#include <huxerui/state.h>

#include "file_source.h"

namespace folio {

struct FilePluginRule {
  huxerui::pluginkit::ExtensionInfo extension;
  std::vector<std::string> suffixes;
  std::string icon;
};

struct PanelFileCommand {
  std::string title;
  std::string title_zh;

  const std::string& Label(bool chinese) const { return chinese && !title_zh.empty() ? title_zh : title; }
};

struct SidePanelInfo {
  std::string id; // Package ID + ":" + manifest panel ID.
  std::string title;
  freeide::plugins::SidePanelSide side;
  std::string icon;
  std::optional<PanelFileCommand> file_command;
};

using SidePanelHandle = huxerui::pluginkit::ExtensionHandle<freeide::plugins::SidePanel>;

#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
struct PluginCommandInfo {
  std::string id;
  std::string title;
  std::string title_zh;
  bool requires_file;
  std::vector<freeide::plugins::CommandOrigin> placements;
  std::optional<KeyCombination> shortcut;
  std::string menu, menu_zh, icon;
};

// Rebuild from the enabled catalog. A suggestion never replaces a host binding
// or wins a tie by registration order.
class SuggestedShortcuts {
public:
  void Add(KeyCombination keys, const std::string& id);
  std::string Owner(KeyCombination keys, const ResolvedShortcuts& host) const;

private:
  struct Binding {
    KeyCombination keys;
    std::string id;
  };
  std::vector<Binding> bindings_;
};

using EditorHandle = huxerui::pluginkit::ExtensionHandle<freeide::plugins::EditorExtension>;
using EditorProviderHandle = huxerui::pluginkit::ExtensionHandle<freeide::plugins::EditorProvider>;

struct EditorProviderInfo {
  std::string id;
  std::string title;
  std::vector<std::string> suffixes;
  bool editable = false;
};

using SettingsPageHandle = huxerui::pluginkit::ExtensionHandle<freeide::plugins::SettingsPage>;

struct PluginSettingsPageInfo {
  std::string id; // Package ID + ":" + manifest page ID.
  std::string title;
  std::vector<std::string> keywords;
};
#endif

class FilePlugins : public std::enable_shared_from_this<FilePlugins> {
public:
  FilePlugins(const huxerui::File& profile, huxerui::TaskScope tasks);

  huxerui::pluginkit::PluginManager manager;
  huxerui::State<bool> ready{false};
  huxerui::State<std::uint64_t> revision{0};
  std::string startup_error;
  enum class PackageWork { Idle, Inspecting, Installing, Changing };
  huxerui::State<PackageWork> package_work{PackageWork::Idle};

  huxerui::Task<void> Initialize();
  huxerui::Task<huxerui::pluginkit::UpgradeStatus> Install(huxerui::File source,
      huxerui::pluginkit::PackageApproval approval,
      std::optional<std::string> installed_digest);
  const std::vector<huxerui::pluginkit::PluginInfo>& Catalog() const;
  void Refresh();
  std::span<const ThemePreset> Themes() const;
  freeide::plugins::I18n Translations(std::string_view qualified_id, const huxerui::Locale& locale) const;
  std::string Label(std::string_view qualified_id, std::string_view kind,
                    const huxerui::Locale& locale, std::string_view fallback) const;
  std::string_view Icon(std::string_view name) const;
  std::optional<huxerui::ImageAsset> ThemedIcon(const freeide::plugins::IconRequest& request);
  const std::vector<SidePanelInfo>& SidePanels() const;
  // Call on the UI thread. Keep the handle alive until the view and its callbacks have detached.
  std::shared_ptr<SidePanelHandle> CreateSidePanel(std::string_view id);
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
  const std::vector<PluginSettingsPageInfo>& SettingsPages() const;
  std::vector<PluginCommandInfo> CommandsFor(freeide::plugins::CommandOrigin origin, bool file) const;
  std::optional<KeyCombination> ShortcutFor(std::string_view id, const ResolvedShortcuts& host) const;
  std::string ShortcutOwner(KeyCombination keys, const ResolvedShortcuts& host) const;
  freeide::plugins::CommandResult ExecuteCommand(const freeide::plugins::CommandRequest& request,
                                                  std::uint64_t expected_revision);

  std::vector<EditorProviderInfo> ProvidersFor(std::string_view filename) const;
  std::shared_ptr<EditorProviderHandle> CreateProvider(std::string_view id, std::string_view filename,
                                                       std::uint64_t expected_revision);

  // Keep these handles alive until editor detach or settings view/callback teardown completes.
  std::vector<std::pair<std::string, std::shared_ptr<EditorHandle>>> CreateEditorExtensions();
  std::shared_ptr<SettingsPageHandle> CreateSettingsPage(std::string_view id);
#endif
  // The host sets package_work to Changing/Installing and detaches extension views before package changes.
  huxerui::Task<void> SetEnabled(std::string id, bool enabled);
  huxerui::Task<void> Uninstall(std::string id, std::string digest);
  huxerui::Task<std::optional<std::string>> Open(FileSource source);

private:
  void ReleaseIconThemes();
  bool CanCreateExtensions() const;
  huxerui::Task<void> WaitForExtensions(std::string plugin_id);
  std::vector<huxerui::pluginkit::PluginInfo> catalog_;
  std::vector<FilePluginRule> rules_;
  std::vector<ThemePreset> themes_;
  std::map<std::string, std::shared_ptr<const freeide::plugins::I18n::Catalog>, std::less<>> translations_;
  std::vector<SidePanelInfo> side_panels_;
  std::map<std::string, huxerui::pluginkit::ExtensionInfo, std::less<>> side_panel_factories_;
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
  std::vector<huxerui::pluginkit::ExtensionInfo> editor_factories_;
  struct CommandEntry {
    PluginCommandInfo info;
    huxerui::pluginkit::ExtensionInfo factory;
  };
  std::map<std::string, CommandEntry, std::less<>> commands_;
  SuggestedShortcuts suggested_keys_;
  struct ProviderEntry {
    EditorProviderInfo info;
    huxerui::pluginkit::ExtensionInfo factory;
  };
  std::map<std::string, ProviderEntry, std::less<>> providers_;
  std::vector<PluginSettingsPageInfo> settings_pages_;
  std::map<std::string, huxerui::pluginkit::ExtensionInfo, std::less<>> settings_page_factories_;
#endif
  std::map<std::string, std::vector<std::weak_ptr<void>>, std::less<>> extension_handles_;
  std::optional<huxerui::pluginkit::ExtensionHandle<freeide::plugins::IconTheme>> icon_theme_;
};

void RegisterFilePluginContracts(huxerui::pluginkit::PluginManager& manager);
void ValidateFilePlugin(const huxerui::pluginkit::PackageInfo& package);
huxerui::Task<huxerui::pluginkit::PackageInspection> InspectFilePlugin(
    std::shared_ptr<huxerui::pluginkit::PluginManager> manager, huxerui::File source);
huxerui::Task<huxerui::pluginkit::UpgradeStatus> CommitFilePlugin(
    std::shared_ptr<huxerui::pluginkit::PluginManager> manager, huxerui::File source,
    huxerui::pluginkit::PackageApproval approval,
    std::optional<std::string> installed_digest);

} // namespace folio
#endif
