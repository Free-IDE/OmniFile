#include "terminal_plugin.h"
#include "freeide_project.h"
#include "freeide_tool_focus.h"
#include "freeide_terminal_preferences.h"

#include <huxerui/huxerui.h>
#include <huxerui/terminal.h>
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <exception>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <string>
#include <utility>
#include <vector>

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

namespace freeide::plugins {
namespace detail {
using namespace huxerui;
using namespace huxerui::terminal;
using TabId = std::uint64_t;
struct TerminalTab {
    TabId id;
    std::optional<TerminalSession> session;
    std::string error;
    bool closing = false;
};
struct TerminalTabs {
    std::vector<TerminalTab> entries;
    std::optional<TabId> selected;
    bool shutting_down = false;
};
struct TerminalToolModel {
    State<TerminalTabs> tabs{TerminalTabs{}};
    TabId next_id = 1;
    std::size_t pending = 0;
    bool stopping = false;
    bool closed = false;
};
} // namespace detail

namespace {
using namespace huxerui;
using namespace huxerui::terminal;
using namespace detail;

constexpr bool DesktopShell() {
#if defined(_WIN32) || defined(__linux__) || (defined(__APPLE__) && TARGET_OS_OSX)
    return true;
#else
    return false;
#endif
}

std::filesystem::path Utf8Path(std::string_view text) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}

// This snapshot is bound to the launcher during composition. A later project
// switch affects new launches only, never an existing terminal's directory.
std::optional<std::filesystem::path> ProjectDirectory(const ProjectContext& project) {
    if (!project.local_directory) return {};
    return Utf8Path(project.local_directory->Path());
}

TerminalShellOptions ShellOptions(const ProjectContext& project) {
    TerminalShellOptions shell;
#ifdef _WIN32
    if (const char* value = std::getenv("COMSPEC"); value && *value)
        shell.executable = Utf8Path(value);
    if (shell.executable.empty()) {
        if (const char* root = std::getenv("SystemRoot"); root && *root)
            shell.executable = Utf8Path(root) / "System32" / "cmd.exe";
        else shell.executable = "cmd.exe";
    }
    shell.arguments = {"/Q"};
#else
    if (const char* value = std::getenv("SHELL"); value && *value) {
        auto path = Utf8Path(value);
        std::error_code error;
        if (path.is_absolute() && std::filesystem::is_regular_file(path, error))
            shell.executable = std::move(path);
    }
    // Absolute paths also avoid the native POSIX backend's PATH lookup branch.
    if (shell.executable.empty()) shell.executable = "/bin/sh";
#endif
    shell.working_directory = ProjectDirectory(project);
    return shell;
}

TerminalStyle ViewStyle(const TerminalPreferences& preferences, const ThemeSpec& theme) {
    TerminalStyle style;
    const auto size = static_cast<float>(preferences.font_size);
    style.font = preferences.font_family.empty() ? Font::Monospace(size) : Font::Named(preferences.font_family, size);
    if (preferences.follow_theme) {
        style.foreground = theme.colors.on_surface;
        style.background = theme.colors.surface_container_low;
        style.cursor = theme.colors.primary;
        style.selection = theme.colors.primary_container;
    } else {
        style.foreground = Color::Rgba32(0xd4d4d4ff);
        style.background = Color::Rgba32(0x1e1e1eff);
        style.cursor = Color::Rgba32(0xffffffff);
        style.selection = Color::Rgba32(0x264f78ff);
    }
    return style;
}

TerminalResult<TerminalSession> OpenCommands(ProjectContext project, TerminalSessionOptions options) {
    const auto directory = ProjectDirectory(project);
    const auto path = directory ? directory->generic_string() : std::string("No local project directory");
    return CreateCommandSession({
        .prompt = "app > ",
        .commands = {
            {.name = "pwd", .help = "Show the bound project's local directory",
             .handler = [path](TerminalCommandContext context) -> Task<int> {
                 co_return (co_await context.output.WriteAsync(path + '\n')).Succeeded() ? 0 : 1;
             }},
            {.name = "project", .help = "Show the bound project",
             .handler = [project](TerminalCommandContext context) -> Task<int> {
                 const auto text = project.id.empty() ? "No open project" : project.name + " (" + project.id + ")";
                 co_return (co_await context.output.WriteAsync(text + '\n')).Succeeded() ? 0 : 1;
             }},
            {.name = "echo", .help = "Print arguments",
             .handler = [](TerminalCommandContext context) -> Task<int> {
                 std::string text;
                 for (const auto& argument : context.arguments) {
                     if (!text.empty()) text += ' ';
                     text += argument;
                 }
                 co_return (co_await context.output.WriteAsync(text + '\n')).Succeeded() ? 0 : 1;
             }},
        },
    }, options);
}

struct PendingOperation {
    std::shared_ptr<TerminalToolModel> model;
    ~PendingOperation() { --model->pending; }
};

void SetResult(const std::shared_ptr<TerminalToolModel>& model, TabId id,
               TerminalResult<TerminalSession> result) {
    auto next = model->tabs.Get();
    auto tab = std::ranges::find(next.entries, id, &TerminalTab::id);
    // A pending tab remains owned until its launch has settled.
    if (result.Succeeded()) tab->session = std::move(result).Value();
    else {
        const auto error = std::move(result).Error();
        tab->error = (error.code == TerminalErrorCode::Unsupported ? "Unsupported: " : "") + error.message;
    }
    model->tabs = std::move(next);
}

void EraseTab(const std::shared_ptr<TerminalToolModel>& model, TabId id);

void NewTerminal(std::shared_ptr<TerminalToolModel> model, const TaskScope& tasks, ProjectContext project,
                 TerminalPreferences preferences) {
    if (model->stopping) return;
    const TerminalSessionOptions session_options{.scrollback_lines = static_cast<std::size_t>(preferences.scrollback_lines)};
    const auto id = model->next_id++;
    auto next = model->tabs.Get();
    next.entries.push_back({.id = id});
    next.selected = id;
    model->tabs = std::move(next);
    if (!DesktopShell()) {
        SetResult(model, id, OpenCommands(std::move(project), session_options));
        return;
    }
    auto options = ShellOptions(project);
    ++model->pending;
    // Use the application scope: panel hiding must not discard a launch result.
    // Shutdown logically cancels new launches, then drains started workers rather
    // than destroying a suspended OpenShellAsync continuation and its result.
    tasks.Launch([model, id, options = std::move(options), session_options]() -> Task<void> {
        PendingOperation pending{model};
        if (model->stopping) co_return;
        try {
            auto result = co_await OpenShellAsync(options, session_options);
            SetResult(model, id, std::move(result));
        } catch (const std::exception& error) {
            SetResult(model, id, TerminalResult<TerminalSession>::Failure(
                {TerminalErrorCode::StartFailed, error.what()}));
        }
        const auto current = model->tabs.Get();
        const auto tab = std::ranges::find(current.entries, id, &TerminalTab::id);
        if (tab != current.entries.end() && tab->closing && !model->stopping) {
            if (tab->session) (void)co_await tab->session->CloseAsync();
            EraseTab(model, id);
        }
    });
}

void EraseTab(const std::shared_ptr<TerminalToolModel>& model, TabId id) {
    auto next = model->tabs.Get();
    std::erase_if(next.entries, [id](const auto& tab) { return tab.id == id; });
    if (next.selected == id) next.selected = next.entries.empty() ? std::nullopt : std::optional(next.entries.back().id);
    model->tabs = std::move(next);
}

void CloseTab(std::shared_ptr<TerminalToolModel> model, const TaskScope& tasks, TabId id) {
    if (model->stopping) return;
    auto next = model->tabs.Get();
    const auto found = std::ranges::find(next.entries, id, &TerminalTab::id);
    if (found == next.entries.end() || found->closing) return;
    if (!found->session) {
        if (!found->error.empty()) EraseTab(model, id);
        else {
            found->closing = true;
            model->tabs = std::move(next);
        }
        return;
    }
    const auto session = *found->session;
    found->closing = true;
    model->tabs = std::move(next);
    ++model->pending;
    tasks.Launch([model, id, session]() -> Task<void> {
        PendingOperation pending{model};
        auto result = TerminalResult<void>::Success();
        try {
            result = co_await session.CloseAsync();
        } catch (const std::exception& error) {
            result = TerminalResult<void>::Failure({TerminalErrorCode::IoFailed, error.what()});
        }
        if (result.Succeeded()) EraseTab(model, id);
        else {
            auto updated = model->tabs.Get();
            const auto tab = std::ranges::find(updated.entries, id, &TerminalTab::id);
            if (tab != updated.entries.end()) {
                tab->error = result.Error().message;
                tab->closing = false;
                model->tabs = std::move(updated);
            }
        }
    });
}

std::string SessionStatus(const TerminalSnapshot& snapshot) {
    if (snapshot.error) return snapshot.error->message;
    if (snapshot.active_command) return snapshot.active_command->cancelling ? "Stopping command" : "Running " + snapshot.active_command->name;
    switch (snapshot.status) {
    case TerminalStatus::Open: return {};
    case TerminalStatus::Closing: return "Closing";
    case TerminalStatus::Closed: return "Closed";
    case TerminalStatus::Failed: return "Failed";
    case TerminalStatus::Exited:
        return snapshot.exit && snapshot.exit->code ? "Exited (" + std::to_string(*snapshot.exit->code) + ")" : "Disconnected";
    }
    return {};
}

[[huxerui::composable]]
View TerminalContent(std::shared_ptr<TerminalToolModel> model) {
    const auto project = UseEnvironment<ProjectContext>();
    const auto preferences = UseEnvironment<TerminalPreferences>();
    const auto style = ViewStyle(preferences, UseTheme());
    const auto focus = UseEnvironment<ToolFocusContext>();
    const auto terminal_focus = UseViewHandle();
    Lifecycle([focus] {
        return [focus] { if (focus.changed) focus.changed(false); };
    });
    const auto tasks = UseApplicationTaskScope();
    auto create = [model, tasks, project, preferences] { NewTerminal(model, tasks, project, preferences); };
    Lifecycle([model, create] {
        if (DesktopShell() && model->tabs.Get().entries.empty()) create();
        return [] {};
    }, model);
    const auto& theme = UseTheme();
    const auto& colors = theme.colors;
    const float tab_height = DesktopShell() ? 24.0F : 44.0F;
    auto close_style = ButtonStyle::Default();
    close_style.background = Color::Transparent();
    close_style.label_style.foreground = colors.on_surface_variant;
    close_style.padding = EdgeInsets::Symmetric(2.0F, 2.0F);
    const auto tabs = model->tabs.Get();
    const auto labels = UseEnvironment<TerminalLabels>();
    Views tab_views;
    const TerminalTab* active = nullptr;
    for (const auto& tab : tabs.entries) {
        const bool selected = tabs.selected == tab.id;
        if (selected) active = &tab;
        const auto title = (DesktopShell() ? labels.title : "Application commands") + " " + std::to_string(tab.id);
        const auto close_label = labels.close + " " + title;
        tab_views.Add(Column{
            Row{
                Text(title, TextRole::Label).LineLimit(1).With(Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
                    Foreground(selected ? colors.on_surface : colors.on_surface_variant)),
                ProvideEnvironment(close_style, Button(tab.closing ? "…" : "×").OnClick([model, tasks, id = tab.id] { CloseTab(model, tasks, id); })
                    .With(Frame{.width = tab_height, .height = tab_height},
                          Enabled(!tab.closing && !tabs.shutting_down), Tooltip(close_label), Semantics{.label = close_label})),
            }.With(CrossAlign(CrossAxisAlignment::Center)),
            Row{}.With(Frame{.height = 2.0F}, Background(selected ? colors.primary : Color::Transparent())),
        }.OnClick([model, id = tab.id] {
            if (!model->stopping) model->tabs.Update([id](auto& value) { value.selected = id; });
        }).With(CrossAlign(CrossAxisAlignment::Stretch), Focusable{}, theme.interactions.indication,
                PointerCursor(PointerCursorKind::Hand), Enabled(!tab.closing && !tabs.shutting_down),
                Semantics{.role = SemanticRole::Tab, .label = title, .selected = selected},
                Background(selected ? colors.surface_container : Color::Transparent())).Key(tab.id));
    }
    const auto new_label = DesktopShell() ? labels.create : "New Application commands";
    if (!active) {
        auto action = ButtonStyle::Default();
        action.background = colors.surface_container;
        action.label_style.foreground = colors.on_surface;
        action.padding = EdgeInsets::Symmetric(12.0F, 4.0F);
        return Column{
            Spacer().With(Grow()),
            ProvideEnvironment(action, Button(new_label).OnClick(create)
                .With(Frame{.height = tab_height + 6.0F}, Enabled(!tabs.shutting_down),
                      Semantics{.identifier = "terminal-new"})),
            Spacer().With(Grow()),
        }.With(Grow(), CrossAlign(CrossAxisAlignment::Center),
               Semantics{.identifier = "terminal-empty-state"}).Key("builtin-terminal");
    }
    View body;
    if (active->session) {
        const auto status = active->error.empty() ? SessionStatus(active->session->Snapshot()) : active->error;
        body = Column{
            Terminal(*active->session, style, {.auto_focus = DesktopShell(), .handle = terminal_focus})
                .On<ViewEvents::FocusChanged>([focus](bool focused) {
                    if (focus.changed) focus.changed(focused);
                }).With(Grow()).Key(active->id),
            status.empty() ? View{} : View(Text(status).LineLimit(1).With(FontSize(11.0F), Padding(4.0F))),
        }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)).Key(active->id);
    } else body = Text(active->error.empty() ? "Starting terminal…" : active->error).With(Padding(12.0F), Grow());
    tab_views.Add(ProvideEnvironment(close_style, Button("+").OnClick(create)
        .With(Frame{.width = tab_height, .height = tab_height}, Enabled(!tabs.shutting_down),
              Tooltip(new_label), Semantics{.label = new_label, .identifier = "terminal-new"})).Key("terminal-add"));
    return Column{
        ScrollView(Row{std::move(tab_views)}.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center)))
            .ScrollAxis(Axis::Horizontal).With(Padding(EdgeInsets::Symmetric(6.0F, 2.0F))),
        DesktopShell() ? View{} : View(Text("Application commands only; a local shell is unsupported on this platform.")
            .With(FontSize(11.0F), Padding(4.0F))),
        std::move(body),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)).Key("builtin-terminal");
}

Task<void> CloseModel(std::shared_ptr<TerminalToolModel> model) {
    if (model->closed) co_return;
    if (model->stopping) {
        while (!model->closed) co_await Delay(1ms);
        co_return;
    }
    model->stopping = true;
    model->tabs.Update([](auto& tabs) { tabs.shutting_down = true; });
    while (model->pending != 0) co_await Delay(1ms);
    const auto tabs = model->tabs.Get();
    std::string failure;
    for (const auto& tab : tabs.entries) {
        if (!tab.session) continue;
        try {
            auto result = co_await tab.session->CloseAsync();
            if (!result.Succeeded() && failure.empty()) failure = result.Error().message;
        } catch (const std::exception& error) {
            if (failure.empty()) failure = error.what();
        }
    }
    model->tabs = TerminalTabs{.shutting_down = true};
    model->closed = true;
    if (!failure.empty()) throw std::runtime_error("Terminal cleanup failed: " + failure);
}
} // namespace

BuiltinTerminal::BuiltinTerminal() : model_(std::make_shared<detail::TerminalToolModel>()) {}
BuiltinTerminal::~BuiltinTerminal() = default;
huxerui::View BuiltinTerminal::Content() { return TerminalContent(model_); }
huxerui::Task<void> BuiltinTerminal::CloseAsync() { return CloseModel(model_); }
std::shared_ptr<ToolWindow> CreateTerminalTool() { return std::make_shared<BuiltinTerminal>(); }
} // namespace freeide::plugins
