#include <huxerui/huxerui.h>
#include <huxerui/pluginkit/plugin.h>
#include <huxerui/testing/ui_test.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <thread>

#include "../src/editor_plugins.h"
#include "../src/panel_file_targets.h"
#include "../src/settings.h"
#include "../src/workbench.h"
#include "../src/workspace_store.h"
#include "folio_test_resources.h"

huxerui::View App();

namespace {
using namespace huxerui;
using namespace huxerui::testing;
using namespace std::chrono_literals;
namespace ce = huxerui::codeeditor;
namespace hpk = huxerui::pluginkit;
namespace fs = std::filesystem;
constexpr auto plugin_id = "freeide.test.native-editor";
constexpr auto settings_id = "freeide.test.native-editor:preferences";

void Check(bool condition, const std::string& message) {
  if (!condition) throw std::runtime_error(message);
}

void Wait(UiTest& ui, const std::function<bool()>& predicate, const char* message) {
  const auto deadline = std::chrono::steady_clock::now() + 20s;
  do {
    ui.Pump(16ms);
    if (predicate()) return;
    std::this_thread::sleep_for(1ms);
  } while (std::chrono::steady_clock::now() < deadline);
  std::cerr << "Native test timeout: " << message << '\n';
  Check(false, message);
}

struct TemporaryProfile {
  fs::path path = fs::temp_directory_path() /
      ("freeide-native-plugin-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  TemporaryProfile() { fs::create_directories(path); }
  ~TemporaryProfile() { std::error_code error; fs::remove_all(path, error); }
};

std::string Events(const File& profile) {
  const auto data = fs::path(profile.Path()) / "data";
  if (!fs::exists(data)) return {};
  for (const auto& entry : fs::recursive_directory_iterator(data)) {
    if (entry.path().filename() == "events.log") {
      std::ifstream input(entry.path());
      return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    }
  }
  return {};
}

std::size_t Count(const std::string& events, std::string_view event) {
  std::size_t result = 0;
  for (std::size_t offset = 0; (offset = events.find(event, offset)) != std::string::npos; offset += event.size()) ++result;
  return result;
}

void PreparePackage(const File& directory, bool invalid_metadata = false) {
  Check(directory.Child("plugin.so").IsFile(), "The native fixture module was built and staged");
  const nlohmann::json manifest{
      {"schema_version", 1}, {"id", plugin_id}, {"version", "1.0.0"},
      {"target", FREEIDE_PLUGIN_TARGET}, {"execution_modes", {"in_process"}},
      {"cpp_abi", hpk::detail::CppAbi},
      {"extensions", {{{"point", "freeide.editor-extensions"}},
          {{"point", "freeide.settings-pages"}, {"metadata", {
              {"id", "preferences"}, {"title", invalid_metadata ? "Invalid\nTitle" : "Native editor preferences"},
              {"keywords", {"modal", "typing"}}}}},
          {{"point", "freeide.side-panels"}, {"metadata", {
              {"id", "bottom"}, {"title", "Native bottom panel"}, {"side", "bottom"},
              {"fileCommand", {{"title", "Inspect project file"}, {"titleZh", "查看项目文件"}}}}}},
          {{"point", "freeide.editor-providers"}, {"metadata", {
              {"id", "preview"}, {"title", "Fixture preview"}, {"input", "text"}, {"mode", "read-only"},
              {"placements", {"beside"}}, {"suffixes", {".txt", ".guide.md"}}}}},
          {{"point", "freeide.commands"}, {"metadata", {
              {"id", "check-file"}, {"title", "Check selected resource"}, {"target", "file"},
              {"placements", {"tree.context", "tab.context", "palette"}}, {"shortcut", "Control+Shift+J"}}}},
          {{"point", "freeide.commands"}, {"metadata", {
              {"id", "check-window"}, {"title", "Check active window"}, {"target", "window"}, {"placements", {"menu.file"}}}}},
          {{"point", "freeide.themes"}, {"metadata", {
              {"id", "ocean"}, {"title", "Ocean"}, {"brightness", "dark"},
              {"colors", {{"canvas", "#101820"}, {"paper", "#152030"}, {"sidebar", "#172333"},
                  {"chrome", "#182536"}, {"control", "#213346"}, {"code", "#203041"},
                  {"ink", "#ffffff"}, {"muted", "#b0bac4"}, {"border", "#354656"},
                  {"accent", "#81cfff"}, {"selection", "#275477"}, {"highlight", "#664422"}}}}}},
          {{"point", "freeide.i18n"}, {"metadata", {{"locales", {
              {"en", {{"heading", "Native fixture settings"}}},
              {"zh", {{"theme.ocean", "海洋"}, {"heading", "插件设置"}}},
              {"zh_Hant", {{"heading", "外掛設定"}}},
              {"fr", {{"command.check-window", "Vérifier la fenêtre"}}}
          }}}}}}},
  };
  Check(directory.Child("plugin.json").WriteString(manifest.dump(2)), "Write the matching native ABI manifest");
}

void PanelScopeIsolation() {
  using Side = freeide::plugins::SidePanelSide;
  folio::PanelFileTargets files;
  files.Select(Side::Left, {"history", "root", "src/a.cpp", 3});
  files.Select(Side::Bottom, {"results", "root", "src/b.cpp", 3});
  Check(files.Resolve(Side::Left, "history", "root", 3).relative_path == "src/a.cpp" &&
        files.Resolve(Side::Bottom, "results", "root", 3).relative_path == "src/b.cpp",
        "Opening a second tool preserves each visible panel's file target");
  files.Select(Side::Bottom);
  Check(files.Resolve(Side::Bottom, "results", "root", 3).relative_path.empty() &&
        files.Resolve(Side::Left, "history", "root", 3).relative_path == "src/a.cpp",
        "Opening from the rail clears only the corresponding slot");
  Check(files.Resolve(Side::Left, "other", "root", 3).relative_path.empty() &&
        files.Resolve(Side::Left, "history", "different", 3).relative_path.empty() &&
        files.Resolve(Side::Left, "history", "root", 4).relative_path.empty(),
        "A different panel, project, or plugin generation cannot inherit the old file");
}

void MetadataContracts(const hpk::PackageInfo& inspected) {
  Check(inspected.extensions.size() == 8, "Inspect original extensions and optional command metadata");
  folio::ValidateFilePlugin(inspected);
  const auto reject_declaration = [&](std::size_t index, const nlohmann::json& patch) {
    auto package = inspected;
    if (patch.is_null()) {
      package.extensions.push_back(package.extensions[index]);
    } else {
      auto metadata = nlohmann::json::parse(*package.extensions[index].metadata_json);
      metadata.merge_patch(patch);
      package.extensions[index].metadata_json = metadata.dump();
    }
    try { folio::ValidateFilePlugin(package); } catch (const std::exception&) { return; }
    Check(false, "Invalid theme or i18n metadata accepted: " + patch.dump());
  };
  reject_declaration(6, nullptr);
  reject_declaration(6, {{"colors", {{"accent", "#ff112z"}}}});
  reject_declaration(6, {{"colors", {{"paper", nullptr}}}});
  reject_declaration(7, nullptr);
  reject_declaration(7, {{"locales", {{"zh-Hant", {{"heading", "Duplicate tag"}}}}}});
  reject_declaration(7, {{"locales", {{"fr", {{"heading", 23}}}}}});
  for (const auto& patch : nlohmann::json::parse(R"([
      {"id":"invalid id"}, {"title":""}, {"titleZh":"x\ny"}, {"target":"unknown"},
      {"placements":[]}, {"placements":["other"]}, {"placements":["palette","palette"]},
      {"shortcut":"J"}, {"shortcut":"Control+C"}, {"shortcut":"Control+Z"}, {"shortcut":"none"},
      {"shortcut":"Control+Meta+J"}, {"shortcut":"Control+K,Control+J"}, {"shortcut":123},
      {"placements":["tree.context"],"shortcut":"Control+Shift+J"},
      {"target":"window","placements":["tree.context"]}, {"id":"check-window"}
  ])")) {
    auto package = inspected;
    auto metadata = nlohmann::json::parse(*package.extensions[4].metadata_json);
    metadata.merge_patch(patch);
    package.extensions[4].metadata_json = metadata.dump();
    bool rejected = false;
    try { folio::ValidateFilePlugin(package); } catch (const std::exception&) { rejected = true; }
    Check(rejected, "Reject invalid command metadata: " + patch.dump());
  }
  const auto reject_provider = [&](const nlohmann::json& patch, bool duplicate = false) {
    auto package = inspected;
    auto metadata = nlohmann::json::parse(*package.extensions[3].metadata_json);
    metadata.merge_patch(patch);
    package.extensions[3].metadata_json = metadata.dump();
    if (duplicate) package.extensions.push_back(package.extensions[3]);
    bool rejected = false;
    try { folio::ValidateFilePlugin(package); } catch (const std::exception&) { rejected = true; }
    Check(rejected, "Reject malformed or unsupported provider: " + patch.dump());
  };
  reject_provider({{"mode", "write"}});
  reject_provider({{"input", "bytes"}});
  reject_provider({{"placements", {"beside", "replace"}}});
  reject_provider({{"suffixes", {".md", ".MD"}}});
  reject_provider({{"suffixes", {".a..md"}}});
  reject_provider({{"suffixes", {"../bad"}}});
  reject_provider(nlohmann::json::object(), true);
  const auto reject = [&](nlohmann::json metadata, bool duplicate = false) {
    auto package = inspected;
    package.extensions[1].metadata_json = metadata.dump();
    if (duplicate) package.extensions.push_back(package.extensions[1]);
    bool rejected = false;
    try { folio::ValidateFilePlugin(package); } catch (const std::exception&) { rejected = true; }
    Check(rejected, "Reject invalid or duplicate settings metadata before install");
  };
  reject({{"id", "bad id"}, {"title", "Preferences"}});
  reject({{"id", "preferences"}, {"title", "First\nSecond"}});
  reject({{"id", "preferences"}, {"title", "Preferences"}, {"keywords", {""}}});
  reject({{"id", "preferences"}, {"title", "Preferences"}}, true);
  for (const auto& invalid : nlohmann::json::parse(
           R"([null, [], "wrong", {}, {"title":" "}, {"title":"bad\nline"}, {"title":"ok","titleZh":""}])")) {
    auto package = inspected;
    auto panel = nlohmann::json::parse(*package.extensions[2].metadata_json);
    panel["fileCommand"] = invalid;
    package.extensions[2].metadata_json = panel.dump();
    bool rejected = false;
    try { folio::ValidateFilePlugin(package); } catch (const std::exception&) { rejected = true; }
    Check(rejected, "Reject invalid panel command metadata before activation");
  }
  // Existing v1 panels need no fileCommand declaration.
  for (const auto* side : {"left", "right", "bottom", "top", "Bottom", ""}) {
    auto package = inspected;
    package.extensions[2].metadata_json = nlohmann::json{
        {"id", "bottom"}, {"title", "Native bottom panel"}, {"side", side}}.dump();
    bool accepted = true;
    try { folio::ValidateFilePlugin(package); } catch (const std::exception&) { accepted = false; }
    Check(accepted == (std::string_view(side) == "left" || std::string_view(side) == "right" ||
                       std::string_view(side) == "bottom"),
          "Side panel metadata accepts the three declared sides and rejects invalid side values");
  }
}

std::string ShellQuote(std::string_view value) {
  std::string quoted = "'";
  for (const auto c : value) quoted += c == '\'' ? "'\\''" : std::string(1, c);
  return quoted + "'";
}

void Bundle(const File& tool, const File& package, const File& output) {
  const auto command = ShellQuote(tool.Path()) + " bundle " + ShellQuote(package.Path()) +
      " --output " + ShellQuote(output.Path());
  Check(std::system(command.c_str()) == 0, "Create a real native bundle with upstream hpk");
}

Task<void> BundleContracts(std::shared_ptr<hpk::PluginManager> manager, File package, File tool) {
  TemporaryProfile temporary;
  const File root(temporary.path.string());
  const auto bundle = root.Child("native.hpk");
  Bundle(tool, package, bundle);
  const auto inspected = co_await folio::InspectFilePlugin(manager, bundle);
  Check(inspected.approval && inspected.approval->bundle_digest &&
        inspected.target == FREEIDE_PLUGIN_TARGET && inspected.bundle_targets.size() == 1,
        "Native bundle inspection approves its full ZIP and selects the exact host target");
  const auto renamed = root.Child("content-recognized.bin");
  fs::copy_file(bundle.Path(), renamed.Path());
  const auto renamed_inspection = co_await folio::InspectFilePlugin(manager, renamed);
  Check(renamed_inspection.approval == inspected.approval,
        "Bundle recognition uses contents regardless of filename suffix");
  // A ZIP comment changes the exact container while preserving every selected payload byte.
  {
    std::fstream zip(bundle.Path(), std::ios::binary | std::ios::in | std::ios::out);
    zip.seekp(-2, std::ios::end);
    const char comment[] = {1, 0, 'x'};
    zip.write(comment, sizeof(comment));
    Check(static_cast<bool>(zip), "Change only the native ZIP container comment");
  }
  const auto changed = co_await folio::InspectFilePlugin(manager, bundle);
  Check(changed.approval && changed.package.digest == inspected.package.digest &&
        changed.approval->bundle_digest != inspected.approval->bundle_digest,
        "Full bundle approval notices container changes with an unchanged payload");
  bool mismatch = false;
  try {
    co_await manager->InstallPackage(bundle, *inspected.approval, {.mode = hpk::ExecutionMode::InProcess});
  } catch (const hpk::Error& error) { mismatch = error.Code() == hpk::ErrorCode::ApprovalMismatch; }
  Check(mismatch && manager->ListPlugins().empty(), "Reject a changed ZIP before committing installation");

  const auto foreign = root.Child("foreign");
  fs::create_directories(foreign.Path());
  fs::copy_file(package.Child("plugin.so").Path(), foreign.Child("plugin.so").Path());
  PreparePackage(foreign);
  const auto contents = foreign.Child("plugin.json").ReadString();
  Check(contents.Succeeded(), "Read the foreign-target fixture manifest");
  auto manifest = nlohmann::json::parse(contents.Value());
  manifest["target"] = std::string_view(FREEIDE_PLUGIN_TARGET) == "linux-x86_64-gnu" ?
      "linux-aarch64-gnu" : "linux-x86_64-gnu";
  Check(foreign.Child("plugin.json").WriteString(manifest.dump()), "Write the foreign-target fixture");
  const auto foreign_bundle = root.Child("foreign.hpk");
  Bundle(tool, foreign, foreign_bundle);
  bool missing_target = false;
  try { (void)co_await manager->InspectPackage(foreign_bundle); }
  catch (const hpk::Error& error) { missing_target = error.Code() == hpk::ErrorCode::InvalidPackage; }
  Check(missing_target, "Reject a native bundle without the exact host target");
}

struct Fixture {
  explicit Fixture(File directory) : profile(std::move(directory)) {}
  File profile;
  std::shared_ptr<folio::FilePlugins> plugins;
  std::shared_ptr<folio::SettingsStore> preferences = std::make_shared<folio::SettingsStore>(std::nullopt);
  ce::EditorController first;
  ce::EditorController second;
  ce::Document first_document{"alpha"};
  ce::Document second_document{"bravo"};
  State<bool> editors{false};
  std::shared_ptr<folio::EditorStatusSource> left = std::make_shared<folio::EditorStatusSource>();
  std::shared_ptr<folio::EditorStatusSource> right = std::make_shared<folio::EditorStatusSource>();
  State<bool> right_active{false};
  State<bool> settings{false};
  State<bool> bottom{false};
  std::shared_ptr<folio::SettingsStore> theme_preferences;
  TaskScope tasks;
  bool initialized = false;
  bool installed = false;
  bool disabled = false;
  std::string failure;
};
Fixture* fixture = nullptr;

[[huxerui::composable]]
View EditorPane(Fixture* state, bool second) {
  return folio::SourceEditorPane(second ? state->second : state->first, {
      .document = second ? state->second_document : state->first_document,
      .language = "text", .filename = second ? "second.txt" : "first.txt",
      .find = UseState(folio::FindPanelState{}), .focus = UseViewHandle(),
      .active = true, .available = true, .read_only = false, .changed = [](huxerui::codeeditor::DocumentSnapshot) {},
      .status_source = second ? state->right : state->left,
  });
}

[[huxerui::composable]]
View NativeBottom(Fixture* state) {
  const auto mounted = UseState(std::shared_ptr<folio::SidePanelHandle>{});
  Lifecycle([state, mounted] { mounted = state->plugins->CreateSidePanel("freeide.test.native-editor:bottom"); });
  const auto handle = mounted.Get();
  return handle ? View(Scope([handle] { return (*handle)->Content(); })) : View{};
}

[[huxerui::composable]]
View NativeFixture() {
  auto* state = fixture;
  const auto tasks = UseApplicationTaskScope();
  return Column{
      Button("Disable fixture").OnClick([state, tasks] {
        state->plugins->package_work = folio::FilePlugins::PackageWork::Changing;
        tasks.Launch([state]() -> Task<void> {
          try { co_await state->plugins->SetEnabled(plugin_id, false); }
          catch (const std::exception& error) { state->failure = error.what(); }
          state->plugins->package_work = folio::FilePlugins::PackageWork::Idle;
          state->disabled = true;
        });
      }),
      state->editors.Get() ? View(Row{
          EditorPane(state, false).With(Grow()).Key("first-pane"),
          EditorPane(state, true).With(Grow()).Key("second-pane"),
      }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch))) : View{},
      state->settings.Get() ? ProvideEnvironment(Locale::FromLanguageTag(state->preferences->Get().locale),
          folio::PluginSettingsContent(state->plugins, settings_id)) : View{},
      state->bottom.Get() && state->plugins->package_work.Get() == folio::FilePlugins::PackageWork::Idle
          ? NativeBottom(state).With(Frame{.height = 96.0F}) : View{},
      folio::WindowStatusBar(state->right_active.Get() ? state->right : state->left),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));
}

bool InputEnabled(const ce::EditorController& editor) {
  const auto handle = editor.GetSettings();
  const auto settings = handle ? handle->Get() : std::nullopt;
  return settings && settings->text_input_enabled;
}

bool HasCaretShape(const ce::EditorController& editor, ce::CaretShape shape) {
  const auto handle = editor.GetSettings();
  const auto settings = handle ? handle->Get() : std::nullopt;
  return settings && settings->caret_shape == shape;
}

std::string Text(const ce::EditorController& editor) {
  const auto document = editor.GetDocument();
  Check(document.has_value(), "Editor has a mounted document");
  return document->GetText();
}

void FocusEditor(UiTest& ui, const char* pane) {
  const auto bounds = ui.Find(UiSelector::Key(pane)).Find(UiSelector::Key("source-editor")).One().bounds;
  ui.TapAt({bounds.x + bounds.width / 2, bounds.y + bounds.height / 2});
  ui.Pump();
}

TextInputResultCode SendText(UiTest& ui, TextInputCommandKind kind, std::string text) {
  const auto active = ui.ActiveTextInput();
  const auto result = ui.SendTextInput({active ? active->session_id : TextInputSessionId{1},
      {{.kind = kind, .text = std::move(text)}}});
  ui.Pump();
  return result.result_code;
}

void NativeHost(const File& profile, const File& package, const File& tool, const char* resources) {
  TemporaryProfile bundle_directory;
  const File install_source((bundle_directory.path / "fixture.hpk").string());
  std::unique_ptr<Fixture> owner;
  const Application application(NativeFixture, {
      .show_debug_overlay = false,
      .application_hooks = {[&](ApplicationContext& context) {
        owner = std::make_unique<Fixture>(profile);
        fixture = owner.get();
        auto& state = *owner;
        state.tasks = UseApplicationTaskScope();
        state.plugins = std::make_shared<folio::FilePlugins>(profile, state.tasks);
        const auto theme_dir = profile.Child("theme-test");
        Check(theme_dir.CreateDirectories(), "Create theme preferences folder");
        const std::string ocean = "freeide.test.native-editor:ocean";
        folio::SettingsStore saved_theme(theme_dir);
        saved_theme.Set({.theme = ocean});
        state.theme_preferences = std::make_shared<folio::SettingsStore>(theme_dir);
        Check(state.theme_preferences->Get().theme == ocean &&
              state.theme_preferences->CurrentTheme(ThemeBrightness::Light).id == "grove",
              "Restore plugin preference before the catalog is available");
        state.theme_preferences->plugins = state.plugins;
        context.Provide(state.preferences);
        context.Provide(std::make_shared<folio::EditorPluginService>(folio::EditorPluginService{state.plugins}));
        state.tasks.Launch([state = &state, package, tool, install_source]() -> Task<void> {
          try {
            const auto manager = std::shared_ptr<hpk::PluginManager>(state->plugins, &state->plugins->manager);
            PreparePackage(package, true);
            const auto rejected = co_await manager->InspectPackage(package);
            Check(rejected.verification && !rejected.verification->accepted && !rejected.approval,
                  "Host verifier rejects invalid settings metadata without issuing approval");
            bool rejected_install = false;
            try {
              co_await manager->InstallPackage(package, {.digest = rejected.package.digest},
                  {.mode = hpk::ExecutionMode::InProcess});
            } catch (const hpk::Error& error) {
              rejected_install = error.Code() == hpk::ErrorCode::PackageRejected;
            }
            Check(rejected_install && manager->ListPlugins().empty(),
                  "Installation independently rejects invalid metadata without trusting a supplied digest");
            PreparePackage(package);
            const auto inspected = co_await folio::InspectFilePlugin(manager, package);
            Check(inspected.approval.has_value(), "Validated native package receives a complete approval");
            MetadataContracts(inspected.package);
            co_await BundleContracts(manager, package, tool);
            Bundle(tool, package, install_source);
            co_await state->plugins->Initialize();
          } catch (const std::exception& error) { state->failure = error.what(); }
          state->initialized = true;
        });
      }},
  });
  UiTest ui(application, {.viewport = {1000, 640},
      .resource_provider = std::make_shared<folio::test::PackageResources>(resources)});
  auto& state = *owner;
  Wait(ui, [&] { return state.initialized; }, "Initialize the real plugin manager");
  Check(state.failure.empty() && state.plugins->startup_error.empty(),
        "Initialize native contracts: " + state.failure + state.plugins->startup_error);
  Check(state.plugins->Catalog().empty(), "New profile starts with an empty, ready plugin catalog");
  state.editors = true;
  Wait(ui, [&] {
    return state.first.GetDocument() && state.second.GetDocument() &&
        InputEnabled(state.first) && InputEnabled(state.second);
  }, "Open ordinary editors before any plugin is installed");
  ui.Pump();
  Check(HasCaretShape(state.first, ce::CaretShape::Bar) &&
        HasCaretShape(state.second, ce::CaretShape::Bar),
        "Ordinary editors start with a bar caret");
  for (const auto* pane : {"first-pane", "second-pane"}) {
    const auto parent = ui.Find(UiSelector::Key(pane));
    const auto bounds = parent.One().bounds;
    const auto editor = parent.Find(UiSelector::Key("source-editor")).One().bounds;
    const auto status = ui.Find(UiSelector::Key("editor-status-bar")).One().bounds;
    const auto language = ui.Find(UiSelector::Key("status-freeide.language")).One().bounds;
    const auto position = ui.Find(UiSelector::Key("status-freeide.position")).One().bounds;
    Check(language.height > 0 && position.height > 0 &&
          language.y >= status.y && position.y >= status.y &&
          language.y + language.height <= status.y + status.height + 0.5F &&
          position.y + position.height <= status.y + status.height + 0.5F,
          "Built-in language and line/column status remain visible before plugin installation");
    Check(bounds.height > 0 && bounds.y + bounds.height <= 640.5F && status.height >= 25.0F &&
          status.y >= editor.y + editor.height - 0.5F &&
          status.y >= bounds.y + bounds.height - 0.5F && status.width >= 999.5F &&
          std::abs(status.y + status.height - 640.0F) <= 0.5F,
          "One full-width footer stays below both editors at the window edge");
  }
  Check(!ui.Find(UiSelector::Key("status-freeide.test.native-editor:mode")).Exists(),
        "Empty catalog mounts contain no plugin status items");
  // Keep the editor and its empty mount alive throughout the catalog change.
  // Installing before mounting cannot catch a stale empty EditorPluginMount.
  const auto catalog_revision = state.plugins->revision.Get();
  state.tasks.Launch([state = &state, package, tool, install_source]() -> Task<void> {
    try {
      const auto manager = std::shared_ptr<hpk::PluginManager>(state->plugins, &state->plugins->manager);
      const auto inspected = co_await folio::InspectFilePlugin(manager, install_source);
      Check(inspected.approval && inspected.approval->bundle_digest,
            "Installation requires the inspected native bundle approval");
      co_await state->plugins->Install(install_source, *inspected.approval, std::nullopt);
      Check(Events(state->profile).empty(), "Catalog and metadata refresh leave native factories lazy");
    } catch (const std::exception& error) { state->failure = error.what(); }
    state->installed = true;
  });
  Wait(ui, [&] { return state.installed; }, "Inspect and install the native package asynchronously");
  Check(state.failure.empty(), "Install the approved native package: " + state.failure);
  Check(state.plugins->ready.Get() && state.plugins->revision.Get() > catalog_revision,
        "Installing refreshes the catalog while it remains ready");
  const std::string ocean = "freeide.test.native-editor:ocean";
  const auto locale = Locale::FromLanguageTag("zh-Hant-TW");
  const auto strings = state.plugins->Translations(settings_id, locale);
  Check(strings.Translate("heading") == "外掛設定" && strings.Translate("missing", "default") == "default" &&
        strings.Translate("missing") == "missing" && state.plugins->Label(ocean, "theme", locale, "Ocean") == "海洋",
        "Translations fall back per key across script, language, literal and key");
  Check(state.plugins->Label("freeide.test.native-editor:check-window", "command",
        Locale::FromLanguageTag("fr-CA"), "Fallback") == "Vérifier la fenêtre" &&
        !state.plugins->Translations("different:preferences", locale).catalog, "Translations are package scoped");
  auto& themes = *state.theme_preferences;
  const auto& active_theme = themes.CurrentTheme(ThemeBrightness::Light);
  Check(active_theme.id == ocean && active_theme.brightness == ThemeBrightness::Dark &&
        active_theme.colors.primary == Color::Rgba32(0x81cfffff), "Apply native theme colors");
  const auto& panels = state.plugins->SidePanels();
  Check(panels.size() == 1 && panels.front().id == "freeide.test.native-editor:bottom" &&
        panels.front().side == freeide::plugins::SidePanelSide::Bottom,
        "Bottom metadata registers a bottom panel in the native catalog");
  Check(panels.front().file_command && panels.front().file_command->Label(false) == "Inspect project file" &&
        panels.front().file_command->Label(true) == "查看项目文件",
        "The host can enumerate localized file commands without constructing the plugin view");
  Check(Count(Events(profile), "bottom-create\n") == 0, "Bottom factories remain lazy until mounted");
  const auto& pages = state.plugins->SettingsPages();
  Check(pages.size() == 1 && pages[0].id == settings_id && pages[0].title == "Native editor preferences" &&
        pages[0].keywords == std::vector<std::string>{"modal", "typing"}, "Register settings page metadata");
  Check(!state.plugins->CreateSettingsPage("unknown:page"), "Unknown settings pages do not activate plugins");
  const auto matches = state.plugins->ProvidersFor("Docs.Guide.MD");
  Check(matches.size() == 1 && matches.front().id == "freeide.test.native-editor:preview" &&
        state.plugins->ProvidersFor("Docs.md").empty(), "Match the full normalized suffix, not its final component");
  const auto& preview_id = matches.front().id;
  const auto generation = state.plugins->revision.Get();
  using namespace freeide::plugins;
  const auto windows = state.plugins->CommandsFor(CommandOrigin::FileMenu, false);
  const folio::KeyCombination chord{Key::J, {.shift = true, .control = true}};
  const auto file_command = "freeide.test.native-editor:check-file";
  const auto defaults = folio::ResolveShortcuts({});
  const auto user = folio::ResolveShortcuts({{"folio.save", {chord}}});
  folio::SuggestedShortcuts suggestions;
  suggestions.Add(chord, "a:open");
  suggestions.Add(chord, "b:open");
  Check(suggestions.Owner(chord, defaults).empty(), "Neither conflicting command wins");
  suggestions.Add(chord, "c:open");
  Check(suggestions.Owner(chord, defaults).empty(), "A third claim cannot revive a conflicting shortcut");
  suggestions = {};
  suggestions.Add(chord, "b:open");
  Check(suggestions.Owner(chord, defaults) == "b:open" && suggestions.Owner(chord, user).empty(),
        "Rebuilding restores a sole suggestion without overriding the user");
  const folio::KeyCombination save{Key::S, {.control = true}};
  suggestions.Add(save, "b:save");
  Check(suggestions.Owner(save, defaults).empty(), "A host default remains authoritative");
  Check(state.plugins->ShortcutOwner(chord, defaults) == file_command &&
        state.plugins->ShortcutFor(file_command, defaults) == chord, "Resolve a suggested key without activating code");
  Check(state.plugins->ShortcutOwner(chord, user).empty() && !state.plugins->ShortcutFor(file_command, user),
        "A user's live binding suppresses both plugin dispatch and shortcut hints");
  Check(windows.size() == 1 && state.plugins->CommandsFor(CommandOrigin::Palette, false).empty() &&
        state.plugins->CommandsFor(CommandOrigin::Palette, true).size() == 1, "Filter commands by origin and target");
  CommandRequest request{windows.front().id, "fixture", CommandOrigin::FileMenu, {}, {}};
  Check(state.plugins->ExecuteCommand(request, catalog_revision).outcome == CommandOutcome::Unavailable,
        "Reject a stale command generation");
  request.project.name = "unrelated";
  Check(state.plugins->ExecuteCommand(request, generation).outcome == CommandOutcome::Unavailable &&
        !Count(Events(profile), "command-create\n"), "Window commands must not receive a project");
  request.project = {};
  Check(state.plugins->ExecuteCommand(request, generation).outcome == CommandOutcome::Completed &&
        Count(Events(profile), "command-create\n") == 1 && Count(Events(profile), "command-destroy\n") == 1,
        "An explicit dispatch invokes one short-lived command provider: " + Events(profile));
  Check(!state.plugins->CreateProvider(preview_id, "other.pdf", generation) &&
        !state.plugins->CreateProvider(preview_id, "notes.txt", catalog_revision) &&
        !state.plugins->CreateProvider("unknown:preview", "notes.txt", generation) &&
        Count(Events(profile), "preview-create\n") == 0, "Reject unsupported and stale requests before activation");
  {
    const auto handle = state.plugins->CreateProvider(preview_id, "notes.txt", generation);
    Check(handle && Count(Events(profile), "preview-create\n") == 1,
          "A valid explicit request creates one real native provider");
  }
  Check(Count(Events(profile), "preview-destroy\n") == 1, "Releasing the provider releases the native instance");

  Wait(ui, [&] {
    if (!state.plugins->startup_error.empty()) throw std::runtime_error("Editor activation: " + state.plugins->startup_error);
    return state.first.GetDocument() && state.second.GetDocument() &&
        !InputEnabled(state.first) && !InputEnabled(state.second);
  }, "Attach two native editor extension instances");
  Check(Count(Events(profile), "activate\n") == 1 && Count(Events(profile), "settings-create\n") == 0,
        "Two editor mounts share one activation without creating settings");
  ui.Pump();
  const auto mode_items = ui.Find(UiSelector::Key("status-freeide.test.native-editor:mode"));
  Check(mode_items.Count() == 1 && ui.Find(UiSelector::Text("FIXTURE NORMAL")).Count() == 1,
        "Only the active editor contributes a mode to the window footer");
  const auto initial_attaches = Count(Events(profile), "attach\n");
  for (int i = 0; i < 4; ++i) ui.Pump(16ms);
  Check(initial_attaches == 2 && Count(Events(profile), "attach\n") == initial_attaches,
        "Mount state recomposition does not repeatedly attach plugin instances");
  Check(HasCaretShape(state.first, ce::CaretShape::Block) &&
        HasCaretShape(state.second, ce::CaretShape::Block),
        "Both plugin editors keep their block carets across recomposition");
  mode_items.Tap();
  ui.Pump();
  Check(InputEnabled(state.first) && Count(Events(profile), "status-mode-activate\n") == 1,
        "A registered status action invokes the native plugin: input="+std::to_string(InputEnabled(state.first))+" events="+Events(profile));
  Check(HasCaretShape(state.first, ce::CaretShape::Underline) &&
        HasCaretShape(state.second, ce::CaretShape::Block),
        "A non-key plugin action changes only its editor's caret");
  auto preferences = state.preferences->Get();
  preferences.editor.text_size = 19;
  state.preferences->Set(std::move(preferences));
  ui.Pump();
  const auto editor_settings = state.first.GetSettings();
  const auto changed_settings = editor_settings ? editor_settings->Get() : std::nullopt;
  Check(changed_settings && changed_settings->editor_text_size == 19.0F &&
        HasCaretShape(state.first, ce::CaretShape::Underline) &&
        HasCaretShape(state.second, ce::CaretShape::Block),
        "Applying new editor settings preserves both active caret overrides");

  mode_items.Tap();
  ui.Pump();
  Check(!InputEnabled(state.first), "Registered status mode returns to Normal");
  Check(HasCaretShape(state.first, ce::CaretShape::Block), "Normal status restores the block caret");
  FocusEditor(ui, "first-pane");
  Check(state.first.GotoPosition({0, 2}), "Position first editor for modal movement");
  ui.Pump();
  const auto initial = Text(state.first);
  Check(SendText(ui, TextInputCommandKind::CommitText, "blocked") != TextInputResultCode::Ok &&
        SendText(ui, TextInputCommandKind::UpdateComposition, "blocked-ime") != TextInputResultCode::Ok &&
        Text(state.first) == initial && !state.first.IsComposing(), "Normal mode rejects native commit and composition");
  Check(ui.SendKey({.key = Key::Q, .text = "q"}), "Unknown printable Normal keys are consumed");
  ui.Pump();
  Check(Text(state.first) == initial, "Consumed printable keys do not edit the document");
  ui.PressKey(Key::H);
  Check(state.first.GetCursorPosition()->column == 1, "Native extension moves the real editor cursor");
  Check(ui.SendKey({.key = Key::I, .text = "i"}), "Insert mode entry is consumed");
  ui.Pump();
  Check(InputEnabled(state.first) && !InputEnabled(state.second) && Text(state.first) == initial &&
        ui.Find(UiSelector::Text("FIXTURE INSERT")).Count() == 1 &&
        !ui.Find(UiSelector::Text("FIXTURE NORMAL")).Exists(),
        "Only the first editor's Insert status is visible");
  state.right_active = true;
  ui.Pump();
  Check(mode_items.Count() == 1 && ui.Find(UiSelector::Text("FIXTURE NORMAL")).Exists(),
        "Switching panes replaces the footer with the second editor's status");
  state.right_active = false;
  ui.Pump();
  Check(HasCaretShape(state.first, ce::CaretShape::Underline) &&
        HasCaretShape(state.second, ce::CaretShape::Block),
        "Switching active panes preserves each caret override");
  Check(SendText(ui, TextInputCommandKind::CommitText, "X") == TextInputResultCode::Ok &&
        Text(state.first) == "aXlpha", "Insert typing reaches the native text client exactly once");
  ui.PressKey(Key::Escape);
  Check(!InputEnabled(state.first) && ui.Find(UiSelector::Text("FIXTURE NORMAL")).Count() == 1 &&
        !ui.Find(UiSelector::Text("FIXTURE INSERT")).Exists(),
        "Escape restores Normal mode status and native text admission");
  Check(HasCaretShape(state.first, ce::CaretShape::Block), "Escape restores the block caret");
  Check(SendText(ui, TextInputCommandKind::CommitText, "blocked") != TextInputResultCode::Ok,
        "Native text admission closes again after Escape");

  state.right_active = true;
  FocusEditor(ui, "second-pane");
  ui.PressKey(Key::I);
  Check(InputEnabled(state.second) && !InputEnabled(state.first), "Second editor owns independent modal state");
  Check(state.second.GotoPosition({0, 0}), "Position second editor");
  Check(SendText(ui, TextInputCommandKind::CommitText, "Y") == TextInputResultCode::Ok &&
        Text(state.second) == "Ybravo" && Text(state.first) == "aXlpha", "Typing stays in the focused editor");
  ui.PressKey(Key::Escape);

  state.plugins->Refresh();
  Wait(ui, [&] { return Count(Events(profile), "attach\n") == initial_attaches + 2; },
       "A later catalog revision replaces both live editor mounts");
  Check(Count(Events(profile), "detach-inert\n") == initial_attaches &&
        Count(Events(profile), "editor-destroy\n") == initial_attaches &&
        Text(state.first) == "aXlpha" && Text(state.second) == "Ybravo" &&
        ui.Find(UiSelector::Text("FIXTURE NORMAL")).Count() == 1,
        "Catalog replacement detaches old sessions exactly once and preserves editor documents");

  state.settings = true;
  Wait(ui, [&] { return ui.Find(UiSelector::Key("fixture-settings-field")).Exists(); }, "Lazily mount native settings view");
  Check(ui.Find(UiSelector::Text("插件资源设置")).Exists() &&
        Count(Events(profile), "settings-create\n") == 1, "Settings Content comes from a real native SettingsPage");
  const auto field = ui.Find(UiSelector::Key("fixture-settings-field"));
  const auto apply = ui.Find(UiSelector::Key("fixture-apply"));
  Check(!apply.One().enabled, "The SDK Apply control rejects an invalid empty draft");
  field.Tap();
  const auto keys_before_settings = Count(Events(profile), "key\n");
  ui.PressKey(Key::I);
  Check(SendText(ui, TextInputCommandKind::UpdateComposition, "preedit") == TextInputResultCode::Ok &&
        !apply.One().enabled && ui.Find(UiSelector::Text("No applied preference")).Exists(),
        "A valid-looking IME preedit is never eligible for Apply");
  Check(SendText(ui, TextInputCommandKind::CommitText, "i preference") == TextInputResultCode::Ok &&
        field.One().value == "i preference" && apply.One().enabled,
        "A focused settings text field types normally while both source editors are Normal");
  auto english = state.preferences->Get();
  english.locale = "en";
  state.preferences->Set(std::move(english));
  ui.Pump();
  Check(ui.Find(UiSelector::Text("Native fixture settings")).Exists() && field.One().value == "i preference" &&
        Count(Events(profile), "settings-create\n") == 1, "Plugin resources follow the locale without losing the draft");
  Check(ui.Find(UiSelector::Text("No applied preference")).Exists(), "Editing does not implicitly commit");
  apply.Tap();
  ui.Pump();
  Check(ui.Find(UiSelector::Text("i preference")).Exists(), "Apply receives the latest committed input");
  field.Tap();
  field.ReplaceText(std::string(33, 'a'));
  Check(!apply.One().enabled && ui.Find(UiSelector::Text("i preference")).Exists(),
        "An invalid replacement cannot overwrite an applied preference");
  Check(Count(Events(profile), "key\n") == keys_before_settings && !InputEnabled(state.first) &&
        !InputEnabled(state.second), "Settings input never reaches editor extension key handlers");

  state.bottom = true;
  Wait(ui, [&] { return ui.Find(UiSelector::Key("fixture-bottom-body")).Exists(); },
       "Mount a real native bottom SidePanel view");
  const auto footer = ui.Find(UiSelector::Key("editor-status-bar")).One().bounds;
  const auto bottom = ui.Find(UiSelector::Key("fixture-bottom-body")).One().bounds;
  Check(footer.y >= bottom.y + bottom.height - 0.5F, "The tool panel stays above the window footer");
  Check(Count(Events(profile), "bottom-create\n") == 1, "Opening the bottom panel creates one native instance");
  const auto attached = Count(Events(profile), "attach\n");
  ui.Find(UiSelector::Text("Disable fixture")).Tap();
  Wait(ui, [&] { return state.disabled; }, "Disable after live views and handles release");
  Check(state.failure.empty(), "Live native disable completes: " + state.failure);
  Check(state.plugins->Themes().empty() && themes.CurrentTheme(ThemeBrightness::Dark).id == "evergreen" &&
        !state.plugins->Translations(settings_id, locale).catalog && strings.Translate("heading") == "外掛設定",
        "Disable releases theme and translations while existing snapshots stay valid");
  const auto stopped = Events(profile);
  Check(!ui.Find(UiSelector::Key("fixture-settings-field")).Exists(), "Changing package work unmounts native settings");
  Check(Count(stopped, "detach-inert\n") == attached && stopped.find("detach-live-session") == std::string::npos,
        "Every native editor detaches after its host session becomes inert");
  Check(!ui.Find(UiSelector::Key("fixture-bottom-body")).Exists() &&
        Count(stopped, "bottom-destroy\n") == 1 &&
        stopped.find("bottom-destroy\n") < stopped.find("deactivate\n"),
        "Native bottom content and handle release before package deactivation");
  Check(stopped.find("settings-destroy\n") < stopped.find("deactivate\n") &&
        stopped.rfind("editor-destroy\n") < stopped.find("deactivate\n"),
        "All native views and editor handles are destroyed before deactivation");
  Check(InputEnabled(state.first) && InputEnabled(state.second) && state.plugins->SettingsPages().empty() &&
        state.plugins->CreateEditorExtensions().empty() && !state.plugins->CreateSettingsPage(settings_id),
        "Disabled plugin restores ordinary input and removes its factories");
  Check(state.plugins->ShortcutOwner(chord, defaults).empty() && !state.plugins->ShortcutFor(file_command, defaults),
        "Disabling an extension releases its suggested key");
  Check(state.plugins->CommandsFor(CommandOrigin::FileMenu, false).empty() &&
        state.plugins->ExecuteCommand(request, generation).outcome == CommandOutcome::Unavailable,
        "Disabled commands cannot be reactivated by a retained request");
  Check(state.plugins->ProvidersFor("notes.txt").empty() &&
        !state.plugins->CreateProvider(preview_id, "notes.txt", state.plugins->revision.Get()),
        "A disabled plugin cannot provide a preview");
  Check(HasCaretShape(state.first, ce::CaretShape::Bar) &&
        HasCaretShape(state.second, ce::CaretShape::Bar) &&
        stopped.find("caret-set-failed") == std::string::npos,
        "Disable releases all caret overrides without failed live updates");
  FocusEditor(ui, "first-pane");
  Check(state.first.GotoPosition({0, 0}), "Position ordinary editor after plugin disable");
  Check(SendText(ui, TextInputCommandKind::CommitText, "Z") == TextInputResultCode::Ok &&
        Text(state.first) == "ZaXlpha", "Typing continues in the same editor after native plugin disable");
  ui.PressKey(Key::I);
  ui.Pump();
  Check(Events(profile) == stopped, "No extension callbacks run after native deactivation");
  bool removed = false;
  state.plugins->package_work = folio::FilePlugins::PackageWork::Changing;
  state.tasks.Launch([&]() -> Task<void> {
    try {
      co_await state.plugins->SetEnabled(plugin_id, true);
      Check(themes.CurrentTheme(ThemeBrightness::Light).id == ocean, "Re-enable restores the preferred theme");
      co_await state.plugins->Uninstall(plugin_id, state.plugins->Catalog().front().package.digest);
    } catch (const std::exception& error) { state.failure = error.what(); }
    removed = true;
  });
  Wait(ui, [&] { return removed; }, "Uninstall theme fixture");
  Check(state.failure.empty() && state.plugins->Catalog().empty() && state.plugins->Themes().empty() &&
        !state.plugins->Translations(settings_id, locale).catalog, "Remove theme and translations: " + state.failure);
  fixture = nullptr;
}

void FileCommandFlow(const File& package, const File& tool, const char* resources) {
  TemporaryProfile storage;
  const File data(storage.path.string());
  Check(data.Child("settings.cfg").WriteString("locale=en\n"),
        "Use the English UI for file-command text assertions");
  const auto root = data.Child("Project");
  const auto document = root.Child("notes.txt");
  Check(root.CreateDirectories() && document.WriteString("sample"), "Create the project file for command routing");
  Check(root.Child("other.txt").WriteString("other"), "Create an unopened file next to the active document");
  const auto bundle = data.Child("fixture.hpk");
  PreparePackage(package);
  Bundle(tool, package, bundle);
  std::shared_ptr<folio::FilePlugins> plugins;
  TaskScope tasks;
  const Application application(App, {.show_debug_overlay = false,
      .application_hooks = {[&](ApplicationContext& context) {
        auto store = std::make_shared<folio::WorkspaceStore>(std::nullopt);
        store->Set({.active_window = "files", .windows = {{.id = "files"}},
                    .recent = {{"root", "Project", {root.Path(), true}, folio::RecentKind::Folder}}});
        folio::InstallFolioWithWorkspace(context, std::move(store), data);
        tasks = UseApplicationTaskScope();
      }},
      .window_hooks = {folio::InstallWorkbench, [&](WindowContext&) {
        plugins = UseService<folio::EditorPluginService>()->plugins;
      }}});
  UiTest ui(application, {.viewport = {1100, 740},
      .resource_provider = std::make_shared<folio::test::PackageResources>(resources)});
  Wait(ui, [&] { return plugins && plugins->ready.Get(); }, "Initialize workbench plugin catalog");
  const auto project = ui.FindSemantics(UiSemanticSelector::Label("Project"));
  Wait(ui, [&] { return project.Exists(); }, "Show recent project");
  project.PerformSemanticAction({SemanticActionKind::Activate, {}});
  const auto file = ui.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::TreeItem),
      UiSemanticSelector::Label("notes.txt")));
  Wait(ui, [&] { return file.Exists(); }, "Expand project tree");
  file.PerformSemanticAction({SemanticActionKind::Activate, {}});
  Wait(ui, [&] { return ui.Find(UiSelector::Key("source-editor")).Exists(); }, "Open a project file");

  const auto command = ui.Find(UiSelector::Key("palette-freeide.test.native-editor:bottom:file"));
  const auto search = ui.Find(UiSelector::Key("palette-query"));
  const auto open_palette = [&] {
    ui.PressKey(Key::P, {.shift = true, .control = true});
    Wait(ui, [&] { return search.Exists(); }, "Open workbench command palette");
    search.ReplaceText("Inspect project file");
    ui.Pump();
  };
  open_palette();
  Check(!command.Exists(), "An uninstalled panel contributes no commands");
  ui.PressKey(Key::Escape);
  Wait(ui, [&] { return !search.Exists(); }, "Dismiss empty command search");
  std::string error;
  bool done = false;
  tasks.Launch([&]() -> Task<void> {
    try {
      const auto manager = std::shared_ptr<hpk::PluginManager>(plugins, &plugins->manager);
      const auto inspection = co_await folio::InspectFilePlugin(manager, bundle);
      Check(inspection.approval.has_value(), "Inspect command fixture");
      co_await plugins->Install(bundle, *inspection.approval, std::nullopt);
    } catch (const std::exception& failure) { error = failure.what(); }
    done = true;
  });
  Wait(ui, [&] { return done; }, "Install command fixture");
  Check(error.empty(), "Install command fixture: " + error);
  const auto profile = data.Child("plugins");
  ui.Find(UiSelector::Key("file-menu")).Tap();
  ui.Find(UiSelector::Text("Check active window")).Tap();
  Wait(ui, [&] { return Count(Events(profile), "invoke:freeide.test.native-editor:check-window::\n") == 1; },
       "A window command receives no file or project even with an editor open");
  open_palette();
  search.ReplaceText("Check selected resource");
  Check(Count(Events(profile), "command-create\n") == 1, "Searching a command does not activate its factory");
  const KeyModifiers shortcut{.shift = true, .control = true};
  Check(ui.Find(UiSelector::Text(folio::ShortcutLabel({Key::J, shortcut}))).Exists(),
        "The palette displays the resolved plugin binding");
  ui.Find(UiSelector::Key("palette-freeide.test.native-editor:check-file")).Tap();
  Wait(ui, [&] { return Count(Events(profile), "invoke:freeide.test.native-editor:check-file:Project:notes.txt\n") == 1; },
       "Palette command receives the actual selected project file once");
  const auto count_file = [&] {
    return Count(Events(profile), "invoke:freeide.test.native-editor:check-file:Project:notes.txt\n");
  };
  ui.Find(UiSelector::Key("source-editor")).Tap();
  ui.Pump();
  ui.PressKey(Key::J, shortcut);
  Check(count_file() == 2, "A shortcut routes once to the selected source file");
  ui.SendKey({.key = Key::J, .modifiers = shortcut, .repeat = true});
  ui.Pump();
  Check(count_file() == 2, "Held keys never re-execute plugin commands");
  open_palette();
  ui.PressKey(Key::J, shortcut);
  Check(count_file() == 2, "Palette input must not invoke a source editor shortcut");
  Wait(ui, [&] { return command.Exists(); }, "Discover file command after live installation");
  Check(!ui.Find(UiSelector::Key("fixture-bottom-body")).Exists(), "Searching does not open a panel");
  command.Tap();
  Wait(ui, [&] { return ui.Find(UiSelector::Text("Project:notes.txt")).Exists(); },
       "The native panel receives the selected project and relative file after dismissal");

  const auto invoke_menu = [&](Rect bounds, const char* label = "Inspect project file") {
    const Point point{bounds.x + bounds.width / 2, bounds.y + bounds.height / 2};
    for (const auto phase : {PointerEventType::Down, PointerEventType::Up}) {
      ui.SendPointer({.type = phase, .pointer_id = 23, .position = point, .device_kind = PointerDeviceKind::Mouse,
                      .changed_button = PointerButton::Secondary,
                      .pressed_buttons = phase == PointerEventType::Down ? PointerButton::Secondary : PointerButton::None});
    }
    const auto item = ui.Find(UiSelector::Text(label));
    Wait(ui, [&] { return item.Exists(); }, "Open a file command from the context menu");
    item.Tap();
    Wait(ui, [&] { return !item.Exists(); }, "Dismiss the file context menu");
  };
  const auto other = ui.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::TreeItem),
      UiSemanticSelector::Label("other.txt")));
  const auto bounds = other.One().bounds.Intersection(ui.Find(UiSelector::Key("file-tree-viewport")).One().visible_bounds);
  invoke_menu(bounds, "Check selected resource");
  Wait(ui, [&] { return Count(Events(profile), "invoke:freeide.test.native-editor:check-file:Project:other.txt\n") == 1; },
       "Tree command receives the unopened resource instead of the active document");
  invoke_menu(bounds);
  Wait(ui, [&] { return ui.Find(UiSelector::Text("Project:other.txt")).Exists(); },
       "The tree uses the clicked file rather than the selected editor");
  const auto editor = ui.FindSemantics(UiSemanticSelector::Identifier("article-editor"));
  Check(editor.One().value == "sample", "The file command must not open or modify a second document");
  const auto tab = ui.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::Tab),
      UiSemanticSelector::Label("notes.txt")));
  if (tab.Exists()) {
    invoke_menu(tab.One().bounds);
  } else {
    Check(ui.FindSemantics(UiSemanticSelector::Identifier("document-switcher")).Exists(),
          "A single-window host exposes the document switcher instead of desktop tabs");
    ui.Find(UiSelector::Key("file-menu")).Tap();
    ui.Find(UiSelector::Text("Inspect project file")).Tap();
  }
  Wait(ui, [&] { return ui.Find(UiSelector::Text("Project:notes.txt")).Exists(); },
       "The document command restores the original document target");

  const auto open_preview = [&] {
    ui.Find(UiSelector::Key("file-menu")).Tap();
    ui.Find(UiSelector::Text("Fixture preview")).Tap();
    Wait(ui, [&] { return ui.Find(UiSelector::Key("fixture-preview")).Exists(); }, "Mount the preview beside source");
  };
  const auto type_source = [&](std::string text) {
    ui.Find(UiSelector::Key("source-editor")).Tap();
    ui.PressKey(Key::I);
    Check(SendText(ui, TextInputCommandKind::CommitText, std::move(text)) == TextInputResultCode::Ok,
          "Commit real source input while a provider is installed");
  };
  const auto preview_matches = [&] {
    return ui.Find(UiSelector::Text("notes.txt:" + editor.One().value)).Exists();
  };
  type_source("1");
  const auto before_preview = editor.One().value;
  Check(before_preview != "sample" && document.ReadString().Value() == "sample", "The edit is in memory only");
  open_preview();
  Wait(ui, preview_matches, "The initial preview includes unsaved source text");
  type_source("2");
  Wait(ui, preview_matches, "The open preview follows committed edits");
  Check(editor.One().value != before_preview, "Typing changes the source while previewing");
  ui.Find(UiSelector::Key("fixture-preview")).Tap();
  const auto notice = ui.Find(UiSelector::Text("Fixture preview error"));
  Wait(ui, [&] { return notice.Exists(); }, "The preview can report an error through the window notification service");
  ui.Find(UiSelector::Key("close-editor-preview")).Tap();
  Wait(ui, [&] { return !ui.Find(UiSelector::Key("fixture-preview")).Exists(); }, "Close only the preview");
  Check(notice.Exists(), "The host retains the error after unmounting its preview");
  ui.Find(UiSelector::Key("notification-close-1")).Tap();
  Wait(ui, [&] { return !notice.Exists(); }, "Dismiss the notification after the preview is gone");
  ui.Find(UiSelector::Key("source-editor")).Tap();
  ui.PressKey(Key::Z, {.control = true});
  Wait(ui, [&] { return editor.One().value == before_preview; }, "Closing a preview preserves source undo");
  open_preview();
  Wait(ui, preview_matches, "A reopened preview starts with the current revision");
  done = false;
  plugins->package_work = folio::FilePlugins::PackageWork::Changing;
  tasks.Launch([&]() -> Task<void> {
    try { co_await plugins->SetEnabled(plugin_id, false); }
    catch (const std::exception& failure) { error = failure.what(); }
    plugins->package_work = folio::FilePlugins::PackageWork::Idle;
    done = true;
  });
  Wait(ui, [&] { return done; }, "Disable the active provider");
  Check(error.empty() && !ui.Find(UiSelector::Key("fixture-bottom-body")).Exists(),
        "Disabling the provider releases its view: " + error);
  Check(!ui.Find(UiSelector::Key("fixture-preview")).Exists() && editor.One().value == before_preview &&
        document.ReadString().Value() == "sample", "Disable preserves unsaved source and original disk contents");
  ui.Find(UiSelector::Key("source-editor")).Tap();
  ui.PressKey(Key::J, shortcut);
  Check(count_file() == 2, "A removed plugin cannot receive shortcuts");
  open_palette();
  Check(!command.Exists(), "A disabled plugin leaves no file command behind");
  ui.PressKey(Key::Escape);
}

// Exercise the independently built plugin, not a renderer linked into the host.
void PreviewFlow(const File& package, const File& tool, const char* resources, bool svg, bool tools) {
  TemporaryProfile storage;
  const File data(storage.path.string());
  const auto document = data.Child(tools ? "Example.cpp" : svg ? "Drawing.SVG" : "Readme.MD");
  const auto bundle = data.Child("preview.hpk");
  const std::string original = tools ? "int main(){ return no_such_symbol_6789; }" : svg
      ? "<svg viewBox='0 0 32 32'>\n<!--🌲--><rect width='32' height='32' fill='red'/><circle id='点' r='3'/></svg>"
      : "# Disk";
  // The tools fixture must stay above CodeEditor’s default 8 MiB cutoff through attach and restart.
  std::string disk = original;
  if (tools) {
    const std::string padding = "\n//" + std::string(125, ' ');
    while (disk.size() <= 8 * 1024 * 1024) disk += padding;
  }
  Check(document.WriteString(disk), "Create preview document");
  Bundle(tool, package, bundle);

  std::shared_ptr<folio::FilePlugins> plugins;
  TaskScope tasks;
  const Application application(App, {.show_debug_overlay = false,
      .application_hooks = {[&](ApplicationContext& context) {
        auto store = std::make_shared<folio::WorkspaceStore>(std::nullopt);
        store->Set({.active_window = "preview", .windows = {{.id = "preview",
            .tabs = {{.id = 1, .name = document.Name(), .location = {document.Path(), true}}}, .selected = 1}}});
        folio::InstallFolioWithWorkspace(context, std::move(store), data);
        tasks = UseApplicationTaskScope();
      }},
      .window_hooks = {folio::InstallWorkbench, [&](WindowContext&) {
        plugins = UseService<folio::EditorPluginService>()->plugins;
      }}});
  UiTest ui(application, {.viewport = {1120, 740},
      .resource_provider = std::make_shared<folio::test::PackageResources>(resources)});
  const auto source = ui.Find(UiSelector::Key("source-editor"));
  const auto editor = ui.FindSemantics(UiSemanticSelector::Identifier("article-editor"));
  const auto preview = ui.Find(UiSelector::Key(svg ? "svg-image" : "markdown-content"));
  // Large files need not expose their contents to accessibility. The diagnostic
  // below verifies that clangd received the source from the editor.
  Wait(ui, [&] { return plugins && plugins->ready.Get() && editor.Exists() && (tools || editor.One().value == original); },
       "Open the original file with no plugin installed");
  const auto full_width = source.One().visible_bounds.width;
  const auto replace = [&](const std::string& text) {
    if (!ui.ActiveTextInput()) source.Tap();
    Wait(ui, [&] { return ui.ActiveTextInput().has_value(); }, "Focus the source editor");
    ui.PressKey(Key::A, {.control = true});
    Check(SendText(ui, TextInputCommandKind::CommitText, text) == TextInputResultCode::Ok,
          "Commit the source edit");
    Wait(ui, [&] { return editor.One().value == text; }, "Apply the edit in CodeEditor");
  };
  if (!svg && !tools) replace("# Unsaved");
  bool done = false;
  std::string error;
  tasks.Launch([&]() -> Task<void> {
    try {
      const auto manager = std::shared_ptr<hpk::PluginManager>(plugins, &plugins->manager);
      const auto inspected = co_await folio::InspectFilePlugin(manager, bundle);
      Check(inspected.approval.has_value(), "Inspect the standalone preview package");
      co_await plugins->Install(bundle, *inspected.approval, std::nullopt);
    } catch (const std::exception& e) { error = e.what(); }
    done = true;
  });
  Wait(ui, [&] { return done; }, "Install the standalone preview provider");
  Check(error.empty(), "Install preview provider: " + error);
  Check(!preview.Exists() && source.One().visible_bounds.width == full_width,
        "Installation alone must not occupy space or replace the active editor");
  if (tools) {
    const auto activity = ui.Find(UiSelector::Key("status-omnifile.lsp:activity"));
    const auto panel = ui.Find(UiSelector::Key("service-panel"));
    const auto toggle = ui.Find(UiSelector::Key("service-toggle"));
    const auto running = ui.Find(UiSelector::Key("service-running"));
    const auto detail = ui.Find(UiSelector::Key("service-detail"));
    Wait(ui, [&] { return activity.Exists() && ui.Find(UiSelector::Text("LSP")).Exists(); },
         "Show the LSP entry without the server name");
    Check(!ui.Find(UiSelector::Text("clangd")).Exists(), "Keep server names inside the panel");
    activity.Tap();
    Wait(ui, [&] { return panel.Exists() && ui.Find(UiSelector::Text("clangd")).Exists() &&
                           running.Exists() && detail.Exists(); }, "Show the running server and diagnostic");
    const auto service = ui.FindSemantics(UiSemanticSelector::Identifier("status-omnifile.lsp:activity"));
    const auto running_label = service.One().value;
    Check(running_label.starts_with("clangd") && service.One().hint.find("no_such_symbol_6789") != std::string::npos, "Announce the server and diagnostic");
    toggle.Tap();
    Wait(ui, [&] { return ui.Find(UiSelector::Key("service-stopped")).Exists(); }, "Stop tools on a large file");
    toggle.Tap();
    Wait(ui, [&] { return ui.Find(UiSelector::Key("service-spinner")).Exists(); }, "Animate server initialization");
    Wait(ui, [&] { return running.Exists() && detail.Exists() && !ui.Find(UiSelector::Key("service-spinner")).Exists(); },
         "Refresh the open panel after restarting tools on a large file");
    ui.PressKey(Key::Escape);
    Wait(ui, [&] { return !panel.Exists(); }, "Dismiss the server panel");
    // No server trigger character is involved in this identifier completion.
    const std::string identifier = "int freeideSampleValue; int f() { return freeideSam";
    replace(identifier);
    const auto has_identifier = [&] {
      const auto rows = ui.FindSemantics(UiSemanticSelector::Role(SemanticRole::ListItem)).All();
      return std::any_of(rows.begin(), rows.end(), [](const auto& row) {
        return row.label.ends_with("freeideSampleValue");
      });
    };
    Check(SendText(ui, TextInputCommandKind::CommitText, "p") == TextInputResultCode::Ok,
          "Type an identifier without blocking the input session");
    Wait(ui, has_identifier, "Suggest identifiers after idle typing");
    ui.PressKey(Key::Escape);
    Wait(ui, [&] { return !has_identifier(); }, "Dismiss identifier completion");
    ui.PressKey(Key::Space, {.control = true});
    Wait(ui, has_identifier, "Request explicit completion through the editor key map");
    ui.PressKey(Key::Escape);
    Wait(ui, [&] { return !has_identifier(); }, "Dismiss explicit completion");
    // Keep typing while the first popup is open.
    const std::string prefix = "struct Point { int distance; }; int f(Point p) { return p";
    replace(prefix);
    auto expected = prefix;
    const auto type = [&](char c) {
      expected += c;
      Check(SendText(ui, TextInputCommandKind::CommitText, std::string(1, c)) == TextInputResultCode::Ok,
            "Accept keyboard input with language tools active");
      Check(editor.One().value == expected, "Apply each character before the completion reply");
    };
    const auto suggested = [&] {
      const auto rows = ui.FindSemantics(UiSemanticSelector::Role(SemanticRole::ListItem)).All();
      return std::any_of(rows.begin(), rows.end(), [](const auto& row) {
        return row.label.ends_with("distance") && row.value == "int";
      });
    };
    const auto input = ui.ActiveTextInput();
    Check(input.has_value(), "Start the editor input session");
    for (char c : std::string_view("xyzXYZ")) type(c);
    Check(SendText(ui, TextInputCommandKind::UpdateComposition, "x") == TextInputResultCode::Ok,
          "Accept preedit while automatic completion is pending");
    type('y');
    replace(prefix);
    expected = prefix;
    type('.');
    Wait(ui, suggested, "Show automatic member completion after a pause");
    const auto popup_input = ui.ActiveTextInput();
    Check(popup_input && popup_input->session_id == input->session_id,
          "Keep the input session while showing the completion popup");
    type('d');
    Wait(ui, [&] { return !suggested(); }, "Dismiss the old suggestion on the next edit");
    type('i');
    type('s');
    Wait(ui, suggested, "Refresh member completion after continuous input");
    ui.PressKey(Key::Tab);
    Wait(ui, [&] { return editor.One().value == prefix + ".distance"; }, "Complete just the typed prefix");
    expected = prefix + ".distance";
    for (char c : std::string_view("; }")) type(c);
    Wait(ui, [&] {
      const auto status = service.One();
      return status.value == running_label && (status.hint.empty() || status.hint == "Language Server Protocol · Ctrl+Space");
    }, "Sync unsaved edits and clear the diagnostic");
    done = false;
    plugins->package_work = folio::FilePlugins::PackageWork::Changing;
    tasks.Launch([&]() -> Task<void> {
      try { co_await plugins->SetEnabled("omnifile.lsp", false); }
      catch (const std::exception& e) { error = e.what(); }
      plugins->package_work = folio::FilePlugins::PackageWork::Idle;
      done = true;
    });
    Wait(ui, [&] { return done && !activity.Exists(); }, "Disable editor tools while running");
    Check(error.empty() && editor.One().value == expected, "Keep unsaved source after disabling tools");
    return;
  }
  const auto show = [&] {
    ui.PressKey(Key::P, {.shift = true, .control = true});
    const auto search = ui.Find(UiSelector::Key("palette-query"));
    Wait(ui, [&] { return search.Exists(); }, "Open the command palette");
    search.ReplaceText(svg ? "SVG" : "Markdown Preview");
    ui.Find(UiSelector::Key(svg ? "palette-omnifile.svg:preview:preview" : "palette-freeide.markdown-preview:preview:preview")).Tap();
    Wait(ui, [&] { return preview.Exists(); }, "Render the real preview module");
  };
  if (svg) {
    show();
    const auto tap = [&](const char* key) { ui.Find(UiSelector::Key(key)).Tap(); };
    Check(!ui.Find(UiSelector::Key("svg-value")).Exists(), "Start in preview mode");
    tap("svg-mode");
    tap("svg-color-#3184EC");
    auto updated = original;
    updated.replace(original.find("red"), 3, "#3184EC");
    Wait(ui, [&] { return editor.One().value == updated; }, "Recolor the rectangle through CodeEditor");
    Check(document.ReadString().Value() == original, "Wait for Save before writing to disk");
    Wait(ui, [&] { return ui.Find(UiSelector::Text("#3184EC")).Exists(); }, "Refresh the node list");
    tap("svg-node-1");
    tap("svg-stroke");
    tap("svg-value");
    ui.Find(UiSelector::Key("svg-value")).ReplaceText("#ABC");
    tap("svg-apply");
    auto outlined = updated;
    outlined.insert(outlined.find("<circle") + 7, " stroke=\"#ABC\"");
    Wait(ui, [&] { return editor.One().value == outlined; }, "Insert stroke on the selected node");
    tap("svg-mode");
    source.Tap();
    ui.PressKey(Key::Z, {.control = true});
    Wait(ui, [&] { return editor.One().value == updated; }, "Undo just the stroke");
    ui.PressKey(Key::S, {.control = true});
    Wait(ui, [&] { return document.ReadString().Value() == updated; }, "Save just the fill");
    return;
  }
  const auto contains = [&](const char* text) { return preview.Find(UiSelector::Text(text)).Exists(); };
  show();
  const auto left = source.One().visible_bounds;
  const auto right = preview.One().visible_bounds;
  Check(contains("Unsaved") && left.width > 100 && right.width > 100 && left.x + left.width <= right.x + 0.5F,
        "The preview is beside the source and reads its unsaved heading");
  replace("# Temporary");
  replace("# Updated\n\n**bold**");
  Wait(ui, [&] { return contains("Updated") && contains("bold"); }, "Refresh rendered Markdown");
  Check(!contains("Temporary") && !contains("Unsaved"), "Do not show an older render");
  ui.Find(UiSelector::Key("close-editor-preview")).Tap();
  Wait(ui, [&] { return !preview.Exists() && source.One().visible_bounds.width == full_width; },
       "Closing the preview restores the full source width");
  source.Tap();
  ui.PressKey(Key::Z, {.control = true});
  Wait(ui, [&] { return editor.One().value == "# Temporary"; }, "Preserve source undo history");
  show();
  Check(contains("Temporary"), "Reopen at the current revision");
  replace("# Pending");
  done = false;
  plugins->package_work = folio::FilePlugins::PackageWork::Changing;
  tasks.Launch([&]() -> Task<void> {
    try { co_await plugins->SetEnabled("freeide.markdown-preview", false); }
    catch (const std::exception& e) { error = e.what(); }
    plugins->package_work = folio::FilePlugins::PackageWork::Idle;
    done = true;
  });
  Wait(ui, [&] { return done; }, "Disable during a scheduled preview refresh");
  ui.Pump(400ms);
  Check(error.empty() && !preview.Exists() && plugins->ProvidersFor(document.Name()).empty() &&
        editor.One().value == "# Pending" && document.ReadString().Value() == "# Disk",
        "Disable leaves the original file and unsaved edits intact: " + error);
}
} // namespace

int main(int argc, char** argv) {
  try {
    if (argc == 5 && (std::string_view(argv[1]) == "--tools" || std::string_view(argv[1]) == "--markdown" || std::string_view(argv[1]) == "--svg")) {
      PreviewFlow(File(argv[3]), File(argv[4]), argv[2], std::string_view(argv[1]) == "--svg", std::string_view(argv[1]) == "--tools");
      return 0;
    }
    Check(argc == 4, "Pass resources, the built native fixture package directory, and upstream hpk");
    PanelScopeIsolation();
    TemporaryProfile temporary;
    const File package(argv[2]);
    NativeHost(File(temporary.path.string()), package, File(argv[3]), argv[1]);
    FileCommandFlow(package, File(argv[3]), argv[1]);
    std::cout << "Native desktop plugin integration passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
