#include "cli.h"
#include <freeide_editor_provider.h>
#include <freeide_i18n.h>
#include <freeide_preview_actions.h>
#include <freeide_side_panel.h>
#include <huxerui/huxerui.h>
#include <algorithm>
#include <future>
#include <thread>

namespace {
using namespace huxerui;
using namespace std::chrono_literals;
namespace fp = freeide::plugins;
namespace hpk = huxerui::pluginkit;
static_assert(std::string_view(hpk::detail::CppAbi) == FREEIDE_EXPECTED_PLUGIN_ABI);
struct Labels {
    bool zh;
    std::string operator()(const char* cn, const char* en) const { return zh ? cn : en; }
};
struct Reply {
    std::string text;
    std::vector<lc::Problem> problems;
};
// Own the native worker through the mount. Cancellation joins it before the
// shared library can be released, even when the child process is waiting.
struct Job {
    std::future<Reply> result;
    std::jthread worker;
    explicit Job(std::function<Reply(std::stop_token)> fn) {
        std::packaged_task<Reply(std::stop_token)> task(std::move(fn));
        result = task.get_future();
        worker = std::jthread(std::move(task));
    }
};
struct Work {
    State<bool> busy;
    State<std::string> error;
    TaskScope tasks;
    void start(std::function<Reply(std::stop_token)> fn, std::function<void(Reply)> done) const {
        if (busy.Get()) return;
        busy = true;
        error = std::string{};
        tasks.Launch([work = *this, fn = std::move(fn), done = std::move(done)]() -> Task<void> {
            try {
                Job job(fn);
                while (job.result.wait_for(0ms) != std::future_status::ready) co_await Delay(35ms);
                auto reply = job.result.get();
                (void)AttributedText(reply.text);
                done(std::move(reply));
            } catch (const std::exception& issue) { work.error = std::string(issue.what()); }
            work.busy = false;
        });
    }
};
Work useWork() {
    const auto busy = UseState(false);
    const auto error = UseState(std::string{});
    return {busy, error, UseTaskScope()};
}
View input(State<TextEditingValue> value, std::string label) {
    return TextField(value).Label(label).Variant(TextFieldVariant::Outlined)
        .OnChanged([value](const TextEditingValue& next) { value = next; });
}
View dropdown(std::string value, std::vector<MenuEntry> items) {
    return Scope([value, items] {
        const auto menu = UseMenu();
        const auto anchor = UseViewHandle();
        return Button(value + " ▾").OnClick([menu, anchor, items] { menu.Show(anchor, items); }).With(anchor);
    });
}
View panel() {
    const Labels tr{UseEnvironment<Locale>().LanguageTag().starts_with("zh")};
    const auto docs = UseEnvironment<fp::PanelDocuments>();
    const auto terminal = UseEnvironment<fp::PanelTerminal>();
    const auto root = UseApplication().Directories().data_directory.Child("LeetCode");
    const auto& theme = UseTheme();
    const auto colors = theme.colors;
    const auto work = useWork();
    const auto login = UseState(false);
    const auto user = UseState(std::string{});
    const auto query = UseState(TextEditingValue{});
    const auto level = UseState(size_t{0});
    const auto language = UseState(size_t{0});
    const auto catalog = UseState(std::shared_ptr<const std::vector<lc::Problem>>{});
    const auto online = bool(catalog.Get());
    const auto problems = online ? catalog.Get() : std::make_shared<const std::vector<lc::Problem>>(lc::examples(tr.zh));
    const auto sync = [=] {
        work.start([](std::stop_token stop) {
            lc::Cli cli(stop);
            auto name = cli.user();
            return Reply{name, cli.list()};
        }, [=](Reply reply) {
            user = reply.text;
            catalog = std::make_shared<const std::vector<lc::Problem>>(std::move(reply.problems));
            login = false;
        });
    };
    const auto open = [=](int id) {
        if (work.busy.Get()) return;
        if (!docs.open) { work.error = tr("请更新 OmniFile 以启用答题页。", "Update OmniFile to open practice tabs."); return; }
        const lc::Solution solution{id, language.Get()};
        const auto file = root.Child(solution.name());
        work.start([root, file, online, solution](std::stop_token stop) {
            if (!root.CreateDirectories()) throw std::runtime_error("Cannot create LeetCode directory");
            if (!file.IsFile()) {
                auto text = online ? lc::Cli(stop).code(solution) : lc::starter(solution);
                if (!stop.stop_requested()) lc::createSource(root.Path(), solution, text);
            }
            return Reply{};
        }, [docs, file, work, tr](Reply) {
            if (!(*docs.open)(file, "practice")) work.error = tr("暂时无法打开，请重试。", "Cannot open now. Try again.");
        });
    };
    std::vector<MenuEntry> langs, filters;
    const std::array<std::string, 4> levels{"All", "Easy", "Medium", "Hard"};
    const std::array<std::string, 4> names{tr("全部", "All"), tr("简单", "Easy"), tr("中等", "Medium"), tr("困难", "Hard")};
    for (size_t i = 0; i < std::size(lc::languages); ++i)
        langs.emplace_back(MenuItem(lc::languages[i].name, [language, i] { language = i; }));
    for (size_t i = 0; i < levels.size(); ++i)
        filters.emplace_back(MenuItem(names[i], [level, i] { level = i; }));
    auto indices = std::make_shared<std::vector<size_t>>();
    for (size_t i = 0; i < problems->size(); ++i) {
        const auto& p = problems->at(i);
        if ((!level.Get() || p.difficulty == levels[level.Get()]) && lc::matchesQuery(p, query->text)) indices->push_back(i);
    }
    const auto extent = std::max(54.f, 2.5f * theme.typography.body_medium + 12.f);
    auto list = VirtualList(indices->size(), [=](size_t index) {
        const auto& p = problems->at(indices->at(index));
        const auto difficulty = p.difficulty == "Easy" ? 1 : p.difficulty == "Medium" ? 2 : 3;
        const auto heading = std::to_string(p.id) + ". " + p.title;
        auto details = names[difficulty] + (p.rate.empty() ? "" : "   ·   " + p.rate) + "   " + p.state;
        return Column{
            Text(heading).LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Tooltip(heading)),
            Text(details, TextRole::Label).With(Foreground(difficulty == 3 ? colors.error :
                difficulty == 1 ? colors.primary : colors.on_surface_variant))
        }.With(Frame{.height = extent}, Padding(EdgeInsets::Symmetric(10.f, 4.f)), Spacing(3.f),
               MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Stretch), Focusable{},
               PointerCursor(PointerCursorKind::Hand), theme.interactions.indication,
               Semantics{.role = SemanticRole::Button, .label = heading})
            .OnClick([open, id = p.id] { open(id); }).Key(heading);
    }).ItemExtent(extent).With(ScrollBar(), Grow(), Enabled(!work.busy.Get()));
    const auto identity = online ? user.Get() : tr("访客", "Guest");
    const auto letter = online && !identity.empty() && static_cast<unsigned char>(identity.front()) < 128 ? identity.substr(0, 1) : "LC";
    return Column{
        Column{
            Row{Row{Text(letter, TextRole::Label).With(Foreground(colors.on_primary_container))}
                    .With(Frame{.width=32.f, .height=32.f}, Background(colors.primary_container), CornerRadius(16.f),
                          MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center)),
                Text(identity).LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()),
                Button(online ? tr("刷新", "Sync") : login.Get() ? tr("收起", "Hide") : tr("登录", "Sign in")).OnClick([=] {
                    if (online) sync(); else login = !login.Get();
                }).With(Enabled(!work.busy.Get()))
            }.With(Spacing(6.f), CrossAlign(CrossAxisAlignment::Center)),
            login.Get() ? View(Column{
                Text(tr("在终端登录后，点击同步。", "Sign in from a terminal, then sync."), TextRole::Label),
                Text("leetcode user -l"),
                Flow{
                    terminal.show ? View(Button(tr("打开终端", "Terminal")).OnClick(*terminal.show)) : View{},
                    Button(tr("同步题库", "Sync problems")).OnClick(sync).With(Enabled(!work.busy.Get()))
                }.With(Spacing(4.f))
            }.With(Spacing(5.f))) : View{},
            input(query, tr("搜索题号或标题", "Search ID or title")),
            Flow{dropdown(lc::languages[language.Get()].name, std::move(langs)), dropdown(names[level.Get()], std::move(filters))}
                .With(Spacing(4.f)),
            Text((online ? tr("题库", "Problems") : tr("离线练习", "Offline practice")) + "   ·   " +
                 std::to_string(indices->size()), TextRole::Label).With(Foreground(colors.on_surface_variant), Tooltip(root.Path())),
            work.busy.Get() ? View(ProgressBar()) : View{},
            work.error->empty() ? View{} : View(Text(work.error.Get(), TextRole::Label).With(Foreground(colors.error)))
        }.With(Spacing(8.f), Padding(9.f), CrossAlign(CrossAxisAlignment::Stretch)),
        Divider(), std::move(list)
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), ClipChildren());
}
class Problems final : public fp::SidePanel {
    View Content() override { return Scope(panel); }
};
struct Request {
    std::string id;
    std::uint64_t revision = 0;
    unsigned serial = 0;
    bool operator==(const Request&) const = default;
};
struct ResultView {
    std::string text;
    std::uint64_t revision = 0;
    bool operator==(const ResultView&) const = default;
};
View practice(fp::EditorPreview preview, lc::Solution solution, State<Request> request) {
    const auto work = useWork();
    const Labels tr{UseEnvironment<Locale>().LanguageTag().starts_with("zh")};
    const auto& colors = UseTheme().colors;
    const auto statement = UseState(lc::description(solution.id, tr.zh));
    const auto testcase = UseState(TextEditingValue{});
    const auto result = UseState(ResultView{});
    const auto confirm = UseState(std::optional<std::uint64_t>{});
    const auto reload = [=] {
        work.start([id = solution.id](std::stop_token stop) { return Reply{lc::Cli(stop).show(id)}; },
                   [statement](Reply reply) { statement = std::move(reply.text); });
    };
    const auto judge = [=](bool submit) {
        confirm = std::nullopt;
        result = ResultView{};
        work.start([solution, submit, text = preview.text, test = testcase->text](std::stop_token stop) {
            return Reply{lc::Cli(stop).judge(solution, *text, submit, test)};
        }, [result, rev = preview.revision](Reply reply) { result = ResultView{std::move(reply.text), rev}; });
    };
    Lifecycle([=] { if (statement->empty()) reload(); }, preview.document_id);
    const auto command = request.Get();
    Lifecycle([=] {
        if (command.id.empty() || request->serial != command.serial) return;
        // Consume before dispatch so that a remount cannot repeat a network action.
        request = Request{{}, 0, command.serial};
        if (work.busy.Get() || command.revision != preview.revision) return;
        confirm = std::nullopt;
        if (command.id == "test") judge(false);
        else if (command.id == "submit") confirm = command.revision;
        else if (command.id == "reload") reload();
    }, command.serial);
    auto title = "#" + std::to_string(solution.id);
    for (const auto& problem : lc::examples(tr.zh)) {
        if (problem.id == solution.id) title += "  " + problem.title;
    }
    title += "   ·   " + std::string(lc::languages[solution.language].name);
    const auto canConfirm = confirm.Get() && *confirm.Get() == preview.revision && !work.busy.Get();
    return ScrollView(Column{
        Text(title, TextRole::Title),
        work.busy.Get() ? View(ProgressBar()) : View{},
        work.error->empty() ? View{} : View(Text(work.error.Get()).With(Foreground(colors.error))),
        canConfirm ? View(Column{
            Text(tr("提交当前代码到 LeetCode？包括未保存的修改。", "Submit to LeetCode, including unsaved edits?") + "\n" + preview.filename),
            Flow{Button(tr("确认提交", "Confirm submission")).OnClick([=] { if (confirm.Get() == preview.revision) judge(true); }),
                 Button(tr("取消", "Cancel")).OnClick([confirm] { confirm = std::nullopt; })}.With(Spacing(6.f))
        }.With(Spacing(6.f), Padding(10.f), Background(colors.surface_container_high), CornerRadius(8.f))) : View{},
        result->text.empty() ? View{} : View(Column{
            Text(result->revision == preview.revision ? tr("判题结果", "Result") : tr("旧版本结果", "Previous revision"), TextRole::Label)
                .With(Foreground(colors.primary)), Text(result->text)
        }.With(Spacing(5.f), Padding(10.f), Background(colors.surface_container_high), CornerRadius(8.f))),
        Text(tr("题目详情", "Description"), TextRole::Label).With(Foreground(colors.primary)),
        Text(statement.Get()), Divider(),
        input(testcase, tr("自定义用例（可选）", "Custom input (optional)")),
        Text(tr("用 \\n 分隔参数。运行会把当前代码发送到 LeetCode。", "Separate inputs with \\n. Run sends the current code to LeetCode."), TextRole::Label)
            .With(Foreground(colors.on_surface_variant)),
        Flow{Button(tr("运行", "Run")).OnClick([judge] { judge(false); }),
             Button(tr("提交…", "Submit…")).OnClick([=] { confirm = preview.revision; })}
            .With(Spacing(6.f), Enabled(!work.busy.Get()))
    }.With(Spacing(12.f), Padding(16.f), CrossAlign(CrossAxisAlignment::Stretch))).With(Grow(), ScrollBar());
}
class Practice final : public fp::EditorProvider, public fp::PreviewRunMenu {
    State<Request> request_{Request{}};
    View Content() override {
        return Scope([request = request_]() -> View {
            const auto snapshot = UseEnvironment<fp::EditorPreview>();
            const auto solution = lc::parseName(snapshot.filename);
            if (!snapshot.text || !solution) return Text("Expected <id>.lc.cpp, <id>.lc.py or <id>.lc.java");
            return Scope(practice, snapshot, *solution, request).Key(snapshot.document_id);
        });
    }
    std::vector<fp::PreviewAction> RunActions(std::string_view language_tag) const override {
        const Labels tr{language_tag.starts_with("zh")};
        return {{"test", tr("运行用例", "Run test")}, {"submit", tr("提交…", "Submit…")},
                {"reload", tr("刷新题面", "Refresh problem")}};
    }
    void Invoke(std::string id, std::uint64_t revision) override {
        request_ = Request{std::move(id), revision, request_->serial + 1};
    }
};
} // namespace

constexpr auto sidebar = hpk::BindExtension<fp::SidePanel, Problems>(fp::SidePanels);
constexpr auto provider = hpk::BindExtension<fp::EditorProvider, Practice>(fp::EditorProviders);
HPK_EXPORT_PLUGIN(nullptr, nullptr, sidebar, provider, fp::TranslationBundleFactory)
