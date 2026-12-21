#include "profile.h"
#include <fstream>

using namespace language;
int main(int argc,char** argv) {
  if (argc!=3) return 1;
  const auto path=fs::path(argv[2])/"test space.cpp";
  const auto profile=Match(argv[1],argv[2],path);
  if (!profile || profile->language!="cpp" ||
      Match(argv[1],argv[2],"draft.cpp") || Match(argv[1],argv[2],path.parent_path()/"note.txt")) return 2;
  const auto c_profile=Match(argv[1],argv[2],path.parent_path()/"sample.c");
  if (!c_profile || c_profile->server!="clangd" || c_profile->language!="c") return 8;
  for (const auto& extension : {".cc", ".cpp", ".cxx", ".hpp", ".hh", ".h", ".hxx"}) {
    const auto cpp_profile=Match(argv[1],argv[2],path.parent_path()/(std::string("sample")+extension));
    if (!cpp_profile || cpp_profile->server!="clangd" || cpp_profile->language!="cpp") return 9;
  }
  const auto builtin_cpp=Match({}, {}, path.parent_path()/"sample.cpp", true);
  const auto builtin_c=Match({}, {}, path.parent_path()/"sample.c", true);
  const auto no_builtin=Match({}, {}, path.parent_path()/"sample.rs", true);
  if (!builtin_cpp || builtin_cpp->server!="clangd" || builtin_cpp->language!="cpp" ||
      !builtin_c || builtin_c->language!="c" || no_builtin) return 13;
  const auto root = path.parent_path() / "profile-test";
  const auto source = root / "src" / "foo.cpp";
  fs::create_directories(source.parent_path());
  std::ofstream(root / "compile_flags.txt") << "-Wall\n";
  const auto options = Options(*profile, source);
  if (options.executable != "clangd" || options.language != "cpp" || options.arguments != profile->args ||
      fs::u8path(options.root) != root) return 10;
  std::ofstream(root / "custom.json") << R"({"schema":1,"server":"custom","args":[],
    "languages":{"cpp":[".cpp"]},"rootMarkers":[]})";
  const auto custom = Match(argv[1], root, source);
  if (!custom || custom->server != "custom" || fs::u8path(Options(*custom, source).root) != source.parent_path()) return 11;
  const auto trusted = Match(argv[1], argv[2], source);
  if (!trusted || trusted->server != "clangd") return 12;
}
