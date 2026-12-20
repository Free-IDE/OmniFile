#include "client.h"

#include <uv.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cctype>
#include <fstream>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>
#ifndef _WIN32
#include <pthread.h>
#include <signal.h>
#endif

namespace language {
using Json = nlohmann::json;
namespace {
std::string Utf8(const fs::path& p) {
  auto bytes = p.generic_u8string();
  return {bytes.begin(), bytes.end()};
}
std::string Uri(const fs::path& file) {
  auto path = Utf8(file);
  std::string uri = path.starts_with('/') ? "file://" : "file:///";
  constexpr char hex[] = "0123456789ABCDEF";
  for (unsigned char c : path) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
        std::string_view("-._~/:").find(c) != std::string_view::npos) uri += c;
    else { uri += '%'; uri += hex[c>>4]; uri += hex[c&15]; }
  }
  return uri;
}
fs::path Root(fs::path path, const Profile& profile) {
  const auto parent = path.parent_path();
  for (auto dir = parent; !dir.empty(); dir = dir.parent_path()) {
    for (const auto& marker : profile.markers)
      if (fs::exists(dir / marker)) return dir;
    if (dir == dir.parent_path()) break;
  }
  return parent;
}
Json Pos(fp::EditorPosition p) { return {{"line",p.line},{"character",p.column}}; }
fp::EditorPosition Decode(const Json& pos) {
  return {pos.at("line").get<unsigned>(),pos.at("character").get<unsigned>()};
}
fp::EditorRange Range(const Json& range) {
  return {Decode(range.at("start")), Decode(range.at("end"))};
}
std::optional<std::size_t> ContentLength(std::string_view header) {
  std::optional<std::size_t> length;
  while (!header.empty()) {
    const auto line_end = header.find("\r\n");
    auto line = header.substr(0, line_end);
    header = line_end == std::string_view::npos ? std::string_view{} : header.substr(line_end + 2);
    const auto colon = line.find(':');
    if (colon == std::string_view::npos) return {};
    std::string name(line.substr(0, colon));
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
      return static_cast<char>(std::tolower(c));
    });
    if (name != "content-length") continue;
    if (length) return {};
    auto value = line.substr(colon + 1);
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.remove_suffix(1);
    std::size_t parsed_length = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), parsed_length);
    if (value.empty() || parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) return {};
    length = parsed_length;
  }
  return length;
}
} // namespace

std::optional<Profile> Match(const fs::path& defaults, const fs::path& custom,
                             const fs::path& path) {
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
  return {};
}

struct Client::Impl {
  struct Request {
    std::uint64_t revision;
    std::vector<fp::DocumentEdit> edits;
    std::optional<fp::EditorPosition> cursor;
  };
  Profile profile;
  fs::path path;
  std::string uri, initial;
  Output output;
  std::uint64_t version;
  std::atomic_bool running{true};
  std::mutex mutex;
  std::vector<Request> pending;
  uv_loop_t loop{};
  uv_process_t process{};
  uv_pipe_t input{}, out{};
  uv_timer_t timer{};
  std::string buffer;
  bool ready = false, closing = false, spawned = false;
  int serial = 1;
  std::optional<fp::EditorPosition> cursor;
  char chunk[65536];
  std::uint64_t deadline=0;
  // Worker-only. A single notification can carry ordered incremental edits
  // from several revisions. Bound both waiting time and buffered text.
  Json changes=Json::array();
  static constexpr std::size_t flushBytes=2 * 1024 * 1024;
  std::size_t changeBytes=0;
  std::optional<fp::EditorPosition> automatic;
  std::uint64_t idleDeadline=0, syncDeadline=0;
  static constexpr std::uint64_t idleMs=180, maxSyncMs=600;
  std::jthread thread;

  Impl(Profile p, fs::path file, std::uint64_t revision, std::string text, Output send)
      : profile(std::move(p)), path(std::move(file)), uri(Uri(path)), initial(std::move(text)),
        output(std::move(send)), version(revision), thread([this] { Run(); }) {}
  ~Impl() {
    running = false;
    thread.join();
  }
  void Queue(Request request) {
    std::lock_guard lock(mutex);
    if (pending.size() >= 512) { running = false; return; }
    pending.push_back(std::move(request));
  }
  void Stop(const std::string& error = {}) {
    if (closing) return;
    closing = true;
    running = false;
    if (!error.empty()) output({.revision=version,.issues=std::vector<fp::Issue>{},
        .status=profile.server+" · retry",.tooltip=error});
    if (spawned) uv_process_kill(&process, SIGKILL);
    uv_walk(&loop, [](uv_handle_t* h, void*) {
      if (h->type != UV_PROCESS && !uv_is_closing(h)) uv_close(h,nullptr);
    },nullptr);
  }
  void Write(Json message) {
    if (closing) return;
    message["jsonrpc"]="2.0";
    // Keep the header separate so framing didOpen never copies the entire document.
    // uv_buf_init takes an unsigned length even on 64-bit systems.
    struct WriteOp { uv_write_t req{}; std::string header, body; };
    auto op = std::make_unique<WriteOp>();
    op->body = message.dump();
    op->header = "Content-Length: "+std::to_string(op->body.size())+"\r\n\r\n";
    std::vector<uv_buf_t> buffers{uv_buf_init(op->header.data(),static_cast<unsigned>(op->header.size()))};
    constexpr std::size_t block = 64 * 1024 * 1024;
    for (std::size_t offset=0; offset<op->body.size();) {
      const auto size = std::min(block,op->body.size()-offset);
      buffers.push_back(uv_buf_init(op->body.data()+offset,static_cast<unsigned>(size)));
      offset += size;
    }
    op->req.data = op.get();
    if (uv_write(&op->req,reinterpret_cast<uv_stream_t*>(&input),buffers.data(),
                 static_cast<unsigned>(buffers.size()),[](uv_write_t* req,int status) {
      auto* self = static_cast<Impl*>(req->handle->data);
      delete static_cast<WriteOp*>(req->data);
      if (status<0) self->Stop("Server input closed");
    }) < 0) return Stop("Cannot write to server");
    op.release();
  }
  void Notify(std::string method, Json params) {
    Write({{"method",method},{"params",std::move(params)}});
  }
  void FlushChanges() {
    if (changes.empty()) return;
    Notify("textDocument/didChange",{{"textDocument",{{"uri",uri},{"version",version}}},
                                     {"contentChanges",std::move(changes)}});
    changes=Json::array();
    changeBytes=0;
  }
  void SendCompletion(fp::EditorPosition position) {
    FlushChanges();
    automatic.reset();
    cursor=position;
    Write({{"id",++serial},{"method","textDocument/completion"},
        {"params",{{"textDocument",{{"uri",uri}}},{"position",Pos(position)}}}});
  }
  void Tick() {
    if (!running) return Stop();
    const auto now=uv_now(&loop);
    if (!ready) {
      if (now>deadline) Stop("Initialization timed out");
      return;
    }
    std::vector<Request> work;
    {
      std::lock_guard lock(mutex);
      work.swap(pending);
    }
    for (auto& request : work) {
      if (request.edits.empty()) {
        if (request.cursor) SendCompletion(*request.cursor);
        continue;
      }
      // One queue entry per edit event also invalidates any previous request.
      cursor.reset();
      automatic=request.cursor;
      version=request.revision;
      if (changes.empty()) syncDeadline=now+maxSyncMs;
      idleDeadline=now+idleMs;
      for (auto& edit : request.edits) {
        changeBytes+=edit.text.size();
        changes.push_back({{"range",{{"start",Pos(edit.range.start)},{"end",Pos(edit.range.end)}}},
                           {"text",std::move(edit.text)}});
      }
      if (changeBytes>=flushBytes || changes.size()>=512) FlushChanges();
    }
    if (!changes.empty() && (now>=idleDeadline || now>=syncDeadline)) FlushChanges();
    if (automatic && now>=idleDeadline) SendCompletion(*automatic);
  }
  void Receive(const Json& message) {
    auto method=message.value("method","");
    if (message.contains("id") && !method.empty()) {
      Write({{"id",message.at("id")},{"error",{{"code",-32601},{"message","Unsupported method"}}}});
      return;
    }
    if (method=="textDocument/publishDiagnostics") {
      const auto& data=message.at("params");
      if (!changes.empty() || data.at("uri")!=uri || (data.contains("version") && data["version"]!=version)) return;
      std::vector<fp::Issue> issues;
      std::string description;
      for (const auto& item : data.at("diagnostics")) {
        if (issues.size()>=1000) break;
        const auto level=std::clamp(item.value("severity",1),1,4);
        issues.push_back({Range(item.at("range")),static_cast<fp::Issue::Severity>(level-1)});
        if (description.empty()) description=item.value("message","");
      }
      const auto count=issues.size();
      output({.revision=version,.issues=std::move(issues),
              .status=profile.server+" · "+std::to_string(count),
              .tooltip=description.empty() || description.size()>500 ? "Click to stop" : description});
      return;
    }
    if (!message.contains("id")) return;
    if (message["id"]==1 && !ready) {
      const auto& caps=message.at("result").at("capabilities");
      const auto sync=caps.value("textDocumentSync",Json(0));
      if ((sync.is_object()?sync.value("change",0):sync.get<int>())!=2 ||
          caps.value("positionEncoding","utf-16")!="utf-16")
        return Stop("This server requires an unsupported sync mode");
      Notify("initialized",Json::object());
      Notify("textDocument/didOpen",{{"textDocument",{{"uri",uri},{"languageId",profile.language},
          {"version",version},{"text",std::move(initial)}}}});
      ready=true;
      Tick();
      output({.revision=version,.status=profile.server,.tooltip="Ctrl+Space · Click to stop"});
    } else if (message["id"]==serial && cursor) {
      const auto& result=message.value("result",Json(nullptr));
      const auto& items=result.is_object()?result.at("items"):result;
      fp::EditorResult reply{.revision=version,.cursor=cursor};
      for (const auto& item : items) {
        if (reply.completions.size()>=150) break;
        if (item.value("insertTextFormat",1)!=1) continue;
        fp::Completion entry{item.at("label").get<std::string>(),item.value("detail",""),item.value("insertText",""),{}};
        if (item.contains("textEdit")) {
          const auto& edit=item["textEdit"];
          entry.replace=Range(edit.contains("range")?edit.at("range"):edit.at("replace"));
          entry.insert=edit.at("newText").get<std::string>();
        } else if (entry.insert.empty()) entry.insert=entry.label;
        reply.completions.push_back(std::move(entry));
      }
      cursor.reset();
      output(std::move(reply));
    }
  }
  void Read(ssize_t count) {
    if (count<0) return Stop("Language server disconnected");
    buffer.append(chunk,count);
    while (!closing) {
      const auto end=buffer.find("\r\n\r\n");
      if (end==std::string::npos) {
        if (buffer.size()>8192) Stop("Invalid server header");
        return;
      }
      const auto length=ContentLength(std::string_view(buffer).substr(0,end));
      if (!length) return Stop("Invalid or missing content length");
      if (*length>16*1024*1024) return Stop("Invalid message length");
      if (buffer.size()<end+4+*length) return;
      Receive(Json::parse(buffer.begin()+end+4,buffer.begin()+end+4+*length));
      buffer.erase(0,end+4+*length);
    }
  }
  void Run() {
#ifndef _WIN32
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals,SIGPIPE);
    pthread_sigmask(SIG_BLOCK,&signals,nullptr);
#endif
    if (uv_loop_init(&loop)!=0) { running=false; return; }
    try { Start(); } catch (...) { Stop("Could not start language server"); }
    uv_run(&loop,UV_RUN_DEFAULT);
    uv_loop_close(&loop);
  }
  void Start() {
    auto root=Root(path,profile);
    auto cwd=Utf8(root);
    std::vector<char*> args{profile.server.data()};
    for (auto& arg : profile.args) args.push_back(arg.data());
    args.push_back(nullptr);
    uv_pipe_init(&loop,&input,0);
    uv_pipe_init(&loop,&out,0);
    uv_timer_init(&loop,&timer);
    input.data=out.data=timer.data=process.data=this;
    uv_stdio_container_t io[3]{};
    io[0].flags=static_cast<uv_stdio_flags>(UV_CREATE_PIPE|UV_READABLE_PIPE);
    io[0].data.stream=reinterpret_cast<uv_stream_t*>(&input);
    io[1].flags=static_cast<uv_stdio_flags>(UV_CREATE_PIPE|UV_WRITABLE_PIPE);
    io[1].data.stream=reinterpret_cast<uv_stream_t*>(&out);
    uv_process_options_t options{};
    options.file=args.front();
    options.args=args.data();
    options.cwd=cwd.c_str();
    options.stdio_count=3;
    options.stdio=io;
    options.exit_cb=[](uv_process_t* child,int64_t,int) {
      auto* self=static_cast<Impl*>(child->data);
      self->spawned=false;
      uv_close(reinterpret_cast<uv_handle_t*>(child),nullptr);
      self->Stop("Language server stopped");
    };
    if (uv_spawn(&loop,&process,&options)!=0) {
      uv_close(reinterpret_cast<uv_handle_t*>(&process),nullptr);
      return Stop("Cannot start "+profile.server+" from PATH");
    }
    spawned=true;
    uv_read_start(io[1].data.stream,[](uv_handle_t* h,size_t,uv_buf_t* buf) {
      auto& chunk=static_cast<Impl*>(h->data)->chunk;
      *buf=uv_buf_init(chunk,sizeof(chunk));
    },[](uv_stream_t* stream,ssize_t n,const uv_buf_t*) {
      auto* self=static_cast<Impl*>(stream->data);
      try { self->Read(n); } catch (...) { self->Stop("Invalid language server response"); }
    });
    deadline=uv_now(&loop)+15000;
    uv_timer_start(&timer,[](uv_timer_t* handle) {
      auto* self=static_cast<Impl*>(handle->data);
      try { self->Tick(); } catch (...) { self->Stop("Language service failed"); }
    },10,25);
    Write({{"id",1},{"method","initialize"},{"params",{{"processId",uv_os_getpid()},
        {"rootUri",Uri(root)},{"capabilities",{{"textDocument",{{"publishDiagnostics",{{"versionSupport",true}}}}}}}}}});
  }
};

Client::Client(Profile profile,fs::path path,std::uint64_t revision,std::string text,Output output)
    : impl_(std::make_unique<Impl>(std::move(profile),std::move(path),revision,std::move(text),std::move(output))) {}
Client::~Client()=default;
bool Client::Running() const { return impl_->running; }
void Client::Change(std::uint64_t version,std::vector<fp::DocumentEdit> edits,
                    std::optional<fp::EditorPosition> automatic) {
  impl_->Queue({version,std::move(edits),automatic});
}
void Client::Complete(fp::EditorPosition pos) { impl_->Queue({0,{},pos}); }
} // namespace language
