#include "profile.h"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <fstream>

namespace language {
using Json = nlohmann::json;
namespace {
std::string Utf8(const fs::path& p) {
  auto bytes = p.generic_u8string();
  return {bytes.begin(), bytes.end()};
}
fs::path Root(fs::path path, const Profile& profile) {
  const auto parent = path.parent_path();
  for (auto dir = parent; !dir.empty(); dir = dir.parent_path()) {
    for (const auto& marker : profile.markers)
      if (std::error_code error; fs::exists(dir / marker, error)) return dir;
    if (dir == dir.parent_path()) break;
  }
  return parent;
}
} // namespace

std::optional<Profile> Match(const fs::path& defaults, const fs::path& custom,
                             const fs::path& path, bool include_builtin) {
  if (!path.is_absolute()) return {};
  // Only installed profiles are trusted. Never load launch commands from a workspace.
  for (const auto& directory : {custom, defaults}) {
    std::error_code error;
    std::vector<fs::path> files;
    if (directory == defaults && fs::is_regular_file(directory, error)) {
      files.push_back(directory);
    } else for (const auto& entry : fs::directory_iterator(directory, error)) {
      if (entry.path().extension() == ".json") files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    for (const auto& file : files) {
      try {
        if (fs::file_size(file) > 65536) continue;
        auto config = Json::parse(std::ifstream(file));
        if (file == defaults) {
          auto profile = config.at("extensions").at(0).at("metadata").at("profile");
          config = std::move(profile);
        }
        if (config.at("schema") != 1) continue;
        for (auto& [id, suffixes] : config.at("languages").items()) {
          if (!suffixes.is_array() || std::find(suffixes.begin(), suffixes.end(), Utf8(path.extension())) == suffixes.end()) continue;
          Profile p{config.at("server").get<std::string>(), id,
                    config.at("args").get<std::vector<std::string>>(),
                    config.at("rootMarkers").get<std::vector<std::string>>()};
          if (p.server.empty() || p.server.size()>60 || p.server.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_") != std::string::npos) continue;
          return p;
        }
      } catch (const std::exception&) { continue; }
    }
  }
  if (include_builtin) {
    const auto extension = Utf8(path.extension());
    if (extension == ".c") {
      return Profile{"clangd", "c", {"--background-index=false", "--clang-tidy=false",
          "--log=error", "-j=2"}, {"compile_commands.json", "compile_flags.txt",
          "CMakeLists.txt", ".git"}};
    }
    if (extension == ".cc" || extension == ".cpp" || extension == ".cxx" ||
        extension == ".h" || extension == ".hh" || extension == ".hpp" || extension == ".hxx") {
      return Profile{"clangd", "cpp", {"--background-index=false", "--clang-tidy=false",
          "--log=error", "-j=2"}, {"compile_commands.json", "compile_flags.txt",
          "CMakeLists.txt", ".git"}};
    }
  }
  return {};
}

freeide::plugins::LanguageServerOptions Options(const Profile& profile, const fs::path& path) {
  return {profile.server, profile.language, Utf8(Root(path, profile)), profile.args};
}
} // namespace language
