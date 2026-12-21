#include "editor_plugins.h"

#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
#include <freeide_editor.h>
#include <huxerui/codeeditor/lsp.h>
#include <chrono>
#include <cctype>
#include <huxerui/huxerui.h>
#include <algorithm>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace folio {
namespace ce = huxerui::codeeditor;
namespace fp = freeide::plugins;

// One connection per workspace. Each tab retains its own document binding. In
// particular two Java tabs cannot launch two JDTLS processes on one -data path.
struct WorkspaceServer {
  std::shared_ptr<ce::LspClient> client;
  huxerui::TaskHandle start;
  std::exception_ptr failure;
  std::size_t users = 0;
  bool starting = true;
};

namespace {
std::shared_ptr<WorkspaceServer> AcquireServer(const fp::LanguageServerOptions& config,
                                                const huxerui::TaskScope& ui) {
  using Key = std::tuple<std::string, std::string, std::vector<std::string>>;
  static std::map<Key, std::weak_ptr<WorkspaceServer>> connections;
  std::erase_if(connections, [](const auto& pair) { return pair.second.expired(); });
  auto& entry = connections[{config.root, config.executable, config.arguments}];
  auto server = entry.lock();
  if (!server || !server->users || (!server->starting && !server->client->IsRunning())) {
    ce::LspClientOptions options;
    options.executable = config.executable;
    options.arguments = config.arguments;
    if (!config.root.empty()) options.root_uri = huxerui::File(config.root).ToUri();
    options.max_document_bytes = 0;
    server = std::make_shared<WorkspaceServer>();
    server->client = std::make_shared<ce::LspClient>(std::move(options));
    entry = server;
    server->start = ui.Launch([server]() -> huxerui::Task<void> {
      try { co_await server->client->StartAsync(); }
      catch (...) { server->failure = std::current_exception(); }
      server->starting = false;
    });
  }
  ++server->users;
  return server;
}
} // namespace

struct EditorPluginMount::CaretOverrides {
  ce::CaretShape Latest() const {
    return values.empty() ? ce::CaretShape::Bar : values.back().second;
  }
  void Remove(const Session* session) {
    std::erase_if(values, [session](const auto& entry) { return entry.first == session; });
  }

  std::vector<std::pair<const Session*, ce::CaretShape>> values;
  huxerui::State<ce::CaretShape> effective{ce::CaretShape::Bar};
};

class EditorPluginMount::Session final : public fp::EditorSession, public fp::EditorTools, public fp::EditorServiceStatus,
    public fp::EditorLanguageServer,
    public std::enable_shared_from_this<Session> {
public:
  Session(ce::EditorController editor, std::string package, std::weak_ptr<void> handle,
      std::shared_ptr<CaretOverrides> caret, std::string path)
      : editor_(std::move(editor)), package_(std::move(package)), handle_(std::move(handle)),
        caret_(std::move(caret)), path_(std::move(path)), ui_(huxerui::UseApplicationTaskScope()) {}
  std::string Path() const override { return Alive() ? path_ : std::string{}; }
  std::size_t ByteLength() const override {
    const auto doc = Alive() ? editor_.GetDocument() : std::nullopt;
    return doc ? doc->GetByteLength() : 0;
  }
  std::uint64_t Revision() const override { return revision_; }
  void Observe(Observer observer) override {
    if (alive_) observer_ = std::move(observer);
  }
  void Changed(const ce::TextChangedEvent& event) {
    if (binding_) {
      try {
        binding_->OnTextChanged(event);
        ScheduleCompletion(event);
      } catch (const std::exception& error) {
        StopServer();
        report_(Phase::Failed, error.what());
      }
    }
    ++revision_;
    if (issues_) ClearIssues();
    if (!observer_) return;
    std::vector<fp::DocumentEdit> edits;
    for (const auto& change : event.changes) {
      const auto& r = change.range;
      edits.push_back({{{r.start.line, r.start.column}, {r.end.line, r.end.column}}, change.new_text});
    }
    const auto pin = handle_.lock();
    if (!pin) return;
    auto notify = observer_;
    try { notify(revision_, edits); } catch (...) { observer_ = {}; }
  }
  void Deliver(fp::EditorResult result) override {
    ui_.Post([weak = weak_from_this(), result = std::move(result)]() mutable {
      auto self = weak.lock();
      if (!self || !self->Alive() || self->revision_ != result.revision) return;
      if (result.cursor && (*result.cursor != self->Cursor() || self->IsComposing())) return;
      if (result.issues) {
        self->ClearIssues();
        ce::LineDecorations<ce::Diagnostic> lines;
        for (const auto& issue : *result.issues) {
          const auto& start = issue.range.start;
          const auto& end = issue.range.end;
          if (start.line >= self->LineCount() || start.column > INT32_MAX) continue;
          const auto width = end.line == start.line && end.column > start.column ? end.column - start.column : 1;
          lines[start.line].push_back({static_cast<std::uint32_t>(start.column),
              static_cast<std::uint32_t>(std::min<std::size_t>(width, INT32_MAX)),
              static_cast<ce::DiagnosticSeverity>(issue.severity)});
        }
        if (!lines.empty()) self->issues_ = self->editor_.SetBatchLineDiagnostics(std::move(lines));
      }
      if (!result.completions.empty()) {
        std::vector<ce::CompletionItem> entries;
        for (auto& entry : result.completions) {
          ce::CompletionItem item;
          item.label = std::move(entry.label);
          item.detail = std::move(entry.detail);
          if (const auto& r = entry.replace) {
            item.text_edit = ce::TextEdit{{{r->start.line,r->start.column},{r->end.line,r->end.column}}, std::move(entry.insert)};
          } else item.insert_text = std::move(entry.insert);
          entries.push_back(std::move(item));
        }
        self->presented_ = self->editor_.ShowCompletionItems(std::move(entries));
      }
      if (!result.status.empty()) {
        auto it = self->items_.find("activity");
        if (it != self->items_.end()) {
          auto item = it->second;
          item.text = std::move(result.status);
          item.tooltip = std::move(result.tooltip);
          self->PublishStatus(std::move(item));
        }
      }
    });
  }
  void ClearIssues() {
    if (std::exchange(issues_, false)) editor_.ClearDiagnostics();
  }
  bool Alive() const override { return alive_ && editor_.GetDocument().has_value(); }
  bool ReadOnly() const override {
    const auto handle = editor_.GetSettings();
    const auto settings = handle ? handle->Get() : std::nullopt;
    return !Alive() || !settings || settings->read_only;
  }
  std::string Text() const override { const auto d = Alive() ? editor_.GetDocument() : std::nullopt; return d ? d->GetText() : ""; }
  std::string Line(std::size_t index) const override { const auto d = Alive() ? editor_.GetDocument() : std::nullopt; return d ? d->GetLineText(index) : ""; }
  std::size_t LineCount() const override { const auto d = Alive() ? editor_.GetDocument() : std::nullopt; return d ? d->GetLineCount() : 0; }
  fp::EditorPosition Cursor() const override {
    const auto p = Alive() ? editor_.GetCursorPosition() : std::nullopt;
    return p ? fp::EditorPosition{p->line, p->column} : fp::EditorPosition{};
  }
  bool Move(fp::EditorPosition p) override { return Alive() && editor_.GotoPosition({p.line, p.column}); }
  std::optional<fp::EditorRange> Selection() const override {
    const auto r = Alive() ? editor_.GetSelection() : std::nullopt;
    if (!r) return {};
    return fp::EditorRange{{r->start.line, r->start.column}, {r->end.line, r->end.column}};
  }
  bool Select(fp::EditorRange r) override { return Alive() && editor_.SetSelection({{r.start.line,r.start.column},{r.end.line,r.end.column}}); }
  bool Replace(fp::EditorRange r, std::string text) override {
    return Alive() && !ReadOnly() && editor_.ReplaceText({{r.start.line,r.start.column},{r.end.line,r.end.column}}, std::move(text));
  }
  bool Undo() override { return Alive() && !ReadOnly() && editor_.Undo(); }
  bool Redo() override { return Alive() && !ReadOnly() && editor_.Redo(); }
  bool Copy() override { return Alive() && editor_.CopyToClipboard(); }
  bool Paste() override { return Alive() && !ReadOnly() && editor_.PasteFromClipboard(); }
  bool IsComposing() const override { return Alive() && editor_.IsComposing(); }
  bool CancelComposition() override { return Alive() && editor_.CancelComposition(); }
  bool SetTextInputEnabled(bool enabled) override {
    if (!Alive()) return false;
    const auto handle = editor_.GetSettings();
    auto settings = handle ? handle->Get() : std::nullopt;
    if (!settings) return false;
    settings->text_input_enabled = enabled;
    if (!handle->Apply(*settings)) return false;
    input_enabled_ = enabled;
    return true;
  }
  bool PublishStatus(fp::StatusItem item) override {
    if (!Alive() || !fp::detail::IsIdentity(item.id) || item.text.size() > 128 ||
        item.tooltip.size() > 512 ||
        (item.side != fp::StatusBarSide::Left && item.side != fp::StatusBarSide::Right) ||
        (!items_.contains(item.id) && items_.size() >= 32) || item.actions.size() > 16) return false;
    std::set<std::string, std::less<>> action_ids;
    for (const auto& action : item.actions) {
      if (!fp::detail::IsIdentity(action.id) || action.text.size() > 128 ||
          !action_ids.insert(action.id).second) return false;
    }
    const auto id = item.id;
    items_.insert_or_assign(id, std::move(item));
    RefreshStatuses();
    return true;
  }
  bool SetStatusTooltip(std::string_view id, std::string tooltip) override {
    if (!Alive() || tooltip.size() > 512) return false;
    const auto found = items_.find(id);
    if (found == items_.end()) return false;
    found->second.tooltip = std::move(tooltip);
    RefreshStatuses();
    return true;
  }
#ifdef FREEIDE_HAS_BUILTIN_LSP
  void PinExtension(const std::shared_ptr<language::BuiltinEditor>& extension) {
    handle_ = extension;
    language_editor_ = extension;
  }
#endif
  bool StartLanguageServer(fp::LanguageServerOptions options) override {
    auto name = options.executable;
    return StartConfiguredServer(std::move(options), std::move(name));
  }
  bool StartConfiguredServer(fp::LanguageServerOptions options, std::string name) {
    if (ReadOnly() || path_.empty() || server_ || options.language.empty() ||
        options.executable.empty() || name.empty() || name.size() > 128) return false;
    if (!PublishStatus({.id="activity", .text="LSP", .tooltip="Language Server Protocol · Ctrl+Space",
                        .side=fp::StatusBarSide::Right, .activate=[this] {
                          if (client_) StopServer();
                          else StartServer();
                        }})) return false;
    server_name_ = std::move(name);
    server_ = std::move(options);
    StartServer();
    return true;
  }
  bool RequestHover(std::optional<fp::EditorPosition> position, fp::EditorLanguageServer::HoverResult result) override {
    hover_.Cancel();
    hover_position_ = position;
    if (!position) return true;
    if (!result || !binding_ || !binding_->IsOpen()) return false;
    const auto revision = revision_;
    hover_ = ui_.Launch([self = shared_from_this(), position = *position, revision, result = std::move(result)]() mutable -> huxerui::Task<void> {
      try {
        co_await huxerui::Delay(std::chrono::milliseconds(300));
        if (self->hover_position_ != position) co_return;
        auto text = co_await self->binding_->HoverAsync({position.line, position.column});
        if (self->Alive() && self->revision_ == revision && self->hover_position_ == position) result(std::move(text));
      } catch (...) {}
    });
    return true;
  }
  bool RequestDefinition(fp::EditorPosition position, fp::EditorLanguageServer::LocationsResult result) override {
    if (!result || !binding_ || !binding_->IsOpen()) return false;
    const auto revision = revision_;
    command_.Cancel();
    command_ = ui_.Launch([self = shared_from_this(), position, revision, result = std::move(result)]() mutable -> huxerui::Task<void> {
      try {
        const auto locations = co_await self->binding_->DefinitionAsync({position.line, position.column});
        if (!self->Alive() || self->revision_ != revision || self->Cursor() != position) co_return;
        std::vector<fp::LanguageServerLocation> converted;
        for (const auto& location : locations) {
          converted.push_back({location.uri.ToString(),
              {{location.range.start.line, location.range.start.column},
               {location.range.end.line, location.range.end.column}}});
        }
        result(std::move(converted));
      } catch (...) {}
    });
    return true;
  }
  bool RequestReferences(fp::EditorPosition position, fp::EditorLanguageServer::LocationsResult result) override {
    if (!result || !binding_ || !binding_->IsOpen()) return false;
    const auto revision = revision_;
    command_.Cancel();
    command_ = ui_.Launch([self = shared_from_this(), position, revision, result = std::move(result)]() mutable -> huxerui::Task<void> {
      try {
        const auto locations = co_await self->binding_->ReferencesAsync({position.line, position.column}, false);
        if (!self->Alive() || self->revision_ != revision || self->Cursor() != position) co_return;
        std::vector<fp::LanguageServerLocation> converted;
        for (const auto& location : locations) {
          converted.push_back({location.uri.ToString(),
              {{location.range.start.line, location.range.start.column},
               {location.range.end.line, location.range.end.column}}});
        }
        result(std::move(converted));
      } catch (...) {}
    });
    return true;
  }
  ce::LspEditorBinding* Binding() { return binding_ && binding_->IsOpen() ? &*binding_ : nullptr; }
  void CancelCompletion() { completion_.Cancel(); }
  Report TrackService(std::string id, std::string name) override {
    if (!Alive() || !items_.contains(id) || name.empty() || name.size() > 128) return {};
    auto& track = services_[id];
    track.state = StatusService{name};
    const auto generation = ++generation_;
    track.generation = generation;
    RefreshStatuses();
    // A late server reply must not change the status of a restarted service.
    return [weak = weak_from_this(), ui = ui_, id, generation](Phase phase, std::string detail) {
      if (detail.size() > 512) detail.clear();
      ui.Post([weak, id, generation, phase, detail = std::move(detail)] {
        const auto self = weak.lock();
        if (!self || !self->Alive()) return;
        auto found = self->services_.find(id);
        if (found == self->services_.end() || found->second.generation != generation) return;
        auto& state = found->second.state;
        auto value = state.Get();
        switch (phase) {
          case Phase::Loading: value.phase = StatusService::Phase::Loading; break;
          case Phase::Running: value.phase = StatusService::Phase::Running; break;
          case Phase::Stopped: value.phase = StatusService::Phase::Stopped; break;
          case Phase::Failed: value.phase = StatusService::Phase::Failed; break;
        }
        value.detail = detail;
        state = std::move(value);
      });
    };
  }
  bool RemoveStatus(std::string_view id) override {
    if (!Alive() || !fp::detail::IsIdentity(id)) return false;
    const auto found = items_.find(id);
    if (found == items_.end()) return false;
    services_.erase(found->first);
    items_.erase(found);
    RefreshStatuses();
    return true;
  }
  bool SetCaretShape(fp::EditorCaretShape shape) override {
    if (!Alive()) return false;
    ce::CaretShape native_shape;
    switch (shape) {
      case fp::EditorCaretShape::Bar: native_shape = ce::CaretShape::Bar; break;
      case fp::EditorCaretShape::Block: native_shape = ce::CaretShape::Block; break;
      case fp::EditorCaretShape::Underline: native_shape = ce::CaretShape::Underline; break;
      default: return false;
    }
    if (!ApplyCaretShape(native_shape)) return false;
    caret_->Remove(this);
    caret_->values.emplace_back(this, native_shape);
    caret_->effective = native_shape;
    return true;
  }
  std::vector<EditorStatusItem> StatusItems() const {
    (void)status_revision_.Get();
    return status_items_;
  }
  void Invalidate() {
    if (!alive_) return;
    StopServer();
    observer_ = {};
    ClearIssues();
    if (presented_) editor_.DismissCompletion();
    (void)SetTextInputEnabled(true);
    alive_ = false;
    const bool owns_caret = !caret_->values.empty() && caret_->values.back().first == this;
    caret_->Remove(this);
    if (owns_caret) {
      const auto shape = caret_->Latest();
      (void)ApplyCaretShape(shape);
      caret_->effective = shape;
    }
    // Destroy plugin callbacks while the mount still owns the extension handle.
    services_.clear();
    items_.clear();
    status_items_.clear();
    ++status_revision_;
  }
  bool InputEnabled() const { return input_enabled_.Get(); }
private:
  void StartServer() {
    report_ = TrackService("activity", server_name_);
    if (!report_) return;
    client_ = AcquireServer(*server_, ui_);
    service_task_ = ui_.Launch([self = shared_from_this(), client = client_]() -> huxerui::Task<void> {
      try {
        while (client->starting) co_await huxerui::Delay(std::chrono::milliseconds(40));
        if (self->client_ != client) co_return;
        if (client->failure) std::rethrow_exception(client->failure);
        self->binding_.emplace(*client->client, self->editor_);
        if (!self->binding_->OpenDocument(huxerui::File(self->path_).ToUri(), self->server_->language)) {
          throw std::runtime_error("Cannot open this document with the language server");
        }
        // The binding exposes diagnostics by reference without a change callback.
        // Only publish changes to the panel, independently of the input path.
        // clangd initializes before it has read the file. Keep the spinner until
        // it publishes the first diagnostics, including a clean (empty) result.
        const bool wait_for_diagnostics = self->server_name_ == "clangd" || self->server_name_ == "clangd.exe";
        std::optional<std::string> last;
        while (self->binding_->IsOpen()) {
          const auto& issues = self->binding_->GetDiagnostics();
          const std::string_view detail = issues.empty() ? std::string_view{} : issues.front().message;
          if ((!wait_for_diagnostics || self->binding_->HasPublishedDiagnostics()) && (!last || *last != detail)) {
            last = detail;
            self->report_(Phase::Running, *last);
          }
          co_await huxerui::Delay(std::chrono::milliseconds(250));
        }
        throw std::runtime_error("Language server disconnected");
      } catch (const std::exception& error) {
        if (self->client_ != client) co_return;
        self->CloseBinding();
        self->ReleaseServer();
        self->report_(Phase::Failed, error.what());
      }
    });
  }
  void CloseBinding() {
#ifdef FREEIDE_HAS_BUILTIN_LSP
    if (auto extension = language_editor_.lock()) extension->Reset();
#endif
    completion_.Cancel();
    command_.Cancel();
    hover_.Cancel();
    hover_position_.reset();
    binding_.reset();
  }
  void StopServer() {
    service_task_.Cancel();
    CloseBinding();
    if (!client_) return;
    report_(Phase::Stopped, {});
    ReleaseServer();
  }
  void ReleaseServer() {
    auto server = std::exchange(client_, {});
    if (!server || --server->users) return;
    server->start.Cancel();
    ui_.Launch([client = server->client]() -> huxerui::Task<void> {
      try { co_await client->StopAsync(); }
      catch (const std::exception&) { /* The client closes a disconnected transport on destruction. */ }
    });
  }
  void ScheduleCompletion(const ce::TextChangedEvent& event) {
    completion_.Cancel();
    if (event.changes.size() != 1 || editor_.IsComposing() ||
        event.kind == ce::TextChangeKind::UNDO || event.kind == ce::TextChangeKind::REDO ||
        (event.source != ce::EditorActionSource::KEYBOARD && event.source != ce::EditorActionSource::IME)) return;
    // CodeEditor handles server trigger characters and Ctrl+Space. Also offer
    // completion after a pause when typing an ordinary identifier.
    const auto& change = event.changes.front();
    const auto& text = change.new_text;
    if (text.empty() || text.size() > 4) return;
    // The editor supplies valid UTF-8. Only a single scalar can start the idle timer.
    const auto first = static_cast<unsigned char>(text.front());
    if (first < 0x80 && first != '_' && !std::isalnum(first)) return;
    if (text.size() != (first < 0x80 ? 1 : first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4)) return;
    auto expected = change.range.start;
    expected.column += text.size() == 4 ? 2 : 1;
    completion_ = ui_.Launch([weak = weak_from_this(), expected]() -> huxerui::Task<void> {
      co_await huxerui::Delay(std::chrono::milliseconds(180));
      const auto self = weak.lock();
      if (self && self->binding_ && self->binding_->IsOpen() && self->editor_.GetCursorPosition() == expected)
        self->editor_.TriggerCompletionIfIdle();
    });
  }
  bool ApplyCaretShape(ce::CaretShape shape) {
    const auto handle = editor_.GetSettings();
    auto settings = handle ? handle->Get() : std::nullopt;
    if (!settings) return false;
    settings->caret_shape = shape;
    return handle->Apply(*settings);
  }
  void RefreshStatuses() {
    std::vector<EditorStatusItem> entries;
    for (const auto& [id, item] : items_) {
      // Copy data fields individually: plugin callbacks never escape this session.
      EditorStatusItem entry{package_ + ":" + id, item.text, item.tooltip, item.icon,
          item.side == fp::StatusBarSide::Right, item.priority, item.enabled, {}};
      if (auto service = services_.find(id); service != services_.end()) entry.service = service->second.state;
      if (item.activate) entry.activate = [weak = weak_from_this(), id] {
        if (const auto session = weak.lock()) session->Activate(id);
      };
      for (const auto& action : item.actions) {
        StatusBarAction wrapped{action.id, action.text, action.enabled, action.checked, {}};
        if (action.activate) wrapped.activate = [weak = weak_from_this(), id, action_id = action.id] {
          if (const auto session = weak.lock()) session->ActivateAction(id, action_id);
        };
        entry.actions.push_back(std::move(wrapped));
      }
      entries.push_back(std::move(entry));
    }
    status_items_ = std::move(entries);
    ++status_revision_;
  }
  void Activate(const std::string& id) {
    // A callback can synchronously close its editor. Pin the handle until the
    // local callback copy is destroyed, even if Detach clears mount ownership.
    const auto pin = handle_.lock();
    if (!pin || !Alive()) return;
    const auto found = items_.find(id);
    if (found == items_.end() || !found->second.enabled || !found->second.activate) return;
    auto callback = found->second.activate;
    try { callback(); }
    catch (...) { (void)RemoveStatus(id); }
  }
  void ActivateAction(const std::string& id, const std::string& action_id) {
    // Pin before copying plugin code so callback destruction precedes unload,
    // including when the action synchronously closes or republishes its editor.
    const auto pin = handle_.lock();
    if (!pin || !Alive()) return;
    const auto found = items_.find(id);
    if (found == items_.end() || !found->second.enabled) return;
    const auto& actions = found->second.actions;
    const auto action = std::find_if(actions.begin(), actions.end(), [&](const auto& candidate) {
      return candidate.id == action_id;
    });
    if (action == actions.end() || !action->enabled || !action->activate) return;
    auto callback = action->activate;
    try { callback(); }
    catch (...) { (void)RemoveStatus(id); }
  }
  ce::EditorController editor_;
  std::string package_;
  std::weak_ptr<void> handle_;
#ifdef FREEIDE_HAS_BUILTIN_LSP
  std::weak_ptr<language::BuiltinEditor> language_editor_;
#endif
  std::map<std::string, fp::StatusItem, std::less<>> items_;
  std::shared_ptr<CaretOverrides> caret_;
  struct ServiceTrack {
    huxerui::State<StatusService> state{StatusService{}};
    std::uint64_t generation = 0;
  };
  std::map<std::string, ServiceTrack> services_;
  std::uint64_t generation_ = 0;
  std::vector<EditorStatusItem> status_items_;
  huxerui::State<std::uint64_t> status_revision_{0};
  std::string path_;
  huxerui::TaskScope ui_;
  std::string server_name_;
  std::optional<fp::LanguageServerOptions> server_;
  std::shared_ptr<WorkspaceServer> client_;
  std::optional<ce::LspEditorBinding> binding_;
  huxerui::TaskHandle service_task_, completion_, command_, hover_;
  std::optional<fp::EditorPosition> hover_position_;
  Report report_;
  Observer observer_;
  std::uint64_t revision_ = 0;
  bool issues_ = false, presented_ = false;
  bool alive_ = true;
  // Only recompose the editor when an extension actually changes input mode.
  huxerui::State<bool> input_enabled_{true};
};

EditorPluginMount::EditorPluginMount(std::shared_ptr<FilePlugins> plugins, ce::EditorController editor,
                                     std::string path, std::string lsp_configuration
#ifdef FREEIDE_HAS_BUILTIN_LSP
                                     , std::optional<language::EditorUi> ui
#endif
                                     )
    : caret_(std::make_shared<CaretOverrides>()) {
#ifdef FREEIDE_HAS_BUILTIN_LSP
  if (ui) {
    auto session = std::make_shared<Session>(editor, language::builtin_id, std::weak_ptr<void>{}, caret_, path);
    auto candidate = language::CreateBuiltinExtension(std::move(lsp_configuration),
        [weak = std::weak_ptr(session)](fp::LanguageServerOptions options, std::string name) {
          const auto owner = weak.lock();
          return owner && owner->StartConfiguredServer(std::move(options), std::move(name));
        }, editor, std::move(*ui), [weak = std::weak_ptr(session)] {
          const auto owner = weak.lock();
          return owner ? owner->Binding() : nullptr;
        });
    session->PinExtension(candidate);
    try {
      candidate->Attach(session);
      language_editor = std::move(candidate);
      sessions_.push_back(std::move(session));
    } catch (...) {
      session->Invalidate();
      try { candidate->Detach(); } catch (...) {}
    }
  }
#endif
  auto candidates = plugins->CreateEditorExtensions();
  for (auto& [package, candidate] : candidates) {
    auto session = std::make_shared<Session>(editor, package, candidate, caret_, path);
    try {
      (*candidate)->Attach(session);
      handles_.push_back(candidate);
      sessions_.push_back(std::move(session));
    } catch (...) {
      try { throw; }
      catch (const std::exception& error) { plugins->startup_error = error.what(); }
      catch (...) { plugins->startup_error = "Editor extension failed to attach"; }
      session->Invalidate();
      try { (*candidate)->Detach(); } catch (...) {}
    }
  }
}
void EditorPluginMount::Changed(const ce::TextChangedEvent& change) {
#ifdef FREEIDE_HAS_BUILTIN_LSP
  if (language_editor) language_editor->Dismiss();
#endif
  for (const auto& session : sessions_) session->Changed(change);
}
EditorPluginMount::~EditorPluginMount() { Detach(); }
void EditorPluginMount::Detach() {
  for (const auto& session : sessions_) session->Invalidate();
#ifdef FREEIDE_HAS_BUILTIN_LSP
  if (auto extension = std::exchange(language_editor, {})) extension->Detach();
#endif
  for (auto& handle : handles_) {
    try { (*handle)->Detach(); } catch (...) {}
  }
  handles_.clear();
}
void EditorPluginMount::CancelCompletion() {
  for (const auto& session : sessions_) session->CancelCompletion();
}
bool EditorPluginMount::HandleKey(const huxerui::KeyEvent& event) {
  if (event.type == huxerui::KeyEventType::Down && (event.key == huxerui::Key::Escape || event.key == huxerui::Key::Space))
    CancelCompletion();
#ifdef FREEIDE_HAS_BUILTIN_LSP
  if (language_editor && language_editor->HandleKey(event)) return true;
#endif
  for (const auto& handle : handles_) {
    try { if ((*handle)->HandleKey(event)) return true; }
    catch (...) { Detach(); return false; }
  }
  return false;
}
void EditorPluginMount::Hover(std::optional<fp::EditorPosition> position) {
#ifdef FREEIDE_HAS_BUILTIN_LSP
  if (language_editor) language_editor->HandleHover(position);
#endif
  for (const auto& handle : handles_) {
    try { (*handle)->HandleHover(position); }
    catch (...) { Detach(); return; }
  }
}
std::string EditorPluginMount::Status() const {
  for (const auto& handle : handles_) {
    try { return (*handle)->Status(); } catch (...) {}
  }
  return {};
}
std::vector<EditorStatusItem> EditorPluginMount::StatusItems() const {
  std::vector<EditorStatusItem> entries;
  for (const auto& session : sessions_) {
    auto published = session->StatusItems();
    entries.insert(entries.end(), std::make_move_iterator(published.begin()),
        std::make_move_iterator(published.end()));
  }
  std::sort(entries.begin(), entries.end(), [](const auto& left, const auto& right) {
    if (left.right != right.right) return left.right < right.right;
    if (left.priority != right.priority) return left.priority > right.priority;
    return left.id < right.id;
  });
  return entries;
}
bool EditorPluginMount::TextInputEnabled() const {
  return std::all_of(sessions_.begin(), sessions_.end(), [](const auto& session) {
    return session->InputEnabled();
  });
}

ce::CaretShape EditorPluginMount::CaretShape() const { return caret_->effective.Get(); }
namespace {
struct SettingsMount {
  std::shared_ptr<SettingsPageHandle> handle;
  huxerui::View content;
};
}

[[huxerui::composable]]
huxerui::View PluginSettingsContent(std::shared_ptr<FilePlugins> plugins, std::string id) {
  using namespace huxerui;
  const auto mounted = UseState(std::shared_ptr<SettingsMount>{});
  const auto error = UseState(std::string{});
  const auto revision = plugins ? plugins->revision.Get() : 0;
  const bool available = plugins && plugins->ready.Get() &&
      plugins->package_work.Get() != FilePlugins::PackageWork::Changing &&
      plugins->package_work.Get() != FilePlugins::PackageWork::Installing;
  Lifecycle([=] {
    mounted = nullptr;
    error = std::string{};
    if (!available) return;
    try {
      auto handle = plugins->CreateSettingsPage(id);
      if (handle) mounted = std::make_shared<SettingsMount>(SettingsMount{handle, (*handle)->Content()});
    } catch (const std::exception& failure) { error = failure.what(); }
  }, available, revision, id);
  const auto instance = mounted.Get();
  return instance ? ProvideEnvironment(plugins->Translations(id, UseEnvironment<Locale>()),
                      View(Scope([instance] { return instance->content; })))
                  : View(Text(error->empty() ? "Plugin settings are unavailable during package changes." : error.Get()));
}

} // namespace folio
#endif
