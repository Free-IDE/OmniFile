#pragma once

#include <iosfwd>
#include <string_view>
#include <vector>

namespace folio {

#if defined(FREEIDE_HAS_PLUGINKIT) && (defined(_WIN32) || defined(__linux__))
inline constexpr std::string_view kPluginList = "plugin list";
inline constexpr std::string_view kPluginBrowse = "plugin browse";
inline constexpr std::string_view kPluginInstall = "plugin install <file.hpk> --yes";
inline constexpr std::string_view kPluginUpdate = "plugin update <file.hpk> --yes";

int HandleCliPlugin(const std::vector<std::string_view>& args, std::ostream& out, std::ostream& err, bool chinese);
#endif

} // namespace folio
