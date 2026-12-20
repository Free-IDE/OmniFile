#include "client.h"
#include <condition_variable>
#include <mutex>
#include <iostream>
#include <algorithm>
#include <thread>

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
  std::mutex mutex;
  std::condition_variable cv;
  bool error=false,clean=false,completion=false,deferredCompletion=false,stale=false;
  auto collect=[&](fp::EditorResult r){
    std::lock_guard lock(mutex);
    std::cerr<<r.revision<<" "<<r.status<<" "<<r.tooltip<<" "<<r.completions.size()<<"\n";
    if (r.issues && !r.issues->empty() && r.revision==0) error=true;
    if (r.issues && r.issues->empty() && r.revision==1) clean=true;
    for (auto& item:r.completions)
      if (item.insert.find("sampleValue")!=std::string::npos) completion=true;
    if (r.cursor && r.revision==2) stale=true;
    if (r.cursor && r.revision==3 && *r.cursor==fp::EditorPosition{1,22}) deferredCompletion=true;
    cv.notify_all();
  };
  // Keep the document above the former size cutoff during edits and completion.
  std::string source="int sampleValue = 42;\nint main(){ return missing; }\n/*";
  source.append(2 * 1024 * 1024, ' ');
  source += "*/\n";
  Client c(*profile,path,0,std::move(source),collect);
  auto wait=[&](bool& flag) {
    std::unique_lock lock(mutex);
    return cv.wait_for(lock,std::chrono::seconds(15),[&]{return flag;});
  };
  if (!wait(error)) return 3;
  c.Change(1,{{{{1,19},{1,26}},"sampleValue"}});
  if (!wait(clean)) return 4;
  c.Complete({1,22});
  if (!wait(completion)) return 5;
  c.Change(2,{{{{1,19},{1,30}},"sa"}},fp::EditorPosition{1,21});
  std::this_thread::sleep_for(std::chrono::milliseconds(80));
  c.Change(3,{{{{1,21},{1,21}},"m"}},fp::EditorPosition{1,22});
  if (!wait(deferredCompletion)) return 6;
  {
    std::lock_guard lock(mutex);
    if (stale) return 7;
  }
  bool c_diagnostic=false;
  Client c_client(*c_profile,path.parent_path()/"sample.c",0,
      "int main(void) { return missing_symbol; }\n",[&](fp::EditorResult result) {
        if (result.issues && !result.issues->empty()) {
          std::lock_guard lock(mutex);
          c_diagnostic=true;
          cv.notify_all();
        }
      });
  if (!wait(c_diagnostic)) return 10;
  std::cout<<"clangd C and C++ profiles, diagnostics, incremental edits and completion passed\n";
}
