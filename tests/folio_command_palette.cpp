#include <huxerui/huxerui.h>
#include <huxerui/testing/ui_test.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <filesystem>
#include <iostream>
#include <regex>
#include <source_location>
#include <stdexcept>
#include <thread>

#include "../src/command_target.h"
#include "../src/document_content.h"
#include "../src/drop_copy.h"
#include "../src/drop_feedback.h"
#include "../src/file_open.h"
#include "../src/source_save.h"
#include "../src/web_url.h"
#include "../src/workbench.h"
#include "../src/settings.h"
#include "../plugin-sdk/freeide_top_bar.h"
#include "../src/workspace_store.h"
#include "folio_test_resources.h"

using namespace huxerui;
using namespace huxerui::testing;
using namespace std::chrono_literals;
using folio::test::PackageResources;

View App();

namespace {

// These fixtures exercise English menu names and keyboard search terms.
void InstallEnglishWorkbench(WindowContext& context) {
  const auto store = UseService<folio::SettingsStore>();
  auto preferences = store->Get();
  preferences.locale = "en";
  store->Set(std::move(preferences));
  folio::InstallWorkbench(context);
}

void Check(bool condition, const char* message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

void WaitForFixtureWithMessage(UiTest& ui, const std::function<bool()>& check, const char* failure) {
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  do {
    ui.Pump(16ms);
    if (check()) {
      return;
    }
    std::this_thread::sleep_for(1ms);
  } while (std::chrono::steady_clock::now() < deadline);
  Check(false, failure);
}

void WaitForFixture(UiTest& ui, const std::function<bool()>& check,
                    std::source_location caller = std::source_location::current()) {
  const auto failure = std::string("Timed out in ") + caller.function_name() + ":" + std::to_string(caller.line());
  WaitForFixtureWithMessage(ui, check, failure.c_str());
}

void Send(UiTest& ui, std::initializer_list<TextInputCommand> commands) {
  const auto active = ui.ActiveTextInput();
  Check(active.has_value(), "A text input client is active");
  Check(ui.SendTextInput({active->session_id, commands}).result_code == TextInputResultCode::Ok,
        "The text input client accepted the commands");
  ui.Pump();
}

void SourceOutlineFlow() {
  using namespace folio;
  auto outline = [](std::string text, std::string language) {
    return BuildOutline({}, TextSnapshot::Create(std::move(text))->document, std::move(language));
  };
  const auto cpp = outline("namespace tools {\r\nstruct Runner {\r\n /* void fake() {} */\r\n"
                           " void run(\r\n int x) {\r\n log.Update([] { });\r\n"
                           " const char* str = \"} class Fake {\";\r\n }\r\n};\r\n}\r\n", "cpp");
  Check(cpp->symbols.size() == 3 && cpp->symbols.back().name == "run" &&
        cpp->symbols.back().line == 3 && cpp->symbols.back().parent == 1 &&
        cpp->AtLine(6) == 2 && cpp->AtLine(8) == 1 && cpp->AtLine(9) == 0 &&
        cpp->AtLine(10) == OutlineSymbol::none, "C++ scopes exclude calls, comments and quoted braces");
  const auto py = outline("class A:\n    \"\"\"\n    def fake():\n    \"\"\"\n"
                          "    async def work(self):\n        pass\nresult = A()\n", "python");
  Check(py->symbols.size() == 2 && py->symbols[1].parent == 0 && py->AtLine(5) == 1 &&
        py->AtLine(6) == OutlineSymbol::none, "Python indentation determines method and class ranges");
  const auto md = outline("# Guide\n~~~\n## hidden\n~~~\n### Page\n## Next\n", "markdown");
  Check(md->symbols.size() == 3 && md->AtLine(2) == 0 && md->symbols[2].parent == 0,
        "Fenced code cannot add headings to the Markdown path");
  const auto large = TextSnapshot::Create(std::string(100001, '\n'));
  std::stop_source cancelled;
  cancelled.request_stop();
  Check(DeferOutline(large->document) && !BuildOutline(cancelled.get_token(), large->document, "cpp"),
        "Large documents defer indexing and honour cancellation");
}

void DesktopDropTargets() {
  using folio::DropArea;
  folio::DropLayout layout;
  int editor = 0, tree = 0, folder = 0, file = 0, read_only = 0;
  layout.Set(&editor, {{.kind = DropArea::Kind::Editor, .editor = 3}, {250, 40, 600, 450}});
  layout.Set(&tree, {{DropArea::Kind::TreeViewport}, {0, 100, 250, 350}});
  layout.Set(&folder, {{DropArea::Kind::Directory, 7}, {20, 105, 230, 30}});
  layout.Set(&file, {{DropArea::Kind::FileRow, 7}, {40, 135, 210, 30}});
  layout.Set(&read_only, {{DropArea::Kind::Directory, 8, false}, {20, 165, 230, 30}});
  const auto edit = layout.Hit({400, 200});
  const auto copy = layout.Hit({8, 145});
  Check(edit && edit->area.kind == DropArea::Kind::Editor && edit->area.editor == 3 &&
            edit->placement == DockPlacement::TabAfter, "A center drop opens in the targeted editor group");
  const auto left = layout.Hit({270, 240});
  const auto right = layout.Hit({830, 240});
  const auto top = layout.Hit({540, 52});
  const auto bottom = layout.Hit({540, 470});
  Check(left && left->placement == DockPlacement::Left && left->bounds == Rect{250, 40, 300, 450} &&
            right && right->placement == DockPlacement::Right && right->bounds == Rect{550, 40, 300, 450} &&
            top && top->placement == DockPlacement::Top && top->bounds == Rect{250, 40, 600, 225} &&
            bottom && bottom->placement == DockPlacement::Bottom && bottom->bounds == Rect{250, 265, 600, 225},
        "Editor edges preview the half-pane where the split will open");
  const auto folder_drop = layout.Hit({270, 240}, false);
  Check(folder_drop && folder_drop->placement == DockPlacement::TabAfter &&
            folder_drop->bounds == Rect{250, 40, 600, 450}, "Folder drops preview the pane without splitting");
  Check(copy && copy->area.directory == 7 && copy->bounds == Rect{0, 105, 250, 30},
        "Dropping on a file row highlights and targets its parent directory");
  Check(!layout.Hit({8, 175}) && !layout.Hit({8, 75}), "Read-only folders and clipped rows reject drops");
  layout.Erase(&tree);
  Check(!layout.Hit({8, 115}), "Unmounted file trees cannot receive drops");

  int strip = 0, first_tab = 0, last_tab = 0;
  layout.Set(&strip, {{.kind = DropArea::Kind::EditorTabStrip, .editor = 3}, {250, 5, 600, 34}});
  layout.Set(&first_tab, {{.kind = DropArea::Kind::EditorTab, .editor = 3, .group_anchor = 3}, {220, 5, 176, 34}});
  layout.Set(&last_tab, {{.kind = DropArea::Kind::EditorTab, .editor = 4, .group_anchor = 3}, {397, 5, 176, 34}});
  const auto before_tab = layout.HitTab({255, 20});
  const auto after_tab = layout.HitTab({690, 20});
  Check(before_tab && before_tab->area.editor == 3 && before_tab->placement == DockPlacement::TabBefore &&
            before_tab->bounds == Rect{250, 5, 3, 34}, "Tab drops respect the scroll viewport");
  Check(after_tab && after_tab->area.editor == 4 && after_tab->placement == DockPlacement::TabAfter,
        "Dropping in empty tab strip space appends to its group");
  Check(!layout.HitTab({240, 20}) && !layout.Hit({255, 20}),
        "Hidden tabs and file drags cannot target tab insertion zones");
}

void DesktopDropCopies(const File& root) {
  const auto source = root.Child("source");
  const auto target = root.Child("target");
  const auto file = source.Child("sample.cpp");
  const auto folder = source.Child("folder");
  Check(folder.Child("sub").CreateDirectories() && target.CreateDirectories() &&
            file.WriteString("int x;\n") && folder.Child("sub").Child("note.txt").WriteString("hello"),
        "Create drop fixtures");
  bool finished = false;
  std::string failure;
  const Application app([] { return View{}; }, {.application_hooks = {[&](ApplicationContext&) {
    UseApplicationTaskScope().Launch([&]() -> Task<void> {
      try {
        const folio::FileSource writable(target, FileType::Directory, true);
        Check((co_await folio::CopyDroppedPath(writable, file)).Succeeded(), "Copy an ordinary file");
        Check((co_await folio::CopyDroppedPath(writable, folder)).Succeeded(), "Copy a nested directory");
        const auto duplicate = co_await folio::CopyDroppedPath(writable, file);
        Check(!duplicate.Succeeded() && duplicate.Error().code == IoErrorCode::AlreadyExists, "Reject existing files");
        const auto overlap = co_await folio::CopyDroppedPath({folder.Child("sub"), FileType::Directory, true}, folder);
        Check(!overlap.Succeeded(), "Reject a recursive copy into the source tree");
        const auto denied = co_await folio::CopyDroppedPath({target, FileType::Directory, false}, file);
        Check(!denied.Succeeded() && denied.Error().code == IoErrorCode::PermissionDenied, "Respect read-only grants");
      } catch (const std::exception& error) {
        failure = error.what();
      }
      finished = true;
    });
  }}});
  UiTest ui(app);
  WaitForFixture(ui, [&] { return finished; });
  Check(failure.empty(), failure.c_str());
  Check(target.Child("sample.cpp").ReadString().Value() == "int x;\n" &&
            target.Child("folder").Child("sub").Child("note.txt").ReadString().Value() == "hello" && file.IsFile(),
        "Copied entries retain their data and leave the sources in place");
}

void FileOpenRouting(const File& root) {
  Check(root.CreateDirectories(), "Create file-opening fixtures");
  const auto plain = root.Child("notes.TXT");
  const auto unknown = root.Child("config.custom");
  const auto empty = root.Child("empty.txt");
  const auto json = root.Child("settings.json");
  const auto markdown = root.Child("README.md");
  const auto malformed_json = root.Child("draft.json");
  const auto pdf = root.Child("sample.PDF");
  const auto binary = root.Child("sample.unknown");
  const auto large = root.Child("large.cpp");
  const auto invalid = root.Child("invalid.txt");
  const auto mapped = root.Child("mapped.cpp");
  const auto million = std::string(1024 * 1024 - 1, 'a') + "中\r\nint value = 42;";
  Check(mapped.WriteString(million), "Write a file above the mapping threshold");
  const std::string split_unicode = std::string(65535, ' ') + "中\r\nint x;";
  Check(large.WriteString(split_unicode) && invalid.WriteBytes(Bytes{std::byte{0xe4}, std::byte{0xb8}}),
        "Write UTF-8 boundary fixtures");
  constexpr std::string_view markdown_text = "# 标题\r\n\r\n**Literal Markdown** and [a link](notes.md)\r\n";
  constexpr std::string_view json_text = "{\r\n  \"version\": 1,\r\n  \"blocks\": [],\r\n  \"name\": \"示例\"\r\n}\r\n";
  Check(plain.WriteString("hello\n") && unknown.WriteString("key=value\n") && empty.WriteString("") &&
            json.WriteString(json_text) && markdown.WriteString(markdown_text) &&
            malformed_json.WriteString("{\n") && pdf.WriteString("%PDF-1.7\n") &&
            binary.WriteBytes(Bytes{std::byte{0x41}, std::byte{0x00}, std::byte{0x42}}),
        "Write file-opening fixtures");
  bool finished = false;
  std::string failure;
  const Application app([] { return View{}; }, {.application_hooks = {[&](ApplicationContext&) {
    UseApplicationTaskScope().Launch([&]() -> Task<void> {
      try {
        for (const auto& text : {plain, unknown, empty, malformed_json}) {
          const auto result = co_await folio::ResolveFileOpen({text, FileType::File, false});
          Check(result.Succeeded() && result.Value() && result.Value()->GetText() == text.ReadString().Value(),
                "Open plain, unknown, empty and malformed JSON files as text");
        }
        const auto markdown_result = co_await folio::ResolveFileOpen({markdown, FileType::File, false});
        Check(markdown_result.Succeeded() && markdown_result.Value() && markdown_result.Value()->GetText() == markdown_text,
              "Open Markdown as plain text with literal markup and original line endings");
        const auto json_result = co_await folio::ResolveFileOpen({json, FileType::File, false});
        Check(json_result.Succeeded() && json_result.Value() && json_result.Value()->GetText() == json_text,
              "Open JSON as plain text with original whitespace and Unicode");
        const auto large_result = co_await folio::ResolveFileOpen({large, FileType::File, false});
        Check(large_result.Succeeded() && large_result.Value() && large_result.Value()->GetText() == split_unicode,
              "Preserve Unicode split across two read buffers and the original line endings");
        const auto loaded = co_await folio::ResolveFileOpen({mapped, FileType::File, true});
        Check(loaded.Succeeded() && loaded.Value() && loaded.Value()->GetLineText(1) == "int value = 42;",
              "Open a large CRLF document");
        const auto fork = huxerui::codeeditor::Document::FromSnapshot(*loaded.Value()).CreateSnapshot();
        Check(fork.GetByteChunk(0).data() == loaded.Value()->GetByteChunk(0).data(),
              "Opening an editor shares the saved pages");
        Check(mapped.WriteString("external") && fork.GetText() == million &&
                  !folio::CommitSourceFile(mapped, fork, fork).Succeeded() && mapped.ReadString().Value() == "external",
              "External truncation preserves snapshots and prevents overwriting the new content");
        for (const auto& external : {pdf, binary, invalid}) {
          const auto result = co_await folio::ResolveFileOpen({external, FileType::File, false});
          Check(result.Succeeded() && !result.Value(), "Route non-text files to the system");
        }
        for (char byte : {'\0', '\v', '\x1f', '\x7f', '\x80'}) {
          std::string block(128, 'a');
          block[63] = byte;
          Check(binary.WriteBytes(std::as_bytes(std::span(block))), "Write a non-text byte inside a full validation block");
          auto result = co_await folio::ResolveFileOpen({binary, FileType::File, false});
          Check(result.Succeeded() && !result.Value(), "Reject binary and malformed UTF-8 inside full blocks");
        }
      } catch (const std::exception& error) {
        failure = error.what();
      }
      finished = true;
    });
  }}});
  UiTest ui(app);
  WaitForFixture(ui, [&] { return finished; });
  Check(failure.empty(), failure.c_str());
}

void WebUrls() {
  for (const std::string_view source : {"HTTP://example.test/photo.png", "https://example.test/a%20b#details"}) {
    const auto url = folio::ParseWebUrl(source);
    Check(url && url->ToString() == source, "Absolute HTTP and HTTPS URLs keep their original spelling");
  }
  for (const std::string_view source : {"attachments/photo.png", "//example.test/photo.png", "https:///photo.png",
                                        "https:photo.png", "ftp://example.test/photo.png", "https://example.test/%xx"}) {
    Check(!folio::ParseWebUrl(source), "Only valid absolute HTTP and HTTPS URLs can open in the browser");
  }
}

void SourceFileSaving(const File& directory) {
  Check(directory.CreateDirectories(), "Create source save fixture");
  const auto file = directory.Child("run.sh");
  const std::string original = "#!/bin/sh\nprintf '原文'\n";
  const std::string updated = "#!/bin/sh\nprintf '修改'\n";
  Check(file.WriteString(original), "Write source save fixture");
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
  const auto path = std::filesystem::path(file.Path());
  const auto permissions = std::filesystem::perms::owner_read | std::filesystem::perms::owner_write |
      std::filesystem::perms::owner_exec;
  std::filesystem::permissions(path, permissions);
#endif
  const auto before = huxerui::codeeditor::Document(original).CreateSnapshot();
  const auto after = huxerui::codeeditor::Document(updated).CreateSnapshot();
  Check(folio::CommitSourceFile(file, before, after).Succeeded() && file.ReadString().Value() == updated,
        "Saving source preserves UTF-8 bytes");
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
  Check(std::filesystem::status(path).permissions() == permissions, "Saving retains executable and access bits");
#endif
  Check(file.WriteString("external edit"), "Simulate an external source edit");
  Check(!folio::CommitSourceFile(file, after, before).Succeeded() && file.ReadString().Value() == "external edit",
        "A conflicting external edit is never overwritten");
  for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(directory.Path()))) {
    Check(!entry.path().filename().string().starts_with(".freeide-"), "Saving cleans staging files after conflicts");
  }
}

void WorkspaceStorage(const File& directory) {
  using namespace folio;
  const auto folder = directory.Child("Project");
  const auto saved = WorkspaceRecord{
      .active_window = "second",
      .windows = {
          {.id = "first",
           .folders = {{1, "Project", {folder.Path(), true}}},
           .tabs = {{.id = 10, .name = "Outline.md", .location = {folder.Child("Outline.md").Path(), false},
                     .folder = 1, .relative = {"Outline.md"}},
                    {.id = 12, .name = "Notes.md", .folder = 1, .relative = {"Meeting", "Notes.md"}}},
           .selected = 12, .sidebar_width = 310.0F, .sidebar_visible = false,
           .left_panel = "freeide.example.side-panel:counter-left", .right_panel = "freeide.example.side-panel:counter-right",
           .right_panel_width = 250.0F, .bottom_panel = "freeide.test.native-editor:bottom",
            .bottom_panel_height = 210.0F},
          {.id = "second", .folders = {{1, "Shared", {}}},
           .tabs = {{.id = 16, .name = "settings.json", .folder = 1, .relative = {"settings.json"}}}, .selected = 16},
      },
      .recent = {{"recent-project", "Project", {folder.Path(), true}, RecentKind::Folder},
                 {"recent-note", "Outline.md", {folder.Child("Outline.md").Path(), false}}},
  };
  WorkspaceStore store(directory);
  Check(store.Get().windows.empty(), "A missing workspace starts empty");
  store.Set(saved);
  Check(!store.WriteFailed() && WorkspaceStore(directory).Get() == saved,
        "Workspace storage preserves ordered windows and tabs, local paths, and opaque grants");

  auto remaining = saved;
  remaining.windows.pop_back();
  remaining.active_window = remaining.windows.front().id;
  store.Set(remaining);
  Check(WorkspaceStore(directory).Get() == remaining && !directory.Child("workspace.json.tmp").Stat().Succeeded(),
        "The saved workspace is replaced and its staging file is removed");

  const auto file = directory.Child("workspace.json");
  auto text = file.ReadString().Value();
  auto legacy = nlohmann::json::parse(text);
  legacy["windows"][0].erase("bottom_panel");
  legacy["windows"][0].erase("bottom_panel_height");
  Check(file.WriteString(legacy.dump()), "Write a workspace saved before bottom panels existed");
  const auto legacy_window = WorkspaceStore(directory).Get().windows.front();
  auto expected_legacy = remaining.windows.front();
  expected_legacy.bottom_panel.clear();
  expected_legacy.bottom_panel_height = default_bottom_panel_height;
  Check(legacy_window == expected_legacy,
        "Old records default to a closed bottom panel without changing existing window metadata");
  store.Set({.active_window = remaining.active_window, .windows = {legacy_window}});
  Check(WorkspaceStore(directory).Get().windows.front() == legacy_window,
        "Saving and reopening a legacy window preserves its default bottom panel height");
  legacy.erase("recent");
  Check(file.WriteString(legacy.dump()), "Restore the legacy recent-location migration fixture");
  const auto migrated = WorkspaceStore(directory).Get().recent;
  Check(migrated.size() == 1 && migrated.front().kind == RecentKind::Folder && migrated.front().name == "Project",
        "A previously mounted folder is migrated into the recent list");
  const auto relative = text.find("\"Meeting\"");
  Check(relative != std::string::npos, "The nested folder path is stored as components");
  text.replace(relative, std::string_view("\"Meeting\"").size(), "\"..\"");
  Check(file.WriteString(text), "Write a workspace containing an invalid relative path");
  const auto sanitized = WorkspaceStore(directory).Get();
  Check(sanitized.windows.size() == 1 && sanitized.windows.front().tabs.size() == 1 &&
            sanitized.windows.front().tabs.front().id == 10 && sanitized.windows.front().selected == 10,
        "An invalid relative path drops only the affected tab and resets the selection");
  auto old = nlohmann::json::parse(file.ReadString().Value());
  old["windows"][0]["tabs"] = nlohmann::json::array({
      {{"id", 20}, {"name", "main.cpp"}, {"location", {{"path", folder.Child("main.cpp").Path()}}}},
      {{"id", 21}, {"name", "Old note"}, {"library_document", "old-note"}},
      {{"id", 22}, {"name", "Old package"}, {"package", {{"path", folder.Child("old-package").Path()}}}},
  });
  old["windows"][0]["selected"] = 21;
  old["windows"][0]["showing_outline"] = true;
  const auto old_contents = old.dump();
  Check(file.WriteString(old_contents), "Write legacy rich document references");
  WorkspaceStore source_only(directory);
  auto clean = source_only.Get();
  Check(clean.windows.size() == 1 && clean.windows.front().tabs.size() == 1 &&
            clean.windows.front().tabs.front().id == 20 && clean.windows.front().selected == 20,
        "Legacy document entries are skipped while source tabs remain available");
  clean.windows.front().sidebar_visible = true;
  source_only.Set(clean);
  const auto backup = directory.Child("workspace.json.legacy").ReadString();
  Check(!source_only.WriteFailed() && backup.Succeeded() && backup.Value() == old_contents &&
            WorkspaceStore(directory).Get() == clean,
        "The original workspace metadata is preserved before migration is written");
  Check(file.WriteString(R"({"version":2,"windows":[{"id":"future"}]})") &&
            WorkspaceStore(directory).Get().windows.empty(),
        "An unknown workspace version starts empty");
}

[[huxerui::composable]]
View WorkspaceFixture() {
  const auto window = UseWindow();
  return Column {App().With(Grow()), Button("Request window close").OnClick([window] { window.Close(); })};
}

void WorkspaceRestoreFlow(const File& directory, const char* package_path) {
  using namespace folio;
  const auto document = directory.Child("Notes.md");
  const auto missing = directory.Child("Missing.md");
  Check(directory.CreateDirectories() && document.WriteString("# Restored heading\n\nRestored body."),
        "Write the saved document fixture");
  const WorkspaceRecord initial{
      .active_window = "workbench",
      .windows = {{.id = "workbench", .tabs = {{.id = 1, .name = document.Name(), .location = {document.Path(), false}},
                                               {.id = 2, .name = missing.Name(), .location = {missing.Path(), false}}},
                   .selected = 2}},
  };
  bool seed = true;
  const Application app(WorkspaceFixture, {
      .show_debug_overlay = false,
      .application_hooks = {[&](ApplicationContext& context) {
        auto store = std::make_shared<WorkspaceStore>(directory);
        if (seed) {
          store->Set(initial);
          seed = false;
        }
        InstallFolioWithWorkspace(context, std::move(store));
      }},
      .window_hooks = {InstallEnglishWorkbench},
  });
  const auto options = UiTestOptions{.viewport = {360, 640},
                                     .resource_provider = std::make_shared<PackageResources>(package_path)};
  const auto window_count = [&] {
    return nlohmann::json::parse(directory.Child("workspace.json").ReadString().Value()).at("windows").size();
  };
  {
    UiTest ui(app, options);
    const auto pending = ui.FindSemantics(UiSemanticSelector::Identifier("restore-document"));
    WaitForFixture(ui, [&] { return pending.Exists(); });
    Check(ui.FindSemantics(UiSemanticSelector::Label("Missing.md, switch document")).Exists(),
          "The selected missing document stays in its tab");
  }
  {
    UiTest ui(app, options);
    const auto pending = ui.FindSemantics(UiSemanticSelector::Identifier("restore-document"));
    WaitForFixture(ui, [&] { return pending.Exists(); });
    const auto switcher = ui.FindSemantics(UiSemanticSelector::Identifier("document-switcher"));
    const auto center = [](const UiSemanticQuery& target) {
      const auto bounds = target.One().bounds;
      return Point{bounds.x + bounds.width / 2, bounds.y + bounds.height / 2};
    };
    ui.TapAt(center(switcher));
    const auto notes = ui.FindSemantics(UiSemanticSelector::Label("Notes.md"));
    WaitForFixture(ui, [&] { return notes.Exists(); });
    ui.TapAt(center(notes));
    const auto article = ui.FindSemantics(UiSemanticSelector::Identifier("article-editor"));
    WaitForFixture(ui, [&] { return article.Exists(); });
    Check(article.One().value == "# Restored heading\n\nRestored body.", "The local document reopens with its disk contents");
    ui.Pump(400ms);
    ui.Pump();
    ui.Find(UiSelector::Key("file-menu")).Tap();
    ui.Find(UiSelector::Text("Load code sample")).Tap();
    ui.Pump(400ms);
    ui.Pump();

    const auto close = ui.Find(UiSelector::Text("Request window close"));
    const auto cancel = ui.Find(UiSelector::Text("Cancel"));
    const auto discard = ui.Find(UiSelector::Text("Discard"));
    close.Tap();
    WaitForFixture(ui, [&] { return cancel.Exists(); });
    cancel.Tap();
    WaitForFixture(ui, [&] { return !cancel.Exists(); });
    Check(window_count() == 1, "Cancel keeps the window in the saved workspace");
    close.Tap();
    WaitForFixture(ui, [&] { return discard.Exists(); });
    discard.Tap();
    WaitForFixture(ui, [&] { return window_count() == 0; });
  }
}

void TapFileTreeAction(UiTest& ui, const UiSemanticQuery& action) {
  const auto viewport = ui.Find(UiSelector::Key("file-tree-viewport")).One().visible_bounds;
  const auto actions = action.All();
  Check(!actions.empty(), "The file tree action exists");
  const auto original = actions.front().bounds;
  const auto overflow = original.x + original.width - (viewport.x + viewport.width);
  if (overflow > 0.0F) {
    ui.SendScroll({.position = {viewport.x + viewport.width / 2.0F, original.y + original.height / 2.0F},
                   .delta_x = overflow});
    ui.Pump(300ms);
  }
  const auto visible = action.All().front().bounds.Intersection(viewport);
  Check(!visible.IsEmpty(), "The action can be reached in the file tree viewport");
  ui.TapAt({visible.x + visible.width / 2.0F, visible.y + visible.height / 2.0F});
}

void LoadingDocumentFlow(const File& directory, const char* package_path) {
  using namespace folio;
  const auto document = directory.Child("Large.log");
  Check(directory.CreateDirectories(), "Create a temporary log directory");
  std::string block(127, 'a');
  block += '\n';
  std::string bytes;
  for (int i = 0; i < 262144; ++i) bytes += block;
  Check(document.WriteString(bytes), "Create the log");
  const Application app(App, {.show_debug_overlay = false,
      .application_hooks = {[&](ApplicationContext& context) {
        auto store = std::make_shared<WorkspaceStore>(std::nullopt);
        store->Set({.active_window = "log", .windows = {{.id = "log"}},
                    .recent = {{"open-log", document.Name(), {document.Path(), true}, RecentKind::File}}});
        InstallFolioWithWorkspace(context, std::move(store));
      }},
      .window_hooks = {InstallEnglishWorkbench}});
  UiTest ui(app, {.viewport = {1120, 780},
      .resource_provider = std::make_shared<PackageResources>(package_path)});
  const auto recent = ui.Find(UiSelector::Key("open-log"));
  const auto progress = ui.Find(UiSelector::Key("document-loading-progress"));
  const auto source = ui.Find(UiSelector::Key("source-editor"));
  WaitForFixtureWithMessage(ui, [&] { return recent.Exists(); }, "Locate recent log");
  ui.FindSemantics(UiSemanticSelector::Label(document.Name())).PerformSemanticAction({SemanticActionKind::Activate, {}});
  WaitForFixtureWithMessage(ui, [&] { return progress.Exists() || source.Exists(); }, "Open the log");
  Check(progress.Exists() && !source.Exists(), "Show progress before mounting the large editor");
  Check(progress.One().visible_bounds.width > 100.0F &&
        ui.Find(UiSelector::Key("document-content")).Find(UiSelector::Text(document.Name())).Exists(),
        "Show the opening filename and a visible progress bar");
  WaitForFixtureWithMessage(ui, [&] { return source.Exists() && !progress.Exists(); }, "Replace progress with the source");
}

void ExternalHistoryFlow(const File& directory, const char* package_path) {
  using namespace folio;
  const auto project = directory.Child("Project");
  const auto document = project.Child("Notes.md");
  Check(project.CreateDirectories() && document.WriteString("# Notes\n\nAn external document."),
        "Create the external document fixture");
  const WorkspaceLocation folder_location{project.Path(), true};
  const WorkspaceLocation file_location{document.Path(), false};
  bool seed = true;
  const Application app(App, {.show_debug_overlay = false,
      .application_hooks = {[&](ApplicationContext& context) {
        auto store = std::make_shared<WorkspaceStore>(directory);
        if (std::exchange(seed, false)) {
          store->Set({.active_window = "external", .windows = {{.id = "external",
              .folders = {{1, "Project", folder_location, "folder"}},
              .tabs = {{.id = 1, .name = "Notes.md", .location = file_location, .folder = 1,
                        .relative = {"Notes.md"}}}, .selected = 1}},
              .recent = {{"folder", "Project", folder_location, RecentKind::Folder},
                         {"file", "Notes.md", file_location}}});
        }
        InstallFolioWithWorkspace(context, std::move(store), directory);
      }},
      .window_hooks = {InstallEnglishWorkbench}});
  const auto options = UiTestOptions{.viewport = {360, 640},
      .resource_provider = std::make_shared<PackageResources>(package_path)};
  const auto tap = [](UiTest& ui, const SemanticNode& node) {
    const auto bounds = node.bounds;
    ui.TapAt({bounds.x + bounds.width / 2.0F, bounds.y + bounds.height / 2.0F});
  };
  for (const bool first_launch : {true, false}) {
    UiTest ui(app, options);
    const auto by_label = [&](std::string label) { return ui.FindSemantics(UiSemanticSelector::Label(std::move(label))); };
    const auto editor = ui.FindSemantics(UiSemanticSelector::Identifier("article-editor"));
    WaitForFixture(ui, [&] { return editor.Exists(); });
    if (first_launch) {
      Check(editor.One().value == "# Notes\n\nAn external document.", "The original external tab opens with its contents");
    } else {
      Check(ui.Find(UiSelector::Key("source-editor")).Exists() && editor.One().value == "{}\n",
            "The newly created source tab survives restart and stays selected");
    }
    tap(ui, ui.FindSemantics(UiSemanticSelector::Identifier("show-sidebar")).One());
    ui.Pump(400ms);
    const auto mounted_project = ui.Find(UiSelector::Key("folder-1"));
    const auto recent_project = ui.Find(UiSelector::Key("folder"));
    Check(recent_project.Exists() && !mounted_project.Exists(),
          "Previously mounted folders start in history and remain unmounted");
    if (!first_launch) {
      Check(!by_label("Notes.md").Exists(), "An explicitly removed recent entry stays removed on restart");
      continue;
    }
    by_label("Project").PerformSemanticAction({SemanticActionKind::Activate, {}});
    WaitForFixtureWithMessage(ui, [&] { return mounted_project.Exists(); },
                              "Activating a recent folder remounts it under External locations");
    TapFileTreeAction(ui, by_label("Actions for Project"));
    ui.Find(UiSelector::Text("New folder…")).Tap();
    const auto external_name = ui.Find(UiSelector::Key("name"));
    external_name.Tap();
    external_name.ReplaceText("Created with Enter");
    ui.PressKey(Key::Enter);
    WaitForFixture(ui, [&] { return !external_name.Exists() && project.Child("Created with Enter").IsDirectory(); });
    TapFileTreeAction(ui, by_label("Actions for Project"));
    ui.Find(UiSelector::Text("New file…")).Tap();
    external_name.Tap();
    external_name.ReplaceText("Created.json");
    ui.PressKey(Key::Enter);
    WaitForFixtureWithMessage(ui, [&] { return !external_name.Exists() && project.Child("Created.json").IsFile(); },
                              "A writable mount can create a file without another picker");
    // Creating a file opens its tab and closes the compact sidebar.
    WaitForFixtureWithMessage(ui, [&] { return editor.Exists() && editor.One().value == "{}\n"; },
                              "New JSON opens as an ordinary JSON object in the source editor");
    Check(project.Child("Created.json").ReadString().Value() == "{}\n", "New JSON has no private schema");
    ui.Pump(400ms);
    tap(ui, ui.FindSemantics(UiSemanticSelector::Identifier("show-sidebar")).One());
    ui.Pump(400ms);
    TapFileTreeAction(ui, by_label("Actions for Project"));
    ui.Find(UiSelector::Text("Remove from external locations")).Tap();
    WaitForFixtureWithMessage(ui, [&] { return !mounted_project.Exists(); }, "Unmounting hides the mounted folder");
    Check(recent_project.Exists(), "Unmounting the folder preserves its recent entry");
    tap(ui, by_label("Actions for Notes.md").One());
    ui.Find(UiSelector::Text("Remove from recently opened")).Tap();
    WaitForFixture(ui, [&] { return !by_label("Notes.md").Exists(); });
    tap(ui, ui.FindSemantics(UiSemanticSelector::Identifier("hide-sidebar")).One());
    ui.Pump(400ms);
    Check(editor.Exists() && document.ReadString().Succeeded(), "Removing a recent item preserves the tab and file");
  }
}

void FileTreeHorizontalScroll(const File& directory, const char* package_path) {
  using namespace folio;
  const std::string filename = "a-long-file-name-at-the-end-of-the-expanded-directory-tree.cpp";
  constexpr std::string_view contents = "int nested = 42;\n";
  const auto project = directory.Child("Deep project");
  std::vector<std::string> levels;
  auto nested = project;
  for (int depth = 0; depth < 12; ++depth) {
    levels.push_back("level-" + std::to_string(depth));
    nested = nested.Child(levels.back());
  }
  Check(nested.CreateDirectories() && nested.Child(filename).WriteString(contents), "Create the deep source tree");
  const Application app(App, {.show_debug_overlay = false,
      .application_hooks = {[&](ApplicationContext& context) {
        auto store = std::make_shared<WorkspaceStore>(std::nullopt);
        store->Set({.active_window = "deep-tree", .windows = {{.id = "deep-tree"}},
                    .recent = {{"deep-project", project.Name(), {project.Path(), true}, RecentKind::Folder}}});
        InstallFolioWithWorkspace(context, std::move(store));
      }},
      .window_hooks = {InstallEnglishWorkbench}});
  const auto tree_key = UiSelector::Key("file-tree-viewport");
  for (const auto size : {Size{360, 940}, Size{880, 820}}) {
    UiTest ui(app, {.viewport = size, .resource_provider = std::make_shared<PackageResources>(package_path)});
    const auto viewport = ui.Find(tree_key);
    const auto sidebar = ui.FindSemantics(UiSemanticSelector::Identifier("show-sidebar"));
    if (sidebar.Exists()) {
      sidebar.PerformSemanticAction({SemanticActionKind::Activate, {}});
    }
    ui.Pump(400ms);
    const auto touch = [&](PointerEventType type, Point point, PointerButton button = PointerButton::None) {
      ui.SendPointer({.type = type, .pointer_id = 42, .position = point, .device_kind = PointerDeviceKind::Touch,
                      .changed_button = button, .pressed_buttons = type == PointerEventType::Down ? button : PointerButton::None});
      ui.Pump(100ms);
    };
    const auto painted = [&](std::string_view alpha) {
      return ui.CaptureSnapshot().ToString().find(alpha) != std::string::npos;
    };
    const auto initial_bounds = viewport.One().visible_bounds;
    const Point blank{initial_bounds.x + 90, initial_bounds.y + initial_bounds.height - 12.0F};
    touch(PointerEventType::Down, blank, PointerButton::Primary);
    Check(!painted("alpha=0.200000"), "Touching empty tree space does not paint a press band");
    touch(PointerEventType::Up, blank, PointerButton::Primary);

    const auto project_row = ui.FindSemantics(UiSemanticSelector::Label(project.Name()));
    WaitForFixture(ui, [&] { return project_row.Exists(); });
    project_row.PerformSemanticAction({SemanticActionKind::Activate, {}});
    const auto tree_item = [&](const std::string& label) {
      return ui.FindSemantics(UiSemanticSelector::AllOf(UiSemanticSelector::Role(SemanticRole::TreeItem),
                                                        UiSemanticSelector::Label(label)));
    };
    for (const auto& level : levels) {
      const auto row = tree_item(level);
      WaitForFixture(ui, [&] { return row.Exists(); });
      row.PerformSemanticAction({SemanticActionKind::Expand, {}});
    }
    const auto leaf = tree_item(filename);
    WaitForFixture(ui, [&] { return leaf.Exists(); });
    const auto bounds = viewport.One().visible_bounds;
    const auto before = leaf.One().bounds;
    const auto first_row = tree_item(levels.front()).One().bounds;
    const float y = first_row.y + first_row.height / 2;
    const auto mouse = [&](PointerEventType type, Point point, PointerButton button = PointerButton::None) {
      ui.SendPointer({.type = type, .pointer_id = 41, .position = point, .device_kind = PointerDeviceKind::Mouse,
                      .changed_button = button, .pressed_buttons = type == PointerEventType::Down ? button : PointerButton::None});
      ui.Pump(16ms);
    };
    const Point label{bounds.x + 90, y};
    const Point outside{bounds.x + bounds.width + 12, y};
    mouse(PointerEventType::Move, outside);
    Check(!painted("alpha=0.090000"), "No file tree hover before entry");
    mouse(PointerEventType::Move, label);
    Check(painted("alpha=0.090000"), "Hover on a folder label with a tooltip paints the row");
    mouse(PointerEventType::Move, {bounds.x + 3, y});
    Check(painted("alpha=0.090000"), "Hover persists across the indentation gutter");
    mouse(PointerEventType::Down, label, PointerButton::Primary);
    Check(painted("alpha=0.200000"), "Press replaces the hover layer");
    mouse(PointerEventType::Cancel, label);
    mouse(PointerEventType::Move, outside);
    Check(!painted("alpha=0.090000"), "Leaving the tree clears hover after cancellation");
    mouse(PointerEventType::Move, label);
    mouse(PointerEventType::Down, label, PointerButton::Primary);
    mouse(PointerEventType::Up, label, PointerButton::Primary);
    Check(painted("alpha=0.090000") && !painted("alpha=0.200000"),
          "Releasing the mouse restores hover instead of retaining the press");
    const auto adjacent = tree_item(levels[1]).One().bounds;
    mouse(PointerEventType::Move, {label.x, adjacent.y + adjacent.height / 2});
    Check(painted("alpha=0.090000"), "Hover follows the next visible row");
    mouse(PointerEventType::Move, outside);
    Check(!painted("alpha=0.090000") && !painted("alpha=0.200000"),
          "Leaving the sidebar clears both transient layers");
    static const std::regex press_rect(
        R"(\n +rect \{\n +bounds \{\n +x=[^\n]+\n +y=([^\n]+)\n +width=[^\n]+\n +height=([^\n]+)\n +\}\n)"
        R"( +brush \{\n +kind="solid"\n +color \{\n +red=[^\n]+\n +green=[^\n]+\n +blue=[^\n]+\n +alpha=0\.200000)");
    const auto press_y = [&] {
      const auto scene = ui.CaptureSnapshot().ToString();
      const std::sregex_iterator press(scene.begin(), scene.end(), press_rect);
      Check(press != std::sregex_iterator{} && std::next(press) == std::sregex_iterator{} &&
                std::abs(std::stof((*press)[2]) - first_row.height) < 1.0F,
            "Touch must paint exactly one band of row height");
      return std::stof((*press)[1]);
    };
    touch(PointerEventType::Down, label, PointerButton::Primary);
    const float first_press_y = press_y();
    touch(PointerEventType::Cancel, label);
    Check(!painted("alpha=0.090000") && !painted("alpha=0.200000"),
          "Canceling a touch clears file tree feedback");
    const Point next_row{label.x, adjacent.y + adjacent.height / 2};
    touch(PointerEventType::Down, next_row, PointerButton::Primary);
    Check(std::abs(press_y() - first_press_y - (adjacent.y - first_row.y)) < 1.0F,
          "Touching another row moves the press band by the corresponding row offset");
    touch(PointerEventType::Cancel, next_row);
    const auto right = bounds.x + bounds.width;
    Check(before.x + before.width > right, "The deep row extends horizontally beyond the sidebar");
    const Point position{bounds.x + bounds.width / 2.0F, bounds.y + bounds.height / 2.0F};
    const auto moved = ui.SendScroll({.position = position, .delta_y = 1000.0F, .modifiers = {.shift = true}});
    ui.Pump(400ms);
    const auto revealed = leaf.One();
    Check(revealed.bounds.x < before.x && moved.y > 0.0F &&
              !revealed.bounds.Intersection(bounds).IsEmpty(),
          ("Horizontal scrolling reveals the deep file row. Viewport " + std::to_string(bounds.x) + "," +
           std::to_string(bounds.y) + " " + std::to_string(bounds.width) + "x" + std::to_string(bounds.height) +
           ", row " + std::to_string(revealed.bounds.x) + "," + std::to_string(revealed.bounds.y) + " " +
           std::to_string(revealed.bounds.width) + "x" + std::to_string(revealed.bounds.height) +
           ", wheel " + std::to_string(moved.y)).c_str());
    Check(revealed.bounds.x + revealed.bounds.width <= right + 1.0F, "The end of the deep row scrolls into view");
    const auto action = ui.FindSemantics(UiSemanticSelector::Label("Actions for " + filename));
    if (action.Exists()) {
      const auto button = action.One().bounds;
      const Point center{button.x + button.width / 2.0F, button.y + button.height / 2.0F};
      Check(bounds.Contains(center), "The deep file's action button scrolls into the sidebar");
      ui.TapAt(center);
      Check(ui.Find(UiSelector::Text("Open file")).Exists(), "The horizontal viewport forwards taps to scrolled rows");
      ui.PressKey(Key::Escape);
    }
  }
}

View TopBarFixture() {
  return ProvideEnvironment(*UseService<freeide::plugins::TopBar>(), App());
}

void TopBarFlow(const char* package_path) {
  using namespace freeide::plugins;
  int last = -1;
  auto commands = std::make_shared<std::vector<TopCommand>>();
  for (int i = 0; i < 12; ++i) {
    commands->push_back({"sample." + std::to_string(i), "Execute " + std::to_string(i),
                         "Tools " + std::to_string(i / 3), i % 2 ? "run" : "preview", [&, i] { last = i; }});
  }
  const Application app(TopBarFixture,
                        {.show_debug_overlay = false, .application_hooks = {folio::InstallFolio,
                            [commands](ApplicationContext& context) {
                              context.Provide(std::make_shared<TopBar>(TopBar{commands}));
                            }},
                         .window_hooks = {InstallEnglishWorkbench}});
  UiTest ui(app, {.viewport = {1200, 640}, .resource_provider = std::make_shared<PackageResources>(package_path)});
  Check(ui.Find(UiSelector::Key("file-menu")).Exists() && !ui.Find(UiSelector::Key("top-more")).Exists(),
        "The wide title bar fits all menu groups and actions");
  ui.Find(UiSelector::Key("top-button-sample.11")).Tap();
  Check(last == 11, "Toolbar dispatches the registered command");
  ui.Find(UiSelector::Key("top-menu-Tools 0")).Tap();
  ui.Find(UiSelector::Text("Execute 0")).Tap();
  Check(last == 0, "Grouped actions run from the menu");
  ui.SetWindowMetrics({.viewport = {360, 640}});
  ui.Pump();
  ui.Find(UiSelector::Key("top-more")).Tap();
  ui.Find(UiSelector::Text("Execute 11")).Tap();
  Check(last == 11, "Overflow retains the hidden action and its callback");
  ui.SetWindowMetrics({.viewport = {1200, 640}});
  ui.Pump();
  Check(!ui.Find(UiSelector::Key("top-more")).Exists(), "Widening restores the visible actions");
}

void SourceEditorFlow(const char* package_path) {
  const Application app(App, {.show_debug_overlay = false, .application_hooks = {folio::InstallFolio},
                              .window_hooks = {InstallEnglishWorkbench}});
  UiTest ui(app, {.viewport = {880, 640}, .resource_provider = std::make_shared<PackageResources>(package_path)});
#if defined(__APPLE__)
  const KeyModifiers primary{.meta = true};
#else
  const KeyModifiers primary{.control = true};
#endif
  ui.PressKey(Key::N, primary);
  const auto editor = ui.Find(UiSelector::Key("source-editor"));
  WaitForFixture(ui, [&] { return editor.Exists(); });
  WaitForFixtureWithMessage(ui, [&] { return ui.ActiveTextInput().has_value(); },
                            "A new document accepts typing without a pointer click");
  Send(ui, {{.kind = TextInputCommandKind::CommitText, .text = "int x;\n// 示例"}});
  const auto article = ui.FindSemantics(UiSemanticSelector::Identifier("article-editor"));
  if (article.One().value != "int x;\n// 示例") {
    throw std::runtime_error("Unexpected source editor value [" + article.One().value + "]");
  }
  ui.PressKey(Key::Z, primary);
  ui.Pump();
  Check(article.One().value.empty(), "Undo retains the source editor's editing history");
  Send(ui, {{.kind = TextInputCommandKind::CommitText, .text = "a"}});
  Send(ui, {{.kind = TextInputCommandKind::CommitText, .text = "b"}});
  ui.PressKey(Key::Backspace);
  Send(ui, {{.kind = TextInputCommandKind::UpdateComposition, .text = "zhong"}});
  Send(ui, {{.kind = TextInputCommandKind::CommitText, .text = "中"}});
  Check(article.One().value == "a中", "Sequential typing and IME commit preserve the insertion point");
  ui.Find(UiSelector::Key("file-menu")).Tap();
  const auto sample = ui.Find(UiSelector::Text("Load code sample"));
  Check(sample.Exists(), "The file menu offers a code sample");
  sample.Tap();
  WaitForFixture(ui, [&] {
    return ui.FindSemantics(UiSemanticSelector::Identifier("article-editor")).One().value.find("int main()") !=
        std::string::npos;
  });
}

void FindReplaceFlow(const char* package_path, Size viewport) {
  const Application app(App, {.show_debug_overlay = false, .application_hooks = {folio::InstallFolio},
                              .window_hooks = {InstallEnglishWorkbench}});
  UiTest ui(app, {.viewport = viewport, .resource_provider = std::make_shared<PackageResources>(package_path)});
#if defined(__APPLE__)
  const KeyModifiers primary{.meta = true};
#else
  const KeyModifiers primary{.control = true};
#endif
  const auto by_id = [&](const char* id) { return ui.FindSemantics(UiSemanticSelector::Identifier(id)); };
  const auto by_label = [&](const char* label) { return ui.FindSemantics(UiSemanticSelector::Label(label)); };
  const auto tap = [&](const UiSemanticQuery& target) {
    const auto bounds = target.One().bounds;
    ui.TapAt({bounds.x + bounds.width / 2.0F, bounds.y + bounds.height / 2.0F});
  };
  ui.PressKey(Key::N, primary);
  const auto editor = ui.Find(UiSelector::Key("source-editor"));
  WaitForFixture(ui, [&] { return editor.Exists(); });
  const auto article = by_id("article-editor");
  const auto find = by_id("find-query");
  const auto replace = by_id("replace-text");
  const auto single = by_label("Replace");
  const auto all = by_label("Replace all");
  const auto count = by_id("find-count");
  const auto previous = by_label("Previous match");
  const auto next = by_label("Next match");
  editor.Tap();
  Send(ui, {{.kind = TextInputCommandKind::CommitText, .text = "词 词 🙂\n词"}});
  ui.PressKey(Key::R, primary);
  WaitForFixture(ui, [&] { return find.Exists() && find.One().focused && replace.Exists(); });
  Check(!replace.One().offscreen && replace.One().bounds.width >= 100.0F,
        "The replacement field has enough visible width to enter text");
  Check(!replace.One().focused, "The platform shortcut expands Replace and focuses the Find field");
  Send(ui, {{.kind = TextInputCommandKind::CommitText, .text = "词"}});
  WaitForFixture(ui, [&] { return all.One().enabled; });
  {
    const auto footer = ui.Find(UiSelector::Key("editor-status-bar")).One().bounds;
    const auto editor = ui.Find(UiSelector::Key("source-editor")).One().bounds;
    Check(!ui.Find(UiSelector::Key("status-bar")).Exists() &&
              std::abs(editor.y + editor.height - footer.y) < 1.0F,
          "No empty message row between the editor and the window footer");
    Check(footer.height >= 25.0F && std::abs(footer.y + footer.height - viewport.height) < 1.0F &&
              std::abs(footer.width - viewport.width) < 1.0F,
          "The full-width status bar remains at the bottom of the window");
  }
  tap(previous);
  Check(count.One().label == "Match 3 of 3", "Previous match wraps to the final result");
  tap(next);
  Check(count.One().label == "Match 1 of 3", "Next match wraps to the first result");
  if (viewport.width == 360.0F) {
    const auto query_bounds = find.One().bounds;
    const auto count_bounds = count.One().bounds;
    const auto previous_bounds = previous.One().bounds;
    const auto next_bounds = next.One().bounds;
    // The compact workbench reserves 40 logical units for the persistent tools rail.
    Check(query_bounds.width >= 140.0F && count_bounds.y >= query_bounds.y &&
              count_bounds.y + count_bounds.height <= query_bounds.y + query_bounds.height &&
              previous_bounds.y == query_bounds.y && next_bounds.y == query_bounds.y &&
              previous_bounds.width <= 32.0F && next_bounds.width <= 32.0F,
          "On a narrow viewport, the match count and navigation share the query row and leave room for text");
  }
  tap(replace);
  Send(ui, {{.kind = TextInputCommandKind::UpdateComposition, .text = "ci"}});
  Check(!single.One().enabled && !all.One().enabled, "Replacement is unavailable during IME preedit");
  ui.PressKey(Key::Enter);
  Check(article.One().value == "词 词 🙂\n词", "Enter while composing does not modify the document");
  Send(ui, {{.kind = TextInputCommandKind::CommitText, .text = "词词"}});
  WaitForFixture(ui, [&] { return all.One().enabled; });
  ui.PressKey(Key::Enter);
  Check(article.One().value == "词 词 🙂\n词", "Enter in the replacement field does not apply an edit");
  tap(single);
  WaitForFixture(ui, [&] { return article.One().value == "词词 词 🙂\n词"; });
  Check(article.One().value == "词词 词 🙂\n词", "Replacing one match advances past its newly inserted matches");
  tap(all);
  WaitForFixture(ui, [&] { return article.One().value == "词词词词 词词 🙂\n词词" && all.One().enabled; });
  tap(replace);
  Send(ui, {{.kind = TextInputCommandKind::CommitText, .text = "新"}});
  ui.PressKey(Key::Z, primary);
  Check(replace.One().value == "词词" && article.One().value == "词词词词 词词 🙂\n词词",
        "Undo in the replacement field leaves the editor's batch history alone");
  tap(by_label("Close find"));
  editor.Tap();
  ui.PressKey(Key::Z, primary);
  Check(article.One().value == "词词 词 🙂\n词", "One Undo reverts Replace all while keeping the earlier replacement");
  auto shifted = primary;
  shifted.shift = true;
  ui.PressKey(Key::Z, shifted);
  Check(article.One().value == "词词词词 词词 🙂\n词词", "One Redo reapplies all replacements");

  ui.PressKey(Key::F, primary);
  WaitForFixture(ui, [&] { return find.Exists() && find.One().focused; });
  if (replace.Exists()) {
    tap(by_id("toggle-replace"));
  }
  Check(!replace.Exists(), "The replacement controls can be collapsed");
  tap(by_id("toggle-replace"));
  Check(replace.Exists() && !replace.One().focused, "Expanding Replace does not focus the replacement field");
  tap(replace);
  ui.PressKey(Key::A, primary);
  ui.PressKey(Key::Backspace);
  WaitForFixture(ui, [&] { return all.One().enabled && replace.One().value.empty(); });
  tap(all);
  Check(article.One().value == "  🙂\n", "An empty replacement removes the matches");
}

void DocumentSnapshotFlow(const File& file) {
  using namespace folio;
  const auto disk = TextSnapshot::Create("A");
  Check(file.WriteString(disk->document.GetText()), "Seed the document snapshot fixture");
  DocumentContent document(disk);
  Check(!document.Dirty(disk), "Loaded document shares its initial saved snapshot");
  document.Publish(huxerui::codeeditor::Document("AB").CreateSnapshot());
  const auto saving = document.Snapshot();
  document.Publish(huxerui::codeeditor::Document("AB").CreateSnapshot());
  Check(document.Snapshot() == saving, "Duplicate notifications do not invalidate in-flight previews");
  document.Publish(huxerui::codeeditor::Document("ABC").CreateSnapshot());
  Check(CommitSourceFile(file, disk->document, saving->document).Succeeded() && file.ReadString().Value() == "AB" &&
            document.Snapshot()->document.GetText() == "ABC" && document.Dirty(saving),
        "Saving the captured version must not acknowledge a newer edit");
  Check(file.WriteString("external"), "Simulate a conflicting disk edit");
  const auto retry = document.Snapshot();
  Check(!CommitSourceFile(file, saving->document, retry->document).Succeeded() && file.ReadString().Value() == "external" &&
            document.Snapshot() == retry && document.Dirty(saving),
        "An external conflict preserves both versions and the last successful baseline");
  document.Publish(huxerui::codeeditor::Document("AB").CreateSnapshot());
  Check(!document.Dirty(saving) && document.Snapshot()->revision == saving->revision + 2,
        "Undo restores saved bytes without reusing a revision");
  DocumentContent draft(TextSnapshot::Create({}));
  Check(!draft.Dirty(nullptr), "An empty unsaved draft needs no save prompt");
  draft.Publish(huxerui::codeeditor::Document("新文档").CreateSnapshot());
  Check(draft.Dirty(nullptr) && document.Snapshot()->document.GetText() == "AB", "Draft content is isolated from other documents");
}

void CapturedCommandTargets() {
  auto tab = std::make_shared<int>(1);
  auto file = std::make_shared<std::string>("README.md");
  const folio::CommandTarget original(tab, file);
  Check(original.Matches(tab, file), "Unchanged target is still usable");
  Check(!original.Matches(std::make_shared<int>(1), file), "A reopened tab is not the original tab");
  Check(!original.Matches(tab, std::make_shared<std::string>(*file)),
        "Save As must invalidate a pending command even when the filename matches");
  const std::weak_ptr<std::string> weak_file = file;
  file.reset();
  Check(weak_file.expired() && !original.Matches(tab, nullptr),
        "A released resource must not match an untitled document");
  const folio::CommandTarget draft(tab, nullptr);
  Check(draft.Matches(tab, nullptr), "An untitled document can be targeted");
  const std::weak_ptr<int> weak_tab = tab;
  tab.reset();
  Check(weak_tab.expired() && !draft.Matches(nullptr, nullptr),
        "A pending command never retains a closed tab or matches an empty window");
}

void PaletteFlow(const char* package_path) {
  const Application app(App, {
      .show_debug_overlay = false,
      .application_hooks = {folio::InstallFolio},
      .window_hooks = {InstallEnglishWorkbench},
  });
  UiTest ui(app, {.viewport = {880, 640}, .resource_provider = std::make_shared<PackageResources>(package_path)});
#if defined(__APPLE__)
  const KeyModifiers primary{.meta = true};
#else
  const KeyModifiers primary{.control = true};
#endif
  auto shifted = primary;
  shifted.shift = true;
  const auto palette = ui.Find(UiSelector::Key("command-palette"));
  const auto query = ui.Find(UiSelector::Key("palette-query"));
  const auto by_id = [&](const char* id) { return ui.FindSemantics(UiSemanticSelector::Identifier(id)); };
  const auto wait_for_close = [&] {
    ui.PumpUntil([&] { return !palette.Exists(); });
    ui.Pump();
  };
  const auto open = [&] {
    ui.PressKey(Key::P, shifted);
    ui.PumpUntil([&] { return by_id("palette-query").Exists() && by_id("palette-query").One().focused; });
  };
  const auto tap_semantic = [&](const UiSemanticQuery& node) {
    const auto rect = node.One().bounds;
    ui.TapAt({rect.x + rect.width / 2.0F, rect.y + rect.height / 2.0F});
  };

  ui.PressKey(Key::N, primary);
  const auto source = ui.Find(UiSelector::Key("source-editor"));
  WaitForFixture(ui, [&] { return source.Exists(); });
  open();
  const auto search_bounds = by_id("palette-query").One().bounds;
  const auto close_bounds = by_id("palette-close").One().bounds;
  Check(std::abs(search_bounds.height - close_bounds.height) < 0.5F &&
            std::abs(close_bounds.width - close_bounds.height) < 0.5F &&
            std::abs(search_bounds.y - close_bounds.y) < 0.5F,
        "The palette search field aligns with the square dismiss button");
  query.EnterText("bold");
  Check(!by_id("palette-editor.bold").Exists(), "Formatting commands are absent even when searched explicitly");
  query.ReplaceText("find");
  const auto find = by_id("palette-folio.find");
  Check(find.Exists() && find.One().enabled, "Source editing has a searchable Find command");
  tap_semantic(find);
  wait_for_close();
  WaitForFixture(ui, [&] { return by_id("find-query").Exists(); });
  open();
  ui.PressKey(Key::Escape);
  wait_for_close();
}

} // namespace

int main(int argc, char** argv) {
  const auto directory = File(std::filesystem::temp_directory_path().u8string()).Child(
      "freeide-workspace-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  try {
    Check(argc == 2, "The Folio resource package path is required");
    WebUrls();
    SourceOutlineFlow();
    DesktopDropTargets();
    DesktopDropCopies(directory.Child("desktop-drop"));
    FileOpenRouting(directory.Child("file-open"));
    SourceFileSaving(directory.Child("source-save"));
    {
      const Application storage([] { return View{}; }, {
          .application_hooks = {[&](ApplicationContext&) {
            WorkspaceStorage(directory.Child("store"));
            DocumentSnapshotFlow(directory.Child("snapshot.txt"));
          }},
      });
      UiTest ui(storage);
    }
    LoadingDocumentFlow(directory.Child("loading"), argv[1]);
    WorkspaceRestoreFlow(directory.Child("flow"), argv[1]);
    ExternalHistoryFlow(directory.Child("external-history"), argv[1]);
    FileTreeHorizontalScroll(directory.Child("deep-tree"), argv[1]);
    TopBarFlow(argv[1]);
    SourceEditorFlow(argv[1]);
    FindReplaceFlow(argv[1], {360, 640});
    FindReplaceFlow(argv[1], {880, 640});
    CapturedCommandTargets();
    PaletteFlow(argv[1]);
  } catch (const std::exception& error) {
    (void)directory.DeleteRecursively();
    std::cerr << error.what() << '\n';
    return 1;
  }
  (void)directory.DeleteRecursively();
}
