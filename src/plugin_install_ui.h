#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <huxerui/huxerui.h>

namespace folio {

struct PluginPackagePreview {
  std::string filename;
  std::string id;
  std::string version;
  std::string target;
  std::vector<std::string> extensions;
  std::string installed_version;
  std::vector<std::string> bundle_targets;
};

enum class PluginInstallPhase { Installing, Installed, RestartRequired, Failed };

struct PluginInstallStatus {
  std::string filename;
  PluginInstallPhase phase = PluginInstallPhase::Installing;
  std::vector<std::string> log;
  bool operator==(const PluginInstallStatus&) const = default;
};

huxerui::View PluginInstallConfirmation(huxerui::DialogContext context, PluginPackagePreview package,
                                        std::function<void()> cancel, std::function<void()> install);
huxerui::View PluginInstallCard(const PluginInstallStatus& status);
struct InstalledPluginEntry {
  std::string id;
  std::string version;
  bool enabled = false;
  std::vector<std::string> extensions;
  std::function<void()> toggle;
  std::function<void()> remove;
  std::function<void()> configure;
};

huxerui::View PluginManagerPage(std::vector<InstalledPluginEntry> entries, huxerui::View status,
                               huxerui::View import_action, bool busy);

} // namespace folio
