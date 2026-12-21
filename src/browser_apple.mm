#include "browser.h"
#include "file_open.h"

#import <AppKit/AppKit.h>

namespace folio {

void OpenBrowser(const huxerui::Uri& url, const huxerui::ToastHandle& toast) {
  auto* address = [NSURL URLWithString:[NSString stringWithUTF8String:url.ToString().c_str()]];
  if (!address) {
    toast.Show("Could not open the link");
    return;
  }
  if (![NSWorkspace.sharedWorkspace openURL:address]) {
    toast.Show("Could not open the link");
  }
}

bool OpenWithSystem(const huxerui::WindowHandle&, const huxerui::File& file) {
  auto* path = [NSString stringWithUTF8String:file.Path().c_str()];
  return path && [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:path]];
}

} // namespace folio
