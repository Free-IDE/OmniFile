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
  const auto profile=Match(argv[1],argv[2],path,100);
  if (!profile || profile->language!="cpp" || Match(argv[1],argv[2],path,limit+1) ||
      Match(argv[1],argv[2],"draft.cpp",12) || Match(argv[1],argv[2],path.parent_path()/"note.txt",1)) return 2;
  std::mutex mutex;
  std::condition_variable cv;
  bool error=false,clean=false,completion=false,deferredCompletion=false;
  auto collect=[&](fp::EditorResult r){
    std::lock_guard lock(mutex);
    std::cerr<<r.revision<<" "<<r.status<<" "<<r.tooltip<<" "<<r.completions.size()<<"\n";
    if (r.issues && !r.issues->empty() && r.revision==0) error=true;
    if (r.issues && r.issues->empty() && r.revision==1) clean=true;
    for (auto& item:r.completions)
      if (item.insert.find("sampleValue")!=std::string::npos) completion=true;
    if (r.cursor && *r.cursor==fp::EditorPosition{0,11}) deferredCompletion=true;
    cv.notify_all();
  };
  const std::string source="int sampleValue = 42;\nint main(){ return missing; }\n";
  Client c(*profile,path,0,source,collect);
  auto wait=[&](bool& flag) {
    std::unique_lock lock(mutex);
    return cv.wait_for(lock,std::chrono::seconds(15),[&]{return flag;});
  };
  if (!wait(error)) return 3;
  c.Change(1,{{{{1,19},{1,26}},"sampleValue"}});
  if (!wait(clean)) return 4;
  c.Complete({1,22});
  if (!wait(completion)) return 5;
  c.Complete({0,10},true);
  std::this_thread::sleep_for(std::chrono::milliseconds(80));
  c.Complete({0,11},true);
  if (!wait(deferredCompletion)) return 6;
  std::cout<<"clangd diagnostics, incremental repair, immediate and deferred completion, and size guard passed\n";
}
