#include "settings.h"
#include "file_plugins.h"
#include "../plugin-sdk/freeide_settings_ui.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <ranges>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include <huxerui/huxerui.h>

#include "shortcut_settings.h"
#include "workbench_metrics.h"
#include "navigation_dialog.h"
#include "app_resources.h"

using namespace huxerui;

namespace l10n = app::strings;
namespace pref = freeide::plugins::settings;

namespace folio {
namespace {

constexpr auto settings_file = "settings.cfg";
constexpr auto staged_settings_file = "settings.cfg.tmp";
constexpr std::string_view shortcut_prefix = "shortcut.";

struct InterfaceLanguage {
  const char* tag;
  const char* name;
};

constexpr std::array interface_languages{
    InterfaceLanguage{"zh", "中文"},
    InterfaceLanguage{"en", "English"},
};

std::size_t LanguageIndex(std::string_view tag) {
  const auto it = std::ranges::find(interface_languages, tag, &InterfaceLanguage::tag);
  return it == interface_languages.end() ? 0 : static_cast<std::size_t>(it - interface_languages.begin());
}

constexpr std::size_t max_syntax_size = 256 * 1024;
constexpr std::size_t max_syntax_count = 24;

bool IsRuleName(std::string_view text) {
  return !text.empty() && text.size() <= 64 && std::ranges::all_of(text, [](char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
  });
}

std::string LowerAscii(std::string_view text) {
  std::string lower(text);
  for (char& ch : lower) {
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
  }
  return lower;
}

std::shared_ptr<const InstalledSyntax> ParseSyntax(std::string_view text) {
  if (text.size() > max_syntax_size) throw std::invalid_argument("A grammar may contain up to 256 KiB");
  const auto json = nlohmann::json::parse(text);
  const auto name = json.at("name").get<std::string>();
  if (!IsRuleName(name) || name == "text") throw std::invalid_argument("Use a lowercase syntax name other than text");
  std::vector<std::string> suffixes;
  if (json.contains("fileSuffix")) suffixes.push_back(json.at("fileSuffix").get<std::string>());
  if (json.contains("fileSuffixes")) {
    auto values = json.at("fileSuffixes").get<std::vector<std::string>>();
    suffixes.insert(suffixes.end(), values.begin(), values.end());
  }
  if (suffixes.empty() || suffixes.size() > 32) throw std::invalid_argument("Specify 1 to 32 file suffixes, for example .demo");
  for (auto& suffix : suffixes) {
    suffix = LowerAscii(suffix);
    if (!suffix.starts_with('.') || !IsRuleName(std::string_view(suffix).substr(1))) {
      throw std::invalid_argument("Use a simple suffix such as .demo");
    }
  }
  const auto grammar = json.dump();
  auto highlight = CompileSyntaxHighlighter(grammar, name);
  return std::make_shared<const InstalledSyntax>(InstalledSyntax{name, std::move(suffixes), grammar, std::move(highlight)});
}

bool IsStatusPosition(std::string_view position) {
  return position == "left" || position == "right" || position == "hidden";
}

bool IsStatusItemId(std::string_view id) {
  return !id.empty() && id.size() <= 256 && std::ranges::none_of(id, [](unsigned char ch) {
    return ch < 32 || ch == 127;
  });
}

void NormalizeStatusBar(StatusBarSettings& settings) {
  settings.left_limit = std::clamp(settings.left_limit, 0, 12);
  settings.right_limit = std::clamp(settings.right_limit, 0, 12);
  std::erase_if(settings.positions, [](const auto& entry) {
    return !IsStatusItemId(entry.first) || !IsStatusPosition(entry.second);
  });
}

void ReadStatusBar(std::string_view text, StatusBarSettings& settings) {
  const auto json = nlohmann::json::parse(text, nullptr, false);
  if (!json.is_object()) return;
  const auto read_limit = [&json](const char* key, int& limit) {
    const auto value = json.find(key);
    if (value == json.end() || !value->is_number_integer()) return;
    if (value->is_number_unsigned()) {
      limit = static_cast<int>(std::min(value->get<std::uint64_t>(), std::uint64_t{12}));
    } else {
      limit = static_cast<int>(std::clamp(value->get<std::int64_t>(), std::int64_t{0}, std::int64_t{12}));
    }
  };
  read_limit("left_limit", settings.left_limit);
  read_limit("right_limit", settings.right_limit);
  if (const auto positions = json.find("positions"); positions != json.end() && positions->is_object()) {
    settings.positions.clear();
    for (const auto& [id, value] : positions->items()) {
      if (IsStatusItemId(id) && value.is_string() && IsStatusPosition(value.get_ref<const std::string&>())) {
        settings.positions.emplace(id, value.get<std::string>());
      }
    }
  }
}

bool IsTerminalFont(std::string_view name) {
  return name.size() <= 128 && std::ranges::none_of(name, [](unsigned char ch) { return ch < 32 || ch == 127; });
}

void NormalizeTerminal(TerminalPreferences& settings) {
  settings.font_size = std::clamp(settings.font_size, 10, 32);
  settings.scrollback_lines = std::clamp(settings.scrollback_lines, 0, 100000);
  if (!IsTerminalFont(settings.font_family)) settings.font_family.clear();
}

void ReadTerminal(std::string_view text, TerminalPreferences& settings) {
  const auto json = nlohmann::json::parse(text, nullptr, false);
  if (!json.is_object()) return;
  const auto read_integer = [&json](const char* key, int& target, int minimum, int maximum) {
    const auto value = json.find(key);
    if (value == json.end() || !value->is_number_integer()) return;
    if (value->is_number_unsigned()) {
      target = static_cast<int>(std::clamp(value->get<std::uint64_t>(),
          static_cast<std::uint64_t>(minimum), static_cast<std::uint64_t>(maximum)));
    } else {
      target = static_cast<int>(std::clamp(value->get<std::int64_t>(),
          static_cast<std::int64_t>(minimum), static_cast<std::int64_t>(maximum)));
    }
  };
  read_integer("font_size", settings.font_size, 10, 32);
  read_integer("scrollback_lines", settings.scrollback_lines, 0, 100000);
  if (const auto font = json.find("font_family"); font != json.end() && font->is_string() &&
      IsTerminalFont(font->get_ref<const std::string&>())) settings.font_family = font->get<std::string>();
  if (const auto follow = json.find("follow_theme"); follow != json.end() && follow->is_boolean()) {
    settings.follow_theme = follow->get<bool>();
  }
}

void ReadChoice(std::string_view entry, std::span<const int> choices, int& value) {
  if (entry.empty()) {
    return;
  }
  int parsed = 0;
  const auto end = entry.data() + entry.size();
  const auto result = std::from_chars(entry.data(), end, parsed);
  if (result.ec == std::errc{} && result.ptr == end && std::ranges::find(choices, parsed) != choices.end()) {
    value = parsed;
  }
}

FolioSettings LoadSettings(const std::optional<File>& directory) {
  FolioSettings settings;
  if (!directory) {
    return settings;
  }
  auto content = directory->Child(settings_file).ReadString();
  if (!content.Succeeded() && content.Error().code == IoErrorCode::NotFound) {
    content = directory->Child("appearance.cfg").ReadString();
  }
  if (!content.Succeeded()) {
    return settings;
  }
  const auto themes = ThemePresets();
  auto lines = std::string_view(content.Value());
  while (!lines.empty()) {
    const auto newline = lines.find('\n');
    auto line = lines.substr(0, newline);
    lines = newline == lines.npos ? std::string_view{} : lines.substr(newline + 1);
    if (line.ends_with('\r')) {
      line.remove_suffix(1);
    }
    const auto separator = line.find('=');
    if (separator == line.npos) {
      continue;
    }
    const auto key = line.substr(0, separator);
    const auto value = line.substr(separator + 1);
    if (key == "locale") {
      settings.locale = interface_languages[LanguageIndex(value)].tag;
    } else if (key == "theme") {
      // The plugin catalog loads asynchronously, after preferences are read.
      const auto colon = value.find(':');
      const auto valid_part = [](std::string_view part) {
        return !part.empty() && part.size() <= 128 &&
            part.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._-") == part.npos;
      };
      const bool plugin_theme = colon != value.npos && valid_part(value.substr(0, colon)) && valid_part(value.substr(colon + 1));
      if (!plugin_theme && value != system_theme && std::ranges::find(themes, value, &ThemePreset::id) == themes.end()) continue;
      settings.theme = value;
    } else if (key == "ui_font_percent") {
      int percent = 0;
      const auto end = value.data() + value.size();
      const auto parsed = std::from_chars(value.data(), end, percent);
      if (parsed.ec == std::errc{} && parsed.ptr == end && percent >= ui_font_percent_min &&
          percent <= ui_font_percent_max && (percent - ui_font_percent_min) % ui_font_percent_step == 0) {
        settings.ui_font_percent = percent;
      }
    } else if (key == "terminal") {
      ReadTerminal(value, settings.terminal);
    } else if (key == "status_bar") {
      ReadStatusBar(value, settings.status_bar);
    } else if (key == "text_size") {
      ReadChoice(value, editor_text_sizes, settings.editor.text_size);
    } else if (key == "code_font" && value.size() <= 128) {
      settings.editor.code_font = value;
    } else if (key == "use_system_code_font") {
      settings.editor.use_system_code_font = value == "1";
    } else if (key == "syntax_rule" && value.size() <= max_syntax_size &&
               settings.editor.syntax_rules.size() < max_syntax_count) {
      settings.editor.syntax_rules.emplace_back(value);
    } else if (key.starts_with(shortcut_prefix) && key.size() > shortcut_prefix.size()) {
      if (auto shortcuts = ParseShortcutKeys(value)) {
        settings.shortcuts[std::string(key.substr(shortcut_prefix.size()))] = std::move(*shortcuts);
      }
    }
  }
  ReconcileShortcutOverrides(settings.shortcuts);
  return settings;
}

std::string SerializeSettings(const FolioSettings& settings) {
  auto content = "locale=" + settings.locale + "\ntheme=" + settings.theme + "\ntext_size=" + std::to_string(settings.editor.text_size) + "\n";
  if (settings.ui_font_percent != 100) content += "ui_font_percent=" + std::to_string(settings.ui_font_percent) + "\n";
  if (!settings.editor.code_font.empty()) content += "code_font=" + settings.editor.code_font + "\n";
  if (settings.editor.use_system_code_font) content += "use_system_code_font=1\n";
  if (settings.status_bar != StatusBarSettings{}) {
    const nlohmann::json status_bar{{"left_limit", settings.status_bar.left_limit},
                                  {"right_limit", settings.status_bar.right_limit},
                                  {"positions", settings.status_bar.positions}};
    content += "status_bar=" + status_bar.dump() + "\n";
  }
  if (settings.terminal != TerminalPreferences::Default()) {
    const nlohmann::json terminal{{"font_family", settings.terminal.font_family},
                                  {"font_size", settings.terminal.font_size},
                                  {"scrollback_lines", settings.terminal.scrollback_lines},
                                  {"follow_theme", settings.terminal.follow_theme}};
    content += "terminal=" + terminal.dump() + "\n";
  }
  for (const auto& rule : settings.editor.syntax_rules) content += "syntax_rule=" + rule + "\n";
  for (const auto& [id, keys] : settings.shortcuts) {
    content += shortcut_prefix;
    content += id + "=" + SerializeShortcutKeys(keys) + "\n";
  }
  return content;
}

#if defined(__EMSCRIPTEN__)
Task<void> SaveSettings(File directory, State<FolioSettings> value, State<bool> writing, State<bool> failed) {
  const auto file = directory.Child(settings_file);
  const auto staged = directory.Child(staged_settings_file);
  // Web filesystem persistence requires asynchronous operations. Coalesce edits behind the current write.
  while (true) {
    const auto snapshot = value.Get();
    const bool saved = (co_await directory.CreateDirectoriesAsync()) &&
        (co_await staged.WriteStringAsync(SerializeSettings(snapshot))) && (co_await staged.MoveToAsync(file, true));
    if (!saved) {
      (void)co_await staged.DeleteAsync();
    }
    failed = !saved;
    if (!saved || snapshot == value.Get()) {
      writing = false;
      co_return;
    }
  }
}
#else
bool SaveSettings(const File& directory, const FolioSettings& settings) {
  const auto staged = directory.Child(staged_settings_file);
  // Commit this small application-owned file before the event returns so an immediate quit can reload it.
  if (directory.CreateDirectories() && staged.WriteString(SerializeSettings(settings)) &&
      staged.MoveTo(directory.Child(settings_file), true)) {
    return true;
  }
  (void)staged.Delete();
  return false;
}
#endif

View Choice(View content, const ThemeSpec& theme, StringVariant label, std::string id,
            bool selected, std::function<void()> select) {
  const auto& colors = theme.colors;
  return std::move(content).OnClick(std::move(select)).Key(id).With(
      Background(selected ? colors.primary_container : colors.surface_container),
      Border{selected ? colors.primary : colors.outline, 1.0F}, CornerRadius(theme.shapes.extra_small),
      Focusable{}, PointerCursor(PointerCursorKind::Hand), theme.interactions.indication,
      Semantics{.role = SemanticRole::RadioButton, .label = std::move(label), .identifier = std::move(id),
                .checked = selected ? SemanticCheckedState::Checked : SemanticCheckedState::Unchecked,
                .descendants = SemanticDescendantPolicy::Exclude});
}

View PreviewMark(Color color, float width, float height) {
  return Row{}.With(Frame{.width = width, .height = height}, Background(color), CornerRadius(height / 2.0F));
}

View ChoiceMark(const ThemeSpec& theme, bool selected) {
  const auto color = selected ? theme.colors.primary : theme.colors.on_surface_variant;
  return Row {selected ? PreviewMark(color, 6.0F, 6.0F) : View{}}.With(
      Frame{.width = 14.0F, .height = 14.0F}, MainAlign(MainAxisAlignment::Center),
      CrossAlign(CrossAxisAlignment::Center), Border{color, 1.0F}, CornerRadius(7.0F));
}

View ThemePreview(const ThemePreset& preset) {
  const auto& colors = preset.colors;
  auto toolbar = Row {
    PreviewMark(colors.primary, 4.0F, 4.0F),
    PreviewMark(colors.outline, 12.0F, 3.0F),
    Spacer().With(Grow()),
    PreviewMark(colors.primary, 8.0F, 3.0F),
  }.With(Frame{.height = 13.0F}, Padding(EdgeInsets::Symmetric(5.0F, 0.0F)), Spacing(3.0F),
         CrossAlign(CrossAxisAlignment::Center), Background(colors.surface_container));
  auto sidebar = Column {
    PreviewMark(colors.primary, 10.0F, 2.0F),
    PreviewMark(colors.outline, 17.0F, 3.0F),
    PreviewMark(colors.outline, 13.0F, 3.0F),
  }.With(Frame{.width = 27.0F}, Padding(EdgeInsets{.top = 7.0F, .left = 5.0F}), Spacing(4.0F),
         Background(colors.surface_container_low));
  auto document = Column {
    Text("Aa").Style(TextStyle{Font::System(16.0F).WithWeight(FontWeight::SemiBold), colors.on_surface}),
    PreviewMark(colors.on_surface_variant, 35.0F, 2.0F),
    Row {PreviewMark(colors.primary, 9.0F, 2.0F)}.With(
        Frame{.height = 8.0F}, Padding(EdgeInsets{.left = 3.0F}), CrossAlign(CrossAxisAlignment::Center),
        Background(colors.surface_container_highest), CornerRadius(2.0F)),
  }.With(Padding(EdgeInsets::Symmetric(6.0F, 4.0F)), Spacing(3.0F),
         Background(colors.surface), CornerRadius(3.0F));
  auto canvas = Column {document}.With(
      Grow(), Padding(EdgeInsets{.top = 5.0F, .right = 6.0F, .left = 6.0F}),
      Background(colors.background), CrossAlign(CrossAxisAlignment::Stretch));
  return Column {
    toolbar,
    Row {sidebar, canvas}.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
  }.With(Frame{.height = 63.0F}, CrossAlign(CrossAxisAlignment::Stretch), ClipChildren(),
         Border{colors.outline, 1.0F}, CornerRadius(5.0F));
}

Text SettingsLabel(StringVariant label, const ThemeSpec& theme, FontWeight weight = FontWeight::Medium) {
  return Text(std::move(label), TextRole::Label).Style(TextStyle{
      Font::FromFamily(theme.typography.family, theme.typography.label_large).WithWeight(weight),
      theme.colors.on_surface});
}

View SectionLabel(StringVariant title, const ThemeSpec& theme) {
  return pref::Heading(std::move(title), theme);
}

View ThemeGroup(std::span<const ThemePreset> presets, ThemeBrightness brightness, bool compact, const ThemeSpec& theme,
                std::string_view active, const std::function<void(std::string_view)>& select) {
  Views rows;
  Views cards;
  const std::size_t columns = compact ? 2 : 4;
  std::size_t count = 0;
  for (const auto& preset : presets) {
    if (preset.brightness != brightness) {
      continue;
    }
    const bool selected = active == preset.id;
    auto content = Column {
      ThemePreview(preset),
      Row {
        SettingsLabel(std::string(preset.name), theme).With(Grow()),
        ChoiceMark(theme, selected),
      }.With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(Padding(5.0F), Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));
    cards.Add(Choice(std::move(content), theme, std::string(preset.name), "theme-" + std::string(preset.id),
                     selected, [select, id = preset.id] { select(id); }).With(Grow()));
    if (++count % columns == 0) {
      rows.Add(Row {std::exchange(cards, Views{})}.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)));
    }
  }
  if (count % columns != 0) {
    rows.Add(Row {std::move(cards)}.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)));
  }
  return Column {
    Text(brightness == ThemeBrightness::Dark ? l10n::dark : l10n::light, TextRole::Label)
        .With(Foreground(theme.colors.on_surface_variant)),
    Column {std::move(rows)}.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)),
  }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

View OptionRow(const ThemeSpec& theme, const std::array<int, 3>& values, const std::array<std::string, 3>& labels,
               const char* id, std::string_view group, int active, const std::function<void(int)>& select) {
  Views options;
  for (std::size_t i = 0; i < labels.size(); ++i) {
    const int value = values[i];
    const bool selected = value == active;
    auto content = Row {
      SettingsLabel(labels[i], theme),
    }.With(Frame{.min_height = IsMobilePlatform() ? 44.0F : desktop::TabStrip(theme)},
           MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center));
    auto label = std::string(group) + ", " + labels[i];
    options.Add(Choice(std::move(content), theme, std::move(label), id + std::to_string(i),
                       selected, [select, value] { select(value); }).With(Grow()));
  }
  return Row {std::move(options)}.With(Spacing(7.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View AppearancePage(const ThemeSpec& theme, bool compact, const std::string& active, const ThemePreset& system_preset,
                    const std::shared_ptr<SettingsStore>& store) {
  const auto builtins = ThemePresets();
  std::vector<ThemePreset> presets(builtins.begin(), builtins.end());
#ifdef FREEIDE_HAS_PLUGINKIT
  if (const auto plugins = store->plugins.lock()) {
    const auto& locale = UseEnvironment<Locale>();
    for (auto preset : plugins->Themes()) {
      preset.name = plugins->Label(preset.id, "theme", locale, preset.name);
      presets.push_back(std::move(preset));
    }
  }
#endif
  const bool follows_system = std::ranges::find(presets, active, &ThemePreset::id) == presets.end();
  const auto select_theme = [store](std::string_view id) {
    auto next = store->Get();
    next.theme = id;
    store->Set(std::move(next));
  };
  return Column {
    Choice(Row {
      SettingsLabel(l10n::follow_system, theme).With(Grow()),
      Text(std::string(system_preset.name), TextRole::Label).With(Foreground(theme.colors.on_surface_variant)),
      ChoiceMark(theme, follows_system),
    }.With(Frame{.min_height = IsMobilePlatform() ? 44.0F : 34.0F}, Padding(EdgeInsets::Symmetric(11.0F, 5.0F)), Spacing(8.0F),
           CrossAlign(CrossAxisAlignment::Center)),
        theme, l10n::follow_system, "theme-system", follows_system, [select_theme] { select_theme(system_theme); }),
    ThemeGroup(presets, ThemeBrightness::Light, compact, theme, active, select_theme),
    ThemeGroup(presets, ThemeBrightness::Dark, compact, theme, active, select_theme),
  }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View CodeSettings(const ThemeSpec& theme, const EditorSettings& editor, std::shared_ptr<SettingsStore> store) {
  const auto font = UseState(TextEditingValue::FromText(editor.code_font));
  const auto save_font = [store, font](std::string name, bool use_system = false) {
    const auto first = name.find_first_not_of(" \t");
    name = first == name.npos ? "" : name.substr(first, name.find_last_not_of(" \t") - first + 1);
    auto next = store->Get();
    next.editor.code_font = name;
    next.editor.use_system_code_font = use_system;
    store->Set(std::move(next));
    font = TextEditingValue::FromText(std::move(name));
  };
  const auto valid_font = [current = editor.code_font](const std::string& name) {
    return name != current && name.find_first_not_of(" \t") != std::string::npos &&
           name.size() <= 128 && std::ranges::none_of(name, [](unsigned char c) { return c < 32; });
  };
  return Column {
    SectionLabel(l10n::code_font, theme),
    pref::TextInput("editor-font-family", l10n::code_font_family,
                    editor.use_system_code_font ? l10n::code_font_reset : l10n::code_font_bundled, font),
    font->text != editor.code_font ? Text(l10n::code_font_pending, TextRole::Label)
        .With(Foreground(theme.colors.on_surface_variant), Semantics{.live_region = SemanticLiveRegion::Polite}) : View{},
    Flow {
      pref::ApplyText(l10n::apply, font, valid_font, save_font),
      Button(l10n::code_font_bundled).OnClick([save_font] { save_font({}); })
          .With(Enabled(editor.use_system_code_font || !editor.code_font.empty())),
      Button(l10n::code_font_reset).OnClick([save_font] { save_font({}, true); })
          .With(Enabled(!editor.use_system_code_font)),
    }.With(Spacing(6.0F)),
  }.With(Spacing(9.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View SyntaxPage(const ThemeSpec& theme, std::shared_ptr<SettingsStore> store) {
  static constexpr std::string_view example = R"grammar({
  "name": "demo",
  "fileSuffixes": [".demo"],
  "states": {"default": [
    {"pattern": "\\b(let|print)\\b", "style": "keyword"},
    {"pattern": "#[^\\r\\n]*", "style": "comment"}
  ]}
})grammar";
  const auto grammar = UseState(TextEditingValue{});
  const auto status = UseState(std::string{});
  const auto busy = UseState(false);
  const auto picker = UseService<FilePicker>();
  const auto tasks = UseTaskScope();
  const auto installed_message = UseString(l10n::syntax_installed);
  const auto install = [store, status, installed_message](std::string_view json) {
    auto error = store->InstallSyntax(json);
    status = error.empty() ? installed_message : std::move(error);
  };
  Views rules;
  for (const auto& rule : store->Syntaxes()) {
    std::string suffixes;
    for (const auto& suffix : rule->suffixes) {
      if (!suffixes.empty()) suffixes += ", ";
      suffixes += suffix;
    }
    rules.Add(Row {
      Column {SettingsLabel(rule->name, theme), Text(std::move(suffixes), TextRole::Label)}.With(Grow()),
      Button(l10n::syntax_edit).OnClick([grammar, rule] { grammar = TextEditingValue::FromText(rule->json); }),
      Button(l10n::syntax_remove).OnClick([store, rule, status] {
        store->RemoveSyntax(rule->name);
        status = std::string{};
      }),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)).Key(rule->name));
  }
  return Column {
    Text(l10n::syntax_rules_hint, TextRole::Label).With(Foreground(theme.colors.on_surface_variant)),
    Column {std::move(rules)}.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    TextField(grammar).Label(l10n::syntax_json).Variant(TextFieldVariant::Outlined)
        .LineLimits(TextFieldLineLimits::MultiLine(4, 10))
        .OnChanged([grammar](const TextEditingValue& next) { grammar = next; }),
    Flow {
      Button(l10n::syntax_install).OnClick([install, grammar] { install(grammar->text); })
          .With(Enabled(!busy.Get() && !grammar->text.empty() && !grammar->composition)),
      Button(l10n::syntax_template).OnClick([grammar] { grammar = TextEditingValue::FromText(std::string(example)); }),
      Button(l10n::syntax_import).OnClick([tasks, picker, busy, status, install] {
        busy = true;
        tasks.Launch([picker, busy, status, install]() -> Task<void> {
          try {
            FilePickerFilter filter{.name = "SweetLine JSON", .extensions = {"json"},
                                    .content_types = {"application/json", "text/plain"}};
            if (const auto file = co_await picker->OpenFileAsync(std::move(filter))) {
              const auto source = co_await file->ReadStringAsync();
              if (source.Succeeded()) install(source.Value());
              else status = source.Error().message;
            }
          } catch (const std::exception& error) {
            status = std::string(error.what());
          }
          busy = false;
        });
      }).With(Enabled(picker && picker->CanOpenFiles() && !busy.Get())),
    }.With(Spacing(6.0F)),
    status.Get().empty() ? View{} : Text(status.Get(), TextRole::Label)
        .With(Semantics{.live_region = SemanticLiveRegion::Polite}),
  }.With(Spacing(9.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View EditorPage(const ThemeSpec& theme, const EditorSettings& editor,
                const std::shared_ptr<SettingsStore>& store) {
  std::array<std::string, editor_text_sizes.size()> text_sizes;
  for (std::size_t i = 0; i < text_sizes.size(); ++i) {
    text_sizes[i] = std::to_string(editor_text_sizes[i]) + " px";
  }
  const auto options = Column {
    SectionLabel(l10n::text_size, theme),
    OptionRow(theme, editor_text_sizes, text_sizes, "text-size-", UseString(l10n::text_size), editor.text_size,
              [store](int size) {
                auto next = store->Get();
                next.editor.text_size = size;
                store->Set(std::move(next));
              }),
  }.With(Spacing(9.0F), CrossAlign(CrossAxisAlignment::Stretch));
  return Column {
    options,
    CodeSettings(theme, editor, store),
    Column {
      SectionLabel(l10n::text_preview, theme),
      Text("if (i != 0) return i >= 1;  0O 1l").Style(TextStyle{
          Font::FromFamily(CodeFontFamily(editor), static_cast<float>(editor.text_size)), theme.colors.on_surface}),
      Text(l10n::preview_text).Style(TextStyle{
          Font::FromFamily(theme.typography.family, static_cast<float>(editor.text_size)), theme.colors.on_surface}),
    }.With(Padding(12.0F), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch),
           Background(theme.colors.surface_container_low), Border{theme.colors.outline, 1.0F},
           CornerRadius(theme.shapes.extra_small)),
  }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch));
}


} // namespace

FontFamily CodeFontFamily(const EditorSettings& settings) {
  if (settings.use_system_code_font) return FontFamily::Monospace();
  if (!settings.code_font.empty()) return FontFamily::Named(settings.code_font);
  return FontFamily::FromResources({app::raw::fonts_MapleMono_ttf});
}

SettingsStore::SettingsStore(std::optional<File> directory)
    : directory_(std::move(directory)), value_(LoadSettings(directory_)),
      bindings_(std::make_shared<const ResolvedShortcuts>(ResolveShortcuts(value_->shortcuts))) {
  std::vector<std::shared_ptr<const InstalledSyntax>> installed;
  for (const auto& json : value_->editor.syntax_rules) {
    try {
      auto grammar = ParseSyntax(json);
      if (std::ranges::none_of(installed, [&](const auto& rule) { return rule->name == grammar->name; })) {
        installed.push_back(std::move(grammar));
      }
    } catch (const std::exception&) {
      // Continue loading the other settings if a stored grammar is damaged.
    }
  }
  syntaxes_ = std::move(installed);
}

std::shared_ptr<const InstalledSyntax> SettingsStore::SyntaxFor(std::string_view filename, std::string_view language) const {
  const auto lower = LowerAscii(filename);
  const auto dot = lower.rfind('.');
  if (dot != lower.npos) {
    const std::string_view suffix = std::string_view(lower).substr(dot);
    for (const auto& rule : syntaxes_.Get() | std::views::reverse) {
      if (std::ranges::find(rule->suffixes, suffix) != rule->suffixes.end()) return rule;
    }
    return {};
  }
  for (const auto& rule : syntaxes_.Get() | std::views::reverse) {
    if (rule->name == language) return rule;
  }
  return {};
}

std::string SettingsStore::InstallSyntax(std::string_view json) {
  std::shared_ptr<const InstalledSyntax> grammar;
  try {
    grammar = ParseSyntax(json);
  } catch (const std::exception& error) {
    return error.what();
  }
  auto installed = syntaxes_.Get();
  const auto removed = std::erase_if(installed, [&](const auto& rule) { return rule->name == grammar->name; });
  if (installed.size() >= max_syntax_count && !removed) return "Up to 24 grammars can be installed";
  installed.push_back(std::move(grammar));
  auto next = Get();
  next.editor.syntax_rules.clear();
  for (const auto& rule : installed) next.editor.syntax_rules.push_back(rule->json);
  syntaxes_ = std::move(installed);
  Set(std::move(next));
  return {};
}

void SettingsStore::RemoveSyntax(std::string_view name) {
  auto installed = syntaxes_.Get();
  if (!std::erase_if(installed, [&](const auto& rule) { return rule->name == name; })) return;
  auto next = Get();
  next.editor.syntax_rules.clear();
  for (const auto& rule : installed) next.editor.syntax_rules.push_back(rule->json);
  syntaxes_ = std::move(installed);
  Set(std::move(next));
}

void SettingsStore::Set(FolioSettings value) {
  value.locale = interface_languages[LanguageIndex(value.locale)].tag;
  NormalizeStatusBar(value.status_bar);
  NormalizeTerminal(value.terminal);
  if (value == value_.Get() && !save_failed_.Get()) {
    return;
  }
  if (value.shortcuts != value_->shortcuts) {
    bindings_ = std::make_shared<const ResolvedShortcuts>(ResolveShortcuts(value.shortcuts));
  }
  value_ = std::move(value);
#if defined(__EMSCRIPTEN__)
  if (directory_ && !writing_.Get()) {
    UseApplicationTaskScope().Launch(SaveSettings(*directory_, value_, writing_, save_failed_));
    writing_ = true;
  }
#else
  if (directory_) {
    save_failed_ = !SaveSettings(*directory_, value_.Get());
  }
#endif
}

const ThemePreset& SettingsStore::CurrentTheme(ThemeBrightness brightness) const {
  const auto& id = Get().theme;
#ifdef FREEIDE_HAS_PLUGINKIT
  if (id.find(':') != id.npos) {
    if (const auto source = plugins.lock()) {
      const auto presets = source->Themes();
      const auto it = std::ranges::find(presets, id, &ThemePreset::id);
      if (it != presets.end()) return *it;
    }
  }
#endif
  return ResolveTheme(id, brightness);
}

[[huxerui::composable]]
View SettingsAppearance() {
  const auto store = UseService<SettingsStore>();
  const auto& theme = UseTheme();
  const auto& settings = store->Get();
  return Column{
    pref::SettingRow(SectionLabel(l10n::language, theme),
        Select(interface_languages, LanguageIndex(settings.locale), [](const InterfaceLanguage& language) {
          return Text(language.name, TextRole::Label).Key(language.tag);
        }).OnChanged([store](std::size_t index) {
          auto next = store->Get();
          next.locale = interface_languages.at(index).tag;
          store->Set(std::move(next));
        }).With(Frame{.width = 144.0F}, Semantics{.label = l10n::language, .identifier = "application-language"})
          .Key("application-language")),
    Divider(),
    pref::IntegerSlider("ui-font-slider", l10n::ui_font_scale, settings.ui_font_percent,
        {ui_font_percent_min, ui_font_percent_max, ui_font_percent_step}, [store](int value) {
          auto next = store->Get();
          next.ui_font_percent = value;
          store->Set(std::move(next));
        }, "%"),
    Divider(),
    AppearancePage(theme, UseViewportClass() != ViewportClass::Expanded || settings.ui_font_percent > 115,
        settings.theme, ResolveTheme(system_theme, UseSystemThemeBrightness()), store),
  }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View SettingsEditor() {
  const auto store = UseService<SettingsStore>();
  return EditorPage(UseTheme(), store->Get().editor, store);
}

[[huxerui::composable]]
View SettingsSyntax() {
  return SyntaxPage(UseTheme(), UseService<SettingsStore>());
}

[[huxerui::composable]]
View SettingsTerminal() {
  const auto store = UseService<SettingsStore>();
  const auto& theme = UseTheme();
  const auto& settings = store->Get().terminal;
  const auto font = UseState(TextEditingValue::FromText(settings.font_family));
  Views history;
  for (const int count : {0, 1000, 10000, 50000, 100000}) {
    history.Add(Choice(
        Row{SettingsLabel(std::to_string(count), theme)}
            .With(Frame{.min_height = IsMobilePlatform() ? 44.0F : desktop::TabStrip(theme)},
                  Padding(EdgeInsets::Symmetric(12.0F, 4.0F)), CrossAlign(CrossAxisAlignment::Center)),
        theme, std::to_string(count),
        "terminal-history-" + std::to_string(count), settings.scrollback_lines == count, [store, count] {
          auto next = store->Get();
          next.terminal.scrollback_lines = count;
          store->Set(std::move(next));
        }));
  }
  return Column {
    pref::Toggle("terminal-follow-theme", l10n::terminal_follow_theme, settings.follow_theme, [store](bool follow) {
      auto next = store->Get();
      next.terminal.follow_theme = follow;
      store->Set(std::move(next));
    }),
    Text(l10n::terminal_background_hint, TextRole::Label).With(Foreground(theme.colors.on_surface_variant)),
    TextField(font).Label(l10n::terminal_font_family).Variant(TextFieldVariant::Outlined)
        .Placeholder(l10n::terminal_system_font)
        .OnChanged([store, font](const TextEditingValue& value) {
          font = value;
          if (value.composition || !IsTerminalFont(value.text)) return;
          auto next = store->Get();
          next.terminal.font_family = value.text;
          store->Set(std::move(next));
        }).Key("terminal-font-family"),
    Text(l10n::terminal_font_hint, TextRole::Label).With(Foreground(theme.colors.on_surface_variant)),
    pref::IntegerSlider("terminal-font-size", l10n::terminal_font_size, settings.font_size, {10, 32}, [store](int size) {
      auto next = store->Get();
      next.terminal.font_size = size;
      store->Set(std::move(next));
    }, " px"),
    SectionLabel(l10n::terminal_history, theme),
    Flow {std::move(history)}.With(Spacing(6.0F)),
    Text(l10n::terminal_history_hint, TextRole::Label).With(Foreground(theme.colors.on_surface_variant)),
    Divider(),
    Flow {
      Text(l10n::terminal_appearance_hint, TextRole::Label).With(Foreground(theme.colors.on_surface_variant)),
      Button(l10n::restore_defaults).OnClick([store, font] {
        auto next = store->Get();
        next.terminal = TerminalPreferences::Default();
        store->Set(std::move(next));
        font = TextEditingValue{};
      }).Key("terminal-reset"),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View SettingsStatusBar() {
  const auto store = UseService<SettingsStore>();
  const auto& theme = UseTheme();
  const auto& settings = store->Get().status_bar;
  const auto count_control = [store](bool left, int count) -> View {
    const auto label = left ? l10n::status_left_count : l10n::status_right_count;
    return pref::IntegerSlider(left ? "status-bar-left-limit" : "status-bar-right-limit", label, count,
                               {0, 12}, [store, left](int limit) {
      auto next = store->Get();
      (left ? next.status_bar.left_limit : next.status_bar.right_limit) = limit;
      store->Set(std::move(next));
    });
  };
  Views overrides;
  for (const auto& [id, position] : settings.positions) {
    const auto set_position = [store, id](std::string side) {
      auto next = store->Get();
      if (side.empty()) next.status_bar.positions.erase(id);
      else next.status_bar.positions[id] = std::move(side);
      store->Set(std::move(next));
    };
    overrides.Add(Column {
      SettingsLabel(id, theme),
      Flow {
        pref::Segments("status-placement-" + id,
            {l10n::status_position_left, l10n::status_position_right, l10n::status_position_hidden},
            position == "left" ? 0U : position == "right" ? 1U : 2U, [set_position](std::size_t index) {
          set_position(index == 0 ? "left" : index == 1 ? "right" : "hidden");
        }),
        Button(l10n::status_position_reset).OnClick([set_position] { set_position({}); }),
      }.With(Spacing(6.0F)),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)).Key("status-position-" + id));
  }
  return Column {
    count_control(true, settings.left_limit),
    count_control(false, settings.right_limit),
    Text(l10n::status_overflow_hint, TextRole::Label)
        .With(Foreground(theme.colors.on_surface_variant)),
    Divider(),
    SectionLabel(l10n::status_positions, theme),
    Text(l10n::status_positions_hint, TextRole::Label)
        .With(Foreground(theme.colors.on_surface_variant)),
    settings.positions.empty() ? Text(l10n::status_positions_empty, TextRole::Label) : View{},
    Column {std::move(overrides)}.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)),
  }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View SettingsDialog(DialogContext context, std::vector<NavigationPage> extra_pages, std::string initial_page) {
  const auto& theme = UseTheme();
  const auto store = UseService<SettingsStore>();
  std::vector<StringVariant> appearance_keywords{l10n::language, l10n::light, l10n::dark, l10n::follow_system,
                                                 l10n::ui_font_scale, l10n::settings_theme_keyword, "theme"};
  for (const auto& language : interface_languages) appearance_keywords.emplace_back(language.name);
  std::vector<NavigationPage> pages{
    {"appearance-options", l10n::appearance, std::move(appearance_keywords),
      [](DialogContext) { return SettingsAppearance(); }, false, app::images::appearance},
    {"editor-options", l10n::editor, {l10n::text_size, l10n::code_font, l10n::code_font_family,
      l10n::code_font_bundled, l10n::code_font_reset, l10n::settings_editor_size_keyword},
      [](DialogContext) { return SettingsEditor(); }, false, app::images::file_pen},
    {"terminal-options", l10n::terminal,
      {l10n::terminal_font_family, l10n::terminal_font_size, l10n::terminal_history, l10n::terminal_follow_theme,
       l10n::terminal_background_hint, l10n::terminal_history_hint, l10n::terminal_system_font},
      [](DialogContext) { return SettingsTerminal(); }, false, app::images::terminal},
    {"status-bar-options", l10n::settings_status_bar,
      {l10n::status_left_count, l10n::status_right_count, l10n::status_overflow_hint, l10n::status_positions,
       l10n::status_positions_hint, l10n::status_position_reset, "status bar", "left", "right", "overflow", "position", "hidden"},
      [](DialogContext) { return SettingsStatusBar(); }, false, app::images::status_bar},
    {"syntax-options", l10n::syntax_rules, {l10n::syntax_import, l10n::syntax_template,
      l10n::syntax_rules_hint, l10n::settings_highlight_keyword, "SweetLine", "highlight"},
      [](DialogContext) { return SettingsSyntax(); }, false, app::images::inline_code},
  };
  if (!IsMobilePlatform()) pages.push_back({"keyboard-shortcuts", l10n::keyboard, {l10n::settings_shortcuts_keyword, l10n::editor},
      [](DialogContext) { return KeyboardSettings(); }, false, app::images::keyboard});
  for (auto& page : extra_pages) pages.push_back(std::move(page));
  // Full-page extensions own their save policy. The shared footer only reports host failures.
  View footer;
  if (store->SaveFailed()) {
    footer = Row{Text(l10n::settings_save_failed).With(Grow(), Foreground(theme.colors.error)),
        Button(l10n::retry).OnClick([store] { store->Set(store->Get()); })}.With(Spacing(8.0F));
  }
  return NavigationDialog(context, l10n::settings, std::move(pages), std::move(initial_page), std::move(footer))
      .With(Semantics{.label = l10n::settings, .identifier = "settings-dialog"}).Key("settings-dialog");
}

} // namespace folio
