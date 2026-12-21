#pragma once

#include <array>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <huxerui/file.h>
#include <huxerui/state.h>

#include "appearance.h"
#include "navigation_dialog.h"
#include "shortcuts.h"
#include "syntax_highlight.h"
#include "../plugin-sdk/freeide_terminal_preferences.h"

namespace huxerui {
class DialogContext;
}

namespace folio {

inline constexpr int ui_font_percent_min = 85;
inline constexpr int ui_font_percent_max = 150;
inline constexpr int ui_font_percent_step = 5;
inline constexpr std::array editor_text_sizes{14, 16, 19};

/// Document presentation in logical pixels, shared by all editor tabs.
struct EditorSettings {
  int text_size = IsMobilePlatform() ? 16 : 14;
  std::string code_font;
  bool use_system_code_font = false;
  std::vector<std::string> syntax_rules;

  bool operator==(const EditorSettings&) const = default;
};

/// Resolves the configured code font using the application's packaged resources.
huxerui::FontFamily CodeFontFamily(const EditorSettings& settings);

/// Explicit overrides keyed by the host's stable qualified status item ID.
struct StatusBarSettings {
  int left_limit = 4;
  int right_limit = 4;
  std::map<std::string, std::string> positions;

  bool operator==(const StatusBarSettings&) const = default;
};

using TerminalPreferences = freeide::plugins::TerminalPreferences;

/// Application preferences shared across windows, independent of documents and editor history.
struct FolioSettings {
  std::string theme{"parchment"};
  std::string locale{"zh"};
  int ui_font_percent = 100;
  EditorSettings editor;
  ShortcutOverrides shortcuts;
  StatusBarSettings status_bar;
  TerminalPreferences terminal;

  bool operator==(const FolioSettings&) const = default;
};

struct InstalledSyntax {
  std::string name;
  std::vector<std::string> suffixes;
  std::string json;
  SyntaxHighlighter highlight;
};

/// Owns the live settings and persists each update in the application's data directory.
class SettingsStore {
public:
  explicit SettingsStore(std::optional<huxerui::File> directory);

#ifdef FREEIDE_HAS_PLUGINKIT
  std::weak_ptr<class FilePlugins> plugins;
#endif
  const ThemePreset& CurrentTheme(huxerui::ThemeBrightness brightness) const;
  const FolioSettings& Get() const { return value_.Get(); }
  const std::shared_ptr<const ResolvedShortcuts>& Bindings() const { return bindings_.Get(); }
  bool SaveFailed() const { return save_failed_.Get(); }
  huxerui::State<std::uint64_t> lsp_revision{0};
  std::optional<huxerui::File> LspConfigurationFile() const {
    return directory_ ? std::optional(directory_->Child("lsp.json")) : std::nullopt;
  }
  const std::vector<std::shared_ptr<const InstalledSyntax>>& Syntaxes() const { return syntaxes_.Get(); }
  std::shared_ptr<const InstalledSyntax> SyntaxFor(std::string_view filename, std::string_view language = {}) const;
  std::string InstallSyntax(std::string_view json);
  void RemoveSyntax(std::string_view name);

  /// Applies settings across windows and saves them. Web storage completes asynchronously in the application scope.
  void Set(FolioSettings value);

private:
  std::optional<huxerui::File> directory_;
  huxerui::State<FolioSettings> value_;
  huxerui::State<std::vector<std::shared_ptr<const InstalledSyntax>>> syntaxes_{
      std::vector<std::shared_ptr<const InstalledSyntax>>{}};
  huxerui::State<std::shared_ptr<const ResolvedShortcuts>> bindings_;
  huxerui::State<bool> save_failed_{false};
#if defined(__EMSCRIPTEN__)
  huxerui::State<bool> writing_{false};
#endif
};

huxerui::View SettingsDialog(huxerui::DialogContext context, std::vector<NavigationPage> extra_pages = {},
                             std::string initial_page = "appearance-options");

} // namespace folio
