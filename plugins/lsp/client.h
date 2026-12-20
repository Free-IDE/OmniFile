#pragma once

#include <freeide_editor.h>
#include <filesystem>
#include <memory>
#include <functional>
#include <vector>

namespace language {
namespace fp = freeide::plugins;
namespace fs = std::filesystem;
struct Profile {
  std::string server, language;
  std::vector<std::string> args, markers;
};
inline constexpr std::size_t limit = 2 * 1024 * 1024;
std::optional<Profile> Match(const fs::path& defaults, const fs::path& custom, const fs::path& path, std::size_t bytes);
class Client {
 public:
  using Output = std::function<void(fp::EditorResult)>;
  Client(Profile profile, fs::path path, std::uint64_t revision, std::string text, Output output);
  ~Client();
  bool Running() const;
  void Change(std::uint64_t revision, std::vector<fp::DocumentEdit> edits,
              std::optional<fp::EditorPosition> automatic = {});
  void Complete(fp::EditorPosition position);
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
} // namespace language
