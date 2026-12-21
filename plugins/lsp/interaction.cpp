#include "builtin.h"

#include <algorithm>
#include <chrono>
#include <string_view>
#include <utility>

namespace language {
namespace {
using namespace huxerui;

// HoverAsync flattens MarkedString and MarkupContent. Keep signatures and code
// verbatim, but make Javadoc list labels readable in the plain text popup.
std::string HoverText(std::string_view input) {
  std::string result;
  bool in_code = false;
  while (!input.empty()) {
    const auto end = input.find('\n');
    auto line = input.substr(0, end);
    input.remove_prefix(end == input.npos ? input.size() : end + 1);
    if (line.starts_with("```")) {
      in_code = !in_code;
      continue;
    }
    if (!result.empty()) result += '\n';
    const auto first = line.find_first_not_of(" \t");
    if (!in_code && first != line.npos && line.substr(first).starts_with("* **")) {
      const auto close = line.find("**", first + 4);
      if (close != line.npos) {
        result += line.substr(0, first);
        result += "• ";
        result += line.substr(first + 4, close - first - 4);
        line.remove_prefix(close + 2);
      }
    } else if (!in_code && line.starts_with("Source: *[") && line.ends_with(")*")) {
      const auto close = line.find("](");
      if (close != line.npos) {
        result += "Source: ";
        line = line.substr(10, close - 10);
      }
    }
    result += line;
  }
  return result;
}

[[huxerui::composable]]
View Documentation(const std::string& text, const std::string& diagnostic) {
  const auto& colors = UseTheme().colors;
  return Column{
    diagnostic.empty() ? View{} : View(Text(diagnostic).LineLimit(4).Overflow(TextOverflow::Ellipsis)
        .With(FontSize(13.0F), Foreground(colors.error))),
    diagnostic.empty() || text.empty() ? View{} : View(Divider()),
    text.empty() ? View{} : View(Text(text).Style({Font::Monospace(13.0F), colors.on_surface})
        .LineLimit(12).Overflow(TextOverflow::Ellipsis)),
  }.With(Frame{.max_width=500.0F}, Padding(10.0F), Spacing(6.0F), Background(colors.surface_container_high),
      Border{colors.outline, 0.5F}, CornerRadius(6.0F)).Key("lsp-documentation");
}

using Results = std::vector<ce::LspLocation>;
[[huxerui::composable]]
View LocationsCard(std::string title, std::shared_ptr<const Results> rows, ce::EditorController editor,
                   File current, std::function<void(std::size_t)> pick) {
  const auto& colors = UseTheme().colors;
  const auto count = rows->size();
  const auto indication = UseTheme().interactions.indication;
  return Column{
    Text(title + "  ·  " + std::to_string(count), TextRole::Label).With(Foreground(colors.on_surface_variant)),
    Divider(),
    VirtualList(count, [=](std::size_t index) {
      const auto& item = rows->at(index);
      const auto point = item.range.start;
      const File file(item.uri);
      auto label = file.Name() + "  " + std::to_string(point.line+1) + ":" + std::to_string(point.column+1);
      auto snippet = file.Path();
      if (file == current) {
        if (const auto doc = editor.GetDocument(); doc && point.line < doc->GetLineCount()) {
          snippet = doc->GetLineSlice(point.line, point.column > 25 ? point.column-25 : 0, 100);
          snippet.erase(0, snippet.find_first_not_of(" \t"));
        }
      }
      return Row{
        Text(label, TextRole::Label).LineLimit(1).Overflow(TextOverflow::Ellipsis)
            .With(Frame{.max_width=170.0F}, Foreground(colors.primary)),
        Text(snippet).Style({Font::Monospace(12.0F), colors.on_surface}).LineLimit(1)
            .Overflow(TextOverflow::Ellipsis).With(Grow()),
      }.OnClick([pick, index] { pick(index); })
       .With(Spacing(10.0F), Padding(5.0F), CrossAlign(CrossAxisAlignment::Center),
             PointerCursor(PointerCursorKind::Hand), indication,
             Semantics{.role=SemanticRole::ListItem, .label=label, .value=snippet}).Key(index);
    }).ItemExtent(34.0F).With(Frame{.height=34.0F*std::min<std::size_t>(count, 7)}, ScrollBar()),
  }.With(Frame{.width=460.0F}, Padding(10.0F), Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch),
         Background(colors.surface), Border{colors.outline, 0.5F}, CornerRadius(7.0F),
         Shadow{.color=Color::Rgb(0,0,0,0.15F),.offset={0,2},.blur_radius=8.0F}).Key("lsp-locations");
}
}

BuiltinEditor::BuiltinEditor(ce::EditorController editor, EditorUi ui, Binding binding)
    : editor_(std::move(editor)), ui_(std::move(ui)), binding_(std::move(binding)), tasks_(UseApplicationTaskScope()) {}

void BuiltinEditor::Enable(std::string path) {
  file_.emplace(std::move(path));
  editor_.SetContextMenuItemProvider([weak = weak_from_this()](const ce::ContextMenuRequest& request) {
    std::vector<ce::ContextMenuSection> sections;
    const auto self = weak.lock();
    if (!self) return sections;
    self->Dismiss();
    const auto& ui = self->ui_;
    const bool ready = self->binding_();
    sections.push_back({{{"lsp.definition",ui.definition,"F12",ready},
                         {"lsp.references",ui.references,"Shift+F12",ready},
                         {"lsp.documentation",ui.documentation,{},ready}}});
    sections.push_back({{{"lsp.format",ui.format,request.has_selection ? "" : "Ctrl+Alt+L",ready}}});
    if (request.has_selection) sections.back().items.push_back({"lsp.selection",ui.format_selection,"Ctrl+Alt+L",ready});
    if (!request.link_target.empty()) sections.push_back({{{"open_link",ui.open_link},{"copy_link",ui.copy_link}}});
    if (request.has_selection) sections.push_back({{{"cut",ui.cut},{"copy",ui.copy}}});
    sections.push_back({{{"paste",ui.paste},{"select_all",ui.select_all}}});
    return sections;
  });
}
void BuiltinEditor::Disable() {
  Reset();
  if (file_) editor_.SetContextMenuItemProvider({});
  file_.reset();
}
void BuiltinEditor::HideTip() {
  hover_.Cancel();
  hovered_.reset();
  if (auto id = std::exchange(tip_, {})) ui_.popup.Dismiss(*id);
}
void BuiltinEditor::Dismiss() {
  HideTip();
  if (auto id = std::exchange(list_, {})) ui_.popup.Dismiss(*id);
}
void BuiltinEditor::Reset() {
  command_.Cancel();
  Dismiss();
}
void BuiltinEditor::Tip(ce::TextPosition position, std::string text, std::string diagnostic) {
  const auto bounds = editor_.GetPositionRect(position);
  if (!bounds || bounds->IsEmpty() || list_) return;
  auto content = [text = std::move(text), diagnostic = std::move(diagnostic)] { return Documentation(text, diagnostic); };
  if (tip_ && ui_.popup.UpdateAnchor(*tip_, *bounds) && ui_.popup.Update(*tip_, content)) return;
  tip_ = ui_.popup.ShowAtAnchor(ui_.anchor, *bounds, std::move(content), {
      .placement={.side=AnchorSide::Above}, .gap=6.0F, .dismiss_on_outside_press=false, .retain_anchor_focus=true});
}
void BuiltinEditor::HandleHover(std::optional<freeide::plugins::EditorPosition> p) {
  if (!file_ || list_) return;
  Hover(p ? std::optional<ce::TextPosition>({p->line,p->column}) : std::nullopt, false);
}
void BuiltinEditor::Hover(std::optional<ce::TextPosition> position, bool explicit_request) {
  if (!explicit_request && position && hovered_ == position) return;
  HideTip();
  if (!position || !binding_()) return;
  hovered_ = position;
  hover_ = tasks_.Launch([self=shared_from_this(), p=*position, explicit_request]() -> Task<void> {
    if (!explicit_request) co_await Delay(std::chrono::milliseconds(320));
    auto* binding = self->binding_();
    if (!binding || self->hovered_ != p) co_return;
    const auto version = binding->GetVersion();
    std::string diagnostic, text;
    for (const auto& issue : binding->GetDiagnostics()) {
      if (!issue.range.contains(p)) continue;
      if (!diagnostic.empty()) diagnostic += '\n';
      diagnostic += issue.message;
    }
    if (!diagnostic.empty()) self->Tip(p, {}, diagnostic);
    try { text = HoverText(co_await binding->HoverAsync(p)); }
    catch (const std::exception& error) { if (explicit_request) text = error.what(); }
    if (self->hovered_ != p || self->binding_() != binding || binding->GetVersion() != version) co_return;
    if (text.empty() && diagnostic.empty() && explicit_request) text = self->ui_.no_documentation;
    if (!text.empty()) self->Tip(p, std::move(text), std::move(diagnostic));
  });
}

bool BuiltinEditor::Pointer(const PointerEvent& event) {
  if (!file_ || event.type != PointerEventType::Down) return false;
  Dismiss();
  if (event.changed_button != PointerButton::Primary || !event.modifiers.control ||
      event.modifiers.shift || event.modifiers.alt || event.modifiers.meta || editor_.IsComposing() || !binding_()) return false;
  const auto position = editor_.GetTextPositionAt(event.position);
  if (!position) return false;
  if (editor_.GetCursorPosition() != position && !editor_.SetCursorPosition(*position)) return false;
  ui_.anchor.RequestFocus();
  return Run(Action::Navigate);
}

void BuiltinEditor::Menu(const ce::ContextMenuItemClickEvent& event) {
  const auto& id = event.item.id;
  if (id == "lsp.format") { Run(Action::Format); return; }
  if (id == "lsp.selection") { Run(Action::FormatSelection); return; }
  if (!id.starts_with("lsp.")) return;
  if (auto p = editor_.GetTextPositionAt(event.request.location_in_editor)) editor_.SetCursorPosition(*p);
  if (id == "lsp.documentation") Run(Action::Documentation);
  if (id == "lsp.definition") Run(Action::Definition);
  if (id == "lsp.references") Run(Action::References);
}

bool BuiltinEditor::HandleKey(const KeyEvent& event) {
  if (!file_ || event.type != KeyEventType::Down) return false;
  if (event.key == Key::Escape && (tip_ || list_)) { Reset(); return true; }
  if (event.key == Key::F12 && event.modifiers == KeyModifiers{}) return Run(Action::Definition);
  if (event.key == Key::F12 && event.modifiers == KeyModifiers{.shift=true}) return Run(Action::References);
  if ((event.key == Key::L && event.modifiers == KeyModifiers{.control=true,.alt=true}) ||
      (event.key == Key::F && event.modifiers == KeyModifiers{.shift=true,.alt=true}))
    return Run(editor_.GetSelection() ? Action::FormatSelection : Action::Format);
  if (!event.modifiers.control && !event.modifiers.meta) Dismiss();
  return false;
}

bool BuiltinEditor::Run(Action action) {
  const auto position = editor_.GetCursorPosition();
  if (!file_ || !position || editor_.IsComposing()) return false;
  Reset();
  editor_.DismissCompletion();
  if (!binding_()) { Tip(*position,ui_.unavailable); return true; }
  if (action == Action::Documentation) { Hover(position,true); return true; }
  command_ = tasks_.Launch([self=shared_from_this(), p=*position, action]() -> Task<void> {
    auto* binding = self->binding_();
    if (!binding) co_return;
    const auto version = binding->GetVersion();
    const auto current = [&] { return self->binding_() == binding && binding->GetVersion() == version &&
                                     self->editor_.GetCursorPosition() == p; };
    try {
      if (action == Action::Format || action == Action::FormatSelection) {
        const auto handle = self->editor_.GetSettings();
        const auto settings = handle ? handle->Get() : std::nullopt;
        if (!settings || settings->read_only) co_return;
        const auto language = self->editor_.GetLanguageConfiguration().value_or(ce::LanguageConfiguration{});
        const auto size = language.tab_size.value_or(settings->tab_size);
        const auto spaces = language.insert_spaces.value_or(settings->insert_spaces);
        bool changed = false;
        if (action == Action::FormatSelection) {
          const auto range = self->editor_.GetSelection();
          if (!range || range->isCollapsed()) co_return;
          changed = co_await binding->FormatRangeAsync(range->normalized(),size,spaces);
        } else {
          changed = co_await binding->FormatAsync(size,spaces);
        }
        if (!changed && current()) self->Tip(p,self->ui_.no_edits);
        co_return;
      }
      if (action != Action::References) {
        auto targets = co_await binding->DefinitionAsync(p);
        if (!current()) co_return;
        const auto on_definition = std::ranges::any_of(targets, [&](const auto& t) {
          return t.uri.Scheme() == "file" && File(t.uri) == *self->file_ && (t.range.contains(p) || t.range.start == p);
        });
        if (action == Action::Definition || (!targets.empty() && !on_definition)) {
          self->Locations(p,std::move(targets),false);
          co_return;
        }
      }
      auto references = co_await binding->ReferencesAsync(p,false);
      if (current()) self->Locations(p,std::move(references),true);
    } catch (const std::exception& error) {
      if (current()) self->Tip(p,error.what());
    }
  });
  return true;
}

void BuiltinEditor::Jump(const ce::LspLocation& target) {
  const File file(target.uri);
  if (file != *file_) {
    if (ui_.open) ui_.open(file, target.range);
    return;
  }
  if (editor_.GotoPosition(target.range.start)) editor_.SetSelection(target.range);
  ui_.anchor.RequestFocus();
}
void BuiltinEditor::Locations(ce::TextPosition p, Results results, bool references) {
  std::erase_if(results, [](const auto& t) { return t.uri.Scheme() != "file"; });
  if (results.empty()) { Tip(p, references ? ui_.no_references : ui_.no_definition); return; }
  if (!references && results.size() == 1) { Jump(results.front()); return; }
  const auto bounds = editor_.GetPositionRect(p);
  if (!bounds) return;
  HideTip();
  auto rows = std::make_shared<const Results>(std::move(results));
  auto pick = [weak=weak_from_this(),rows](std::size_t index) {
    if (auto self=weak.lock(); self && self->file_ && self->list_) {
      self->Dismiss();
      self->Jump(rows->at(index));
    }
  };
  list_ = ui_.popup.ShowAtAnchor(ui_.anchor,*bounds,
      [title=references ? ui_.references : ui_.definition, rows, editor=editor_, file=*file_, pick] {
        return LocationsCard(title,rows,editor,file,pick);
      }, {.placement={.side=AnchorSide::Below,.alignment=AnchorAlignment::Start}, .gap=5.0F, .retain_anchor_focus=true,
          .on_dismiss_request=[weak=weak_from_this()] { if (auto self=weak.lock()) self->Dismiss(); }});
}
} // namespace language
