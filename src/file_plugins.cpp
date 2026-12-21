#include "file_plugins.h"
#ifdef FREEIDE_HAS_BUILTIN_LSP
#include "../plugins/lsp/builtin.h"
#endif

#ifdef FREEIDE_HAS_PLUGINKIT
#include <algorithm>
#include <chrono>
#include <charconv>
#include <set>
#include <stdexcept>

#include <freeide_file_handler.h>
#include <huxerui/text.h>
#include <nlohmann/json.hpp>

namespace folio {
namespace {
namespace hpk = huxerui::pluginkit;
using freeide::plugins::FileHandlers;
using freeide::plugins::IconThemes;
using freeide::plugins::SidePanelSide;
constexpr auto extension_release_timeout = std::chrono::seconds(2);
constexpr std::size_t max_preview_size = 8 * 1024 * 1024;

std::string LowerAscii(std::string_view value) {
  std::string result(value);
  for (auto& c : result) {
    if ('A' <= c && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return result;
}

std::vector<std::string> ReadSuffixes(const nlohmann::json& metadata) {
  auto suffixes = metadata.at("suffixes").get<std::vector<std::string>>();
  if (suffixes.empty() || suffixes.size() > 64) {
    throw std::invalid_argument("Declare between 1 and 64 file suffixes.");
  }
  for (auto& suffix : suffixes) {
    suffix = LowerAscii(suffix);
    if (suffix.size() < 2 || suffix.size() > 64 || suffix.front() != '.' ||
        suffix.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._-", 1) != std::string::npos) {
      throw std::invalid_argument("Invalid file suffix in plugin metadata: " + suffix);
    }
  }
  return suffixes;
}

FilePluginRule ReadRule(const hpk::ExtensionInfo& extension) {
  const auto metadata = nlohmann::json::parse(extension.metadata_json.value_or("{}"));
  FilePluginRule rule{extension, ReadSuffixes(metadata), metadata.value("icon", "")};
  if (rule.icon != "" && rule.icon != "text" && rule.icon != "code" && rule.icon != "image" &&
      rule.icon != "archive" && rule.icon != "data") {
    throw std::invalid_argument("Unknown file icon category: " + rule.icon);
  }
  return rule;
}

bool IsMetadataText(std::string_view text, std::size_t max_size) {
  return text.size() <= max_size && text.find_first_not_of(' ') != std::string_view::npos &&
      std::ranges::none_of(text, [](unsigned char c) { return c < 0x20 || c == 0x7f; });
}

ThemePreset ReadTheme(const hpk::ExtensionInfo& extension) {
  const auto metadata = nlohmann::json::parse(extension.metadata_json.value_or("{}"));
  const auto id = metadata.at("id").get<std::string>();
  const auto title = metadata.at("title").get<std::string>();
  const auto mode = metadata.at("brightness").get<std::string>();
  if (!freeide::plugins::detail::IsIdentity(id) || !IsMetadataText(title, 128) ||
      (mode != "light" && mode != "dark")) {
    throw std::invalid_argument("Invalid theme id, title or brightness.");
  }
  const auto& colors = metadata.at("colors");
  const auto color = [&](const char* key) {
    const auto& hex = colors.at(key).get_ref<const std::string&>();
    std::uint32_t value = 0;
    if (hex.size() != 7 || hex[0] != '#' ||
        std::from_chars(hex.data() + 1, hex.data() + 7, value, 16).ptr != hex.data() + 7) {
      throw std::invalid_argument(std::string("Expected #RRGGBB for theme color ") + key);
    }
    return value;
  };
  return Preset(extension.PluginId() + ':' + id, title,
      mode == "dark" ? huxerui::ThemeBrightness::Dark : huxerui::ThemeBrightness::Light,
      {color("canvas"), color("paper"), color("sidebar"), color("chrome"), color("control"), color("code"),
       color("ink"), color("muted"), color("border"), color("accent"), color("selection"), color("highlight")});
}

freeide::plugins::I18n::Catalog ReadTranslations(const hpk::ExtensionInfo& extension) {
  const auto metadata = nlohmann::json::parse(extension.metadata_json.value_or("{}"));
  const auto& locales = metadata.at("locales");
  if (!locales.is_object() || locales.empty()) throw std::invalid_argument("Missing translation locales.");
  freeide::plugins::I18n::Catalog result;
  for (const auto& [tag, entries] : locales.items()) {
    const auto locale = huxerui::Locale::FromLanguageTag(tag);
    const auto [language, inserted] = result.try_emplace(std::string(locale.LanguageTag()));
    if (!inserted || !entries.is_object() || entries.empty()) {
      throw std::invalid_argument("Empty or duplicate translation locale: " + tag);
    }
    for (const auto& [key, value] : entries.items()) {
      const auto& text = value.get_ref<const std::string&>();
      if (!freeide::plugins::detail::IsIdentity(key) || text.empty() || text.size() > 4096 ||
          text.find('\0') != text.npos) throw std::invalid_argument("Invalid translation: " + key);
      language->second.emplace(key, text);
    }
  }
  return result;
}

SidePanelInfo ReadSidePanel(const hpk::ExtensionInfo& extension) {
  const auto metadata = nlohmann::json::parse(extension.metadata_json.value_or("{}"));
  const auto id = metadata.value("id", std::string{});
  const auto title = metadata.value("title", std::string{});
  const auto side = metadata.value("side", std::string{});
  const auto icon = metadata.value("icon", std::string{});
  if (!freeide::plugins::detail::IsIdentity(id)) {
    throw std::invalid_argument("A side panel needs a valid id containing lowercase ASCII letters, digits, '.', '_' or '-'.");
  }
  if (!IsMetadataText(title, 128)) {
    throw std::invalid_argument("A side panel needs a single-line title of at most 128 UTF-8 bytes.");
  }
  if (side != "left" && side != "right" && side != "bottom") {
    throw std::invalid_argument("A side panel must declare side 'left', 'right', or 'bottom'.");
  }
  if (!icon.empty() && !freeide::plugins::detail::IsIdentity(icon)) {
    throw std::invalid_argument("A side panel icon must be a valid icon name.");
  }
  auto position = SidePanelSide::Bottom;
  if (side == "left") position = SidePanelSide::Left;
  if (side == "right") position = SidePanelSide::Right;
  SidePanelInfo panel{extension.PluginId() + ':' + id, title, position, icon, std::nullopt};
  if (const auto command = metadata.find("fileCommand"); command != metadata.end()) {
    if (!command->is_object()) throw std::invalid_argument("A panel fileCommand must be an object.");
    PanelFileCommand value{command->value("title", std::string{}), command->value("titleZh", std::string{})};
    if (!IsMetadataText(value.title, 128) ||
        (command->contains("titleZh") && !IsMetadataText(value.title_zh, 128))) {
      throw std::invalid_argument("A panel fileCommand requires single-line titles of 1 to 128 UTF-8 bytes.");
    }
    panel.file_command = std::move(value);
  }
  return panel;
}

#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
using freeide::plugins::CommandOrigin;
using freeide::plugins::CommandOutcome;

PluginCommandInfo ReadCommand(const hpk::ExtensionInfo& extension) {
  const auto metadata = nlohmann::json::parse(extension.metadata_json.value_or("{}"));
  const auto id = metadata.value("id", std::string{});
  const auto title = metadata.value("title", std::string{});
  const auto title_zh = metadata.value("titleZh", std::string{});
  const auto target = metadata.value("target", std::string{});
  if (!freeide::plugins::detail::IsIdentity(id) || !IsMetadataText(title, 128) ||
      (metadata.contains("titleZh") && !IsMetadataText(title_zh, 128))) {
    throw std::invalid_argument("A command needs a valid id and single-line titles of 1 to 128 bytes.");
  }
  if (target != "window" && target != "file") {
    throw std::invalid_argument("Command target must be window or file.");
  }
  PluginCommandInfo info{extension.PluginId() + ':' + id, title, title_zh, target == "file", {}};
  const auto& slots = metadata.at("placements");
  if (!slots.is_array() || slots.empty() || slots.size() > 6) {
    throw std::invalid_argument("Declare one to six command placements.");
  }
  for (const auto& slot : slots) {
    CommandOrigin origin;
    if (slot == "palette") origin = CommandOrigin::Palette;
    else if (slot == "menu.file") origin = CommandOrigin::FileMenu;
    else if (slot == "top.menu") {
      origin = CommandOrigin::TopMenu;
      info.menu = metadata.value("menu", std::string{});
      info.menu_zh = metadata.value("menuZh", std::string{});
      if (!IsMetadataText(info.menu, 64) || (metadata.contains("menuZh") && !IsMetadataText(info.menu_zh, 64))) {
        throw std::invalid_argument("A top menu needs a single-line menu name of 1 to 64 bytes.");
      }
    } else if (slot == "top.button") {
      origin = CommandOrigin::TopButton;
      info.icon = metadata.value("icon", std::string{});
      if (info.icon != "run" && info.icon != "preview" && info.icon != "code" &&
          info.icon != "compare" && info.icon != "settings") {
        throw std::invalid_argument("Unsupported title bar icon: " + id);
      }
    } else if (info.requires_file && slot == "tree.context") origin = CommandOrigin::Tree;
    else if (info.requires_file && slot == "tab.context") origin = CommandOrigin::Tab;
    else throw std::invalid_argument("Unsupported command placement for this target.");
    if (std::ranges::find(info.placements, origin) != info.placements.end()) {
      throw std::invalid_argument("Duplicate command placement: " + id);
    }
    info.placements.push_back(origin);
  }
  if (const auto shortcut = metadata.find("shortcut"); shortcut != metadata.end()) {
    if (std::ranges::find(info.placements, CommandOrigin::Palette) == info.placements.end()) {
      throw std::invalid_argument("A command shortcut requires a palette placement.");
    }
    if (!shortcut->is_string() || shortcut->get_ref<const std::string&>().size() > 48) {
      throw std::invalid_argument("A command shortcut must be a single key combination.");
    }
    const auto keys = ParseShortcutKeys(shortcut->get_ref<const std::string&>());
    if (!keys || keys->size() != 1 || !ShortcutRecordingError(keys->front()).empty()) {
      throw std::invalid_argument("Invalid command shortcut: " + id);
    }
    const auto key = keys->front().key;
    if (key == huxerui::Key::Z || key == huxerui::Key::Y || key == huxerui::Key::R) {
      throw std::invalid_argument("Undo and redo keys are reserved for the editor.");
    }
    info.shortcut = keys->front();
  }
  return info;
}

bool MatchesCommand(const PluginCommandInfo& info, CommandOrigin origin, bool file) {
  return info.requires_file == file && std::ranges::find(info.placements, origin) != info.placements.end();
}

EditorProviderInfo ReadProvider(const hpk::ExtensionInfo& extension) {
  const auto metadata = nlohmann::json::parse(extension.metadata_json.value_or("{}"));
  const auto id = metadata.value("id", std::string{});
  const auto title = metadata.value("title", std::string{});
  if (!freeide::plugins::detail::IsIdentity(id) || !IsMetadataText(title, 128)) {
    throw std::invalid_argument("An editor provider needs a valid id and a single-line title of 1 to 128 UTF-8 bytes.");
  }
  const auto mode = metadata.value("mode", "");
  if (metadata.value("input", "") != "text" || (mode != "read-only" && mode != "edit") ||
      metadata.at("placements") != nlohmann::json::array({"beside"})) {
    throw std::invalid_argument("Expected a read-only or edit provider beside the text editor.");
  }
  auto suffixes = ReadSuffixes(metadata);
  std::ranges::sort(suffixes);
  if (std::ranges::adjacent_find(suffixes) != suffixes.end() || std::ranges::any_of(suffixes, [](const auto& suffix) {
        return suffix.ends_with('.') || suffix.find("..") != suffix.npos;
      })) throw std::invalid_argument("Editor provider suffixes must be distinct and contain no empty components.");
  return {extension.PluginId() + ':' + id, title, std::move(suffixes), mode == "edit"};
}

PluginSettingsPageInfo ReadSettingsPage(const hpk::ExtensionInfo& extension) {
  const auto metadata = nlohmann::json::parse(extension.metadata_json.value_or("{}"));
  const auto id = metadata.value("id", std::string{});
  const auto title = metadata.value("title", std::string{});
  auto keywords = metadata.value("keywords", std::vector<std::string>{});
  if (!freeide::plugins::detail::IsIdentity(id)) {
    throw std::invalid_argument("A settings page needs a valid id containing lowercase ASCII letters, digits, '.', '_' or '-'.");
  }
  if (!IsMetadataText(title, 128)) {
    throw std::invalid_argument("A settings page needs a single-line title of at most 128 UTF-8 bytes.");
  }
  if (keywords.size() > 32 || std::ranges::any_of(keywords, [](const auto& keyword) {
        return !IsMetadataText(keyword, 128);
      })) {
    throw std::invalid_argument("A settings page may declare at most 32 single-line search keywords of 1 to 128 UTF-8 bytes.");
  }
  return {extension.PluginId() + ':' + id, title, std::move(keywords)};
}
#endif

std::size_t MatchLength(const auto& rule, std::string_view name) {
  std::size_t length = 0;
  for (const auto& suffix : rule.suffixes) {
    if (name.ends_with(suffix)) length = std::max(length, suffix.size());
  }
  return length;
}
} // namespace

FilePlugins::FilePlugins(const huxerui::File& profile, huxerui::TaskScope tasks)
    : manager(profile, std::nullopt, std::move(tasks)) {
  RegisterFilePluginContracts(manager);
}

void RegisterFilePluginContracts(hpk::PluginManager& manager) {
  // PluginKit calls this policy on private snapshots, including pending upgrades at startup.
  // Metadata validation is stateless and safe for overlapping background invocations.
  manager.SetPackageVerifier([](const hpk::PackageVerificationSource& source) -> hpk::PackageVerification {
    try {
      ValidateFilePlugin(source.package);
      return {.accepted = true, .message = {}};
    } catch (const std::exception& error) {
      return {.accepted = false, .message = error.what()};
    }
  });
  manager.RegisterExtensionPoint(FileHandlers);
  manager.RegisterExtensionPoint(IconThemes);
  manager.RegisterExtensionPoint(freeide::plugins::ColorThemes);
  manager.RegisterExtensionPoint(freeide::plugins::TranslationBundles);
  manager.RegisterExtensionPoint(freeide::plugins::SidePanels);
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
  manager.RegisterExtensionPoint(freeide::plugins::EditorExtensions);
  manager.RegisterExtensionPoint(freeide::plugins::Commands);
  manager.RegisterExtensionPoint(freeide::plugins::EditorProviders);
  manager.RegisterExtensionPoint(freeide::plugins::SettingsPages);
#endif
}

void ValidateFilePlugin(const hpk::PackageInfo& package) {
  if (std::ranges::find(package.execution_modes, hpk::ExecutionMode::InProcess) == package.execution_modes.end() ||
      package.extensions.empty()) {
    throw std::invalid_argument("Choose a native OmniFile plugin package.");
  }
  std::set<std::string> panel_ids, theme_ids;
  bool has_translations = false;
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
  std::set<std::string> settings_ids;
  std::set<std::string> provider_ids;
  std::set<std::string> command_ids;
#endif
  for (const auto& extension : package.extensions) {
    if (extension.Point() == FileHandlers.id) {
      (void)ReadRule(extension);
    } else if (extension.Point() == freeide::plugins::ColorThemes.id) {
      const auto theme = ReadTheme(extension);
      if (!theme_ids.insert(theme.id).second) throw std::invalid_argument("Duplicate theme: " + theme.id);
    } else if (extension.Point() == freeide::plugins::TranslationBundles.id) {
      if (has_translations) throw std::invalid_argument("Only one translation bundle per plugin is allowed.");
      (void)ReadTranslations(extension);
      has_translations = true;
    } else if (extension.Point() == freeide::plugins::SidePanels.id) {
      const auto panel = ReadSidePanel(extension);
      if (!panel_ids.insert(panel.id).second) {
        throw std::invalid_argument("Duplicate side panel id: " + panel.id);
      }
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
    } else if (extension.Point() == freeide::plugins::EditorExtensions.id) {
      // Editor extensions need no metadata; each factory creates one instance per editor mount.
    } else if (extension.Point() == freeide::plugins::Commands.id) {
      const auto info = ReadCommand(extension);
      if (!command_ids.insert(info.id).second) {
        throw std::invalid_argument("Duplicate command id: " + info.id);
      }
    } else if (extension.Point() == freeide::plugins::EditorProviders.id) {
      const auto provider = ReadProvider(extension);
      if (!provider_ids.insert(provider.id).second) {
        throw std::invalid_argument("Duplicate editor provider id: " + provider.id);
      }
    } else if (extension.Point() == freeide::plugins::SettingsPages.id) {
      const auto page = ReadSettingsPage(extension);
      if (!settings_ids.insert(page.id).second) {
        throw std::invalid_argument("Duplicate settings page id: " + page.id);
      }
#endif
    } else if (extension.Point() != IconThemes.id) {
      throw std::invalid_argument("Unsupported extension point: " + extension.Point());
    }
  }
}

huxerui::Task<void> FilePlugins::Initialize() {
  try {
    for (const auto& change : co_await manager.ApplyPendingChanges()) {
      if (change.error) startup_error = change.plugin_id + ": " + change.message;
    }
    Refresh();
  } catch (const std::exception& error) {
    startup_error = error.what();
  }
  ready = true;
}

huxerui::Task<hpk::PackageInspection> InspectFilePlugin(std::shared_ptr<hpk::PluginManager> manager,
                                                       huxerui::File source) {
  auto inspection = co_await manager->InspectPackage(std::move(source));
  ValidateFilePlugin(inspection.package);
  co_return inspection;
}

huxerui::Task<hpk::UpgradeStatus> CommitFilePlugin(std::shared_ptr<hpk::PluginManager> manager, huxerui::File source,
                                                hpk::PackageApproval approval,
                                                std::optional<std::string> installed_digest) {
  if (installed_digest) {
    hpk::UpgradeApproval upgrade{.expected_digest = std::move(*installed_digest), .replacement = std::move(approval)};
    co_return co_await manager->UpgradePackage(std::move(source), std::move(upgrade));
  }
  co_await manager->InstallPackage(std::move(source), std::move(approval), {.mode = hpk::ExecutionMode::InProcess});
  co_return hpk::UpgradeStatus::Applied;
}

huxerui::Task<hpk::UpgradeStatus> FilePlugins::Install(huxerui::File source, hpk::PackageApproval approval,
                                                      std::optional<std::string> installed_digest) {
  const auto owner = shared_from_this();
  if (installed_digest) {
    const auto installed = std::ranges::find_if(catalog_, [&](const auto& plugin) {
      return plugin.package.digest == *installed_digest;
    });
    if (installed == catalog_.end()) throw std::runtime_error("The installed plugin changed. Refresh before upgrading it.");
    const auto plugin_id = installed->package.id;
    co_await WaitForExtensions(plugin_id);
    ReleaseIconThemes();
  }
  hpk::UpgradeStatus result;
  try {
    result = co_await CommitFilePlugin(std::shared_ptr<hpk::PluginManager>(owner, &owner->manager),
                                      std::move(source), std::move(approval), std::move(installed_digest));
  } catch (...) {
    Refresh();
    throw;
  }
  Refresh();
  co_return result;
}

const std::vector<hpk::PluginInfo>& FilePlugins::Catalog() const {
  (void)revision.Get();
  return catalog_;
}

std::span<const ThemePreset> FilePlugins::Themes() const {
  (void)revision.Get();
  return themes_;
}

freeide::plugins::I18n FilePlugins::Translations(std::string_view id, const huxerui::Locale& locale) const {
  (void)revision.Get();
  const auto it = translations_.find(id.substr(0, id.find(':')));
  return {locale, it == translations_.end() ? nullptr : it->second};
}

std::string FilePlugins::Label(std::string_view id, std::string_view kind, const huxerui::Locale& locale,
                               std::string_view fallback) const {
  const auto split = id.find(':');
  if (split == id.npos || fallback.empty()) return std::string(fallback);
  const auto text = Translations(id, locale).Translate(std::string(kind) + "." + std::string(id.substr(split + 1)), fallback);
  return IsMetadataText(text, kind == "menu" ? 64 : 128) ? text : std::string(fallback);
}

void FilePlugins::Refresh() {
  catalog_ = manager.ListPlugins();
  themes_.clear();
  translations_.clear();
  for (const auto& extension : manager.ListExtensions(freeide::plugins::ColorThemes)) {
    try {
      themes_.push_back(ReadTheme(extension));
    } catch (const std::exception& error) {
      startup_error = extension.PluginId() + ": " + error.what();
    }
  }
  std::ranges::sort(themes_, {}, &ThemePreset::id);
  for (const auto& extension : manager.ListExtensions(freeide::plugins::TranslationBundles)) {
    try {
      translations_.emplace(extension.PluginId(),
          std::make_shared<const freeide::plugins::I18n::Catalog>(ReadTranslations(extension)));
    } catch (const std::exception& error) {
      startup_error = extension.PluginId() + ": " + error.what();
    }
  }
  std::vector<FilePluginRule> rules;
  for (const auto& extension : manager.ListExtensions(FileHandlers)) {
    try {
      rules.push_back(ReadRule(extension));
    } catch (const std::exception& error) {
      startup_error = extension.PluginId() + ": " + error.what();
    }
  }
  std::ranges::stable_sort(rules, {}, [](const FilePluginRule& rule) { return rule.extension.PluginId(); });
  rules_ = std::move(rules);

  std::vector<SidePanelInfo> panels;
  decltype(side_panel_factories_) panel_factories;
  for (auto extension : manager.ListExtensions(freeide::plugins::SidePanels)) {
    try {
      auto panel = ReadSidePanel(extension);
      if (!panel_factories.try_emplace(panel.id, extension).second) {
        throw std::invalid_argument("Duplicate side panel id: " + panel.id);
      }
      panels.push_back(std::move(panel));
    } catch (const std::exception& error) {
      startup_error = extension.PluginId() + ": " + error.what();
    }
  }
  std::ranges::sort(panels, [](const SidePanelInfo& left, const SidePanelInfo& right) {
    if (left.side != right.side) return left.side < right.side;
    return left.id < right.id;
  });
  side_panels_ = std::move(panels);
  side_panel_factories_ = std::move(panel_factories);

#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
  // ListExtensions returns enabled factories only. Keep catalog refresh lazy for desktop views.
  auto editors = manager.ListExtensions(freeide::plugins::EditorExtensions);
  std::ranges::stable_sort(editors, {}, [](const auto& extension) { return extension.PluginId(); });
  editor_factories_ = std::move(editors);

  decltype(commands_) commands;
  for (const auto& extension : manager.ListExtensions(freeide::plugins::Commands)) {
    try {
      auto info = ReadCommand(extension);
      const auto id = info.id;
      if (!commands.try_emplace(id, CommandEntry{std::move(info), extension}).second) {
        throw std::invalid_argument("Duplicate command id: " + id);
      }
    } catch (const std::exception& error) { startup_error = extension.PluginId() + ": " + error.what(); }
  }
  SuggestedShortcuts suggestions;
  for (const auto& [id, entry] : commands) {
    if (entry.info.shortcut) suggestions.Add(*entry.info.shortcut, id);
  }
  commands_ = std::move(commands);
  suggested_keys_ = std::move(suggestions);

  decltype(providers_) providers;
  for (const auto& extension : manager.ListExtensions(freeide::plugins::EditorProviders)) {
    try {
      auto info = ReadProvider(extension);
      const auto id = info.id;
      if (!providers.try_emplace(id, ProviderEntry{std::move(info), extension}).second) {
        throw std::invalid_argument("Duplicate editor provider id: " + id);
      }
    } catch (const std::exception& error) { startup_error = extension.PluginId() + ": " + error.what(); }
  }
  providers_ = std::move(providers);

  std::vector<PluginSettingsPageInfo> pages;
  decltype(settings_page_factories_) page_factories;
  for (const auto& extension : manager.ListExtensions(freeide::plugins::SettingsPages)) {
    try {
      auto page = ReadSettingsPage(extension);
      if (!page_factories.try_emplace(page.id, extension).second) {
        throw std::invalid_argument("Duplicate settings page id: " + page.id);
      }
      pages.push_back(std::move(page));
    } catch (const std::exception& error) {
      startup_error = extension.PluginId() + ": " + error.what();
    }
  }
  std::ranges::sort(pages, {}, &PluginSettingsPageInfo::id);
  settings_pages_ = std::move(pages);
  settings_page_factories_ = std::move(page_factories);
#endif

  ReleaseIconThemes();
  for (const auto& theme : manager.ListExtensions(IconThemes)) {
    try {
      icon_theme_.emplace(manager.CreateExtension(IconThemes, theme));
      break;
    } catch (const std::exception& error) {
      startup_error = theme.PluginId() + ": " + error.what();
    }
  }
  revision = revision.Get() + 1;
}

std::string_view FilePlugins::Icon(std::string_view name) const {
  (void)revision.Get();
  const auto lower = LowerAscii(name);
  std::string_view icon;
  std::size_t longest = 0;
  for (const auto& rule : rules_) {
    if (rule.icon.empty()) continue;
    const auto length = MatchLength(rule, lower);
    if (length > longest) {
      longest = length;
      icon = rule.icon;
    }
  }
  return icon;
}

std::optional<huxerui::ImageAsset> FilePlugins::ThemedIcon(const freeide::plugins::IconRequest& request) {
  (void)revision.Get();
  if (!icon_theme_) return std::nullopt;
  try {
    return (*icon_theme_)->Resolve(request);
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

const std::vector<SidePanelInfo>& FilePlugins::SidePanels() const {
  (void)revision.Get();
  return side_panels_;
}

bool FilePlugins::CanCreateExtensions() const {
  const auto work = package_work.Get();
  return ready.Get() && (work == PackageWork::Idle || work == PackageWork::Inspecting);
}

std::shared_ptr<SidePanelHandle> FilePlugins::CreateSidePanel(std::string_view id) {
  if (!CanCreateExtensions()) return {};
  const auto found = side_panel_factories_.find(id);
  if (found == side_panel_factories_.end()) return {};

  const auto& extension = found->second;
  auto& handles = extension_handles_[extension.PluginId()];
  std::erase_if(handles, [](const auto& handle) { return handle.expired(); });
  auto handle = std::make_shared<SidePanelHandle>(manager.CreateExtension(freeide::plugins::SidePanels, extension));
  handles.emplace_back(handle);
  return handle;
}

#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
std::vector<PluginCommandInfo> FilePlugins::CommandsFor(CommandOrigin origin, bool file) const {
  (void)revision.Get();
  std::vector<PluginCommandInfo> result;
  if (!CanCreateExtensions()) return result;
  for (const auto& [id, entry] : commands_) {
    if (MatchesCommand(entry.info, origin, file)) result.push_back(entry.info);
  }
  return result;
}

void SuggestedShortcuts::Add(KeyCombination keys, const std::string& id) {
  const auto existing = std::ranges::find(bindings_, keys, &Binding::keys);
  if (existing == bindings_.end()) bindings_.push_back({keys, id});
  else if (existing->id != id) existing->id.clear(); // Preserve ambiguity for subsequent claims.
}

std::string SuggestedShortcuts::Owner(KeyCombination keys, const ResolvedShortcuts& host) const {
  const auto found = std::ranges::find(bindings_, keys, &Binding::keys);
  if (found == bindings_.end() || found->id.empty()) return {};
  if (std::ranges::find(host.window, keys, &WindowKeyBinding::keys) != host.window.end()) return {};
  return found->id;
}

std::string FilePlugins::ShortcutOwner(KeyCombination keys, const ResolvedShortcuts& host) const {
  (void)revision.Get();
  return CanCreateExtensions() ? suggested_keys_.Owner(keys, host) : std::string{};
}

std::optional<KeyCombination> FilePlugins::ShortcutFor(std::string_view id, const ResolvedShortcuts& host) const {
  (void)revision.Get();
  const auto entry = commands_.find(id);
  if (entry == commands_.end()) return {};
  const auto& shortcut = entry->second.info.shortcut;
  if (!shortcut || ShortcutOwner(*shortcut, host) != id) return {};
  return shortcut;
}

freeide::plugins::CommandResult FilePlugins::ExecuteCommand(const freeide::plugins::CommandRequest& request,
                                                            std::uint64_t expected_revision) {
  const freeide::plugins::CommandResult unavailable{CommandOutcome::Unavailable, {}};
  if (!CanCreateExtensions() || expected_revision != revision.Get() || request.window_id.empty()) return unavailable;
  const auto it = commands_.find(request.id);
  const bool file = !request.relative_path.empty();
  if (it == commands_.end() || !MatchesCommand(it->second.info, request.origin, file) ||
      (file ? request.project.id.empty() : request.project != freeide::plugins::ProjectContext{})) return unavailable;

  // Copy before crossing into native code: callbacks can synchronously refresh
  // the catalog. Track the handle for the full lifetime of the invocation.
  const auto extension = it->second.factory;
  try {
    using Handle = hpk::ExtensionHandle<freeide::plugins::CommandProvider>;
    auto handle = std::make_shared<Handle>(manager.CreateExtension(freeide::plugins::Commands, extension));
    auto& handles = extension_handles_[extension.PluginId()];
    std::erase_if(handles, [](const auto& weak) { return weak.expired(); });
    handles.emplace_back(handle);
    if (!CanCreateExtensions() || expected_revision != revision.Get()) return unavailable;
    auto result = (*handle)->Execute(request);
    if (!result.message.empty() && !IsMetadataText(result.message, 512)) result.message.clear();
    return result;
  } catch (...) {
    return {CommandOutcome::Failed, {}};
  }
}

std::vector<EditorProviderInfo> FilePlugins::ProvidersFor(std::string_view filename) const {
  (void)revision.Get();
  if (!CanCreateExtensions()) return {};
  const auto lower = LowerAscii(filename);
  std::vector<EditorProviderInfo> matches;
  for (const auto& [id, entry] : providers_) {
    if (MatchLength(entry.info, lower)) matches.push_back(entry.info);
  }
  // providers_ is ordered by stable qualified ID, including when suffix lengths tie.
  std::stable_sort(matches.begin(), matches.end(), [&](const auto& a, const auto& b) {
    return MatchLength(a, lower) > MatchLength(b, lower);
  });
  return matches;
}

std::shared_ptr<EditorProviderHandle> FilePlugins::CreateProvider(std::string_view id, std::string_view filename,
                                                                std::uint64_t expected_revision) {
  if (!CanCreateExtensions() || revision.Get() != expected_revision) return {};
  const auto found = providers_.find(id);
  if (found == providers_.end() || !MatchLength(found->second.info, LowerAscii(filename))) return {};
  const auto& extension = found->second.factory;
  auto& handles = extension_handles_[extension.PluginId()];
  std::erase_if(handles, [](const auto& handle) { return handle.expired(); });
  auto handle = std::make_shared<EditorProviderHandle>(manager.CreateExtension(freeide::plugins::EditorProviders, extension));
  handles.emplace_back(handle);
  return handle;
}

const std::vector<PluginSettingsPageInfo>& FilePlugins::SettingsPages() const {
  (void)revision.Get();
  return settings_pages_;
}

std::vector<std::pair<std::string, std::shared_ptr<EditorHandle>>> FilePlugins::CreateEditorExtensions() {
  std::vector<std::pair<std::string, std::shared_ptr<EditorHandle>>> result;
  if (!CanCreateExtensions()) return result;
  for (const auto& extension : editor_factories_) {
#ifdef FREEIDE_HAS_BUILTIN_LSP
    if (extension.PluginId() == language::builtin_id) continue;
#endif
    try {
      auto& handles = extension_handles_[extension.PluginId()];
      std::erase_if(handles, [](const auto& handle) { return handle.expired(); });
      auto handle = std::make_shared<EditorHandle>(manager.CreateExtension(freeide::plugins::EditorExtensions, extension));
      handles.emplace_back(handle);
      result.emplace_back(extension.PluginId(), std::move(handle));
    } catch (const std::exception& error) {
      startup_error = extension.PluginId() + ": " + error.what();
    }
  }
  return result;
}

std::shared_ptr<SettingsPageHandle> FilePlugins::CreateSettingsPage(std::string_view id) {
  if (!CanCreateExtensions()) return {};
  const auto found = settings_page_factories_.find(id);
  if (found == settings_page_factories_.end()) return {};
  const auto& extension = found->second;
  auto& handles = extension_handles_[extension.PluginId()];
  std::erase_if(handles, [](const auto& handle) { return handle.expired(); });
  auto handle = std::make_shared<SettingsPageHandle>(manager.CreateExtension(freeide::plugins::SettingsPages, extension));
  handles.emplace_back(handle);
  return handle;
}
#endif

huxerui::Task<void> FilePlugins::WaitForExtensions(std::string plugin_id) {
  const auto deadline = std::chrono::steady_clock::now() + extension_release_timeout;
  for (;;) {
    const auto found = extension_handles_.find(plugin_id);
    if (found == extension_handles_.end()) co_return;
    auto& handles = found->second;
    std::erase_if(handles, [](const auto& handle) { return handle.expired(); });
    if (handles.empty()) {
      extension_handles_.erase(found);
      co_return;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      throw std::runtime_error(plugin_id + ": timed out waiting for its extension views and editor handles to detach.");
    }
    // Let the UI reconcile and release its views before PluginKit stops the package.
    co_await huxerui::Delay(std::chrono::milliseconds(16));
  }
}

void FilePlugins::ReleaseIconThemes() {
  icon_theme_.reset();
}

huxerui::Task<void> FilePlugins::SetEnabled(std::string id, bool enabled) {
  if (!enabled) co_await WaitForExtensions(id);
  ReleaseIconThemes();
  try {
    co_await manager.SetEnabled(id, enabled);
  } catch (...) {
    Refresh();
    throw;
  }
  Refresh();
}

huxerui::Task<void> FilePlugins::Uninstall(std::string id, std::string digest) {
  co_await WaitForExtensions(id);
  ReleaseIconThemes();
  try {
    co_await manager.UninstallPackage(id, digest);
  } catch (...) {
    Refresh();
    throw;
  }
  Refresh();
}

huxerui::Task<std::optional<std::string>> FilePlugins::Open(FileSource source) {
  if (!ready.Get()) co_return std::nullopt;
  const auto name = source.Name();
  const auto lower = LowerAscii(name);
  if (std::ranges::none_of(rules_, [&](const auto& rule) { return MatchLength(rule, lower) != 0; })) {
    co_return std::nullopt;
  }
  const auto local = source.AsFile();
  auto input = source.Reference() ? co_await source.Reference()->OpenReadAsync() : co_await local->OpenReadAsync();
  if (!input.Succeeded()) throw std::runtime_error(input.Error().message);
  std::string bytes;
  for (;;) {
    auto chunk = co_await input.Value().ReadAsync(64 * 1024);
    if (!chunk.Succeeded()) throw std::runtime_error(chunk.Error().message);
    if (chunk.Value().empty()) break;
    if (chunk.Value().size() > max_preview_size - bytes.size()) co_return std::nullopt;
    bytes.append(reinterpret_cast<const char*>(chunk.Value().data()), chunk.Value().size());
  }
  // Wait without taking PluginKit's catalog lock while the installer holds it on a worker.
  while (package_work.Get() == PackageWork::Installing || package_work.Get() == PackageWork::Changing) {
    co_await huxerui::Delay(std::chrono::milliseconds(20));
  }
  // Read the live catalog after I/O so an intervening disable or uninstall takes effect.
  std::vector<std::pair<std::size_t, hpk::ExtensionInfo>> candidates;
  for (const auto& rule : rules_) {
    if (const auto length = MatchLength(rule, lower)) candidates.emplace_back(length, rule.extension);
  }
  std::ranges::stable_sort(candidates, std::greater{}, &decltype(candidates)::value_type::first);
  for (const auto& [length, candidate] : candidates) {
    try {
      auto handler = manager.CreateExtension(FileHandlers, candidate);
      auto text = handler->OpenText(name, bytes);
      if (!text) continue;
      if (text->size() > max_preview_size || text->find('\0') != std::string::npos) {
        throw std::runtime_error("Invalid plugin preview content.");
      }
      (void)huxerui::AttributedText(*text);
      co_return text;
    } catch (const std::exception& error) {
      throw std::runtime_error(candidate.PluginId() + ": " + error.what());
    }
  }
  co_return std::nullopt;
}
} // namespace folio
#endif
