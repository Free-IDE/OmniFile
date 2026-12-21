#include <huxerui/huxerui.h>
#include "../src/status_bar.h"
#include <huxerui/codeeditor.h>
#include <huxerui/testing/ui_test.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <set>
#include <stdexcept>
#include <thread>

#include "../src/appearance.h"
#include "../src/workbench_metrics.h"
#include "../src/labels.h"
#include "../src/settings.h"
#include "../src/source_highlight.h"
#include "../src/plugin_install_ui.h"
#include "../src/project_panel_layout.h"
#include "folio_test_resources.h"

using namespace huxerui;
using namespace huxerui::testing;
using namespace folio;
using namespace std::chrono_literals;

namespace {

void Check(bool condition, std::string message) {
  if (!condition) {
    throw std::runtime_error(std::move(message));
  }
}

Point Center(Rect rect) { return {rect.x + rect.width / 2.0F, rect.y + rect.height / 2.0F}; }

double Luminance(Color color) {
  const auto linear = [](double channel) {
    return channel <= 0.04045 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * linear(color.red) + 0.7152 * linear(color.green) + 0.0722 * linear(color.blue);
}

ce::DecorationResult Analyze(SourceAnalysis& analysis, const ce::DecorationContext& request) {
  ce::DecorationResult result;
  analysis.Analyze(request, [&](ce::DecorationResult next) {
    result = std::move(next);
    return true;
  }, [] { return false; });
  return result;
}

void SourceHighlighting() {
  SourceAnalysis markdown("markdown");
  ce::DecorationContext md;
  md.document = ce::Document("# 标题\n```cpp\nint n = 42; // 注释\n```\n~~~py\nprint('ok')\n~~~\n# End").CreateSnapshot();
  md.visible_line_range = {0, 7};
  const auto md_spans = Analyze(markdown, md).syntax_spans;
  Check(md_spans.values.at(0).size() >= 2 && md_spans.values.at(2).size() >= 3 &&
        md_spans.values.at(5).size() >= 2 && md_spans.values.at(7).size() >= 2,
        "Markdown headings and embedded C++ and Python recover across fences");
  ce::DecorationContext tagged;
  tagged.document = ce::Document("| key |\n|---|\n| <code>id</code> |\n# After\n"
                                 "~~~{.cpp}\nint n = 42;\n~~~\n~~~language-py\nprint('ok')\n~~~\n# End").CreateSnapshot();
  tagged.document_generation = 2;
  tagged.visible_line_range = {0, 10};
  const auto tagged_spans = Analyze(markdown, tagged).syntax_spans;
  Check(tagged_spans.values.at(2).size() > 3 && tagged_spans.values.at(3).size() >= 2 &&
        tagged_spans.values.at(5).size() >= 2 && tagged_spans.values.at(8).size() >= 2 &&
        tagged_spans.values.at(10).size() >= 2, "Table tags and extended fences recover to Markdown");
  const std::string block = "# 新行\r\nprint('✓')";
  const auto runs = HighlightCodeBlock("py", block, true);
  Check(std::ranges::any_of(runs, [&](const auto& t) { return block.substr(t.offset, t.length) == "print"; }) &&
        HighlightCodeBlock("unlisted", block, false).empty(), "Preview uses UTF-8 offsets and plain text fallback");
  SourceAnalysis guides("cpp");
  ce::DecorationContext guide_request;
  guide_request.document = ce::Document(
      "void f() {\n  if (ready) {\n    run();\n  } else {\n    wait();\n  }\n\n  finish();\n}\n").CreateSnapshot();
  guide_request.visible_line_range = {0, 9};
  const auto guide_result = Analyze(guides, guide_request);
  Check(guide_result.indent_guides.mode == ce::ApplyMode::ReplaceAll &&
        !guide_result.indent_guides.values.empty(), "Indent guides follow nested C++ scopes");
  Check(guide_result.flow_guides.mode == ce::ApplyMode::ReplaceAll &&
        std::ranges::any_of(guide_result.flow_guides.values, [](const auto& guide) {
          return guide.start.line == 0 && guide.end == ce::TextPosition{1, 1};
        }) && std::ranges::any_of(guide_result.flow_guides.values, [](const auto& guide) {
          return guide.start.line == 0 && guide.end == ce::TextPosition{3, 3};
        }), "C++ if and else connect to the containing scope");
  Check(guide_result.separator_guides.mode == ce::ApplyMode::ReplaceAll &&
        guide_result.separator_guides.values.size() == 1 && guide_result.separator_guides.values.front().line == 6,
        "A blank-line gap between code blocks gets one separator guide");
  SourceAnalysis c_guides("c");
  guide_request.document = ce::Document(
      "switch (n) {\n  case 1: break;\n  default: break;\n}\n").CreateSnapshot();
  guide_request.visible_line_range = {0, 4};
  const auto cases = Analyze(c_guides, guide_request).flow_guides.values;
  Check(cases.size() == 2 && cases[0].end == ce::TextPosition{1, 1} && cases[1].end == ce::TextPosition{2, 1},
        "C switch branches include both case and default");
  SourceAnalysis cpp("cpp");
  std::string text = "/* start\r\n";
  for (int i = 0; i < 80; ++i) text += "int value = 42;\r\n";
  text += "*/\r\nint x; //" + std::string(100000, 'x') + "\r\nint value = 42;";
  ce::DecorationContext request;
  request.document = ce::Document(text).CreateSnapshot();
  request.visible_line_range = {80, 83};
  const auto spans = Analyze(cpp, request).syntax_spans;
  Check(spans.mode == ce::ApplyMode::ReplaceRange && !spans.values.contains(79),
        "Distant viewport publishes only visible rows");
  Check(!spans.values.at(82).empty() && spans.values.at(83).size() >= 2,
        "A very long line keeps its prefix and does not suppress later lines");
  Check(spans.values.at(80).front().style_id != spans.values.at(83).front().style_id,
        "A multiline comment beginning more than 64 lines above the viewport changes the visible syntax");
  request.document = ce::Document(text.substr(10)).CreateSnapshot();
  request.text_revision = 1;
  request.text_changes.push_back({{{0, 0}, {1, 0}}, "/* start\r\n", ""});
  request.visible_line_range = {79, 79};
  Check(Analyze(cpp, request).syntax_spans.values.at(79) == spans.values.at(83),
        "Removing a distant comment opener updates the cached state after a line deletion");
  SourceAnalysis sample("sample", CompileSyntaxHighlighter(
      R"json({"name":"sample","fileSuffixes":[".demo"],"states":{"default":[{"pattern":"print","style":"keyword"}]}})json", "sample"));
  request = {};
  request.document = ce::Document("\xF0\x9F\x98\x80 print").CreateSnapshot();
  request.visible_line_range = {0, 0};
  const auto token = Analyze(sample, request).syntax_spans.values.at(0).front();
  Check(token.column == 3 && token.length == 5, "Custom syntax uses UTF-16 columns after supplementary characters");
}

void PresetContrast() {
  auto spec = MaterialDarkThemeSpec();
  spec.typography.body_medium = 14.0F;
  Check(desktop::FileRow(spec) == 24 && desktop::TabStrip(spec) == 30, "Compact desktop rows at 100%");
  spec.typography.body_medium = 21.0F;
  Check(desktop::FileRow(spec) >= 36 && desktop::TabStrip(spec) >= desktop::FileRow(spec),
        "Scaled tabs and file rows grow with the UI text");
  std::set<std::string_view> ids;
  std::size_t dark = 0;
  for (const auto& preset : ThemePresets()) {
    Check(ids.insert(preset.id).second && preset.id != system_theme, "Each theme has a unique explicit ID");
    Check(&ResolveTheme(preset.id, ThemeBrightness::Dark) == &preset &&
              &ResolveTheme(preset.id, ThemeBrightness::Light) == &preset,
          "An explicit theme is independent of the system preference");
    dark += preset.brightness == ThemeBrightness::Dark;
    const auto& colors = preset.colors;
    const auto readable = [&](Color foreground, Color background, const char* role) {
      const auto [low, high] = std::minmax({Luminance(foreground), Luminance(background)});
      Check((high + 0.05) / (low + 0.05) >= 4.5, std::string(preset.name) + " " + role + " contrast");
    };
    readable(colors.on_surface, colors.surface, "editor text");
    readable(colors.on_surface, colors.surface_container_highest, "code text");
    readable(colors.on_surface_variant, colors.surface_container, "toolbar label");
    readable(colors.on_surface_variant, colors.surface_container_low, "sidebar label");
    readable(colors.on_surface_variant, colors.surface_container_high, "menu label");
    readable(colors.primary, colors.surface, "editor link");
    readable(colors.primary, colors.primary_container, "selected theme indicator");
    readable(colors.on_primary, colors.primary, "primary action");
    readable(colors.on_primary_container, colors.primary_container, "active control");
    readable(colors.on_tertiary_container, colors.tertiary_container, "highlighted text");
  }
  Check(ids.size() == 8 && dark == 4, "Four light and four dark presets are available");
  Check(ResolveTheme(system_theme, ThemeBrightness::Light).id == "grove" &&
            ResolveTheme(system_theme, ThemeBrightness::Dark).id == "evergreen",
        "Follow system resolves to the matching default preset");
}

[[huxerui::composable]]
View SettingsLauncher() {
  const auto dialog = UseDialog();
  const bool dark = UseTheme().brightness == ThemeBrightness::Dark;
  return Column {
    Button("Open settings").OnClick([dialog] { dialog.Show(SettingsDialog, std::vector<NavigationPage>{}, std::string("appearance-options")); }),
    Text(dark ? "Dark workbench" : "Light workbench"),
  };
}

View SettingsFixture() {
  const auto& settings = UseService<SettingsStore>()->Get();
  const auto brightness = settings.theme == system_theme ? UseSystemThemeBrightness() : ThemeBrightness::Light;
  return Theme(FolioTheme(ResolveTheme(settings.theme, brightness), settings.ui_font_percent), SettingsLauncher());
}

[[huxerui::composable]]
View LanguageSettingsFixture() {
  const auto locale = Locale::FromLanguageTag(UseService<SettingsStore>()->Get().locale);
  return ProvideEnvironment(locale, SettingsFixture());
}

void LanguageSelectionFlow(Size viewport, const std::shared_ptr<PlatformResources>& resources) {
  std::shared_ptr<SettingsStore> store;
  const Application app(LanguageSettingsFixture, {.show_debug_overlay = false,
      .application_hooks = {[&](ApplicationContext& context) {
        store = std::make_shared<SettingsStore>(std::nullopt);
        context.Provide(store);
      }}});
  UiTest ui(app, {.viewport = viewport, .resource_provider = resources});
  Check(store->Get().locale == "zh", "Chinese is the initial interface language");
  ui.Find(UiSelector::Text("Open settings")).Tap();
  ui.PumpAndSettle();
  const auto picker = ui.Find(UiSelector::Key("application-language"));
  Check(picker.Exists() && ui.Find(UiSelector::Text("外观")).Exists() && !ui.Find(UiSelector::Text("English")).Exists(),
        "The closed language picker only shows the selected language");
  const auto check_row = [&](const char* label, const char* scale) {
    const auto title = ui.Find(UiSelector::Text(label)).One().bounds;
    const auto field = picker.One().bounds;
    const auto search = ui.Find(UiSelector::Key("navigation-search-field")).One().bounds;
    if (!IsMobilePlatform()) {
      Check(std::abs(search.height - field.height) < 1.0F, "Desktop dropdown matches the settings search height");
    }
    const auto heading = ui.Find(UiSelector::Text(scale)).One().bounds;
    const auto percent = ui.Find(UiSelector::Text("100%")).One().bounds;
    Check(title.x + title.width <= field.x && std::abs(Center(title).y - Center(field).y) < 1.0F &&
              std::abs(title.x - heading.x) < 1.0F &&
              std::abs(field.x + field.width - percent.x - percent.width) < 1.0F,
          "Language label and dropdown share a row aligned with the font scale setting");
  };
  check_row("语言", "界面字体倍率");
  picker.Tap();
  ui.PumpAndSettle();
  ui.Find(UiSelector::Text("English")).Tap();
  ui.PumpAndSettle();
  Check(store->Get().locale == "en" && ui.Find(UiSelector::Text("Appearance")).Exists(),
        "English selection updates the settings immediately");
  check_row("Language", "UI font scale");
  picker.Tap();
  ui.PumpAndSettle();
  ui.Find(UiSelector::Text("中文")).Tap();
  ui.PumpAndSettle();
  Check(store->Get().locale == "zh" && ui.Find(UiSelector::Text("外观")).Exists(),
        "Chinese selection updates the settings immediately");
}

void UiFontScaleFlow(const File& directory, const std::shared_ptr<PlatformResources>& resources) {
  std::shared_ptr<SettingsStore> store;
  const Application app(SettingsFixture, {.show_debug_overlay = false,
      .application_hooks = {[&](ApplicationContext& context) {
        store = std::make_shared<SettingsStore>(directory);
        context.Provide(store);
      }}});
  UiTest ui(app, {.viewport = {900, 640}, .resource_provider = resources});
  const auto launcher = ui.Find(UiSelector::Text("Open settings"));
  const auto initial_width = launcher.One().bounds.width;
  const auto initial_size = store->Get().editor.text_size;
  Check(initial_size == (IsMobilePlatform() ? 16 : 14), "The initial code size fits the platform");
  launcher.Tap();
  ui.Pump(300ms);
  const auto scale = ui.FindSemantics(UiSemanticSelector::Identifier("ui-font-slider"));
  scale.PerformSemanticAction({SemanticActionKind::SetValue, 150.0});
  ui.Pump(300ms);
  Check(store->Get().ui_font_percent == 150 && store->Get().editor.text_size == initial_size,
        "UI scaling changes the shared setting independently of editor text size");
  ui.Find(UiSelector::Text("Done")).Tap();
  ui.Pump(300ms);
  Check(launcher.One().bounds.width > initial_width, "Workbench text scales immediately");
#if !defined(__EMSCRIPTEN__)
  const auto saved = directory.Child("settings.cfg").ReadString();
  Check(saved.Succeeded() && saved.Value().find("ui_font_percent=150\n") != std::string::npos,
        "UI font scale is saved to disk");
#endif
}

void StatusBarSettingsFlow(const std::shared_ptr<PlatformResources>& resources) {
  std::shared_ptr<SettingsStore> store;
  const Application app(SettingsFixture, {.show_debug_overlay = false,
      .application_hooks = {[&](ApplicationContext& context) {
        store = std::make_shared<SettingsStore>(std::nullopt);
        auto settings = store->Get();
        settings.status_bar.positions["plugin.sample/item"] = "hidden";
        store->Set(std::move(settings));
        context.Provide(store);
      }}});
  UiTest ui(app, {.viewport = {1000, 760}, .resource_provider = resources});
  ui.Find(UiSelector::Text("Open settings")).Tap();
  ui.Pump(300ms);
  const auto tab = ui.FindSemantics(UiSemanticSelector::AllOf(
      UiSemanticSelector::Role(SemanticRole::Tab), UiSemanticSelector::Label("Status bar"))).One();
  ui.TapAt(Center(tab.bounds));
  Check(ui.Find(UiSelector::Key("status-bar-options")).Exists(), "Settings navigation opens the Status bar page");
  ui.FindSemantics(UiSemanticSelector::Identifier("status-bar-left-limit"))
      .PerformSemanticAction({SemanticActionKind::SetValue, 0.0});
  ui.FindSemantics(UiSemanticSelector::Identifier("status-bar-right-limit"))
      .PerformSemanticAction({SemanticActionKind::SetValue, 12.0});
  Check(store->Get().status_bar.left_limit == 0 && store->Get().status_bar.right_limit == 12,
        "Status bar displayed counts include all-overflow zero and the maximum twelve");
  Check(ui.Find(UiSelector::Text("plugin.sample/item")).Exists(), "The page lists persisted qualified item overrides");
  ui.Find(UiSelector::Text("Left")).Tap();
  Check(store->Get().status_bar.positions.at("plugin.sample/item") == "left", "An override can move to the left");
  ui.Find(UiSelector::Text("Right")).Tap();
  Check(store->Get().status_bar.positions.at("plugin.sample/item") == "right", "An override can move to the right");
  ui.Find(UiSelector::Text("Hidden")).Tap();
  Check(store->Get().status_bar.positions.at("plugin.sample/item") == "hidden", "An override can hide its item");
  ui.Find(UiSelector::Text("Reset")).Tap();
  Check(store->Get().status_bar.positions.empty() && ui.Find(UiSelector::Text("No item position overrides.")).Exists(),
        "Reset removes the override without adding registered defaults");
}

void LocalizedSettingsFlow(const std::shared_ptr<PlatformResources>& resources) {
  std::shared_ptr<SettingsStore> store;
  const Application app(SettingsFixture, {.show_debug_overlay = false,
      .application_hooks = {[&](ApplicationContext& context) {
        store = std::make_shared<SettingsStore>(std::nullopt);
        auto settings = store->Get();
        settings.status_bar.positions["example:mode"] = "hidden";
        store->Set(std::move(settings));
        context.Provide(store);
      }}});
  UiTest ui(app, {.viewport = {980, 740}, .resources = {.locale = Locale::FromLanguageTag("zh-CN")},
                  .resource_provider = resources});
  ui.Find(UiSelector::Text("Open settings")).Tap();
  ui.Pump(300ms);
  const auto search = ui.Find(UiSelector::Key("navigation-search-field"));
  const auto filter = [&](const char* query, const char* target) {
    search.Tap();
    search.ReplaceText(query);
    Check(ui.Find(UiSelector::Key(target)).Exists(), std::string("Localized settings search: ") + query);
  };
  filter("快捷键", "nav-keyboard-shortcuts");
  filter("语法高亮", "nav-syntax-options");
  filter("历史行数", "nav-terminal-options");
  filter("  溢出菜单  ", "nav-status-bar-options");
  Check(!ui.Find(UiSelector::Key("nav-editor-options")).Exists(), "Chinese search filters unrelated tabs");
  ui.Find(UiSelector::Key("nav-status-bar-options")).Tap();
  Check(ui.Find(UiSelector::Text("状态栏")).Exists() && ui.Find(UiSelector::Text("自定义项目位置")).Exists() &&
            ui.FindSemantics(UiSemanticSelector::Identifier("status-bar-left-limit")).One().label == "左侧显示数量" &&
            ui.FindSemantics(UiSemanticSelector::Identifier("status-bar-right-limit")).One().label == "右侧显示数量",
        "Chinese localized heading and slider accessibility labels");
  ui.Find(UiSelector::Text("右侧")).Tap();
  Check(store->Get().status_bar.positions.at("example:mode") == "right", "Translated control keeps the storage key");
  ui.Find(UiSelector::Text("重置")).Tap();
  Check(ui.Find(UiSelector::Text("尚未自定义项目位置。")).Exists(), "Localized empty status overrides");
  filter("代码字体", "nav-editor-options");
  ui.Find(UiSelector::Key("nav-editor-options")).Tap();
  ui.Find(UiSelector::Text("使用系统等宽字体")).Tap();
  ui.Find(UiSelector::Key("text-size-2")).Tap();
  const auto apply_font = ui.Find(UiSelector::Text("应用")).One();
  Check(!apply_font.enabled, "No font change to apply after a size change");
  ui.TapAt(Center(apply_font.bounds));
  Check(store->Get().editor.use_system_code_font && store->Get().editor.code_font.empty(),
        "Applying a size change preserves system monospace");
  const auto font = ui.Find(UiSelector::Key("editor-font-family"));
  font.Tap();
  font.ReplaceText("Cascadia Mono");
  Check(store->Get().editor.code_font.empty() && ui.Find(UiSelector::Text("字体名称尚未应用")).Exists() &&
            !ui.Find(UiSelector::Text("设置会自动保存")).Exists(), "Unapplied font edits never claim to be saved");
  ui.Find(UiSelector::Text("应用")).Tap();
  Check(store->Get().editor.code_font == "Cascadia Mono" && !ui.Find(UiSelector::Text("字体名称尚未应用")).Exists(),
        "Applying the code font clears its local draft indication");
}

void PluginSettingsSearchFlow(const std::shared_ptr<PlatformResources>& resources) {
  struct Probe { bool opened = false; };
  const auto probe = std::make_shared<Probe>();
  const Application app([]() -> View {
    return Scope([]() -> View {
      const auto dialog = UseDialog();
      const auto probe = UseService<Probe>();
      return Button("Settings fixture").OnClick([dialog, probe] {
        std::vector<NavigationPage> extra;
        for (int i = 0; i < 20; ++i) {
          extra.push_back({"fixture:" + std::to_string(i), "Plugin " + std::to_string(i), {"keyword-" + std::to_string(i)},
              [probe](DialogContext) {
                probe->opened = true;
                return Scope([]() -> View {
                  const auto draft = UseState(TextEditingValue{});
                  return TextField(draft).OnChanged([draft](const TextEditingValue& next) { draft = next; }).Key("plugin-draft");
                });
              }});
        }
        dialog.Show(SettingsDialog, std::move(extra), std::string("appearance-options"));
      });
    });
  }, {.application_hooks = {[&](ApplicationContext& context) {
        context.Provide(probe);
        context.Provide(std::make_shared<SettingsStore>(std::nullopt));
      }}});
  UiTest ui(app, {.viewport = {320, 520}, .resource_provider = resources});
  ui.Find(UiSelector::Text("Settings fixture")).Tap();
  ui.Pump(300ms);
  Check(ui.Find(UiSelector::Key("appearance-options")).One().visible_bounds.height > 80.0F,
        "Extra plugin pages cannot push compact details offscreen");
  const auto search = ui.Find(UiSelector::Key("navigation-search-field"));
  search.Tap();
  search.ReplaceText("  KEYWORD-19 ");
  Check(!probe->opened, "Filtering titles and keywords does not instantiate plugin content");
  ui.Find(UiSelector::Key("nav-fixture:19")).Tap();
  const auto draft = ui.Find(UiSelector::Key("plugin-draft"));
  Check(probe->opened && draft.Exists() && !ui.Find(UiSelector::Text("Changes are saved automatically")).Exists(),
        "Explicit selection opens the whole plugin page with no misleading host save promise");
  draft.Tap();
  draft.ReplaceText("unapplied");
  search.Tap();
  search.ReplaceText("no-such-keyword");
  Check(ui.Find(UiSelector::Text("No matches")).Exists() && draft.One().value == "unapplied",
        "An empty result list keeps the current plugin draft mounted");
  ui.FindSemantics(UiSemanticSelector::Label("Clear search"))
      .PerformSemanticAction({SemanticActionKind::Activate, {}});
  Check(search.One().value == "" && ui.Find(UiSelector::Key("nav-editor-options")).Exists() &&
            draft.One().value == "unapplied", "Clearing search restores navigation and preserves the plugin draft");
  const auto done = ui.FindSemantics(UiSemanticSelector::Identifier("settings-done")).One();
  Check(done.bounds.y >= 0 && done.bounds.y + done.bounds.height <= 520.5F,
        "Compact settings footer remains on screen");
  ui.TapAt(Center(done.bounds));
  ui.PumpUntil([&] { return !ui.Find(UiSelector::Key("settings-dialog")).Exists(); });
  Check(!draft.Exists(), "The compact footer closes settings normally");
}

void TerminalSettingsFlow(const std::shared_ptr<PlatformResources>& resources) {
  std::shared_ptr<SettingsStore> store;
  const Application app(SettingsFixture, {.show_debug_overlay = false,
      .application_hooks = {[&](ApplicationContext& context) {
        store = std::make_shared<SettingsStore>(std::nullopt);
        context.Provide(store);
      }}});
  UiTest ui(app, {.viewport = {1000, 900}, .resource_provider = resources});
  ui.Find(UiSelector::Text("Open settings")).Tap();
  ui.Pump(300ms);
  const auto tab = ui.FindSemantics(UiSemanticSelector::AllOf(
      UiSemanticSelector::Role(SemanticRole::Tab), UiSemanticSelector::Label("Terminal"))).One();
  ui.TapAt(Center(tab.bounds));
  Check(ui.Find(UiSelector::Key("terminal-options")).Exists(), "Settings navigation opens the terminal page");
  Check(store->Get().terminal.follow_theme, "Terminal backgrounds follow the application palette by default");
  ui.FindSemantics(UiSemanticSelector::Identifier("terminal-follow-theme"))
      .PerformSemanticAction({SemanticActionKind::Activate, {}});
  Check(!store->Get().terminal.follow_theme, "The terminal theme switch updates the shared setting immediately");
  ui.Find(UiSelector::Key("terminal-font-family")).Tap();
  ui.Find(UiSelector::Key("terminal-font-family")).ReplaceText("Cascadia Mono");
  Check(store->Get().terminal.font_family == "Cascadia Mono", "Terminal font changes apply immediately");
  ui.FindSemantics(UiSemanticSelector::Identifier("terminal-font-size"))
      .PerformSemanticAction({SemanticActionKind::SetValue, 32.0});
  Check(store->Get().terminal.font_size == 32, "Terminal font size includes the maximum size");
  ui.Find(UiSelector::Key("terminal-history-0")).Tap();
  Check(store->Get().terminal.scrollback_lines == 0, "Zero disables terminal scrollback");
  ui.Find(UiSelector::Key("terminal-history-100000")).Tap();
  Check(store->Get().terminal.scrollback_lines == 100000, "Terminal history includes its maximum limit");
  ui.Find(UiSelector::Key("terminal-reset")).Tap();
  Check(store->Get().terminal == TerminalPreferences::Default(), "Reset restores all terminal defaults");
  ui.Find(UiSelector::Key("terminal-font-family")).Tap();
  ui.Find(UiSelector::Key("terminal-font-family")).ReplaceText("Mono");
  ui.Find(UiSelector::Key("terminal-font-family")).ReplaceText("");
  Check(store->Get().terminal.font_family.empty(), "An empty terminal font selects system monospace");
}

void SettingsFlow(Size viewport, std::optional<File> directory, bool compact,
                  const std::shared_ptr<PlatformResources>& resources) {
  const Application app(SettingsFixture, {
      .show_debug_overlay = false,
      .application_hooks = {[directory](ApplicationContext& context) {
        context.Provide(std::make_shared<SettingsStore>(directory));
      }},
  });
  UiTest ui(app, {.viewport = viewport, .safe_area = {.top = 22.0F, .bottom = 18.0F},
                  .resource_provider = resources});
  ui.Find(UiSelector::Text("Open settings")).Tap();
  ui.Pump(300ms);

  const auto panel = ui.Find(UiSelector::Key("settings-dialog")).One().bounds;
  const auto scroll = ui.Find(UiSelector::Key("appearance-options"));
  const auto options = scroll.One().bounds;
  const auto field = ui.Find(UiSelector::Key("navigation-search-field")).One().bounds;
  const auto nav = ui.Find(UiSelector::Key("nav-appearance-options")).One().bounds;
  if (compact) {
    Check(nav.height >= 44.0F && nav.y + nav.height <= options.y,
          "Compact settings keep the touch targets above the content");
  } else {
    Check(field.height <= 36.0F && nav.height <= 34.0F && field.x + field.width <= options.x,
          "Desktop settings use a compact search and navigation column beside the content");
  }
  Check(options.y + options.height <= panel.y + panel.height,
        "The options scroll viewport stays inside the dialog in a short window");
  const auto theme_bounds = [&](std::string_view key) { return ui.Find(UiSelector::Key(key)).One().bounds; };
  Check((theme_bounds("theme-grove").y == theme_bounds("theme-parchment").y) == !compact,
        "Theme grid adapts to available width");
  const auto checked = [&](const char* id) {
    return ui.FindSemantics(UiSemanticSelector::Identifier(id)).One().checked == SemanticCheckedState::Checked;
  };
  Check(checked("theme-parchment") && !checked("theme-system"), "A fresh settings panel selects Parchment");
  for (const auto& preset : ThemePresets()) {
    const auto option = ui.FindSemantics(UiSemanticSelector::Identifier("theme-" + std::string(preset.id))).One();
    Check(option.role == SemanticRole::RadioButton && option.label == preset.name, "A theme has an accessible label");
  }
  scroll.ScrollUntil(UiSelector::Key("theme-porcelain"), {.step = {0.0F, 60.0F}}).Tap();
  Check(checked("theme-porcelain") && !checked("theme-system"), "Theme choice updates while the dialog is open");
  scroll.ScrollUntil(UiSelector::Key("theme-system"), {.step = {0.0F, -60.0F}}).Tap();
  Check(checked("theme-system"), "Follow system can be restored");
  scroll.ScrollUntil(UiSelector::Key("theme-ember"), {.step = {0.0F, 80.0F}}).Tap();
  Check(checked("theme-ember"), "Dark preset is selectable");
  const auto select_page = [&](const char* label) {
    const auto tab = ui.FindSemantics(UiSemanticSelector::AllOf(
        UiSemanticSelector::Role(SemanticRole::Tab), UiSemanticSelector::Label(label))).One();
    ui.TapAt(Center(tab.bounds));
  };
  select_page("Editor");
  const auto editor_options = ui.Find(UiSelector::Key("editor-options"));
  editor_options.ScrollUntil(UiSelector::Key("text-size-2")).Tap();
  Check(checked("text-size-2"), "Document text size is selectable");
  const auto search = ui.FindSemantics(UiSemanticSelector::Identifier("navigation-search"));
  ui.TapAt(Center(search.One().bounds));
  ui.Find(UiSelector::Key("navigation-search-field")).EnterText("Keyboard");
  ui.Pump();
  Check(!ui.Find(UiSelector::Key("nav-appearance-options")).Exists(), "Settings search filters the navigation list");
  select_page("Keyboard");
  Check(ui.Find(UiSelector::Key("keyboard-shortcuts")).Exists() &&
            ui.Find(UiSelector::Text("Find in document")).Exists(),
        "Settings offers a keyboard page with the search shortcut");
  ui.Find(UiSelector::Text("Done")).Tap();
  ui.Pump(300ms);
  Check(!ui.FindSemantics(UiSemanticSelector::Identifier("settings-dialog")).Exists() &&
            ui.Find(UiSelector::Text("Dark workbench")).Exists(),
        "Closing settings reveals the workbench with the chosen theme");

  if (directory) {
    ui.PumpUntil([&] {
      std::this_thread::sleep_for(2ms);
      const auto stored = directory->Child("settings.cfg").ReadString();
      return stored.Succeeded() && stored.Value() == "locale=zh\ntheme=ember\ntext_size=19\n";
    });
  }
}

void StatusBarSettingsPersistence(const File& directory) {
  const Application app([]() -> View { return Text(""); }, {
      .application_hooks = {[&](ApplicationContext&) {
        SettingsStore store(directory);
        auto settings = store.Get();
        settings.theme = "ember";
        settings.editor.text_size = 19;
        settings.status_bar = {.left_limit = 0, .right_limit = 12,
            .positions = {{"plugin.sample/item", "left"}, {"folio.cursor", "right"}, {"plugin.sample/hidden", "hidden"}}};
        store.Set(settings);
        Check(!store.SaveFailed() && SettingsStore(directory).Get() == settings,
              "Status bar preferences round-trip while preserving existing editor and theme settings");
        settings.status_bar.left_limit = -8;
        settings.status_bar.right_limit = 90;
        settings.status_bar.positions[""] = "left";
        settings.status_bar.positions[std::string(257, 'x')] = "right";
        settings.status_bar.positions["bad\nitem"] = "hidden";
        settings.status_bar.positions["plugin.sample/invalid"] = "center";
        store.Set(settings);
        const auto normalized = store.Get();
        Check(normalized.status_bar.left_limit == 0 && normalized.status_bar.right_limit == 12 &&
                  normalized.status_bar.positions.size() == 3 && SettingsStore(directory).Get() == normalized,
              "Set clamps displayed counts and rejects invalid override keys and sides before saving");
        Check(directory.Child("settings.cfg").WriteString(
            "theme=lilac\ntext_size=14\nstatus_bar={\"left_limit\":-99,\"right_limit\":18446744073709551615,"
            "\"positions\":{\"plugin.good/item\":\"right\",\"\":\"left\",\"bad\\nitem\":\"hidden\","
            "\"plugin.bad/item\":\"center\",\"plugin.number/item\":42}}\n"), "Write malformed status bar preferences");
        const auto loaded = SettingsStore(directory).Get();
        Check(loaded.theme == "lilac" && loaded.editor.text_size == 14 && loaded.status_bar.left_limit == 0 &&
                  loaded.status_bar.right_limit == 12 && loaded.status_bar.positions ==
                      std::map<std::string, std::string>{{"plugin.good/item", "right"}},
              "Load clamps extreme limits and keeps only valid string position overrides");
        Check(directory.Child("settings.cfg").WriteString(
            "theme=ember\nstatus_bar={broken\ntext_size=19\n"), "Write invalid status bar JSON");
        const auto damaged = SettingsStore(directory).Get();
        Check(damaged.theme == "ember" && damaged.editor.text_size == 19 && damaged.status_bar == StatusBarSettings{},
              "Invalid status bar JSON falls back to defaults without losing surrounding preferences");
      }},
  });
  UiTest ui(app);
}

void TerminalSettingsPersistence(const File& directory) {
  const Application app([]() -> View { return Text(""); }, {
      .application_hooks = {[&](ApplicationContext&) {
        SettingsStore store(directory);
        auto settings = store.Get();
        settings.theme = "ember";
        settings.editor.text_size = 19;
        settings.terminal = {.font_family = "Cascadia Mono", .font_size = 22, .scrollback_lines = 50000,
                             .follow_theme = false};
        store.Set(settings);
        Check(!store.SaveFailed() && SettingsStore(directory).Get() == settings,
              "Terminal preferences round-trip with editor and theme preferences");
        settings.terminal.font_size = 99;
        settings.terminal.scrollback_lines = -9;
        settings.terminal.font_family = "bad\nfont";
        store.Set(settings);
        Check(store.Get().terminal.font_size == 32 && store.Get().terminal.scrollback_lines == 0 &&
                  store.Get().terminal.font_family.empty() && SettingsStore(directory).Get() == store.Get(),
              "Set normalizes terminal limits and rejects control characters before saving");
        settings.terminal.font_family = std::string(129, 'x');
        settings.terminal.font_size = 0;
        settings.terminal.scrollback_lines = 100001;
        store.Set(settings);
        Check(store.Get().terminal.font_family.empty() && store.Get().terminal.font_size == 10 &&
                  store.Get().terminal.scrollback_lines == 100000,
              "Terminal normalization enforces both bounds and the font length limit");
        const auto load = [&](std::string json) {
          Check(directory.Child("settings.cfg").WriteString("theme=lilac\nterminal=" + json + "\ntext_size=14\n"),
                "Write terminal test preferences");
          const auto loaded = SettingsStore(directory).Get();
          Check(loaded.theme == "lilac" && loaded.editor.text_size == 14,
                "Malformed terminal preferences preserve neighboring settings");
          return loaded.terminal;
        };
        Check(load(R"({"font_size":-99,"scrollback_lines":18446744073709551615,"follow_theme":false})") ==
                  TerminalPreferences{.font_size = 10, .scrollback_lines = 100000, .follow_theme = false},
              "Load clamps extreme signed and unsigned terminal limits");
        Check(load(R"({"font_family":"bad\u007ffont","font_size":"22","scrollback_lines":true,"follow_theme":0})") ==
                  TerminalPreferences::Default(), "Invalid terminal fields retain defaults with strict integer and bool types");
        Check(load(R"({"font_family":[],"font_size":24,"scrollback_lines":1.5,"follow_theme":"false"})") ==
                  TerminalPreferences{.font_size = 24}, "Invalid fields do not discard an independently valid field");
        Check(load("{broken") == TerminalPreferences::Default() && load("[]") == TerminalPreferences::Default(),
              "Broken JSON and non-object terminal settings retain defaults");
        Check(load("{\"font_family\":\"" + std::string(129, 'x') + "\"}") == TerminalPreferences::Default(),
              "Load rejects terminal font names exceeding 128 bytes");
        SettingsStore reset(directory);
        auto defaults = reset.Get();
        defaults.terminal.font_size = 20;
        reset.Set(defaults);
        defaults.terminal = TerminalPreferences::Default();
        reset.Set(defaults);
        const auto saved = directory.Child("settings.cfg").ReadString();
        Check(saved.Succeeded() && saved.Value() == "locale=zh\ntheme=lilac\ntext_size=14\n",
              "Default terminal preferences are omitted to preserve legacy serialization");
      }},
  });
  UiTest ui(app);
}

void CodeSettingsPersistence(const File& directory) {
  constexpr auto grammar = R"json({"name":"sample","fileSuffixes":[".demo"],"states":{"default":[{"pattern":"print","style":"keyword"}]}})json";
  const Application app([]() -> View { return Text(""); }, {
      .application_hooks = {[&](ApplicationContext&) {
        SettingsStore store(directory);
        auto settings = store.Get();
        settings.editor.code_font = "Cascadia Mono";
        store.Set(std::move(settings));
        Check(store.InstallSyntax(grammar).empty(), "A standalone SweetLine rule installs");
        Check(!store.InstallSyntax("{invalid").empty(), "Invalid JSON returns feedback");
        Check(store.Syntaxes().size() == 1 && store.SyntaxFor("main.DEMO"), "Invalid JSON leaves the installed rule intact");
        Check(!store.SaveFailed(), "Code settings are persisted");
        SettingsStore restored(directory);
        Check(restored.Get().editor.code_font == "Cascadia Mono", "The code font survives reopening settings");
        const auto rule = restored.SyntaxFor("main.demo");
        Check(rule && rule->name == "sample", "The grammar and its suffix survive reopening settings");
        SourceAnalysis analysis(rule->name, rule->highlight);
        ce::DecorationContext request;
        request.document = ce::Document("print value").CreateSnapshot();
        request.visible_line_range = {0, 0};
        const auto spans = Analyze(analysis, request).syntax_spans.values.at(0);
        Check(spans.size() == 1 && spans[0].column == 0 && spans[0].length == 5,
              "The installed grammar highlights the configured token");
        Check(restored.InstallSyntax(R"json({"name":"sample","fileSuffixes":[".new"],"states":{"default":[{"pattern":"let","style":"keyword"}]}})json").empty(),
              "A rule with the same name replaces the installed grammar");
        Check(!restored.SyntaxFor("main.demo") && restored.SyntaxFor("main.new"), "Replacement updates suffix matching");
        restored.RemoveSyntax("sample");
        Check(SettingsStore(directory).Syntaxes().empty(), "Removal survives reopening settings");
        Check(restored.InstallSyntax(R"json({"name":"source","fileSuffixes":[".md",".json"],"states":{"default":[{"pattern":"source","style":"keyword"}]}})json").empty() &&
                  restored.SyntaxFor("notes.md") && restored.SyntaxFor("settings.json"),
              "Markdown and JSON use configurable source syntax rules");
      }},
  });
  UiTest ui(app);
}

void CheckLoaded(const File& directory, FolioSettings expected) {
  const Application app([]() -> View { return Text(""); }, {
      .show_debug_overlay = false,
      .application_hooks = {[&](ApplicationContext&) {
        Check(SettingsStore(directory).Get() == expected, "Settings load in a new application");
      }},
  });
  UiTest ui(app);
}

#if !defined(__EMSCRIPTEN__)
FolioSettings SettingsBeforeQuit() {
  return {.theme = "lilac", .locale = "en", .editor = {.text_size = 14},
          .shortcuts = {{"folio.find", {{Key::G, {.control = true}}}}}};
}

void SettingsSurviveQuit(const File& directory) {
  {
    const Application app([]() -> View {
      const auto store = UseService<SettingsStore>();
      const auto application = UseApplication();
      return Text("Settings").On<ViewEvents::KeyIntercept>([store, application](const KeyEvent& event) {
        if (event.type != KeyEventType::Down || event.key != Key::F8) {
          return false;
        }
        store->Set({.theme = "grove"});
        store->Set(SettingsBeforeQuit());
        application.Quit();
        return true;
      });
    }, {
        .show_debug_overlay = false,
        .application_hooks = {[directory](ApplicationContext& context) {
          context.Provide(std::make_shared<SettingsStore>(directory));
        }},
    });
    UiTest ui(app);
    Check(ui.SendKey({.type = KeyEventType::Down, .key = Key::F8}), "Apply settings and quit before the next frame");
  }
  CheckLoaded(directory, SettingsBeforeQuit());
}
#endif

const ShortcutCommand& Shortcut(std::string_view id) {
  const auto commands = ShortcutCommands();
  const auto entry = std::ranges::find(commands, id, &ShortcutCommand::id);
  Check(entry != commands.end(), "Expected shortcut command " + std::string(id));
  return *entry;
}

void ShortcutChanges() {
  const auto& find = Shortcut("folio.find");
  const auto& open = Shortcut("folio.open");
  const auto& save = Shortcut("folio.save");
  const auto open_key = open.defaults.front();
  const folio::KeyCombination control_f{Key::F, {.control = true}};
  const folio::KeyCombination meta_f{Key::F, {.meta = true}};
  const auto relocated = PlanShortcutChange({}, find, ShortcutKeys{open_key});
  Check(relocated.conflicts == std::vector<ShortcutConflict>{{&open, open_key}}, "Only the Open shortcut conflicts");
  auto expected_open = ShortcutKeys(open.defaults.begin(), open.defaults.end());
  std::erase(expected_open, open_key);
  Check(relocated.overrides.at("folio.open") == expected_open, "Open retains every other default alias");
  const auto bindings = ResolveShortcuts(relocated.overrides);
  const auto new_find = std::ranges::find(bindings.window, open_key, &WindowKeyBinding::keys);
  Check(std::ranges::find(bindings.window, control_f, &WindowKeyBinding::keys) == bindings.window.end() &&
            std::ranges::find(bindings.window, meta_f, &WindowKeyBinding::keys) == bindings.window.end() &&
            new_find != bindings.window.end() && new_find->command == FolioCommand::Find,
        "Find releases its previous keys and resolves to the replacement");
  const auto restored = PlanShortcutChange(relocated.overrides, open, std::nullopt);
  Check(restored.conflicts == std::vector<ShortcutConflict>{{&find, open_key}} &&
            restored.overrides.at("folio.find").empty() && !restored.overrides.contains("folio.open"),
        "Single reset restores defaults and removes just the conflicting key from Find");
  const auto cleared = PlanShortcutChange(restored.overrides, save, ShortcutKeys{});
  Check(cleared.conflicts.empty() && EffectiveShortcuts(cleared.overrides, save).empty(), "Clear explicitly unbinds");

  const ShortcutKeys sample{
      {Key::Comma, {.shift = true, .control = true}},
      {Key::F4, {.meta = true}},
      {Key::Y, {.control = true, .meta = true}},
  };
  Check(ParseShortcutKeys(SerializeShortcutKeys(sample)) == sample && ShortcutLabel(sample[0]) == "Ctrl + Shift + ,",
        "Punctuation, function keys, and default aliases round-trip");
  Check(ParseShortcutKeys("none") == ShortcutKeys{} && !ParseShortcutKeys("Control+Control+Y") &&
            !ParseShortcutKeys("Control+Y,Control+Y") && !ParseShortcutKeys("Control+V") &&
            !ShortcutRecordingError({Key::Space, {.control = true}}).empty(),
        "Invalid keys are rejected and explicit unbindings survive parsing");
  ShortcutOverrides existing{{"folio.save", {open_key}}};
  ReconcileShortcutOverrides(existing);
  Check(existing.at("folio.save") == ShortcutKeys{open_key} && existing.at("folio.open").empty(),
        "A newly added default does not replace a user's existing custom shortcut");

  ShortcutOverrides ambiguous{{"folio.find", {open_key}}, {"folio.save", {open_key}}, {"folio.settings", {}}};
  ReconcileShortcutOverrides(ambiguous);
  Check(ambiguous == ShortcutOverrides{{"folio.settings", {}}},
        "A corrupt file drops duplicate custom shortcuts and keeps unrelated overrides");
}

void ShortcutSettingsFlow(const File& directory, bool restore, const std::shared_ptr<PlatformResources>& resources) {
  const Application app(SettingsFixture, {
      .show_debug_overlay = false,
      .application_hooks = {[directory](ApplicationContext& context) {
        context.Provide(std::make_shared<SettingsStore>(directory));
      }},
  });
  UiTest ui(app, {.viewport = {360.0F, 630.0F}, .resource_provider = resources});
  const UiPointerOptions mouse{.device_kind = PointerDeviceKind::Mouse};
  const auto by_id = [&](const char* id) { return ui.FindSemantics(UiSemanticSelector::Identifier(id)); };
  const auto tap = [&](const char* id) { ui.TapAt(Center(by_id(id).One().bounds), mouse); };
  ui.Find(UiSelector::Text("Open settings")).Tap(mouse);
  ui.Pump(300ms);
  ui.Find(UiSelector::Key("navigation-tabs"))
      .ScrollUntil(UiSelector::Key("nav-keyboard-shortcuts"), {.step = {70.0F, 0.0F}}).Tap(mouse);
  const auto list = ui.Find(UiSelector::Key("keyboard-shortcuts"));
  const auto edit = [&](const char* id) {
    const auto target = ui.Find(UiSelector::Key(id));
    const float direction = target.One().bounds.y < list.One().bounds.y ? -60.0F : 60.0F;
    list.ScrollUntil(UiSelector::Key(id), {.step = {0.0F, direction}}).Tap(mouse);
    ui.Pump(300ms);
    Check(by_id("shortcut-dialog").Exists(), std::string("The shortcut editor opens for ") + id);
    Check(!ui.ActiveTextInput(), "The recorder does not open a text input session");
  };
  const auto wait_for_recorder_exit = [&](const char* message) {
    try {
      ui.PumpUntil([&] { return !ui.Find(UiSelector::Key("shortcut-capture")).Exists(); });
    } catch (const UiTestFailure&) {
      throw std::runtime_error(message);
    }
  };
  const auto apply = [&] {
    tap("shortcut-apply");
    wait_for_recorder_exit("A mouse click on the primary action dismisses the recorder");
  };
  const auto find_label = "Find in document, " + ShortcutLabel(Shortcut("folio.open").defaults.front());
  if (!restore) {
    edit("shortcut-folio.find");
    ui.PressKey(Key::A, {.control = true});
    Check(ui.Find(UiSelector::Text("This key is reserved for clipboard or selection commands.")).Exists(),
          "The recorder starts focused and reports a reserved combination");
    ui.PressKey(Key::O, Shortcut("folio.open").defaults.front().modifiers);
    Check(by_id("shortcut-conflict-folio.open").Exists(), "Recording the Open binding reports the specific conflicting alias");
    const auto cancel = UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::Button),
                                                  UiSemanticSelector::Label("Cancel"));
    ui.TapAt(Center(by_id("shortcut-dialog").Find(cancel).One().bounds), mouse);
    wait_for_recorder_exit("A mouse click on Cancel dismisses the recorder");
    Check(!by_id("shortcut-dialog").Exists() && by_id("shortcut-folio.find").One().label != find_label,
          "A mouse click on Cancel dismisses the recorder without changing the shortcut");
    edit("shortcut-folio.find");
    ui.PressKey(Key::Escape);
    wait_for_recorder_exit("Escape still dismisses the recorder");
    edit("shortcut-folio.find");
    ui.PressKey(Key::O, Shortcut("folio.open").defaults.front().modifiers);
    apply();
    Check(by_id("shortcut-folio.find").One().label == find_label,
          "The settings list shows the new shortcut immediately");
  } else {
    Check(by_id("shortcut-folio.find").One().label == find_label,
          "Reopening the application restores the custom shortcut in the settings UI");
    edit("shortcut-folio.open");
    tap("shortcut-restore");
    Check(by_id("shortcut-conflict-folio.find").Exists(), "Restoring one command asks before reassigning its alias");
    apply();
    Check(by_id("shortcut-folio.find").One().label == "Find in document, Unassigned",
          "The conflicting owner loses its last shortcut");
    edit("shortcut-folio.find");
    tap("shortcut-restore");
    wait_for_recorder_exit("Restoring the default dismisses the recorder");
    Check(!by_id("shortcut-dialog").Exists() && by_id("shortcut-folio.find").One().label != "Find in document, Unassigned",
          "An uncontested reset restores the single command immediately");
    edit("shortcut-folio.find");
    tap("shortcut-clear");
    wait_for_recorder_exit("Clearing the shortcut dismisses the recorder");
    Check(by_id("shortcut-folio.find").One().label == "Find in document, Unassigned", "Clear removes every alias");
    list.ScrollUntil(UiSelector::Key("shortcuts-restore-all"), {.step = {0.0F, -60.0F}}).Tap(mouse);
    ui.Pump(300ms);
    tap("shortcuts-restore-confirm");
    ui.Pump(300ms);
    Check(by_id("shortcut-folio.find").One().label != "Find in document, Unassigned",
          "Restore all brings back the default shortcuts");
  }
  const std::string preferences = "locale=zh\ntheme=ember\ntext_size=19\n";
  ui.PumpUntil([&] {
    std::this_thread::sleep_for(2ms);
    const auto saved = directory.Child("settings.cfg").ReadString();
    return saved.Succeeded() && (restore ? saved.Value() == preferences
        : saved.Value().starts_with(preferences) && saved.Value().find("shortcut.folio.find=" + SerializeShortcutKeys(Shortcut("folio.open").defaults) + "\n") !=
              std::string::npos);
  });
}

constexpr auto long_filename = "很长的文档 👩‍💻 e\u0301 — A detailed research outline for November.md";

[[huxerui::composable]]
View TitleStatusFixture() {
  const auto showing = UseState(false);
  return Column {
    Column {
      Row {
        EllipsizedLabel(long_filename, UseTheme().colors.on_surface, {.identifier = "filename"})
            .With(Grow(), Tooltip(long_filename)).Key("filename"),
        Button("Toggle status").OnClick([showing] { showing = !showing.Get(); }),
      }.With(Frame{.width = 255.0F}, CrossAlign(CrossAxisAlignment::Center)),
    }.With(CrossAlign(CrossAxisAlignment::Start)),
    Row {Text("Document")}.With(Grow()).Key("document"),
    EditorStatusBar({}, showing.Get() ? std::string("Saved ") + long_filename : ""),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));
}

void TitleAndStatus(Size viewport) {
  const Application app(TitleStatusFixture, {.show_debug_overlay = false,
      .application_hooks = {[](ApplicationContext& context) {
        context.Provide(std::make_shared<SettingsStore>(std::nullopt));
      }}});
  UiTest ui(app, {.viewport = viewport});
  Check(ui.CaptureSnapshot().ToString().find("…") != std::string::npos, "A narrow file title draws an ellipsis");
  Check(ui.FindSemantics(UiSemanticSelector::Identifier("filename")).One().label == long_filename,
        "Accessibility retains the complete Unicode filename");
  if (viewport.width > 600.0F) {
    const auto name = ui.Find(UiSelector::Key("filename")).One().bounds;
    ui.SendPointer({.type = PointerEventType::Move, .position = Center(name)});
    ui.Pump();
    ui.Pump(750ms);
    ui.Pump();
    Check(ui.Find(UiSelector::Text(long_filename)).Exists(), "Desktop hover reveals the full name");
    ui.SendPointer({.type = PointerEventType::Move, .position = {viewport.width - 10.0F, viewport.height - 10.0F}});
    ui.Pump(250ms);
  }
  const auto document = ui.Find(UiSelector::Key("document"));
  const auto bounds = document.One().bounds;
  Check(ui.Find(UiSelector::Key("editor-status-bar")).Count() == 1 && !ui.Find(UiSelector::Key("status-bar")).Exists(),
        "Only the window footer reserves space, even with no message");
  const auto status = ui.FindSemantics(UiSemanticSelector::Identifier("preview-status"));
  const auto toggle = ui.Find(UiSelector::Text("Toggle status"));
  toggle.Tap();
  Check(document.One().bounds == bounds && status.One().label == std::string("Saved ") + long_filename,
        "A status message leaves the document bounds fixed and announces the full message");
  toggle.Tap();
  Check(document.One().bounds == bounds && !status.Exists(), "Clearing the status leaves the document bounds fixed");
}

[[huxerui::composable]]
View DialogActionsFixture() {
  const auto& theme = UseTheme();
  const auto confirmation = ScrollableDialogPanel(
      Text("Save this document?", TextRole::Title),
      ScrollView(Text("The document has unsaved changes.")).With(Frame{.max_height = 168.0F}),
      DialogActions(theme, Button("Cancel").Key("cancel"), Button("Save as JSON").Key("primary"),
                    Button("Export with formatting loss").Key("secondary"), true),
      theme, 600.0F).Key("confirmation");
  return Column {confirmation}.With(CrossAlign(CrossAxisAlignment::Center));
}

void DialogActionLayout() {
  const Application app(DialogActionsFixture, {.show_debug_overlay = false});
  UiTest ui(app, {.viewport = {620.0F, 300.0F}});
  const auto secondary = ui.Find(UiSelector::Key("secondary"));
  const auto cancel = ui.Find(UiSelector::Key("cancel"));
  const auto primary = ui.Find(UiSelector::Key("primary"));
  Check(ui.Find(UiSelector::Key("confirmation")).One().bounds.height < 220.0F,
        "A short confirmation wraps its message and actions instead of filling the window");
  Check(secondary.One().bounds.y == primary.One().bounds.y && secondary.One().bounds.x < cancel.One().bounds.x,
        "The secondary action stays to the left when the footer fits on one line");
  const auto discard_bounds = secondary.One().bounds;
  const auto cancel_bounds = cancel.One().bounds;
  const auto save_bounds = primary.One().bounds;
  Check(cancel_bounds.width >= 76.0F && save_bounds.width >= 76.0F && cancel_bounds.height == save_bounds.height &&
            cancel_bounds.x - discard_bounds.x - discard_bounds.width <= 12.0F,
        "The footer groups the actions and gives short buttons a consistent footprint");
  ui.SetWindowMetrics({.viewport = {260.0F, 320.0F}});
  ui.Pump();
  Check(secondary.One().bounds.y < cancel.One().bounds.y && cancel.One().bounds.y == primary.One().bounds.y,
        "A narrow footer wraps only between the secondary and the cancel/primary pair");
}

void PluginBrowserLayout(const std::shared_ptr<PlatformResources>& resources) {
  bool toggled = false;
  struct Actions { bool* toggled; };
  const Application app([]() -> View {
    return Scope([]() -> View {
      const auto dialog = UseDialog();
      const auto actions = UseService<Actions>();
      return Button("Open plugin browser").OnClick([dialog, actions] {
        std::vector<NavigationPage> pages{{"plugins-options", "Plugins", {}, [actions](DialogContext) {
          return PluginManagerPage({
              {.id = "freeide.example.counter", .version = "1.0", .enabled = true,
               .extensions = {"freeide.side-panels"}, .toggle = [actions] { *actions->toggled = true; }, .remove = [] {}},
              {.id = "freeide.example.icons", .version = "2.0", .extensions = {"freeide.icon-themes"},
               .toggle = [] {}, .remove = [] {}},
          }, {}, Button("Install plugin…"), false);
        }, true}};
        dialog.Show(NavigationDialog, StringVariant("Settings"), std::move(pages), std::string("plugins-options"), View{});
      });
    });
  }, {.application_hooks = {[&](ApplicationContext& context) { context.Provide(std::make_shared<Actions>(Actions{&toggled})); }}});
  UiTest ui(app, {.viewport = {1000, 680}, .resource_provider = resources});
  ui.Find(UiSelector::Text("Open plugin browser")).Tap();
  ui.Pump(300ms);
  const auto list = ui.Find(UiSelector::Key("plugin-list"));
  const auto details = ui.Find(UiSelector::Key("plugin-details"));
  const auto search = ui.Find(UiSelector::Key("plugin-search"));
  const auto counter = ui.FindSemantics(UiSemanticSelector::Identifier("plugin-item-freeide.example.counter"));
  const auto icons = ui.FindSemantics(UiSemanticSelector::Identifier("plugin-item-freeide.example.icons"));
  Check(list.One().visible_bounds.x + list.One().visible_bounds.width <= details.One().visible_bounds.x,
        "Desktop settings shows the plugin list and details side by side");
  search.Tap();
  search.ReplaceText("ICON-THEMES");
  Check(!counter.Exists() && icons.Exists() && details.Find(UiSelector::Text("freeide.icon-themes")).Exists(),
        "Plugin search filters extension points and updates the desktop selection");
  search.ReplaceText("");
  ui.SetWindowMetrics({.viewport = {320, 560}});
  ui.Pump(300ms);
  Check(list.Exists() && !details.Exists(), "Compact settings starts on the plugin list");
  counter.PerformSemanticAction({SemanticActionKind::Activate, {}});
  Check(!list.Exists() && details.Exists(), "Compact settings opens details in the list's place");
  details.Find(UiSelector::Text("Disable")).Tap();
  Check(toggled, "The detail pane calls the selected plugin action");
  ui.Find(UiSelector::Key("plugin-back")).Tap();
  Check(list.Exists() && !details.Exists(), "Returning from plugin details restores the list");
}

void ProjectPanelLayout(const std::shared_ptr<PlatformResources>& resources) {
  using freeide::plugins::ProjectContext;
  const Application app([]() -> View {
    return Scope([]() -> View {
      const auto project = UseState(ProjectContext{.id = "first", .name = "First project"});
      auto panel = Column{
          Button("Change project").OnClick([project] {
            project = ProjectContext{.id = "second", .name = "Second project"};
          }),
          ProjectPanelBody(project.Get(), Scope([]() -> View {
            const auto& active = UseEnvironment<ProjectContext>();
            return Column{Text(active.name), VirtualList(20, [](std::size_t index) {
              return Text(std::to_string(index));
            }).ItemExtent(28.0F).With(Grow())}.With(CrossAlign(CrossAxisAlignment::Stretch));
          })),
      }.With(CrossAlign(CrossAxisAlignment::Stretch)).Key("plugin-panel");
      return SplitLayout{Column{std::move(panel).With(Grow())}
          .With(Frame{.width = 260.0F}, CrossAlign(CrossAxisAlignment::Stretch)),
          Text("Editor").With(Grow())};
    });
  });
  UiTest ui(app, {.viewport = {900, 600}, .resource_provider = resources});
  Check(ui.Find(UiSelector::Text("First project")).Exists(), "The plugin body inherits the project's environment");
  ui.Find(UiSelector::Text("Change project")).Tap();
  Check(ui.Find(UiSelector::Text("Second project")).Exists() && !ui.Find(UiSelector::Text("First project")).Exists(),
        "Project changes update the mounted plugin inside a split pane");
}

struct BottomPanelFixture {
  huxerui::codeeditor::EditorController controller;
};

void BottomPanelLayout(const std::shared_ptr<PlatformResources>& resources) {
  std::shared_ptr<BottomPanelFixture> fixture;
  const Application app([]() -> View {
    return Scope([]() -> View {
      const auto fixture = UseService<BottomPanelFixture>();
      const auto registered = UseState(false);
      const auto open = UseState(false);
      const auto height = UseState(180.0F);
      const auto second = UseState(false);
      const auto editor = Scope([fixture]() -> View {
        const auto controller = huxerui::codeeditor::UseCodeEditor();
        fixture->controller = controller;
        const auto document = UseState(huxerui::codeeditor::Document{"Draft"});
        return huxerui::codeeditor::CodeEditor(controller, {.document = document.Get()}).Key("test-editor");
      });
      return Column{
          Row{
              Button("Register panel").OnClick([registered] { registered = true; }),
              Button("Switch bottom source").OnClick([second] { second = !second.Get(); }),
          },
          Row{
              LeftWorkbenchRail({}, registered.Get() ? View(Button("Toggle bottom panel")
                  .OnClick([open] { open = !open.Get(); })) : View{}, Button("Settings")),
              EditorWithBottomPanel(editor,
                  true, registered.Get() && open.Get()
                      ? View(Column{Text(second.Get() ? "Second bottom source" : "First bottom source"),
                          Text("Oversized panel content").With(Frame{.height = 1000.0F}).Key("bottom-overflow")}) : View{},
                  Frame{.height = height.Get(), .min_height = 96.0F, .max_height = 480.0F},
                  [height](float value) { height = value; }).With(Grow()),
          }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
      }.With(CrossAlign(CrossAxisAlignment::Stretch));
    });
  }, {.application_hooks = {[&](ApplicationContext& context) {
    fixture = std::make_shared<BottomPanelFixture>();
    context.Provide(fixture);
  }}});
  for (const auto size : {Size{920, 640}, Size{360, 640}}) {
    UiTest ui(app, {.viewport = size, .resource_provider = resources});
    const auto& controller = fixture->controller;
    const auto editor = ui.Find(UiSelector::Key("test-editor"));
    const auto toggle = ui.Find(UiSelector::Text("Toggle bottom panel"));
    const auto panel = ui.Find(UiSelector::Key("bottom-panel"));
    const auto settings = ui.Find(UiSelector::Text("Settings"));
    Check(settings.Exists() && !toggle.Exists() && !panel.Exists(),
          "Settings stay available when there is no bottom panel plugin");
    ui.Find(UiSelector::Text("Register panel")).Tap();
    Check(toggle.Exists() && !panel.Exists(), "Registering adds a toggle and leaves the panel closed");
    ui.PumpUntil([&] { return controller.GetDocument().has_value(); });
    Check(controller.GotoPosition({0, 5}) && controller.InsertText(" stays in the editor"),
          "Prepare an undoable edit in the mounted source editor");
    ui.Pump();
    const auto cursor = controller.GetCursorPosition();
    const auto rail = ui.Find(UiSelector::Key("workbench-rail-left")).One().bounds;
    const auto toggle_bounds = toggle.One().bounds;
    const auto settings_bounds = settings.One().bounds;
    Check(toggle_bounds.x < editor.One().bounds.x && settings_bounds.x < editor.One().bounds.x &&
              toggle_bounds.y < settings_bounds.y && rail.y + rail.height - settings_bounds.y < 50.0F,
          "The panel toggle and Settings are grouped at the bottom of the left rail");
    toggle.Tap();
    // SplitLayout copies pane keys to its clipping slots as well as the content.
    const auto editor_pane = ui.Find(UiSelector::Key("editor-pane")).All().front().bounds;
    const auto panel_bounds = [&] { return panel.All().front().bounds; };
    const auto original = panel_bounds();
    const auto overflow = ui.Find(UiSelector::Key("bottom-overflow")).One().visible_bounds;
    Check(overflow.y >= original.y && overflow.y + overflow.height <= original.y + original.height + 0.5F,
          "Oversized native-style content is clipped inside the bottom panel");
    ui.Find(UiSelector::Text("Switch bottom source")).Tap();
    Check(ui.Find(UiSelector::Text("Second bottom source")).Exists() &&
              controller.GetCursorPosition() == cursor && controller.CanUndo(),
          "Switching bottom sources preserves the source editor cursor and history");
    Check(original.y > editor_pane.y + editor_pane.height && original.width == editor_pane.width,
          "The panel is under the editor and matches its width");
    const Point separator{original.x + original.width / 2.0F,
                          (original.y + editor_pane.y + editor_pane.height) / 2.0F};
    ui.Drag(separator, {separator.x, separator.y - 50.0F});
    const auto resized = panel_bounds().height;
    Check(resized > original.height + 30.0F, "Dragging the divider resizes the bottom panel");
    toggle.Tap();
    Check(!panel.Exists() && controller.GetDocument()->GetText() == "Draft stays in the editor" &&
              controller.GetCursorPosition() == cursor && controller.CanUndo(),
          "Closing the panel preserves the source document, cursor, and undo history");
    toggle.Tap();
    Check(std::abs(panel_bounds().height - resized) < 1.0F, "Reopening retains the resized height");
    Check(controller.Undo() && controller.GetDocument()->GetText() == "Draft" && controller.Redo() &&
              controller.GetDocument()->GetText() == "Draft stays in the editor",
          "Undo and redo still work after switching, resizing, closing, and reopening the bottom panel");
  }
}

struct PluginInstallFixture {
  State<PluginInstallStatus> status{PluginInstallStatus{.filename = "side-panel-android-arm64.hpk",
      .log = {"Installing native bundle"}}};
  bool approved = false;
};

void PluginInstallLayout(const std::shared_ptr<PlatformResources>& resources) {
  std::shared_ptr<PluginInstallFixture> fixture;
  const Application app([]() -> View {
    return Scope([]() -> View {
      const auto fixture = UseService<PluginInstallFixture>();
      const auto dialog = UseDialog();
      return Column{
          Button("Review test package").OnClick([dialog, fixture] {
            dialog.Show(PluginInstallConfirmation,
                PluginPackagePreview{"side-panel-android-arm64.hpk", "freeide.example.side-panel", "1.0.0",
                    "android-arm64-v8a", {"freeide.side-panels", "freeide.side-panels"}},
                std::function<void()>([] {}), std::function<void()>([fixture] { fixture->approved = true; }));
          }),
          PluginInstallCard(fixture->status.Get()),
      }.With(CrossAlign(CrossAxisAlignment::Stretch));
    });
  }, {.application_hooks = {[&fixture](ApplicationContext& context) {
    fixture = std::make_shared<PluginInstallFixture>();
    context.Provide(fixture);
  }}});
  UiTest ui(app, {.viewport = {320.0F, 520.0F}, .resource_provider = resources});
  Check(ui.Find(UiSelector::Text("Installing plugin…")).Exists(), "Native installation shows its actual working phase");
  const auto log = ui.Find(UiSelector::Key("plugin-install-log"));
  Check(!log.Exists(), "Routine installation details start collapsed");
  fixture->status.Update([](PluginInstallStatus& next) {
    next.phase = PluginInstallPhase::Failed;
    next.log.push_back("Package validation failed");
  });
  ui.Pump();
  Check(log.Exists() && ui.Find(UiSelector::Text("Plugin installation failed")).Exists(),
        "Failure opens the log and shows the failure heading");
  ui.FindSemantics(UiSemanticSelector::Identifier("plugin-log-toggle"))
      .PerformSemanticAction({SemanticActionKind::Activate, {}});
  Check(!log.Exists(), "The log can be collapsed again after failure");
  for (const auto size : {Size{320, 360}, Size{960, 640}}) {
    fixture->approved = false;
    ui.SetWindowMetrics({.viewport = size});
    ui.Pump();
    ui.Find(UiSelector::Text("Review test package")).Tap();
    ui.Pump(300ms);
    Check(ui.Find(UiSelector::Key("plugin-install-confirmation")).Exists(), "Review opens a package dialog");
    Check(ui.Find(UiSelector::Text("freeide.side-panels × 2")).Exists(), "Review groups duplicate extension points");
    ui.Find(UiSelector::Text("Install")).Tap();
    ui.Pump(300ms);
    Check(fixture->approved, "The install action is reachable on small and large viewports");
  }
}

} // namespace

int main(int argc, char** argv) {
  const auto directory = File(std::filesystem::temp_directory_path().u8string()).Child(
      "folio-appearance-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  try {
    Check(argc == 2, "The Folio resource package path is required");
    const auto resources = std::make_shared<folio::test::PackageResources>(argv[1]);
    Check(FolioSettings{}.locale == "zh", "Chinese is the default interface language");
    SourceHighlighting();
    PresetContrast();
    TitleAndStatus({1050.0F, 640.0F});
    TitleAndStatus({360.0F, 620.0F});
    DialogActionLayout();
    PluginInstallLayout(resources);
    PluginBrowserLayout(resources);
    ProjectPanelLayout(resources);
    BottomPanelLayout(resources);
    LanguageSelectionFlow({900, 640}, resources);
    LanguageSelectionFlow({360, 600}, resources);
    ShortcutChanges();
    const auto legacy = directory.Child("legacy");
    Check(legacy.CreateDirectories() &&
              legacy.Child("appearance.cfg").WriteString("theme=lilac\ntext_size=14\nreading_width=560\n"),
          "Write legacy preferences");
    CheckLoaded(legacy, {.theme = "lilac", .editor = {.text_size = 14}});
    UiFontScaleFlow(directory.Child("ui-font"), resources);
    StatusBarSettingsFlow(resources);
    LocalizedSettingsFlow(resources);
    PluginSettingsSearchFlow(resources);
    TerminalSettingsFlow(resources);
    SettingsFlow({1060.0F, 500.0F}, std::nullopt, false, resources);
    SettingsFlow({360.0F, 600.0F}, directory, true, resources);
    CheckLoaded(directory, {.theme = "ember", .editor = {.text_size = 19}});
    ShortcutSettingsFlow(directory, false, resources);
    const auto remapped = PlanShortcutChange({}, Shortcut("folio.find"), ShortcutKeys{Shortcut("folio.open").defaults.front()});
    CheckLoaded(directory, {.theme = "ember", .editor = {.text_size = 19},
                            .shortcuts = remapped.overrides});
    ShortcutSettingsFlow(directory, true, resources);
    CheckLoaded(directory, {.theme = "ember", .editor = {.text_size = 19}});
#if !defined(__EMSCRIPTEN__)
    SettingsSurviveQuit(directory);
    CodeSettingsPersistence(directory.Child("code-settings"));
    StatusBarSettingsPersistence(directory.Child("status-bar-settings"));
    TerminalSettingsPersistence(directory.Child("terminal-settings"));
#endif
    Check(directory.Child("settings.cfg").WriteString("theme=unknown\ntext_size=19\nreading_width=0\n"),
          "Write invalid preferences");
    CheckLoaded(directory, {.editor = {.text_size = 19}});
    Check(directory.DeleteRecursively(), "Remove the settings test directory");
    return 0;
  } catch (const std::exception& error) {
    (void)directory.DeleteRecursively();
    std::cerr << error.what() << '\n';
    return 1;
  }
}
