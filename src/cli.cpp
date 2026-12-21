#include "cli.h"

#include "cli_plugins.h"

#include <cstdlib>
#include <exception>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace folio {
namespace {

constexpr std::string_view kAppName =
#ifdef FREEIDE_APP_NAME
    FREEIDE_APP_NAME;
#else
    "OmniFile";
#endif

constexpr std::string_view kAppVersion = FREEIDE_APP_VERSION;

enum class CliLocale { En, Zh };

std::string LowerAscii(std::string_view value) {
  std::string out(value);
  for (char& ch : out) {
    if ('A' <= ch && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
  }
  return out;
}

CliLocale DetectCliLocale() {
  for (const char* env_name : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
    if (const char* value = std::getenv(env_name); value && *value) {
      const auto lang = LowerAscii(value);
      return lang == "zh" || lang.starts_with("zh_") || lang.starts_with("zh-") || lang.starts_with("zh.")
          ? CliLocale::Zh : CliLocale::En;
    }
  }
#ifdef _WIN32
  if (PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE) return CliLocale::Zh;
#endif
  return CliLocale::En;
}

std::string ProgramName(int argc, const char* const* argv) {
  if (argc > 0 && argv && argv[0] && *argv[0]) {
    std::string_view raw(argv[0]);
    const auto slash = raw.find_last_of("/\\");
    if (slash != std::string_view::npos && slash + 1 < raw.size()) {
      raw.remove_prefix(slash + 1);
    }
    return std::string(raw);
  }
  return std::string(kAppName);
}

void PrintHelp(std::ostream& out, std::string_view program, CliLocale locale) {
  const bool zh = locale == CliLocale::Zh;
  out << kAppName << ' ' << kAppVersion << (zh ? " - 通用文件查看器\n\n" : " - Universal File Viewer\n\n")
      << (zh ? "用法:\n" : "Usage:\n")
      << "  " << program << (zh ? "                           启动图形界面\n" : "                           Launch the GUI\n")
      << "  " << program << " [--lang <en|zh>] <command> [args]\n\n"
      << (zh ? "子命令:\n" : "Commands:\n")
      << "  help, -h, --help\n      " << (zh ? "显示帮助。\n" : "Show help.\n")
      << "  version, -V, --version\n      " << (zh ? "显示版本。\n" : "Show the application version.\n")
      << "  agent\n      " << (zh ? "显示面向 AI Agent 的使用指南。\n" : "Show usage guidance for AI agents.\n");
#if defined(FREEIDE_HAS_PLUGINKIT) && (defined(_WIN32) || defined(__linux__))
  out << "  " << kPluginList << "\n      " << (zh ? "列出已安装的插件。\n" : "List installed plugins.\n")
      << "  " << kPluginBrowse << "\n      " << (zh ? "输出 Free-IDE GitHub 组织的网址。\n" : "Print the Free-IDE GitHub organization URL.\n")
      << "  " << kPluginInstall << "\n      "
      << (zh ? "从本地 .hpk 文件安装插件。\n" : "Install a plugin from a local .hpk file.\n")
      << "  " << kPluginUpdate << "\n      "
      << (zh ? "使用本地 .hpk 文件为已安装的插件准备更新。\n" : "Stage an update for an installed plugin from a local .hpk file.\n");
#endif
}

void PrintAgentGuide(std::ostream& out, std::string_view program, CliLocale locale) {
  const bool zh = locale == CliLocale::Zh;
  out << "# " << kAppName << (zh ? " Agent 指南\n\n" : " Agent Guide\n\n")
      << "- `" << program << " help` " << (zh ? "显示当前构建支持的指令。\n" : "shows commands supported by this build.\n")
      << "- `" << program << " version` " << (zh ? "显示应用版本。\n" : "prints the application version.\n");
#if defined(FREEIDE_HAS_PLUGINKIT) && (defined(_WIN32) || defined(__linux__))
  out << "- `" << program << ' ' << kPluginList << "`\n"
      << "- `" << program << ' ' << kPluginBrowse << "` "
      << (zh ? "输出 Free-IDE GitHub 组织的网址。\n" : "prints the Free-IDE GitHub organization URL.\n")
      << "- `" << program << ' ' << kPluginInstall << "`\n"
      << "- `" << program << ' ' << kPluginUpdate << "`\n"
      << (zh ? "  插件安装和更新须使用本地 `.hpk` 文件并显式传入 `--yes`。请仅安装可信任的原生插件。\n"
             : "  Installation and updates require a local `.hpk` file and explicit `--yes`. Install native plugins only from sources you trust.\n");
#endif
  out << (zh ? "- 退出码 0 表示成功，1 表示操作失败，2 表示用法错误。\n"
             : "- Exit code 0 indicates success, 1 an operation failure, and 2 a usage error.\n");
}

bool IsHelpCommand(std::string_view arg) {
  return arg == "help" || arg == "--help" || arg == "-h";
}

bool IsVersionCommand(std::string_view arg) {
  return arg == "version" || arg == "--version" || arg == "-V";
}

bool IsCliRequest(int argc, const char* const* argv) {
  if (argc <= 1 || !argv || !argv[1]) return false;
  const std::string_view first(argv[1]);
#ifdef _WIN32
  // The SDK consumes these from the original Windows command line on GUI startup.
  if (first == "--huxerui-notification-activate" || first == "--huxerui-notification-payload") return false;
#endif
  return first.starts_with('-') || IsHelpCommand(first) || IsVersionCommand(first) ||
      first == "agent" || first == "plugin";
}

#ifdef _WIN32
bool HasOutputHandle(HANDLE handle) {
  return handle && handle != INVALID_HANDLE_VALUE && GetFileType(handle) != FILE_TYPE_UNKNOWN;
}

class WindowsOutput final : public std::streambuf {
 public:
  WindowsOutput(DWORD id, HANDLE inherited)
      : handle_(HasOutputHandle(inherited) ? inherited : GetStdHandle(id)) {
    if (!HasOutputHandle(handle_)) {
      HANDLE console = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   nullptr, OPEN_EXISTING, 0, nullptr);
      if (console != INVALID_HANDLE_VALUE) {
        handle_ = console;
        close_handle_ = true;
      }
    }
    DWORD mode;
    console_ = GetConsoleMode(handle_, &mode) != 0;
  }

  ~WindowsOutput() override {
    if (close_handle_) CloseHandle(handle_);
  }

 protected:
  std::streamsize xsputn(const char* data, std::streamsize count) override {
    if (count == 0) return 0;
    if (console_) {
      if (count > (std::numeric_limits<int>::max)()) return 0;
      const int size = static_cast<int>(count);
      const int wide_size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, size, nullptr, 0);
      if (wide_size == 0) return 0;
      std::wstring wide(static_cast<std::size_t>(wide_size), L'\0');
      if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, size, wide.data(), wide_size)) return 0;
      for (DWORD offset = 0; offset < static_cast<DWORD>(wide_size);) {
        constexpr DWORD max_chunk = 8192;
        DWORD chunk = static_cast<DWORD>(wide_size) - offset;
        if (chunk > max_chunk) {
          chunk = max_chunk;
          // Keep UTF-16 surrogate pairs together across console writes.
          if (wide[offset + chunk] >= 0xDC00 && wide[offset + chunk] <= 0xDFFF) --chunk;
        }
        DWORD written;
        if (!WriteConsoleW(handle_, wide.data() + offset, chunk, &written, nullptr) || written != chunk) return 0;
        offset += written;
      }
      return count;
    }
    std::streamsize offset = 0;
    while (offset < count) {
      constexpr DWORD max_chunk = 65536;
      const auto remaining = count - offset;
      const DWORD chunk = remaining > max_chunk ? max_chunk : static_cast<DWORD>(remaining);
      DWORD written;
      if (!WriteFile(handle_, data + offset, chunk, &written, nullptr) || written == 0) break;
      offset += written;
    }
    return offset;
  }

  int_type overflow(int_type value) override {
    if (traits_type::eq_int_type(value, traits_type::eof())) return traits_type::not_eof(value);
    const char ch = traits_type::to_char_type(value);
    return xsputn(&ch, 1) == 1 ? value : traits_type::eof();
  }

 private:
  HANDLE handle_;
  bool console_;
  bool close_handle_ = false;
};
#endif

} // namespace

std::optional<int> TryHandleCli(int argc, const char* const* argv, std::ostream& out, std::ostream& err) {
  if (!IsCliRequest(argc, argv)) return std::nullopt;

  std::vector<std::string_view> positional;
  const std::string program = ProgramName(argc, argv);
  auto locale = DetectCliLocale();
  const auto language_usage = [&] {
    err << (locale == CliLocale::Zh ? "用法: " : "Usage: ") << program << " [--lang <en|zh>] <command> [args]\n";
    return 2;
  };
  bool options = true;
  for (int i = 1; i < argc; ++i) {
    if (!argv[i]) continue;
    const std::string_view arg(argv[i]);
    if (options && (arg == "--lang" || arg.starts_with("--lang="))) {
      if (arg == "--lang" && (i + 1 == argc || !argv[i + 1])) return language_usage();
      const auto value = LowerAscii(arg == "--lang" ? std::string_view(argv[++i]) : arg.substr(7));
      if (value == "zh") locale = CliLocale::Zh;
      else if (value == "en") locale = CliLocale::En;
      else return language_usage();
      continue;
    }
    if (arg == "--") options = false;
    positional.push_back(arg);
  }

  if (positional.empty()) return language_usage();
  const auto command = positional[0];
  if (IsHelpCommand(command) || IsVersionCommand(command) || command == "agent") {
    if (positional.size() != 1) {
      err << (locale == CliLocale::Zh ? "用法: " : "Usage: ") << program << ' ' << command << '\n';
      return 2;
    }
    if (IsHelpCommand(command)) {
      PrintHelp(out, program, locale);
    } else if (command == "agent") {
      PrintAgentGuide(out, program, locale);
    } else {
      out << kAppName << ' ' << kAppVersion << '\n';
    }
    out.flush();
    if (out) return 0;
    err << program << ": " << (locale == CliLocale::Zh ? "无法写入标准输出。\n" : "cannot write stdout.\n");
    return 1;
  }
  if (command == "plugin") {
#if defined(FREEIDE_HAS_PLUGINKIT) && (defined(_WIN32) || defined(__linux__))
    return HandleCliPlugin(positional, out, err, locale == CliLocale::Zh);
#else
    err << program << ": " << (locale == CliLocale::Zh ? "当前构建未启用插件管理。\n" : "plugin management is not enabled in this build.\n");
    return 1;
#endif
  }
  const bool option = command.starts_with('-');
  if (locale == CliLocale::Zh) {
    err << program << (option ? ": 未知选项 '" : ": 未知子命令 '") << command << "'\n"
        << "请运行 '" << program << " help' 查看用法。\n";
  } else {
    err << program << (option ? ": unknown option '" : ": unknown command '") << command << "'\n"
        << "Run '" << program << " help' for usage.\n";
  }
  return 2;
}

std::optional<int> RunCliIfRequested(int argc, const char* const* argv) {
  if (!IsCliRequest(argc, argv)) return std::nullopt;
#ifdef _WIN32
  const HANDLE stdout_handle = GetStdHandle(STD_OUTPUT_HANDLE);
  const HANDLE stderr_handle = GetStdHandle(STD_ERROR_HANDLE);
  if (!HasOutputHandle(stdout_handle) || !HasOutputHandle(stderr_handle)) {
    AttachConsole(ATTACH_PARENT_PROCESS);
  }
  // AttachConsole may replace standard handles. Keep each inherited pipe or file independently.
  WindowsOutput stdout_buffer(STD_OUTPUT_HANDLE, stdout_handle);
  WindowsOutput stderr_buffer(STD_ERROR_HANDLE, stderr_handle);
  std::ostream out(&stdout_buffer);
  std::ostream err(&stderr_buffer);
#else
  auto& out = std::cout;
  auto& err = std::cerr;
#endif
  try {
    return TryHandleCli(argc, argv, out, err);
  } catch (const std::exception& failure) {
    err << ProgramName(argc, argv) << ": " << failure.what() << '\n';
    return 1;
  }
}

} // namespace folio
