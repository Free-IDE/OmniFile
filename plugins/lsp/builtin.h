#pragma once

#include <freeide_editor.h>
#include <functional>
#include <memory>
#include <string>

namespace language {
inline constexpr auto builtin_id = "omnifile.lsp";
using Launch = std::function<bool(freeide::plugins::LanguageServerOptions, std::string)>;
std::shared_ptr<freeide::plugins::EditorExtension> CreateBuiltinExtension(std::string config_path, Launch launch);
bool EnsureBuiltinConfiguration(std::string config_path);
}
