#include "file_open.h"
#include "utf8_validation.h"

#include <algorithm>
#include <array>
#include <string_view>

#include <huxerui/task.h>

#if defined(_WIN32)
#include <filesystem>
#include <huxerui/windows/platform_registry.h>
#include <ShlObj_core.h>
#elif defined(__linux__)
#include <gio/gio.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace folio {
namespace {
using namespace huxerui;

// Keep the common ASCII path in one vectorizable pass. A non-ASCII byte
// anywhere requires validating the full UTF-8 stream, including read boundaries.
class SourceValidation {
 public:
  bool Accept(std::string_view bytes) {
    while (bytes.size() >= 64) {
      unsigned char flags = 0;
      for (unsigned i = 0; i < 64; ++i) flags |= Classify(bytes[i]);
      if (flags & binary) return false;
      flags_ |= flags;
      bytes.remove_prefix(64);
    }
    for (unsigned char byte : bytes) flags_ |= Classify(byte);
    return !(flags_ & binary);
  }

  bool Finish(std::string_view text) const {
    return !text.starts_with("%PDF-") && (!(flags_ & non_ascii) || ValidUtf8(text));
  }

 private:
  static constexpr unsigned char binary = 1, non_ascii = 0x80;
  static unsigned char Classify(unsigned char byte) {
    // Bitwise comparisons allow the compiler to test a vector of bytes together.
    const bool control = ((byte < 0x20) & (byte != '\t') & (byte != '\n') & (byte != '\r') &
                          (byte != '\f')) | (byte == 0x7f);
    return (byte & non_ascii) | static_cast<unsigned char>(control);
  }

  unsigned char flags_ = 0;
};

bool HasBinaryExtension(std::string_view name) {
  const auto dot = name.rfind('.');
  if (dot == name.npos) return false;
  std::string extension(name.substr(dot));
  for (auto& c : extension) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
  }
  constexpr std::array binary_extensions{
      ".pdf", ".png", ".jpg", ".jpeg", ".gif", ".webp", ".ico", ".bmp", ".tiff", ".avif",
      ".mp3", ".wav", ".flac", ".ogg", ".mp4", ".mkv", ".mov", ".webm",
      ".zip", ".gz", ".7z", ".rar", ".tar", ".apk", ".doc", ".docx", ".xls", ".xlsx",
      ".ppt", ".pptx", ".odt", ".ods", ".exe", ".dll", ".msi", ".com", ".so", ".bin",
  };
  return std::ranges::find(binary_extensions, extension) != binary_extensions.end();
}

SourceOpenResult FinishOpen(std::string document, const SourceValidation& validation) {
  if (!validation.Finish(document)) return SourceOpenResult::Success(std::nullopt);
  return SourceOpenResult::Success(codeeditor::Document(std::move(document)).CreateSnapshot());
}

#if defined(__linux__)
// Map a private backing file. A direct mapping of the user's inode can change under
// the saved snapshot or raise SIGBUS when another process truncates the source.
class MappedInput {
 public:
  explicit MappedInput(std::size_t size) : size_(size) {
    if (fd_ >= 0 && ftruncate(fd_, size_) == 0) {
      data_ = mmap(nullptr, size_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    }
  }
  MappedInput(const MappedInput&) = delete;
  MappedInput& operator=(const MappedInput&) = delete;
  ~MappedInput() {
    Unmap();
    if (fd_ >= 0) close(fd_);
  }

  std::optional<SourceOpenResult> Read(InputStream& input) {
    if (data_ == MAP_FAILED) return std::nullopt;
    SourceValidation validation;
    std::span bytes(static_cast<std::byte*>(data_), size_);
    while (!bytes.empty()) {
      auto read = input.Read(bytes.first(std::min<std::size_t>(bytes.size(), 1024 * 1024)));
      if (!read.Succeeded()) return SourceOpenResult::Failure(read.Error());
      if (!read.Value()) return std::nullopt;
      const std::string_view block(reinterpret_cast<const char*>(bytes.data()), read.Value());
      if (!validation.Accept(block)) return SourceOpenResult::Success(std::nullopt);
      bytes = bytes.subspan(read.Value());
    }
    std::byte extra;
    auto eof = input.Read(std::span(&extra, 1));
    if (!eof.Succeeded()) return SourceOpenResult::Failure(eof.Error());
    if (eof.Value()) return std::nullopt;
    const std::string_view text(static_cast<const char*>(data_), size_);
    if (!validation.Finish(text)) return SourceOpenResult::Success(std::nullopt);
    Unmap();
    auto document = codeeditor::Document::FromFile(File("/proc/self/fd/" + std::to_string(fd_)));
    if (document.GetByteLength() != size_) return std::nullopt;
    return SourceOpenResult::Success(document.CreateSnapshot());
  }

 private:
  void Unmap() {
    if (data_ != MAP_FAILED) munmap(data_, size_);
    data_ = MAP_FAILED;
  }

  int fd_ = memfd_create("OmniFile-source", MFD_CLOEXEC);
  std::size_t size_;
  void* data_ = MAP_FAILED;
};

SourceOpenResult ReadLocalSource(FileSource source, File local) {
  auto opened = source.Reference() ? source.Reference()->OpenRead() : local.OpenRead();
  if (!opened.Succeeded()) return SourceOpenResult::Failure(opened.Error());

  SourceValidation validation;
  std::string document;
  const auto info = local.Stat();
  if (info.Succeeded() && info->size >= 1024 * 1024 && info->size <= SIZE_MAX) {
    MappedInput mapped(info->size);
    if (auto result = mapped.Read(opened.Value())) return std::move(*result);
    // Mapping unavailable or size changed during the read. Reopen through the grant.
    opened = source.Reference() ? source.Reference()->OpenRead() : local.OpenRead();
    if (!opened.Succeeded()) return SourceOpenResult::Failure(opened.Error());
  }
  std::array<std::byte, 64 * 1024> buffer;
  while (true) {
    const auto read = opened.Value().Read(buffer);
    if (!read.Succeeded()) return SourceOpenResult::Failure(read.Error());
    if (!read.Value()) break;
    const std::string_view text(reinterpret_cast<const char*>(buffer.data()), read.Value());
    if (!validation.Accept(text)) return SourceOpenResult::Success(std::nullopt);
    if (document.empty() && info.Succeeded()) {
      document.reserve(std::min<std::uint64_t>(info->size, 64 * 1024 * 1024));
    }
    document.append(text);
  }
  return FinishOpen(std::move(document), validation);
}
#endif

} // namespace

huxerui::Task<SourceOpenResult> ResolveFileOpen(FileSource source) {
  if (source.Type() != FileType::File) {
    co_return SourceOpenResult::Failure({IoErrorCode::Unsupported, "Expected a file"});
  }
  const auto name = source.Name();
  if (HasBinaryExtension(name)) co_return SourceOpenResult::Success(std::nullopt);

  const auto local = source.AsFile();
#if defined(__linux__)
  if (local) {
    auto result = co_await RunWorker(ReadLocalSource, source, *local);
    if (result.Succeeded() || result.Error().code != IoErrorCode::Unsupported) co_return result;
  }
#endif
  auto opened = source.Reference() ? co_await source.Reference()->OpenReadAsync()
                                   : co_await local->OpenReadAsync();
  if (!opened.Succeeded()) co_return SourceOpenResult::Failure(opened.Error());
  SourceValidation validation;
  std::string document;
  while (true) {
    auto chunk = co_await opened.Value().ReadAsync(64 * 1024);
    if (!chunk.Succeeded()) co_return SourceOpenResult::Failure(chunk.Error());
    const auto& bytes = chunk.Value();
    if (bytes.empty()) break;
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (!validation.Accept(text)) co_return SourceOpenResult::Success(std::nullopt);
    document.append(text);
  }
  co_return FinishOpen(std::move(document), validation);
}

#if !defined(__APPLE__)
bool OpenWithSystem(const huxerui::WindowHandle& window, const huxerui::File& file) {
#if defined(_WIN32)
  const auto utf8 = file.Path();
  const std::filesystem::path path(std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
  const OPENASINFO info{path.c_str(), nullptr, OAIF_EXEC};
  const auto result = SHOpenWithDialog(huxerui::windows::GetPlatformWindow(window), &info);
  return SUCCEEDED(result) || result == HRESULT_FROM_WIN32(ERROR_CANCELLED) || result == E_ABORT;
#elif defined(__linux__)
  (void)window;
  return g_app_info_launch_default_for_uri(file.ToUri().ToString().c_str(), nullptr, nullptr);
#else
  (void)window;
  (void)file;
  return false;
#endif
}
#endif

} // namespace folio
