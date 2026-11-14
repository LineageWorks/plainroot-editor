#include "editor_ui.hpp"

#include <plainroot/i18n/i18n.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

int create_clipboard_spool() {
  try {
    std::filesystem::path cache_root;
    const char *xdg_cache_home = std::getenv("XDG_CACHE_HOME");
    if (xdg_cache_home != nullptr && *xdg_cache_home != '\0' &&
        std::filesystem::path(xdg_cache_home).is_absolute()) {
      cache_root = xdg_cache_home;
    } else {
      const char *home = std::getenv("HOME");
      if (home == nullptr || *home == '\0' ||
          !std::filesystem::path(home).is_absolute())
        return -1;
      cache_root = std::filesystem::path(home) / ".cache";
    }

    const auto directory = cache_root / "plainroot" / "editor" / "clipboard";
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error != std::error_code{}) return -1;
    struct stat directory_info{};
    if (lstat(directory.c_str(), &directory_info) < 0 ||
        !S_ISDIR(directory_info.st_mode) || directory_info.st_uid != geteuid())
      return -1;
    if (chmod(directory.c_str(), 0700) < 0) return -1;

    std::string path = (directory / "selection-XXXXXX").string();
    const int fd = mkstemp(path.data());
    if (fd < 0)
      return -1;
    const bool secure =
        fchmod(fd, 0600) == 0 && fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
    const int unlink_result = unlink(path.c_str());
    if (!secure || unlink_result < 0) {
      close(fd);
      return -1;
    }
    return fd;
  } catch (...) {
    return -1;
  }
}

}  // namespace

EditorUi::OpenDocument::~OpenDocument() {
  if (pending_large_clipboard_fd >= 0)
    close(pending_large_clipboard_fd);
}

bool EditorUi::queue_large_document_clipboard(bool cut) {
  const auto fail_message = cut ? _("Unable to cut the selection.")
                                : _("Unable to copy the selection.");
  auto *session = active_large_document();
  auto *opened = active_open_document_;
  if (session == nullptr || opened == nullptr ||
      std::any_of(open_documents_.begin(), open_documents_.end(),
                  [](const auto &document) {
                    return document->pending_large_clipboard_fd >= 0;
                  }) ||
      session->stream_pending()) {
    set_status(fail_message);
    return false;
  }

  const int fd = create_clipboard_spool();
  if (fd < 0) {
    set_status(fail_message);
    return false;
  }
  std::uint64_t byte_length = 0;
  if (session->stream_document_selection(fd, &byte_length) !=
      prototype::RequestStatus::queued) {
    close(fd);
    set_status(fail_message);
    return false;
  }

  opened->pending_large_clipboard_fd = fd;
  opened->pending_large_clipboard_bytes = byte_length;
  opened->pending_large_clipboard_cut = cut;
  opened->pending_large_clipboard_cancel_requested = false;
  update_large_document_clipboard_cancel_control();
  set_status(_("Preparing clipboard transfer…"));
  return true;
}

void EditorUi::cancel_large_document_clipboard() {
  for (const auto &document : open_documents_) {
    if (document->pending_large_clipboard_fd < 0 ||
        document->pending_large_clipboard_cancel_requested)
      continue;
    auto *session = document->large_document.get();
    if (session == nullptr) {
      set_status(_("Unable to cancel clipboard transfer."));
      return;
    }
    const bool worker_cancelled = session->cancel_stream();
    document->pending_large_clipboard_cancel_requested = true;
    update_large_document_clipboard_cancel_control();
    set_status(worker_cancelled ? _("Cancelling clipboard transfer…")
                               : _("Clipboard transfer is finishing."));
    return;
  }
}

void EditorUi::update_large_document_clipboard_cancel_control() {
  if (cancel_clipboard_button_ == nullptr) return;
  const auto pending = std::find_if(
      open_documents_.begin(), open_documents_.end(), [](const auto &document) {
        return document->pending_large_clipboard_fd >= 0;
      });
  const bool transfer_pending = pending != open_documents_.end();
  const bool can_cancel =
      transfer_pending && !(*pending)->pending_large_clipboard_cancel_requested;
  (void)plainroot_ui_widget_set_visible_v1(cancel_clipboard_button_,
                                           transfer_pending ? 1 : 0);
  (void)plainroot_ui_widget_set_enabled_v1(cancel_clipboard_button_,
                                           can_cancel ? 1 : 0);
}

void EditorUi::complete_large_document_clipboard(
    OpenDocument &opened, const prototype::SessionUpdate &update) {
  const bool is_active = &opened == active_open_document_;
  const int fd = opened.pending_large_clipboard_fd;
  const std::uint64_t expected_bytes = opened.pending_large_clipboard_bytes;
  const bool was_cut = opened.pending_large_clipboard_cut;
  const bool cancellation_requested =
      opened.pending_large_clipboard_cancel_requested;
  opened.pending_large_clipboard_fd = -1;
  opened.pending_large_clipboard_bytes = 0;
  opened.pending_large_clipboard_cut = false;
  opened.pending_large_clipboard_cancel_requested = false;
  update_large_document_clipboard_cancel_control();

  bool clipboard_ready = !cancellation_requested && update.stream_succeeded &&
                         fd >= 0 &&
                         application_ != nullptr &&
                         update.stream_bytes_written == expected_bytes;
  bool toolkit_offer_attempted = false;
  bool toolkit_offer_succeeded = false;
  if (clipboard_ready) {
    std::array<char, 512> error{};
    toolkit_offer_attempted = true;
    toolkit_offer_succeeded =
        plainroot_toolkit_application_set_clipboard_file_v1(
            application_, fd, expected_bytes, error.data(), error.size()) ==
        PLAINROOT_TOOLKIT_RESULT_OK;
    clipboard_ready = toolkit_offer_succeeded;
  }
  if (std::getenv("PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE") != nullptr) {
    if (auto *session = opened.large_document.get(); session != nullptr) {
      prototype::DocumentSelection document_selection{};
      const bool selection_valid =
          session->document_selection(&document_selection);
      const std::uint64_t selection_bytes =
          !selection_valid
              ? 0
              : (document_selection.anchor > document_selection.cursor
                     ? document_selection.anchor - document_selection.cursor
                     : document_selection.cursor - document_selection.anchor);
      std::fprintf(
          stderr,
          "plainroot-editor-large-profile op=clipboard-result cut=%u "
          "accepted=%u stream_succeeded=%u stream_bytes=%llu "
          "expected_bytes=%llu toolkit_offer_attempted=%u "
          "toolkit_offer_succeeded=%u dirty=%u selection_valid=%u "
          "selection_bytes=%llu\n",
          was_cut ? 1U : 0U, clipboard_ready ? 1U : 0U,
          update.stream_succeeded ? 1U : 0U,
          static_cast<unsigned long long>(update.stream_bytes_written),
          static_cast<unsigned long long>(expected_bytes),
          toolkit_offer_attempted ? 1U : 0U,
          toolkit_offer_succeeded ? 1U : 0U, session->dirty() ? 1U : 0U,
          selection_valid ? 1U : 0U,
          static_cast<unsigned long long>(selection_bytes));
    }
  }
  if (fd >= 0)
    close(fd);

  if (!clipboard_ready) {
    if (is_active || cancellation_requested) {
      if (cancellation_requested ||
          update.source_error == prototype::SourceError::cancelled) {
        set_status(was_cut ? _("Cut cancelled.") : _("Copy cancelled."));
      } else {
        set_status(was_cut ? _("Unable to cut the selection.")
                           : _("Unable to copy the selection."));
      }
    }
    return;
  }

  if (!was_cut) {
    if (is_active) {
      set_status(_("Selection copied."));
    }
    return;
  }

  auto *session = opened.large_document.get();
  if (session != nullptr && session->replace_document_selection({}) ==
                                prototype::RequestStatus::queued) {
    opened.pending_large_clipboard_cut_edit = true;
    return;
  }
  if (is_active) {
    set_status(_("Unable to cut the selection."));
  }
}

}  // namespace plainroot::editor
