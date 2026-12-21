#include "profile.h"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <fstream>
#include <set>

namespace language {
using Json = nlohmann::json;
namespace {
std::string Utf8(const fs::path& p) {
  auto bytes = p.generic_u8string();
  return {bytes.begin(), bytes.end()};
}
fs::path Root(fs::path path, const Profile& profile, bool required = false) {
  const auto parent = path.parent_path();
  for (auto dir = parent; !dir.empty(); dir = dir.parent_path()) {
    for (const auto& marker : profile.markers)
      if (std::error_code error; fs::exists(dir / marker, error)) return dir;
    if (dir == dir.parent_path()) break;
  }
  return required ? fs::path{} : parent;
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

namespace {
constexpr std::string_view default_configuration = R"json({
  "schema": 1,
  "servers": [
    {
      "id": "clangd",
      "enabled": true,
      "command": "clangd",
      "env": {},
      "args": ["--background-index=false", "--clang-tidy=false", "--log=error", "-j=2"],
      "languages": [
        {
          "id": "c",
          "extensions": [".c"],
          "requireRootMarker": false,
          "rootMarkers": ["compile_commands.json", "compile_flags.txt", "CMakeLists.txt", ".git"]
        },
        {
          "id": "cpp",
          "extensions": [".cc", ".cpp", ".cxx", ".hpp", ".hh", ".h", ".hxx"],
          "requireRootMarker": false,
          "rootMarkers": ["compile_commands.json", "compile_flags.txt", "CMakeLists.txt", ".git"]
        }
      ]
    }
  ]
}
)json";

bool ValidToken(std::string_view value) {
  return !value.empty() && value.size() <= 128 &&
      value.find_first_of("\r\n") == value.npos && value.find('\0') == value.npos;
}
} // namespace

bool EnsureConfiguration(const fs::path& config) {
  std::error_code error;
  if (fs::exists(config, error)) return !error && fs::is_regular_file(config, error);
  fs::create_directories(config.parent_path(), error);
  if (error) return false;
  std::ofstream output(config, std::ios::binary | std::ios::out | std::ios::trunc);
  output << default_configuration;
  output.close();
  return output.good();
}

std::optional<Profile> MatchConfiguration(const fs::path& config, const fs::path& path,
                                          std::string* error) {
  if (error) error->clear();
  if (!path.is_absolute()) return {};
  try {
    std::error_code fs_error;
    if (!fs::is_regular_file(config, fs_error)) {
      if (error) *error = "LSP configuration file is missing or unavailable";
      return {};
    }
    if (fs::file_size(config) > 1024 * 1024) throw std::runtime_error("LSP configuration exceeds 1 MiB");
    const auto document = Json::parse(std::ifstream(config));
    if (!document.is_object() || document.at("schema") != 1 ||
        !document.at("servers").is_array()) {
      throw std::runtime_error("Expected schema 1 and a servers array");
    }
    const auto extension = Utf8(path.extension());
    for (const auto& server : document.at("servers")) {
      if (!server.value("enabled", true)) continue;
      const auto command = server.at("command").get<std::string>();
      const auto server_id = server.value("id", Utf8(fs::u8path(command).filename()));
      if (!ValidToken(server_id) || command.empty() || command.find_first_of("\r\n=") != command.npos ||
          command.find('\0') != command.npos || command.front() == '-' ||
          (fs::u8path(command).has_parent_path() && !fs::u8path(command).is_absolute()))
        throw std::runtime_error("Expected a server id and an executable name or absolute path");
      const auto args = server.value("args", std::vector<std::string>{});
      if (std::ranges::any_of(args, [](const auto& arg) { return arg.find('\0') != arg.npos; }))
        throw std::runtime_error("NUL in LSP argument");
      const auto env = server.value("env", Json::object());
      if (!env.is_object()) throw std::runtime_error("Expected an env object");
      std::vector<std::string> environment;
      for (const auto& [key, value] : env.items()) {
        if (!ValidToken(key) || key.find('=') != key.npos || key.front() == '-' || !value.is_string() ||
            value.get_ref<const std::string&>().find('\0') != std::string::npos)
          throw std::runtime_error("Invalid LSP environment variable");
        environment.push_back(key + "=" + value.get<std::string>());
      }
#ifdef _WIN32
      if (!environment.empty()) throw std::runtime_error("Per-server env requires Linux or macOS");
#endif
      if (!server.at("languages").is_array()) throw std::runtime_error("Expected a languages array");
      for (const auto& language : server.at("languages")) {
        const auto extensions = language.at("extensions").get<std::vector<std::string>>();
        if (std::ranges::find(extensions, extension) == extensions.end()) continue;
        const auto id = language.at("id").get<std::string>();
        const auto markers = language.value("rootMarkers", std::vector<std::string>{});
        const bool required = language.value("requireRootMarker", false);
        if (!ValidToken(id) || (required && markers.empty()) || std::ranges::any_of(markers, [](const auto& marker) {
              const auto relative = fs::u8path(marker);
              return marker.empty() || marker.find('\0') != marker.npos || relative.has_root_path() ||
                  std::ranges::find(relative, "..") != relative.end();
            })) throw std::runtime_error("Invalid language id or rootMarkers");
        Profile profile{command, id, args, markers, server_id, {}, environment};
        profile.root = Root(path, profile, required);
        if (!profile.root.empty()) return profile;
      }
    }
    return {};
  } catch (const std::exception& failure) {
    if (error) *error = failure.what();
    return {};
  }
}

freeide::plugins::LanguageServerOptions Options(const Profile& profile, const fs::path& path) {
  const auto root = Utf8(profile.root.empty() ? Root(path, profile) : profile.root);
  if (profile.environment.empty()) return {profile.server, profile.language, root, profile.args};
  // CodeEditor launches with inherited environment. env replaces itself with
  // the server, preserving stdio and keeping overrides local to this child.
  auto arguments = profile.environment;
  arguments.push_back(profile.server);
  arguments.insert(arguments.end(), profile.args.begin(), profile.args.end());
  return {"/usr/bin/env", profile.language, root, std::move(arguments)};
}
} // namespace language
