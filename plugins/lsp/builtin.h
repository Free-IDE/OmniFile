#pragma once

#include <freeide_editor.h>
#include <memory>

namespace language {
std::shared_ptr<freeide::plugins::EditorExtension> CreateBuiltinExtension();
}
