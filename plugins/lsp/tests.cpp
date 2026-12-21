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
  const auto configuration = path.parent_path()/"lsp.json";
  fs::remove(configuration);
  if (!EnsureConfiguration(configuration)) return 14;
  std::string configuration_error;
  const auto configured_cpp = MatchConfiguration(configuration, path, &configuration_error);
  const auto configured_c = MatchConfiguration(configuration, path.parent_path()/"sample.c", &configuration_error);
  const auto configured_unknown = MatchConfiguration(configuration, path.parent_path()/"sample.rs", &configuration_error);
  if (!configured_cpp || configured_cpp->language!="cpp" || !configured_c || configured_c->language!="c" ||
      configured_unknown || !configuration_error.empty()) return 15;
  std::ofstream(configuration, std::ios::trunc) << R"({"schema":1,"servers":[{"enabled":false,
      "command":"clangd","args":[],"languages":[{"id":"cpp","extensions":[".cpp"],"rootMarkers":[]}]}]})";
  if (MatchConfiguration(configuration, path, &configuration_error)) return 16;
  std::ofstream(configuration, std::ios::trunc) << "{invalid";
  if (MatchConfiguration(configuration, path, &configuration_error) || configuration_error.empty()) return 17;
  const auto root = path.parent_path() / "profile-test";
  const auto source = root / "src" / "foo.cpp";
  fs::create_directories(source.parent_path());
  std::ofstream(root / "compile_flags.txt") << "-Wall\n";
  const auto marker = root / "marker-for-lsp-test";
  fs::remove(marker);
  std::ofstream(configuration) << R"({"schema":1,"servers":[
    {"id":"project","command":"clangd","languages":[{"id":"cpp","extensions":[".cpp"],
        "requireRootMarker":true,"rootMarkers":["marker-for-lsp-test"]}]},
    {"command":"fallback","languages":[{"id":"cpp","extensions":[".cpp"]}]}]})";
  if (!EnsureConfiguration(configuration)) return 18;
  const auto fallback = MatchConfiguration(configuration, source, &configuration_error);
  if (!configuration_error.empty() || !fallback || fallback->server != "fallback" ||
      fallback->root != source.parent_path()) return 19;
  std::ofstream(marker) << "project";
  const auto required = MatchConfiguration(configuration, source, &configuration_error);
  if (!required || required->id != "project" || required->root != root) return 20;
  fs::remove(marker);
  std::ofstream(configuration) << R"({"schema":1,"servers":[{"command":"clangd","args":["-j=1"],
    "env":{"TEST_LSP":"a b=c"},"languages":[{"id":"cpp","extensions":[".cpp"]}]}]})";
  const auto environment = MatchConfiguration(configuration, source, &configuration_error);
#ifdef _WIN32
  if (environment || configuration_error.empty()) return 21;
#else
  if (!environment || !configuration_error.empty()) return 21;
  const auto launch = Options(*environment, source);
  if (launch.executable != "/usr/bin/env" ||
      launch.arguments != std::vector<std::string>{"TEST_LSP=a b=c", "clangd", "-j=1"}) return 22;
#endif
  for (const auto invalid : {R"("command":"bad\u0000name")", R"("command":"../bad")",
                              R"("command":"clangd","env":{"A=B":"x"})", R"("command":"clangd","args":["a\u0000b"])"}) {
    std::ofstream(configuration) << R"({"schema":1,"servers":[{)" << invalid
        << R"(,"languages":[{"id":"cpp","extensions":[".cpp"]}]}]})";
    if (MatchConfiguration(configuration, source, &configuration_error) || configuration_error.empty()) return 23;
  }
  fs::remove(configuration);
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
