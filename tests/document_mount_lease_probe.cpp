#include "document.hpp"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <thread>
#include <unistd.h>

int main(int argc, char** argv) {
  if (argc != 3) {
    std::fprintf(stderr,
                 "usage: document-mount-lease-probe FILE RELEASE_FILE\n");
    return 2;
  }

  plainroot::editor::Document document;
  std::int32_t native_error = 0;
  const auto result = document.open(argv[1], &native_error);
  if (result != PLAINROOT_CORE_FS_OK ||
      !document.holds_filesystem_mount()) {
    std::fprintf(stderr,
                 "document open failed (result=%u errno=%d mount_lease=%u)\n",
                 static_cast<unsigned>(result), native_error,
                 document.holds_filesystem_mount() ? 1U : 0U);
    return 1;
  }

  std::puts("READY");
  std::fflush(stdout);
  while (::access(argv[2], F_OK) != 0) {
    if (errno != ENOENT) {
      std::perror("access release file");
      return 1;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }

  document.new_document();
  if (document.holds_filesystem_mount()) {
    std::fprintf(stderr, "document retained its mount lease after release\n");
    return 1;
  }
  std::puts("RELEASED");
  return 0;
}
