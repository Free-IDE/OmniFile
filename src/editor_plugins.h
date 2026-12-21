#pragma once

#include <huxerui/codeeditor.h>
#include <huxerui/task.h>
#include <memory>
#include <string>
#include "file_plugins.h"
#include "status_bar.h"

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
                    std::string path = {}, std::string lsp_configuration = {});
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
  std::vector<std::shared_ptr<freeide::plugins::EditorExtension>> builtins_;
  std::vector<std::shared_ptr<Session>> sessions_;
  std::vector<std::shared_ptr<EditorHandle>> handles_;
};
#endif

} // namespace folio
