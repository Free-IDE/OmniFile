#include <huxerui/app.h>
#include <cstdlib>

#include "cli.h"
#include "desktop_drop_linux.h"

int main(int argc, char* argv[]) {
  // LinuxHub's Android syscall bridge can return an invalid ring descriptor
  // during libuv initialization. Select the epoll fallback before any threads
  // or plugins start, preserving explicit user overrides.
  if (std::getenv("NR_ROOTFS") && std::getenv("NR_LD")) {
    setenv("UV_USE_IO_URING", "0", 0);
  }
  if (const auto code = folio::RunCliIfRequested(argc, argv)) {
    return *code;
  }
  return folio::RunLinuxDesktop(argc, argv);
}
