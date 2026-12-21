#pragma once

#include <huxerui/codeeditor.h>
#include <huxerui/task.h>
#include <memory>
#include <string>
#include "file_plugins.h"
#include "status_bar.h"
#ifdef FREEIDE_HAS_BUILTIN_LSP
#include "../plugins/lsp/builtin.h"
#endif

namespace folio {

#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
struct EditorPluginService {
  std::shared_ptr<FilePlugins> plugins;
  std::function<bool(const huxerui::KeyEvent&)> focused_editor_key;
  std::string lsp_configuration;
};
huxerui::View PluginSettingsContent(std::shared_ptr<FilePlugins> plugins, std::string id);

// Snapshots contain host activation wrappers, never a copied plugin callback.
using EditorStatusItem = StatusBarEntry;

class EditorPluginMount {
public:
  EditorPluginMount(std::shared_ptr<FilePlugins> plugins, huxerui::codeeditor::EditorController editor,
                    std::string path = {}, std::string lsp_configuration = {}
#ifdef FREEIDE_HAS_BUILTIN_LSP
                    , std::optional<language::EditorUi> ui = {}
#endif
                    );
#ifdef FREEIDE_HAS_BUILTIN_LSP
  std::shared_ptr<language::BuiltinEditor> language_editor;
#endif
  void Changed(const huxerui::codeeditor::TextChangedEvent& change);
  ~EditorPluginMount();
  EditorPluginMount(const EditorPluginMount&) = delete;
  bool HandleKey(const huxerui::KeyEvent& event);
  void Hover(std::optional<freeide::plugins::EditorPosition> position);
  std::string Status() const;
  // Reading during composition subscribes to each session's reactive entries.
  std::vector<EditorStatusItem> StatusItems() const;
  bool TextInputEnabled() const;
  huxerui::codeeditor::CaretShape CaretShape() const;
  void CancelCompletion();
  void Detach();
private:
  class Session;
  struct CaretOverrides;
  std::shared_ptr<CaretOverrides> caret_;
  std::vector<std::shared_ptr<Session>> sessions_;
  std::vector<std::shared_ptr<EditorHandle>> handles_;
};
#endif

} // namespace folio
