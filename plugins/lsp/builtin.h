#pragma once

#include <freeide_editor.h>
#include <huxerui/codeeditor.h>
#include <huxerui/codeeditor/lsp.h>
#include <huxerui/huxerui.h>
#include <functional>
#include <memory>
#include <string>

namespace language {
namespace ce = huxerui::codeeditor;
inline constexpr auto builtin_id = "omnifile.lsp";
using Launch = std::function<bool(freeide::plugins::LanguageServerOptions, std::string)>;
struct EditorUi {
  huxerui::PopupHandle popup;
  huxerui::ViewHandle anchor;
  std::function<void(huxerui::File, ce::TextRange)> open;
  std::string definition, references, documentation, format, format_selection;
  std::string no_definition, no_references, no_documentation, no_edits, unavailable;
  std::string cut, copy, paste, select_all, open_link, copy_link;
};

class BuiltinEditor : public freeide::plugins::EditorExtension, public std::enable_shared_from_this<BuiltinEditor> {
 public:
  using Binding = std::function<ce::LspEditorBinding*()>;
  BuiltinEditor(ce::EditorController editor, EditorUi ui, Binding binding);
  bool HandleKey(const huxerui::KeyEvent&) override;
  void HandleHover(std::optional<freeide::plugins::EditorPosition>) override;
  bool Pointer(const huxerui::PointerEvent& event);
  void Menu(const ce::ContextMenuItemClickEvent& event);
  void Dismiss();
  void Reset();
 protected:
  void Enable(std::string path);
  void Disable();
 private:
  enum class Action { Navigate, Definition, References, Documentation, Format, FormatSelection };
  bool Run(Action action);
  void Hover(std::optional<ce::TextPosition> position, bool explicit_request);
  void HideTip();
  void Tip(ce::TextPosition position, std::string text, std::string diagnostic = {});
  void Locations(ce::TextPosition position, std::vector<ce::LspLocation> results, bool references);
  void Jump(const ce::LspLocation& target);
  ce::EditorController editor_;
  EditorUi ui_;
  Binding binding_;
  huxerui::TaskScope tasks_;
  huxerui::TaskHandle command_, hover_;
  std::optional<huxerui::LayerId> tip_, list_;
  std::optional<huxerui::File> file_;
  std::optional<ce::TextPosition> hovered_;
};
std::shared_ptr<BuiltinEditor> CreateBuiltinExtension(std::string config_path, Launch launch,
    ce::EditorController editor, EditorUi ui, BuiltinEditor::Binding binding);
bool EnsureBuiltinConfiguration(std::string config_path);
}
