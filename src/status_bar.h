#pragma once
#include <huxerui/huxerui.h>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace folio {
// Local UI data stays usable without the desktop plugin SDK (including Android).
struct StatusBarAction {
  std::string id;
  std::string text;
  bool enabled = true;
  std::optional<bool> checked;
  std::function<void()> activate;
};
struct StatusService {
  enum class Phase { Loading, Running, Stopped, Failed };
  std::string name;
  Phase phase = Phase::Loading;
  std::string detail;
  bool operator==(const StatusService&) const = default;
};
struct StatusBarEntry {
  std::string id;
  std::string text;
  std::string tooltip;
  std::optional<huxerui::ImageAsset> icon;
  bool right = false;
  int priority = 0;
  bool enabled = true;
  std::function<void()> activate;
  std::vector<StatusBarAction> actions;
  std::optional<huxerui::State<StatusService>> service;
};
huxerui::View EditorStatusBar(std::vector<StatusBarEntry> entries, std::string message = {},
                                huxerui::View trail = {});
} // namespace folio
