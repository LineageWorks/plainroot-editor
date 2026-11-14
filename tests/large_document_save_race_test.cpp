#include "large_document_source_prototype.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace std::chrono_literals;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SourceError;
using plainroot::editor::prototype::ViewCompletion;

constexpr std::uint64_t kDocumentBytes = 256ULL * 1024ULL * 1024ULL;
constexpr std::size_t kWriteChunkBytes = LargeDocumentSource::kMaximumLineBytes;

bool check(bool condition, std::string_view message) {
  if (condition) return true;
  std::cerr << "FAIL: " << message << '\n';
  return false;
}

bool write_fixture(const std::filesystem::path &path) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return false;
  std::vector<char> chunk(kWriteChunkBytes, 'a');
  chunk.back() = '\n';
  std::uint64_t remaining = kDocumentBytes;
  while (remaining != 0) {
    const auto amount = static_cast<std::size_t>(
        std::min<std::uint64_t>(remaining, chunk.size()));
    if (!output.write(chunk.data(), static_cast<std::streamsize>(amount)))
      return false;
    remaining -= amount;
  }
  return true;
}

bool await_request(LargeDocumentSource &source, std::uint64_t request_id,
                   ViewCompletion *completion) {
  if (completion == nullptr) return false;
  const auto deadline = std::chrono::steady_clock::now() + 30s;
  while (std::chrono::steady_clock::now() < deadline) {
    source.wait_for_completion(100ms);
    ViewCompletion next;
    while (source.take_completion(&next)) {
      if (next.request_id == request_id) {
        *completion = std::move(next);
        return true;
      }
    }
  }
  return false;
}

bool run_case(const std::filesystem::path &build_dir, bool mutate_source) {
  const auto test_dir = build_dir /
      (mutate_source ? "large-document-source-save-race"
                     : "large-document-target-save-race");
  const auto source_path = test_dir / "source.txt";
  const auto target_path = test_dir / "target.txt";
  const auto injected_path =
      test_dir / "external-update.txt";
  std::error_code filesystem_error;
  std::filesystem::remove_all(test_dir, filesystem_error);
  if (!check(std::filesystem::create_directories(test_dir, filesystem_error) &&
                 !filesystem_error,
             "create the isolated save-race fixture directory"))
    return false;

  if (!check(write_fixture(source_path), "write 256 MiB source fixture"))
    return false;
  {
    std::ofstream target(target_path, std::ios::binary | std::ios::trunc);
    target << "initial destination";
    if (!check(static_cast<bool>(target), "write initial Save As destination"))
      return false;
  }

  LargeDocumentSource source(source_path.string());
  if (!check(source.start(), "start source worker") ||
      !check(source.wait_for_index(30s), "index 256 MiB source"))
    return false;

  std::uint64_t edit_id = 0;
  if (!check(source.request_replace(0, 0, "x", 1, &edit_id) ==
                 RequestStatus::queued,
             "queue a one-byte edit"))
    return false;
  ViewCompletion edit;
  if (!check(await_request(source, edit_id, &edit) &&
                 edit.error == SourceError::none && edit.edit.result ==
                     plainroot::editor::prototype::EditResult::applied,
             "apply the one-byte edit"))
    return false;

  std::atomic<bool> stop_monitor{false};
  std::atomic<bool> external_change_applied{false};
  std::atomic<bool> monitor_failed{false};
  std::thread monitor([&] {
    const auto deadline = std::chrono::steady_clock::now() + 30s;
    while (!stop_monitor.load(std::memory_order_relaxed) &&
           std::chrono::steady_clock::now() < deadline) {
      std::error_code error;
      for (std::filesystem::directory_iterator it(test_dir, error), end;
           !error && it != end; it.increment(error)) {
        const auto name = it->path().filename().string();
        if (!name.starts_with(".plainroot-tmp-")) continue;
        const auto size = it->file_size(error);
        if (error || size < 1024U * 1024U) {
          error.clear();
          continue;
        }

        if (mutate_source) {
          std::ofstream source_update(source_path,
                                      std::ios::binary | std::ios::app);
          source_update << "external source update";
          if (!source_update) {
            monitor_failed.store(true, std::memory_order_relaxed);
            return;
          }
        } else {
          {
            std::ofstream replacement(injected_path,
                                      std::ios::binary | std::ios::trunc);
            replacement << "external destination update";
            if (!replacement) {
              monitor_failed.store(true, std::memory_order_relaxed);
              return;
            }
          }
          std::filesystem::rename(injected_path, target_path, error);
          if (error) {
            monitor_failed.store(true, std::memory_order_relaxed);
            return;
          }
        }
        external_change_applied.store(true, std::memory_order_relaxed);
        return;
      }
      std::this_thread::sleep_for(1ms);
    }
  });

  std::uint64_t save_id = 0;
  const RequestStatus save_status =
      source.request_save_as(target_path.string(), 2, true, &save_id);
  ViewCompletion saved;
  const bool completed = save_status == RequestStatus::queued &&
                         await_request(source, save_id, &saved);
  stop_monitor.store(true, std::memory_order_relaxed);
  monitor.join();

  std::ifstream target(target_path, std::ios::binary);
  const std::string target_contents{std::istreambuf_iterator<char>(target),
                                    std::istreambuf_iterator<char>()};
  const auto source_size = std::filesystem::file_size(source_path,
                                                       filesystem_error);
  source.stop();
  std::filesystem::remove_all(test_dir, filesystem_error);

  if (mutate_source &&
      (!saved.source_changed || saved.error != SourceError::source_changed ||
       saved.save_committed || saved.save_result != PLAINROOT_CORE_FS_BUSY)) {
    std::cerr << "source-race completion: error="
              << static_cast<int>(saved.error)
              << " source_changed=" << saved.source_changed
              << " save_conflict=" << saved.save_conflict
              << " committed=" << saved.save_committed
              << " result=" << saved.save_result
              << " native_error=" << saved.native_error << " source_size="
              << source_size << '\n';
  }

  bool ok = true;
  ok &= check(completed, "large Save As completes");
  ok &= check(external_change_applied.load(std::memory_order_relaxed),
              mutate_source
                  ? "source is changed while the writer streams"
                  : "destination is replaced while the writer streams");
  ok &= check(!monitor_failed.load(std::memory_order_relaxed),
              "external file update succeeds");
  ok &= check(!saved.save_committed &&
                  saved.save_result == PLAINROOT_CORE_FS_BUSY,
              "save does not commit after an external file update");
  if (mutate_source) {
    ok &= check(saved.source_changed && !saved.save_conflict &&
                    saved.error == SourceError::source_changed,
                "save reports that its opened source changed");
    ok &= check(source_size == kDocumentBytes +
                                  std::string_view("external source update").size(),
                "save preserves the source file update");
    ok &= check(target_contents == "initial destination",
                "source conflict leaves the Save As target untouched");
  } else {
    ok &= check(!saved.source_changed && saved.save_conflict &&
                    saved.error == SourceError::none,
                "save reports a destination conflict");
    ok &= check(target_contents == "external destination update",
                "save preserves the external destination contents");
  }
  return ok;
}
}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    check(false, "expected the Meson build directory");
    return 1;
  }
  const std::filesystem::path build_dir(argv[1]);
  if (!run_case(build_dir, false) || !run_case(build_dir, true)) return 1;
  std::cout << "large-document save race checks passed\n";
  return 0;
}
