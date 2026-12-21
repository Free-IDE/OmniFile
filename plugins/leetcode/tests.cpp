#include "cli.h"
#include <fstream>
#include <iostream>
#include <source_location>
#include <sys/stat.h>
#include <unistd.h>
namespace fs = std::filesystem;
using namespace lc;
void check(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) throw std::runtime_error("Failed check at line " + std::to_string(where.line()));
}
template<class F> void fails(F fn) {
    try { fn(); } catch (const std::exception&) { return; }
    throw std::runtime_error("Expected an error");
}
int main() {
    auto pattern = (fs::temp_directory_path() / "lc test-XXXXXX").string();
    check(mkdtemp(pattern.data()));
    const fs::path root(pattern);
    struct Cleanup { fs::path path; ~Cleanup() { fs::remove_all(path); } } cleanup{root};
    for (auto p : examples(true)) for (size_t i = 0; i < 3; ++i) {
        Solution s{p.id, i};
        check(parseName(s.name())->language == i && s.matches(starter(s)));
        check(!description(p.id, true).empty());
    }
    for (auto name : {"../1.lc.py", "1.cpp", "1.lc.py.bak", "0.lc.py", "9;.lc.cpp", "001.lc.cpp"})
        check(!parseName(name));
    Solution s{1, 0};
    auto original = starter(s);
    check(!s.matches(starter({3, 0})) && !s.matches(starter({1, 1})) && !s.matches(original+original));
    createSource(root, s, original);
    fails([&] { createSource(root, s, original + "// extra"); });
    check(fs::file_size(root / s.name()) == original.size());
    auto fake = root / "fake cli";
    std::ofstream(fake) << R"(#!/bin/sh
case "$1" in
user) echo '  ✔ tester  https://leetcode.com/u/tester/' ;;
list) [ "$2 $3" = '-q L' ] || exit 2
      printf '  ✔ [  42] 接雨水   Hard  (62.12 %%)\n'
      printf '    [   1] Two Sum   \033[32mEasy\033[0m ( 50.00 %%)' ;;
show) if [ "$2" = 99 ]; then exec sleep 5; fi
      if [ "$3" = -x ]; then echo "[$2] Description"; else
        [ "$2 $3 $4 $5" = '1 -c -l cpp' ] || exit 2
        cat "${0%/*}/1.lc.cpp"; fi ;;
test) [ "$#" = 3 ] && [ "$3" = '--testcase=-2\n$(echo surprise)' ] || exit 1
      grep -q UNSAVED "$2" && echo "$2" ;;
submit) [ "$#" = 2 ] || exit 1; echo 'Wrong Answer'; exit 1 ;;
esac
)";
    chmod(fake.c_str(), 0700);
    setenv("OMNIFILE_LEETCODE_CLI", fake.c_str(), 1);
    setenv("TMPDIR", root.c_str(), 1);
    Cli cli({});
    check(cli.user() == "tester");
    check(parseList(" [ 1] Two Sum Easy 50.3%\ninvalid").size() == 1);
    auto list = cli.list();
    check(list.size() == 2 && list[0].id == 1 && list[1].rate == "62.12 %");
    check(matchesQuery(list[0], "SUM") && matchesQuery(list[1], "接雨") && matchesQuery(list[1], "42"));
    check(cli.code(s) == original && cli.show(1).starts_with("[1]"));
    auto modified = original;
    modified.replace(modified.find("TODO"), 4, "UNSAVED");
    auto temp = cli.judge(s, modified, false, "-2\\n$(echo surprise)");
    temp.pop_back();
    check(temp.ends_with("/1.lc.cpp") && !fs::exists(fs::path(temp).parent_path()));
    check(cli.judge(s, original, true) == "Wrong Answer\n");
    fails([&] { cli.judge(s, "", true); });
    fails([&] { cli.judge(s, original, false, std::string(8193, 'a')); });
    fails([&] { cli.judge(s, original + std::string(1024 * 1024, ' '), true); });
    fails([&] { cli.judge(s, starter({42, 0}), true); });
    fails([] { Cli({}, std::chrono::milliseconds(80)).show(99); });
    std::stop_source cancel;
    cancel.request_stop();
    fails([&] { Cli(cancel.get_token()).list(); });
    setenv("OMNIFILE_LEETCODE_CLI", "relative/path", 1);
    fails([] { Cli cli({}); });
    std::cout << "LeetCode workflow OK\n";
}
