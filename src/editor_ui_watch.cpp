#include "editor_ui.hpp"

#include <plainroot/core/filesystem_watch.hpp>

#include <cerrno>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

namespace plainroot::editor {
namespace {

constexpr std::uint32_t kFileWatchReady = 1U << 0;
constexpr std::uint32_t kFileWatchChanged = 1U << 1;
constexpr std::uint32_t kFileWatchUnavailable = 1U << 2;

bool is_file_change(plainroot::core::filesystem::WatchEventKind kind) {
  switch (kind) {
    case PLAINROOT_CORE_FS_WATCH_CREATED:
    case PLAINROOT_CORE_FS_WATCH_REMOVED:
    case PLAINROOT_CORE_FS_WATCH_MODIFIED:
    case PLAINROOT_CORE_FS_WATCH_ATTRIBUTES_CHANGED:
    case PLAINROOT_CORE_FS_WATCH_RENAMED:
    case PLAINROOT_CORE_FS_WATCH_ROOT_UNAVAILABLE:
    case PLAINROOT_CORE_FS_WATCH_RESCAN_REQUIRED:
      return true;
  }
  return false;
}

}  // namespace

void EditorUi::start_file_watch(const std::string& path) {
  stop_file_watch();
  if (path.empty() || shutting_down_filesystem_.load()) {
    if (active_open_document_ != nullptr)
      active_open_document_->file_watch_available = true;
    return;
  }

  if (active_open_document_ != nullptr)
    active_open_document_->file_watch_available = true;
  file_watch_stop_fd_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (file_watch_stop_fd_ < 0) {
    post_file_watch_event(kFileWatchUnavailable);
    return;
  }
  const int stop_descriptor = file_watch_stop_fd_;
  try {
    file_watch_thread_ = std::jthread(
        [this, path, stop_descriptor](std::stop_token stop_token) {
          plainroot::core::filesystem::Watcher watcher;
          const auto result =
              plainroot::core::filesystem::Watcher::watch_file(path, watcher);
          if (result != PLAINROOT_CORE_FS_OK) {
            post_file_watch_event(kFileWatchUnavailable);
            return;
          }
          post_file_watch_event(kFileWatchReady);

          const int descriptor = watcher.notification_fd();
          if (descriptor < 0) {
            post_file_watch_event(kFileWatchChanged | kFileWatchUnavailable);
            return;
          }

          while (!stop_token.stop_requested()) {
            pollfd watched_fds[2] = {
                {descriptor, POLLIN, 0}, {stop_descriptor, POLLIN, 0}};
            const int ready = ::poll(watched_fds, 2, -1);
            if (ready < 0) {
              if (errno == EINTR) continue;
              post_file_watch_event(kFileWatchChanged | kFileWatchUnavailable);
              return;
            }
            if ((watched_fds[1].revents & POLLIN) != 0) return;
            if ((watched_fds[1].revents &
                 (POLLERR | POLLHUP | POLLNVAL)) != 0) {
              post_file_watch_event(kFileWatchChanged | kFileWatchUnavailable);
              return;
            }
            if ((watched_fds[0].revents &
                 (POLLERR | POLLHUP | POLLNVAL)) != 0) {
              post_file_watch_event(kFileWatchChanged | kFileWatchUnavailable);
              return;
            }
            if ((watched_fds[0].revents & POLLIN) == 0) continue;

            bool changed = false;
            bool unavailable = false;
            const auto dispatch_result = watcher.dispatch(
                [&changed, &unavailable](
                    const plainroot::core::filesystem::WatchEvent& event) {
                  changed = changed || is_file_change(event.kind);
                  unavailable = unavailable ||
                      event.kind == PLAINROOT_CORE_FS_WATCH_ROOT_UNAVAILABLE;
                });
            if (dispatch_result != PLAINROOT_CORE_FS_OK) {
              post_file_watch_event(kFileWatchChanged | kFileWatchUnavailable);
              return;
            }
            std::uint32_t events = 0;
            if (changed) events |= kFileWatchChanged;
            if (unavailable) events |= kFileWatchUnavailable;
            if (events != 0) post_file_watch_event(events);
          }
        });
  } catch (...) {
    ::close(file_watch_stop_fd_);
    file_watch_stop_fd_ = -1;
    post_file_watch_event(kFileWatchUnavailable);
  }
}

void EditorUi::stop_file_watch() {
  if (file_watch_thread_.joinable()) {
    file_watch_thread_.request_stop();
    const std::uint64_t signal = 1;
    ssize_t written;
    do {
      written = ::write(file_watch_stop_fd_, &signal, sizeof(signal));
    } while (written < 0 && errno == EINTR);
    file_watch_thread_.join();
  }
  if (file_watch_stop_fd_ >= 0) {
    ::close(file_watch_stop_fd_);
    file_watch_stop_fd_ = -1;
  }
  pending_file_watch_events_.store(0);
  file_watch_dispatch_posted_.store(false);
  if (active_open_document_ != nullptr)
    active_open_document_->file_watch_available = true;
}

void EditorUi::post_file_watch_event(std::uint32_t events) {
  pending_file_watch_events_.fetch_or(events);
  if (application_ == nullptr || shutting_down_filesystem_.load()) return;

  bool expected = false;
  if (!file_watch_dispatch_posted_.compare_exchange_strong(expected, true))
    return;

  if (plainroot_toolkit_application_post_v1(
          application_, dispatch_file_watch_events, this, nullptr) !=
      PLAINROOT_TOOLKIT_RESULT_OK)
    file_watch_dispatch_posted_.store(false);
}

void EditorUi::dispatch_file_watch_events(void* user_data) {
  auto* self = static_cast<EditorUi*>(user_data);
  if (self != nullptr) self->dispatch_file_watch_events();
}

void EditorUi::dispatch_file_watch_events() {
  file_watch_dispatch_posted_.store(false);
  const std::uint32_t events = pending_file_watch_events_.exchange(0);
  if (shutting_down_filesystem_.load() || active_open_document_ == nullptr)
    return;

  if ((events & kFileWatchReady) != 0)
    active_open_document_->file_watch_available = true;
  if ((events & kFileWatchUnavailable) != 0)
    active_open_document_->file_watch_available = false;
  if ((events & kFileWatchChanged) != 0)
    active_open_document_->external_change_detected = true;
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
  if (events != 0 &&
      !active_open_document_->large_document_initial_view_pending)
#else
  if (events != 0)
#endif
    update_status_position();

  if (pending_file_watch_events_.load() != 0)
    post_file_watch_event(0);
}

}  // namespace plainroot::editor
