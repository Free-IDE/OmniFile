#include "desktop_drop.h"

#if defined(_WIN32)
#include <filesystem>
#include <memory>
#include <string>
#include <utility>

#include <huxerui/windows/platform_registry.h>
#include <ole2.h>
#include <shellapi.h>

namespace folio {
namespace {

using huxerui::File;
DesktopDropKind DescribePaths(const std::vector<File>& paths) {
  bool has_file = false;
  bool has_folder = false;
  for (const auto& file : paths) {
    const auto path = file.Path();
    const std::filesystem::path native(std::u8string_view(reinterpret_cast<const char8_t*>(path.data()), path.size()));
    const auto attributes = GetFileAttributesW(native.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)) has_folder = true;
    else has_file = true;
    if (has_file && has_folder) return DesktopDropKind::Mixed;
  }
  return has_folder ? DesktopDropKind::Folder : DesktopDropKind::File;
}

FORMATETC ExplorerPaths() { return {CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; }

bool OffersPaths(IDataObject* source) {
  auto format = ExplorerPaths();
  return source && SUCCEEDED(source->QueryGetData(&format));
}

bool OffersApplicationDrag(IDataObject* source) {
  static const auto marker = RegisterClipboardFormatW(L"HuxerUI.ApplicationDrag");
  FORMATETC format{static_cast<CLIPFORMAT>(marker), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
  return marker && source && source->QueryGetData(&format) == S_OK;
}

std::vector<File> ReadPaths(IDataObject* source) {
  auto format = ExplorerPaths();
  STGMEDIUM data{};
  if (!source || FAILED(source->GetData(&format, &data))) return {};
  struct ReleaseMedium {
    STGMEDIUM& data;
    ~ReleaseMedium() { ReleaseStgMedium(&data); }
  } release{data};
  if (data.tymed != TYMED_HGLOBAL || !data.hGlobal) return {};
  const auto drop = static_cast<HDROP>(data.hGlobal);
  const auto count = DragQueryFileW(drop, 0xffffffffU, nullptr, 0);
  std::vector<File> files;
  files.reserve(count);
  for (UINT i = 0; i < count; ++i) {
    const auto length = DragQueryFileW(drop, i, nullptr, 0);
    if (length == 0) continue;
    std::wstring path(static_cast<std::size_t>(length) + 1, L'\0');
    if (DragQueryFileW(drop, i, path.data(), length + 1) != length) continue;
    path.resize(length);
    const auto local = std::filesystem::path(path);
    if (local.is_absolute()) files.emplace_back(local.u8string());
  }
  return files;
}

class ExplorerDropTarget final : public IDropTarget {
 public:
  ExplorerDropTarget(HWND window, DesktopDropCallbacks callbacks)
      : window_(window), callbacks_(std::move(callbacks)) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** result) override {
    if (!result) return E_POINTER;
    *result = nullptr;
    if (!IsEqualIID(id, IID_IUnknown) && !IsEqualIID(id, IID_IDropTarget)) return E_NOINTERFACE;
    *result = static_cast<IDropTarget*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = --refs_;
    if (!remaining) delete this;
    return remaining;
  }

  HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* source, DWORD keys, POINTL point, DWORD* effect) override {
    if (!effect) return E_POINTER;
    if (count_ || hovering_tab_) ClearFeedback();
    count_ = 0;
    application_drag_offered_ = false;
    try {
      application_drag_offered_ = callbacks_.tab_hover && callbacks_.tab_drop && OffersApplicationDrag(source);
      if (OffersPaths(source)) {
        const auto paths = ReadPaths(source);
        kind_ = DescribePaths(paths);
        count_ = paths.size();
      }
    } catch (...) {}
    return DragOver(keys, point, effect);
  }
  HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL point, DWORD* effect) override {
    if (!effect) return E_POINTER;
    const bool copy = (*effect & DROPEFFECT_COPY) != 0;
    *effect = DROPEFFECT_NONE;
    try {
      if (const auto position = copy ? Position(point) : std::nullopt) {
        if (application_drag_offered_) {
          if (const auto accepted = callbacks_.tab_hover(*position)) {
            hovering_tab_ = true;
            if (*accepted) *effect = DROPEFFECT_COPY;
            return S_OK;
          }
        }
        if (count_) {
          if (hovering_tab_) ClearFeedback();
          if (callbacks_.hover({*position, kind_, count_})) *effect = DROPEFFECT_COPY;
          return S_OK;
        }
      }
    } catch (...) {}
    ClearFeedback();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE DragLeave() override {
    application_drag_offered_ = false;
    count_ = 0;
    ClearFeedback();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Drop(IDataObject* source, DWORD, POINTL point, DWORD* effect) override {
    if (!effect) return E_POINTER;
    const bool copy = (*effect & DROPEFFECT_COPY) != 0;
    *effect = DROPEFFECT_NONE;
    bool drop_paths = std::exchange(count_, 0) != 0;
    const bool application_drag_offered = std::exchange(application_drag_offered_, false);
    const auto position = copy ? Position(point) : std::nullopt;
    if (position && application_drag_offered) {
      try {
        // The marker is public. Recheck the application's current drag and the release position.
        if (OffersApplicationDrag(source)) {
          if (const auto accepted = callbacks_.tab_hover(*position)) {
            drop_paths = false;
            if (*accepted && callbacks_.tab_drop(*position)) *effect = DROPEFFECT_COPY;
          }
        }
      } catch (...) {
        drop_paths = false;
      }
    }
    ClearFeedback();
    if (position && drop_paths) {
      try {
        auto files = ReadPaths(source);
        if (!files.empty() && callbacks_.drop(*position, std::move(files))) *effect = DROPEFFECT_COPY;
      } catch (...) {}
    }
    return S_OK;
  }

 private:
  void ClearFeedback() noexcept {
    hovering_tab_ = false;
    try { callbacks_.leave(); } catch (...) {}
  }

  std::optional<huxerui::Point> Position(POINTL screen) const {
    POINT client{screen.x, screen.y};
    if (!ScreenToClient(window_, &client)) return {};
    using GetDpi = UINT (WINAPI*)(HWND);
    static const auto get_dpi = reinterpret_cast<GetDpi>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    const auto dpi = get_dpi ? get_dpi(window_) : 96U;
    const float scale = dpi ? 96.0F / dpi : 1.0F;
    return huxerui::Point{client.x * scale, client.y * scale};
  }

  HWND window_;
  DesktopDropCallbacks callbacks_;
  ULONG refs_ = 1;
  std::size_t count_ = 0;
  DesktopDropKind kind_ = DesktopDropKind::File;
  bool application_drag_offered_ = false;
  bool hovering_tab_ = false;
};

} // namespace

std::function<void()> InstallDesktopDrop(huxerui::WindowHandle window, DesktopDropCallbacks callbacks) {
  const auto hwnd = huxerui::windows::GetPlatformWindow(window);
  if (!hwnd) return {};
  // The SDK registers its own IDropTarget before mounting the application. That receiver
  // rejects batches containing a directory. Windows allows one OLE target per HWND.
  auto target = std::shared_ptr<ExplorerDropTarget>(new ExplorerDropTarget(hwnd, std::move(callbacks)),
                                                   [](auto* object) { object->Release(); });
  std::function<void()> cleanup = [hwnd] { if (IsWindow(hwnd)) RevokeDragDrop(hwnd); };
  auto result = RegisterDragDrop(hwnd, target.get());
  if (result == DRAGDROP_E_ALREADYREGISTERED && SUCCEEDED(RevokeDragDrop(hwnd))) {
    result = RegisterDragDrop(hwnd, target.get());
  }
  return SUCCEEDED(result) ? std::move(cleanup) : std::function<void()>{};
}

bool DesktopDropCanWrite(const File& file, huxerui::FileType type) {
  const auto path = file.Path();
  const std::filesystem::path native(std::u8string_view(reinterpret_cast<const char8_t*>(path.data()), path.size()));
  const bool directory = type == huxerui::FileType::Directory;
  const DWORD access = directory ? FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY : FILE_WRITE_DATA;
  const HANDLE handle = CreateFileW(native.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, directory ? FILE_FLAG_BACKUP_SEMANTICS : 0, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return false;
  CloseHandle(handle);
  return true;
}

std::optional<bool> PointerOutsideDesktopWindows(const std::vector<huxerui::WindowHandle>& windows) {
  POINT cursor{};
  if (!GetCursorPos(&cursor)) return std::nullopt;
  for (const auto& window : windows) {
    const auto hwnd = huxerui::windows::GetPlatformWindow(window);
    RECT rect{};
    if (hwnd && IsWindowVisible(hwnd) && !IsIconic(hwnd) && GetWindowRect(hwnd, &rect) &&
        PtInRect(&rect, cursor)) return false;
  }
  return true;
}

} // namespace folio
#endif

namespace folio {

#if !defined(__linux__)
void OnDesktopOpen(std::function<void(std::vector<huxerui::File>)>) {}
#endif

#if defined(_WIN32) || defined(__linux__)
std::optional<bool> PointerOutsideDesktopWindows(const std::vector<huxerui::WindowHandle>& windows);
#else
std::function<void()> InstallDesktopDrop(huxerui::WindowHandle, DesktopDropCallbacks) { return {}; }
bool DesktopDropCanWrite(const huxerui::File&, huxerui::FileType) { return false; }
std::optional<bool> PointerOutsideDesktopWindows(const std::vector<huxerui::WindowHandle>&) { return {}; }
#endif

bool ShouldDetachTab(const huxerui::DragDropResult& result, huxerui::WindowHandle source,
                     const std::vector<huxerui::WindowHandle>& windows) {
  if (result.dropped) return false;
  if (result.released_outside_application) return true;
  if (result.drag.device_kind == huxerui::PointerDeviceKind::Mouse) {
    if (auto outside = PointerOutsideDesktopWindows(windows)) return *outside;
  }
  // Touch and pen drags stay local to the source and have no desktop mouse position.
  const auto point = result.drag.window_position;
  const auto size = source.ClientSize();
  return size.width > 0 && size.height > 0 &&
      (point.x < 0 || point.y < 0 || point.x >= size.width || point.y >= size.height);
}

} // namespace folio
