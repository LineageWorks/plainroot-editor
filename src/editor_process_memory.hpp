#pragma once

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

namespace plainroot::editor::detail {

struct ProcessMemorySnapshot final {
  std::uint64_t rss_kib = 0;
  std::uint64_t pss_kib = 0;
  std::uint64_t private_kib = 0;
  std::uint64_t vmhwm_kib = 0;
};

inline bool read_process_kib_field(const char *path, std::string_view field,
                                   std::uint64_t *value) {
  if (path == nullptr || value == nullptr) return false;
  std::ifstream input(path);
  std::string line;
  while (std::getline(input, line)) {
    if (!line.starts_with(field)) continue;
    const auto begin = line.find_first_of("0123456789");
    if (begin == std::string::npos) return false;
    const auto end = line.find_first_not_of("0123456789", begin);
    const auto parsed = std::from_chars(
        line.data() + begin,
        line.data() + (end == std::string::npos ? line.size() : end), *value);
    return parsed.ec == std::errc{};
  }
  return false;
}

inline bool capture_process_memory(ProcessMemorySnapshot *snapshot) {
  if (snapshot == nullptr) return false;
  std::uint64_t private_clean = 0;
  std::uint64_t private_dirty = 0;
  const bool valid =
      read_process_kib_field("/proc/self/smaps_rollup", "Rss:",
                             &snapshot->rss_kib) &&
      read_process_kib_field("/proc/self/smaps_rollup", "Pss:",
                             &snapshot->pss_kib) &&
      read_process_kib_field("/proc/self/smaps_rollup", "Private_Clean:",
                             &private_clean) &&
      read_process_kib_field("/proc/self/smaps_rollup", "Private_Dirty:",
                             &private_dirty) &&
      read_process_kib_field("/proc/self/status", "VmHWM:",
                             &snapshot->vmhwm_kib);
  snapshot->private_kib = private_clean + private_dirty;
  return valid;
}

inline void log_process_memory(std::string_view stage) {
  ProcessMemorySnapshot snapshot;
  const bool valid = capture_process_memory(&snapshot);
  std::fprintf(stderr,
               "plainroot-editor-large-profile op=process-memory stage=%.*s "
               "rss_kib=%llu pss_kib=%llu private_kib=%llu "
               "vmhwm_kib=%llu success=%u\n",
               static_cast<int>(stage.size()), stage.data(),
               static_cast<unsigned long long>(snapshot.rss_kib),
               static_cast<unsigned long long>(snapshot.pss_kib),
               static_cast<unsigned long long>(snapshot.private_kib),
               static_cast<unsigned long long>(snapshot.vmhwm_kib),
               valid ? 1U : 0U);
}

}  // namespace plainroot::editor::detail
