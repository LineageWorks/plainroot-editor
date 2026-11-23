#pragma once

#include <chrono>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <system_error>
#include <time.h>

namespace plainroot::editor::prototype {

struct LargeDocumentMemoryProfile;

using LargeDocumentProfileClock = std::chrono::steady_clock;

inline std::uint64_t large_document_profile_monotonic_ns() {
  timespec timestamp{};
  if (clock_gettime(CLOCK_MONOTONIC, &timestamp) != 0) return 0;
  return static_cast<std::uint64_t>(timestamp.tv_sec) * 1'000'000'000ULL +
         static_cast<std::uint64_t>(timestamp.tv_nsec);
}

inline std::uint64_t large_document_profile_thread_cpu_ns() {
  timespec timestamp{};
  if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &timestamp) != 0) return 0;
  return static_cast<std::uint64_t>(timestamp.tv_sec) * 1'000'000'000ULL +
         static_cast<std::uint64_t>(timestamp.tv_nsec);
}

inline bool large_document_path_enabled() {
  const char *value = std::getenv("PLAINROOT_EDITOR_LARGE_DOCUMENTS");
  if (value == nullptr) return true;
  const std::string_view setting(value);
  return setting == "1" || setting == "true";
}

inline bool large_document_open_limit_override_enabled() {
  const char *value = std::getenv("PLAINROOT_EDITOR_LARGE_DOCUMENTS");
  return value != nullptr &&
         (std::string_view(value) == "1" || std::string_view(value) == "true");
}

inline constexpr std::uint64_t kLargeDocumentPreviewThresholdBytes =
    8ULL * 1024ULL * 1024ULL;
inline constexpr std::uint64_t kLargeDocumentDefaultOpenLimitBytes =
    256ULL * 1024ULL * 1024ULL;

inline std::uint64_t large_document_open_limit_bytes() {
  return large_document_open_limit_override_enabled()
             ? 0
             : kLargeDocumentDefaultOpenLimitBytes;
}

inline bool large_document_profile_enabled() {
  const char *value = std::getenv("PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE");
  if (value == nullptr) return false;
  const std::string_view setting(value);
  return setting == "1" || setting == "true";
}

inline bool large_document_profile_presentations_enabled() {
  if (!large_document_profile_enabled()) return false;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_PRESENTATIONS");
  if (value == nullptr) return false;
  const std::string_view setting(value);
  return setting == "1" || setting == "true";
}

inline bool large_document_profile_exit_after_first_view() {
  if (!large_document_profile_presentations_enabled()) return false;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_EXIT_AFTER_FIRST_VIEW");
  if (value == nullptr) return false;
  const std::string_view setting(value);
  return setting == "1" || setting == "true";
}

inline bool large_document_profile_pending_view_edit() {
  if (!large_document_profile_enabled()) return false;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_PENDING_VIEW_EDIT");
  if (value == nullptr) return false;
  const std::string_view setting(value);
  return setting == "1" || setting == "true";
}

inline bool large_document_profile_line_windows() {
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS");
  if (value == nullptr) return false;
  const std::string_view setting(value);
  return setting == "1" || setting == "true";
}

inline bool large_document_profile_line_windows_presentations() {
  if (!large_document_profile_line_windows() ||
      !large_document_profile_presentations_enabled())
    return false;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_PRESENTATIONS");
  if (value == nullptr) return false;
  const std::string_view setting(value);
  return setting == "1" || setting == "true";
}

inline bool large_document_profile_line_windows_compositor_key_input() {
  if (!large_document_profile_line_windows()) return false;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_KEY_INPUT");
  return value != nullptr && std::string_view(value) == "compositor";
}

inline bool large_document_profile_line_windows_require_source_bidi() {
  if (!large_document_profile_line_windows())
    return false;
  const char *value = std::getenv("PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_"
                                  "LINE_WINDOWS_REQUIRE_SOURCE_BIDI");
  if (value == nullptr)
    return false;
  const std::string_view setting(value);
  return setting == "1" || setting == "true";
}

inline bool large_document_profile_line_windows_source_bidi_during_index() {
  if (!large_document_profile_line_windows()) return false;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_SOURCE_BIDI_DURING_INDEX");
  if (value == nullptr) return false;
  const std::string_view setting(value);
  return setting == "1" || setting == "true";
}

inline bool large_document_profile_line_windows_post_edit_source_bidi() {
  if (!large_document_profile_line_windows())
    return false;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_POST_EDIT_SOURCE_BIDI");
  if (value == nullptr)
    return false;
  const std::string_view setting(value);
  return setting == "1" || setting == "true";
}

inline bool large_document_profile_line_windows_wait_for_index() {
  if (!large_document_profile_line_windows())
    return false;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_WAIT_FOR_INDEX");
  if (value == nullptr)
    return false;
  const std::string_view setting(value);
  return setting == "1" || setting == "true";
}

inline bool large_document_profile_line_windows_seek() {
  if (!large_document_profile_line_windows())
    return false;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_SEEK");
  if (value == nullptr)
    return false;
  const std::string_view setting(value);
  return setting == "1" || setting == "true";
}

inline bool large_document_profile_line_windows_seek_pointer_input() {
  if (!large_document_profile_line_windows_seek()) return false;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_SEEK_INPUT");
  return value != nullptr &&
         (std::string_view(value) == "pointer" ||
          std::string_view(value) == "compositor");
}

inline bool large_document_profile_line_windows_seek_compositor_input() {
  if (!large_document_profile_line_windows_seek()) return false;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_SEEK_INPUT");
  return value != nullptr && std::string_view(value) == "compositor";
}

inline bool large_document_profile_line_windows_compositor_pointer_input() {
  if (!large_document_profile_line_windows_seek_pointer_input()) return false;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_SEEK_CARET_INPUT");
  return value != nullptr && std::string_view(value) == "compositor";
}

inline bool large_document_profile_line_windows_pointer_drag() {
  if (!large_document_profile_line_windows_seek_pointer_input()) return false;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_LINE_WINDOWS_POINTER_DRAG");
  return value != nullptr &&
         (std::string_view(value) == "1" ||
          std::string_view(value) == "true");
}

inline bool large_document_profile_memory_baseline() {
  if (!large_document_profile_enabled()) return false;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_MEMORY_BASELINE");
  if (value == nullptr) return false;
  const std::string_view setting(value);
  return setting == "1" || setting == "true";
}

inline std::uint32_t large_document_profile_pending_view_edit_row() {
  if (!large_document_profile_enabled()) return 1;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_PENDING_VIEW_EDIT_ROW");
  if (value == nullptr) return 1;
  const std::string_view setting(value);
  std::uint32_t row = 0;
  const auto parsed =
      std::from_chars(setting.data(), setting.data() + setting.size(), row);
  if (parsed.ec != std::errc{} || parsed.ptr != setting.data() + setting.size() ||
      row == 0 || row > 64)
    return 0;
  return row;
}

inline std::uint64_t large_document_profile_interaction_count() {
  if (!large_document_profile_enabled()) return 0;
  const char *value =
      std::getenv("PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_INTERACTIONS");
  if (value == nullptr) return 0;
  const std::string_view setting(value);
  std::uint64_t count = 0;
  const auto parsed =
      std::from_chars(setting.data(), setting.data() + setting.size(), count);
  if (parsed.ec != std::errc{} || parsed.ptr != setting.data() + setting.size() ||
      count == 0 || count > 100000)
    return 0;
  return count;
}

inline std::uint32_t large_document_profile_edit_bytes() {
  if (!large_document_profile_enabled()) return 1;
  const char *value =
      std::getenv("PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_EDIT_BYTES");
  if (value == nullptr) return 1;
  const std::string_view setting(value);
  std::uint32_t bytes = 0;
  const auto parsed =
      std::from_chars(setting.data(), setting.data() + setting.size(), bytes);
  if (parsed.ec != std::errc{} || parsed.ptr != setting.data() + setting.size() ||
      bytes == 0 || bytes > 4096)
    return 0;
  return bytes;
}

inline std::uint32_t large_document_profile_burst_chars() {
  if (!large_document_profile_enabled()) return 0;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_BURST_CHARS");
  if (value == nullptr) return 0;
  const std::string_view setting(value);
  std::uint32_t count = 0;
  const auto parsed =
      std::from_chars(setting.data(), setting.data() + setting.size(), count);
  if (parsed.ec != std::errc{} ||
      parsed.ptr != setting.data() + setting.size() || count == 0 ||
      count > 1024)
    return 0;
  return count;
}

inline std::uint32_t large_document_profile_history_edit_count() {
  if (!large_document_profile_enabled()) return 0;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_HISTORY_EDITS");
  if (value == nullptr) return 0;
  const std::string_view setting(value);
  std::uint32_t count = 0;
  const auto parsed =
      std::from_chars(setting.data(), setting.data() + setting.size(), count);
  if (parsed.ec != std::errc{} || parsed.ptr != setting.data() + setting.size() ||
      count == 0 || count > 5000)
    return 0;
  return count;
}

inline bool large_document_profile_history_mixed_edits() {
  if (!large_document_profile_enabled()) return false;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_HISTORY_PATTERN");
  return value != nullptr && std::string_view(value) == "mixed";
}

inline std::uint32_t large_document_profile_search_cancel_count() {
  if (!large_document_profile_enabled()) return 0;
  const char *value = std::getenv(
      "PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_SEARCH_CANCELS");
  if (value == nullptr) return 0;
  const std::string_view setting(value);
  std::uint32_t count = 0;
  const auto parsed =
      std::from_chars(setting.data(), setting.data() + setting.size(), count);
  if (parsed.ec != std::errc{} ||
      parsed.ptr != setting.data() + setting.size() || count == 0 ||
      count > 100)
    return 0;
  return count;
}

inline void log_large_document_profile(
    const char *operation, LargeDocumentProfileClock::time_point started,
    std::uint64_t line, std::uint64_t source_bytes, bool succeeded = true) {
  const auto now = LargeDocumentProfileClock::now();
  const auto elapsed = std::chrono::duration<double, std::milli>(
      now - started);
  const auto steady_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                             now.time_since_epoch())
                             .count();
  std::fprintf(stderr,
               "plainroot-editor-large-profile op=%s elapsed_ms=%.3f "
               "steady_ns=%llu "
               "line=%llu source_bytes=%llu success=%u\n",
               operation, elapsed.count(),
               static_cast<unsigned long long>(steady_ns),
               static_cast<unsigned long long>(line),
               static_cast<unsigned long long>(source_bytes),
               succeeded ? 1U : 0U);
}

void log_large_document_memory_profile(
    std::string_view stage, const LargeDocumentMemoryProfile &profile);

}  // namespace plainroot::editor::prototype
