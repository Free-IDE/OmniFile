#pragma once

#include <freeide_editor.h>
#include <filesystem>
#include <optional>
#include <vector>

namespace language {
namespace fp = freeide::plugins;
namespace fs = std::filesystem;
struct Profile {
  std::string server, language;
  std::vector<std::string> args, markers;
  std::string id;
  fs::path root;
  std::vector<std::string> environment;
};
std::optional<Profile> Match(const fs::path& defaults, const fs::path& custom, const fs::path& path,
                             bool include_builtin = false);
std::optional<Profile> MatchConfiguration(const fs::path& config, const fs::path& path,
                                          std::string* error = nullptr);
bool EnsureConfiguration(const fs::path& config);
fp::LanguageServerOptions Options(const Profile& profile, const fs::path& path);
} // namespace language
