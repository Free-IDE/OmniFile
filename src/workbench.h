#pragma once

#include <cstdint>

#include <huxerui/huxerui.h>
#include <huxerui/codeeditor.h>

#include "document_content.h"
#include "status_bar.h"
#include "source_outline.h"
namespace folio {

class WorkspaceStore;

enum class FindField { None, Query, Replacement };

struct FindPanelState {
  bool open = false;
  bool replace_open = false;
  FindField focused = FindField::None;
  std::uint64_t focus_request = 0;
  bool operator==(const FindPanelState&) const = default;
};

struct SourceNavigation {
  huxerui::State<std::size_t> line{0};
  huxerui::State<std::optional<bool>> expanded{std::nullopt};
  huxerui::State<Outline> index{Outline{}};
  std::weak_ptr<const TextSnapshot> indexed;
  std::string language;
  huxerui::WorkerSequence worker;
  std::function<void(std::size_t)> jump;
  huxerui::State<std::optional<huxerui::codeeditor::TextRange>> target{std::nullopt};
};

struct PathSegment {
  std::string label;
  std::function<void()> activate;
};

huxerui::View SourceOutline(std::shared_ptr<SourceNavigation> navigation);
void UseSourceOutline(std::shared_ptr<SourceNavigation> navigation, TextSnapshot::Ptr snapshot, std::string language);
huxerui::View SourceTrail(std::shared_ptr<SourceNavigation> navigation, std::vector<PathSegment> path);

// Each tab supplies its own actions and status to the surrounding workbench.
struct EditorStatusSource {
  std::shared_ptr<SourceNavigation> navigation = std::make_shared<SourceNavigation>();
  using Tools = std::function<huxerui::View()>;
  huxerui::State<std::shared_ptr<Tools>> tools{std::shared_ptr<Tools>{}};
  using Read = std::function<std::vector<StatusBarEntry>()>;
  huxerui::State<std::shared_ptr<Read>> reader{std::shared_ptr<Read>{}};
};

huxerui::View WindowStatusBar(std::shared_ptr<EditorStatusSource> source, std::string message = {},
                               huxerui::View trail = {});

struct SourceEditorOptions {
  huxerui::codeeditor::Document document;
  std::function<void()> compare_saved;
  std::string language;
  std::string filename;
  std::string local_path;
  huxerui::State<FindPanelState> find;
  huxerui::ViewHandle focus;
  bool active;
  bool available;
  bool read_only;
  std::function<void(huxerui::codeeditor::DocumentSnapshot)> changed;
  std::shared_ptr<EditorStatusSource> status_source;
  std::function<bool(const huxerui::KeyEvent&)> command_shortcut;
  std::function<void(huxerui::File, huxerui::codeeditor::TextRange)> open_location;
};

huxerui::View SourceEditorPane(huxerui::codeeditor::EditorController editor, SourceEditorOptions options);
struct Comparison {
  std::string filename;
  std::string title;
  huxerui::codeeditor::Document original;
  huxerui::codeeditor::Document modified;
  TextSnapshot::Ptr initial;
  std::uint64_t revision;
};
huxerui::View ComparisonPane(std::shared_ptr<const Comparison> comparison, std::string language,
                             std::function<void(ce::DocumentSnapshot)> changed);
using WorkbenchKeyHandler = std::function<bool(const huxerui::KeyEvent&)>;
huxerui::View Workbench(huxerui::State<WorkbenchKeyHandler> dispatch);
huxerui::WindowOptions FolioWindowOptions();
void InstallFolio(huxerui::ApplicationContext& context);
void InstallFolioWithWorkspace(huxerui::ApplicationContext& context, std::shared_ptr<WorkspaceStore> store,
                               std::optional<huxerui::File> data_directory = {});
void InstallWorkbench(huxerui::WindowContext& context);

} // namespace folio
