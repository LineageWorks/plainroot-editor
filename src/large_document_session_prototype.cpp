#include "large_document_session_prototype.hpp"
#include "large_document_profile.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <limits>

namespace plainroot::editor::prototype {
namespace {

std::uint64_t next_document_identity() {
  static std::atomic<std::uint64_t> next{1};
  auto identity = next.fetch_add(1, std::memory_order_relaxed);
  while (identity == 0)
    identity = next.fetch_add(1, std::memory_order_relaxed);
  return identity;
}

bool remap_offset_after_edit(std::uint64_t offset,
                             const EditCompletion &edit,
                             std::uint64_t *remapped) {
  if (remapped == nullptr ||
      edit.removed_bytes >
          std::numeric_limits<std::uint64_t>::max() - edit.change_offset)
    return false;
  const std::uint64_t removed_end = edit.change_offset + edit.removed_bytes;
  if (offset < edit.change_offset) {
    *remapped = offset;
    return true;
  }
  const std::uint64_t base =
      offset >= removed_end ? offset - edit.removed_bytes : edit.change_offset;
  if (edit.inserted_bytes >
      std::numeric_limits<std::uint64_t>::max() - base)
    return false;
  *remapped = base + edit.inserted_bytes;
  return true;
}

void try_log_memory_profile(std::string_view stage,
                            const LargeDocumentSession& session) {
  LargeDocumentMemoryProfile profile;
  if (session.try_memory_profile(&profile)) {
    log_large_document_memory_profile(stage, profile);
    return;
  }
  std::fprintf(stderr,
               "plainroot-editor-large-profile "
               "op=memory-snapshot-deferred stage=%.*s "
               "reason=document-state-busy\n",
               static_cast<int>(stage.size()), stage.data());
}

}  // namespace

LargeDocumentSession::LargeDocumentSession(std::string path, Wakeup wakeup,
                                           void *wakeup_data,
                                           std::size_t
                                               bidi_visual_index_limit_bytes,
                                           std::shared_ptr<
                                               plainroot_render_text_context>
                                               shaping_context,
                                           std::string shaping_language)
    : document_id_(next_document_identity()), source_path_(path),
      source_(std::move(path), wakeup, wakeup_data,
              bidi_visual_index_limit_bytes, std::move(shaping_context),
              std::move(shaping_language)) {}

bool LargeDocumentSession::start() {
  if (!source_.start()) return false;
  return request_view() == RequestStatus::queued;
}

void LargeDocumentSession::stop() { source_.stop(); }

void LargeDocumentSession::set_selection(Selection selection,
                                         std::uint32_t anchor_affinity,
                                         std::uint32_t cursor_affinity) {
  if (pending_stream_id_ != 0) return;
  selection.anchor = std::min(selection.anchor, viewport_text_.size());
  selection.cursor = std::min(selection.cursor, viewport_text_.size());
  if (anchor_affinity != kCaretAffinityLeading &&
      anchor_affinity != kCaretAffinityTrailing)
    anchor_affinity = kCaretAffinityLeading;
  if (cursor_affinity != kCaretAffinityLeading &&
      cursor_affinity != kCaretAffinityTrailing)
    cursor_affinity = kCaretAffinityLeading;
  if (document_selection_valid_ && selection.anchor == selection_.anchor &&
      selection.cursor == selection_.cursor &&
      anchor_affinity == selection_anchor_affinity_ &&
      cursor_affinity == selection_cursor_affinity_)
    return;
  if (document_selection_valid_ && selection.anchor == selection_.anchor &&
      map_view_offset(selection.cursor, &document_selection_.cursor)) {
    selection_ = selection;
    selection_anchor_affinity_ = anchor_affinity;
    selection_cursor_affinity_ = cursor_affinity;
    document_selection_cursor_affinity_ = cursor_affinity;
    std::uint64_t mapped_anchor = 0;
    if (map_view_offset(selection.anchor, &mapped_anchor) &&
        mapped_anchor == document_selection_.anchor)
      document_selection_anchor_affinity_ = anchor_affinity;
    document_selection_cursor_line_ = line_for_view_offset(selection.cursor);
    return;
  }
  selection_ = selection;
  selection_anchor_affinity_ = anchor_affinity;
  selection_cursor_affinity_ = cursor_affinity;
  document_selection_valid_ =
      map_view_offset(selection.anchor, &document_selection_.anchor) &&
      map_view_offset(selection.cursor, &document_selection_.cursor);
  if (document_selection_valid_) {
    document_selection_anchor_affinity_ = anchor_affinity;
    document_selection_cursor_affinity_ = cursor_affinity;
    document_selection_anchor_line_ = line_for_view_offset(selection.anchor);
    document_selection_cursor_line_ = line_for_view_offset(selection.cursor);
  } else {
    document_selection_anchor_line_ = 0;
    document_selection_cursor_line_ = 0;
  }
}

void LargeDocumentSession::clear_document_selection() {
  if (pending_stream_id_ != 0) return;
  document_selection_valid_ = false;
  document_selection_anchor_line_ = 0;
  document_selection_cursor_line_ = 0;
}

bool LargeDocumentSession::document_selection(
    DocumentSelection *selection) const {
  if (selection == nullptr || !document_selection_valid_) return false;
  *selection = document_selection_;
  return true;
}

bool LargeDocumentSession::selection_extends_past_viewport() const {
  if (!document_selection_valid_ ||
      document_selection_.anchor == document_selection_.cursor)
    return false;
  std::size_t anchor = 0;
  std::size_t cursor = 0;
  return !map_document_offset(document_selection_.anchor, &anchor) ||
         !map_document_offset(document_selection_.cursor, &cursor);
}

void LargeDocumentSession::remember_document_selection_for_view_change() {
  if (document_selection_valid_) {
    pending_document_anchor_ = document_selection_.anchor;
    pending_document_cursor_ = document_selection_.cursor;
    pending_document_anchor_affinity_ =
        document_selection_anchor_affinity_;
    pending_document_cursor_affinity_ =
        document_selection_cursor_affinity_;
    pending_document_anchor_line_ = document_selection_anchor_line_;
    pending_document_cursor_line_ = document_selection_cursor_line_;
    pending_document_selection_valid_ = true;
    return;
  }
  pending_document_selection_valid_ =
      map_view_offset(selection_.anchor, &pending_document_anchor_) &&
      map_view_offset(selection_.cursor, &pending_document_cursor_);
  if (pending_document_selection_valid_) {
    pending_document_anchor_affinity_ = selection_anchor_affinity_;
    pending_document_cursor_affinity_ = selection_cursor_affinity_;
    pending_document_anchor_line_ = line_for_view_offset(selection_.anchor);
    pending_document_cursor_line_ = line_for_view_offset(selection_.cursor);
  }
}

bool LargeDocumentSession::wait_for_update(
    std::chrono::milliseconds timeout) {
  return source_.wait_for_completion(timeout);
}

RequestStatus LargeDocumentSession::request_view() {
  if (pending_view_id_ != 0 || pending_operation_id_ != 0)
    return RequestStatus::queued;
  const SourceProgress current = source_.progress();
  const bool append = line_window_line_ == 0 &&
                      viewport_first_line_ == desired_first_line_ &&
                      !lines_.empty() &&
                      lines_.size() < kViewportLines &&
                      (!current.line_count_exact ||
                       lines_.back().line_number < current.known_line_starts);
  const std::uint64_t first_line =
      append ? lines_.back().line_number + 1 : desired_first_line_;
  const std::uint32_t line_count =
      append ? kViewportLines - static_cast<std::uint32_t>(lines_.size())
             : kViewportLines;
  std::uint64_t request_id = 0;
  const bool request_window = !append && line_window_line_ >= first_line &&
                              line_window_line_ < first_line + line_count;
  const auto result = request_window
                          ? source_.request_line_window(
                                first_line, line_count, line_window_line_,
                                line_window_offset_, revision_, &request_id)
                          : source_.request_lines(first_line, line_count,
                                                  revision_, &request_id);
  if (result == RequestStatus::queued) {
    pending_view_id_ = request_id;
    source_bidi_refinement_request_id_ = 0;
    pending_view_anchor_line_ = desired_first_line_;
    pending_view_append_ = append;
  }
  return result;
}

RequestStatus LargeDocumentSession::refresh_view() {
  return request_view();
}

RequestStatus LargeDocumentSession::navigate_lines(std::int64_t delta) {
  if (pending_operation_id_ != 0 || pending_stream_id_ != 0 ||
      deferred_edit_view_pending_)
    return RequestStatus::queue_full;
  const SourceProgress current = source_.progress();
  std::uint64_t next = desired_first_line_;
  if (delta < 0) {
    const auto amount = static_cast<std::uint64_t>(-(delta + 1)) + 1;
    next = amount >= next - 1 ? 1 : next - amount;
  } else if (delta > 0) {
    const auto amount = static_cast<std::uint64_t>(delta);
    if (amount > std::numeric_limits<std::uint64_t>::max() - next)
      return RequestStatus::invalid_argument;
    next += amount;
  }
  if (current.line_count_exact) {
    const std::uint64_t maximum_first =
        current.known_line_starts > kViewportLines
            ? current.known_line_starts - kViewportLines + 1
            : 1;
    next = std::min(next, maximum_first);
  }
  if (next == desired_first_line_ && pending_view_id_ == 0)
    return RequestStatus::queued;
  remember_document_selection_for_view_change();
  desired_first_line_ = next;
  line_window_line_ = 0;
  line_window_offset_ = 0;
  const auto result = request_view();
  if (result != RequestStatus::queued && pending_view_id_ == 0)
    pending_document_selection_valid_ = false;
  return result;
}

RequestStatus LargeDocumentSession::navigate_to_line(
    std::uint64_t one_based_line) {
  if (pending_operation_id_ != 0 || pending_stream_id_ != 0 ||
      deferred_edit_view_pending_)
    return RequestStatus::queue_full;
  if (one_based_line == 0) return RequestStatus::invalid_argument;
  const SourceProgress current = source_.progress();
  if (current.line_count_exact && one_based_line > current.known_line_starts)
    return RequestStatus::invalid_argument;
  desired_first_line_ = one_based_line;
  if (current.line_count_exact) {
    const std::uint64_t maximum_first =
        current.known_line_starts > kViewportLines
            ? current.known_line_starts - kViewportLines + 1
            : 1;
    desired_first_line_ = std::min(desired_first_line_, maximum_first);
  }
  selection_ = {};
  document_selection_valid_ = false;
  pending_document_selection_valid_ = false;
  pending_selection_target_valid_ = false;
  pending_window_selection_step_ = 0;
  document_selection_anchor_line_ = 0;
  document_selection_cursor_line_ = 0;
  line_window_line_ = 0;
  line_window_offset_ = 0;
  return request_view();
}

bool LargeDocumentSession::compute_edit(std::string_view before,
                                        std::string_view after,
                                        std::size_t *prefix,
                                        std::size_t *removed_end,
                                        std::size_t *inserted_end) {
  if (prefix == nullptr || removed_end == nullptr || inserted_end == nullptr)
    return false;
  std::size_t common = 0;
  const std::size_t limit = std::min(before.size(), after.size());
  while (common < limit && before[common] == after[common]) ++common;
  while (common > 0 &&
         ((common < before.size() &&
           (static_cast<unsigned char>(before[common]) & 0xc0U) == 0x80U) ||
          (common < after.size() &&
           (static_cast<unsigned char>(after[common]) & 0xc0U) == 0x80U)))
    --common;

  std::size_t suffix = 0;
  while (suffix < before.size() - common &&
         suffix < after.size() - common &&
         before[before.size() - suffix - 1] ==
             after[after.size() - suffix - 1])
    ++suffix;
  while (suffix > 0) {
    const std::size_t before_start = before.size() - suffix;
    const std::size_t after_start = after.size() - suffix;
    const bool splits_codepoint =
        (before_start < before.size() &&
         (static_cast<unsigned char>(before[before_start]) & 0xc0U) == 0x80U) ||
        (after_start < after.size() &&
         (static_cast<unsigned char>(after[after_start]) & 0xc0U) == 0x80U);
    if (!splits_codepoint) break;
    --suffix;
  }
  *prefix = common;
  *removed_end = before.size() - suffix;
  *inserted_end = after.size() - suffix;
  return common <= *removed_end && common <= *inserted_end;
}

RequestStatus LargeDocumentSession::replace_view(
    std::string_view next_text, Selection next_selection) {
  if (pending_stream_id_ != 0) return RequestStatus::queue_full;
  const bool edit_in_flight = pending_operation_id_ != 0 &&
                              pending_edit_view_match_;
  const bool pending_view_is_append =
      pending_view_id_ != 0 && pending_view_append_ &&
      pending_view_anchor_line_ == desired_first_line_ &&
      viewport_first_line_ == desired_first_line_;
  if ((pending_view_id_ != 0 && !pending_view_is_append) ||
      (pending_operation_id_ != 0 && !edit_in_flight) ||
      pending_save_id_ != 0 ||
      pending_find_id_ != 0 || pending_find_view_ ||
      lines_.empty() || next_text.size() > kMaximumViewportTextBytes)
    return RequestStatus::invalid_argument;
  std::size_t prefix = 0;
  std::size_t removed_end = 0;
  std::size_t inserted_end = 0;
  if (!compute_edit(viewport_text_, next_text, &prefix, &removed_end,
                    &inserted_end))
    return RequestStatus::invalid_argument;
  const bool text_changed = prefix != removed_end || prefix != inserted_end;
  if (text_changed && edit_touches_oversized_placeholder(prefix, removed_end))
    return RequestStatus::invalid_argument;
  if (text_changed && selection_extends_past_viewport())
    return RequestStatus::invalid_argument;

  if (edit_in_flight) {
    std::string deferred;
    try {
      deferred.assign(next_text);
    } catch (...) {
      return RequestStatus::out_of_memory;
    }
    deferred_edit_view_text_.swap(deferred);
    deferred_edit_selection_ = next_selection;
    deferred_edit_first_line_ = desired_first_line_;
    deferred_edit_view_pending_ = true;
    return RequestStatus::queued;
  }

  if (!text_changed) {
    set_selection(next_selection);
    return RequestStatus::queued;
  }

  std::uint64_t document_begin = 0;
  std::uint64_t document_end = 0;
  if (!map_view_offset(prefix, &document_begin) ||
      !map_view_offset(removed_end, &document_end) ||
      document_end < document_begin)
    return RequestStatus::invalid_argument;

  std::string submitted_view;
  try {
    submitted_view.assign(next_text);
  } catch (...) {
    return RequestStatus::out_of_memory;
  }

  std::uint64_t request_id = 0;
  const auto result = source_.request_replace(
      document_begin, document_end - document_begin,
      next_text.substr(prefix, inserted_end - prefix), revision_, &request_id,
      desired_first_line_, kViewportLines, line_window_line_,
      line_window_offset_);
  if (result == RequestStatus::queued) {
    pending_operation_id_ = request_id;
    pending_selection_ = next_selection;
    pending_edit_view_text_.swap(submitted_view);
    pending_edit_view_match_ = true;
    document_selection_valid_ = false;
    document_selection_anchor_line_ = 0;
    document_selection_cursor_line_ = 0;
  }
  return result;
}

RequestStatus LargeDocumentSession::undo() {
  if (pending_operation_id_ != 0 || pending_save_id_ != 0 ||
      pending_stream_id_ != 0 || pending_find_id_ != 0 || pending_find_view_)
    return RequestStatus::queue_full;
  remember_document_selection_for_view_change();
  const SourceProgress current = source_.progress();
  pending_history_line_count_ = current.known_line_starts;
  pending_history_line_count_exact_ = current.line_count_exact;
  std::uint64_t request_id = 0;
  const auto result = source_.request_undo(revision_, &request_id);
  if (result == RequestStatus::queued) {
    pending_operation_id_ = request_id;
  } else {
    pending_document_selection_valid_ = false;
  }
  return result;
}

RequestStatus LargeDocumentSession::redo() {
  if (pending_operation_id_ != 0 || pending_save_id_ != 0 ||
      pending_stream_id_ != 0 || pending_find_id_ != 0 || pending_find_view_)
    return RequestStatus::queue_full;
  remember_document_selection_for_view_change();
  const SourceProgress current = source_.progress();
  pending_history_line_count_ = current.known_line_starts;
  pending_history_line_count_exact_ = current.line_count_exact;
  std::uint64_t request_id = 0;
  const auto result = source_.request_redo(revision_, &request_id);
  if (result == RequestStatus::queued) {
    pending_operation_id_ = request_id;
  } else {
    pending_document_selection_valid_ = false;
  }
  return result;
}

RequestStatus LargeDocumentSession::revert() {
  if (pending_operation_id_ != 0 || pending_save_id_ != 0 ||
      pending_stream_id_ != 0 || pending_find_id_ != 0 || pending_find_view_)
    return RequestStatus::queue_full;
  std::uint64_t request_id = 0;
  const auto result = source_.request_revert(revision_, &request_id);
  if (result == RequestStatus::queued)
    pending_operation_id_ = request_id;
  return result;
}

RequestStatus LargeDocumentSession::save_as(std::string_view path,
                                            bool allow_overwrite) {
  if (pending_operation_id_ != 0 || pending_save_id_ != 0 ||
      pending_stream_id_ != 0 || pending_find_id_ != 0 || pending_find_view_)
    return RequestStatus::queue_full;
  std::uint64_t request_id = 0;
  const auto result = source_.request_save_as(path, revision_, allow_overwrite,
                                               &request_id);
  if (result == RequestStatus::queued) pending_save_id_ = request_id;
  return result;
}

bool LargeDocumentSession::take_update(SessionUpdate *update) {
  if (update == nullptr) return false;
  *update = {};
  ViewCompletion completion;
  bool received = false;
  while (source_.take_completion(&completion)) {
    received = true;
    if (large_document_profile_enabled() &&
        completion.profile_queued_at.time_since_epoch().count() != 0 &&
        completion.profile_worker_started_at.time_since_epoch().count() != 0 &&
        completion.profile_worker_completed_at.time_since_epoch().count() != 0) {
      const auto session_received_at = LargeDocumentProfileClock::now();
      const auto milliseconds = [](auto later, auto earlier) {
        return std::chrono::duration<double, std::milli>(later - earlier)
            .count();
      };
      const char *operation = "view-pipeline";
      switch (completion.kind) {
      case CompletionKind::view:
        operation = "view-pipeline";
        break;
      case CompletionKind::source_bidi_refinement:
        operation = "source-bidi-refinement";
        break;
      case CompletionKind::source_bidi_visual_index:
        operation = "source-bidi-visual-index";
        break;
      case CompletionKind::find_next:
        operation = "find-pipeline";
        break;
      case CompletionKind::edit:
        operation = "edit-pipeline";
        break;
      case CompletionKind::undo:
        operation = "undo-pipeline";
        break;
      case CompletionKind::redo:
        operation = "redo-pipeline";
        break;
      case CompletionKind::revert:
        operation = "revert-pipeline";
        break;
      case CompletionKind::save_as:
        operation = "save-pipeline";
        break;
      case CompletionKind::stream_range:
        operation = "stream-pipeline";
        break;
      }
      const auto lock_acquired =
          completion.profile_document_lock_acquired_at;
      const auto request_started =
          completion.profile_request_started_at.time_since_epoch().count() != 0
              ? completion.profile_request_started_at
              : completion.profile_queued_at;
      const bool has_lock_timing =
          lock_acquired.time_since_epoch().count() != 0;
      const double lock_wait_ms =
          has_lock_timing
              ? milliseconds(lock_acquired,
                             completion.profile_worker_started_at)
              : 0.0;
      const double work_ms =
          has_lock_timing
              ? milliseconds(completion.profile_worker_completed_at,
                             lock_acquired)
              : milliseconds(completion.profile_worker_completed_at,
                             completion.profile_worker_started_at);
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=%s request=%llu "
                   "queue_ms=%.3f document_lock_wait_ms=%.3f "
                   "work_ms=%.3f worker_ms=%.3f "
                   "completion_dispatch_ms=%.3f total_ms=%.3f "
                   "request_age_ms=%.3f\n",
                   operation,
                   static_cast<unsigned long long>(completion.request_id),
                   milliseconds(completion.profile_worker_started_at,
                                completion.profile_queued_at),
                   lock_wait_ms, work_ms,
                   milliseconds(completion.profile_worker_completed_at,
                                completion.profile_worker_started_at),
                   milliseconds(session_received_at,
                                completion.profile_worker_completed_at),
                   milliseconds(session_received_at,
                                completion.profile_queued_at),
                   milliseconds(completion.profile_worker_completed_at,
                                request_started));
    }
    std::uint64_t refinement_line = 0;
    std::uint64_t refinement_window_offset = 0;
    if (completion.kind == CompletionKind::view &&
        completion.source_bidi_refinement_pending) {
      for (const ViewLine &line : completion.lines) {
        if (line.windowed && line.byte_length != 0 &&
            !line.source_bidi_window_resolved) {
          refinement_line = line.line_number;
          refinement_window_offset = line.window_offset;
          break;
        }
      }
    }
    if (completion.kind != CompletionKind::source_bidi_refinement &&
        completion.kind != CompletionKind::source_bidi_visual_index)
      update->source_error = completion.error;
    if (completion.kind == CompletionKind::view &&
        completion.request_id == pending_view_id_) {
      const bool append = pending_view_append_;
      const std::uint64_t requested_anchor = pending_view_anchor_line_;
      const bool superseded_by_edit =
          pending_operation_id_ != 0 && pending_edit_view_match_;
      pending_view_id_ = 0;
      if (superseded_by_edit) {
        source_bidi_refinement_request_id_ = 0;
        // The user edited the displayed viewport while this append read was
        // waiting for the index. Its result predates that edit; keep the
        // optimistic text until the edit completion supplies a fresh view.
      } else if (requested_anchor != desired_first_line_) {
        (void)request_view();
      } else if (completion.error == SourceError::stale_revision) {
        revision_ = completion.document_revision;
        (void)request_view();
      } else if (completion.document_revision != revision_) {
        (void)request_view();
      } else if (update_viewport(completion, append)) {
        viewport_first_line_ = requested_anchor;
        update->viewport_changed = true;
        source_bidi_refinement_request_id_ =
            completion.source_bidi_refinement_pending &&
                    refinement_line != 0
                ? completion.request_id
                : 0;
        source_bidi_refinement_line_ = refinement_line;
        source_bidi_refinement_window_offset_ =
            refinement_window_offset;
        source_bidi_refinement_first_line_ = requested_anchor;
        if (deferred_edit_view_pending_ &&
            requested_anchor == deferred_edit_first_line_ &&
            completion.document_revision == revision_)
          update->preserve_optimistic_edit = true;
        if (pending_edit_view_match_) {
          update->viewport_matches_submitted_edit =
              viewport_text_ == pending_edit_view_text_;
          pending_edit_view_text_.clear();
          pending_edit_view_match_ = false;
        }
        if (pending_find_view_) {
          const bool match_line_visible = std::any_of(
              lines_.begin(), lines_.end(), [this](const ViewLine &line) {
                return line.line_number == pending_find_line_;
              });
          if (match_line_visible) {
            std::size_t anchor = 0;
            std::size_t cursor = 0;
            if (map_document_offset(pending_document_anchor_, &anchor) &&
                map_document_offset(pending_document_cursor_, &cursor)) {
              selection_ = {anchor, cursor};
              selection_anchor_affinity_ =
                  pending_document_anchor_affinity_;
              selection_cursor_affinity_ =
                  pending_document_cursor_affinity_;
              document_selection_ = {pending_document_anchor_,
                                     pending_document_cursor_};
              document_selection_valid_ = true;
              document_selection_anchor_affinity_ =
                  pending_document_anchor_affinity_;
              document_selection_cursor_affinity_ =
                  pending_document_cursor_affinity_;
              document_selection_anchor_line_ =
                  line_for_view_offset(anchor);
              document_selection_cursor_line_ =
                  line_for_view_offset(cursor);
              pending_document_selection_valid_ = false;
              update->find_finished = true;
              update->find_found = true;
            } else {
              update->find_finished = true;
              update->find_match_not_displayable = true;
              update->source_error = SourceError::result_too_large;
              pending_document_selection_valid_ = false;
            }
            pending_find_view_ = false;
          } else if (completion.range_complete || completion.index_complete) {
            update->find_finished = true;
            update->find_match_not_displayable = true;
            update->source_error = SourceError::out_of_range;
            pending_find_view_ = false;
            pending_document_selection_valid_ = false;
          }
        }
        const bool requested_window_missing =
            line_window_line_ != 0 &&
            std::none_of(lines_.begin(), lines_.end(), [this](const ViewLine &line) {
              return line.line_number == line_window_line_ && line.windowed;
            });
        const bool waiting_on_oversized_line =
            !completion.index_complete && !lines_.empty() &&
            (lines_.back().oversized || lines_.back().windowed);
        // A read for the following row cannot finish until this long line is
        // indexed. Leave the viewport idle so input can request its first
        // bounded window instead of waiting behind that read.
        if (requested_window_missing ||
            (lines_.size() < kViewportLines && !completion.range_complete &&
             !completion.index_complete && !waiting_on_oversized_line))
          (void)request_view();
      } else if (completion.error == SourceError::out_of_range &&
                 completion.index_complete &&
                 completion.known_line_starts != 0) {
        pending_line_window_seek_ = false;
        pending_edit_view_text_.clear();
        pending_edit_view_match_ = false;
        if (deferred_edit_view_pending_) {
          deferred_edit_view_text_.clear();
          deferred_edit_view_pending_ = false;
          update->deferred_edit_failed = true;
        }
        desired_first_line_ =
            completion.known_line_starts > kViewportLines
                ? completion.known_line_starts - kViewportLines + 1
                : 1;
        (void)request_view();
      } else if (pending_edit_view_match_ && completion.error !=
                                                SourceError::stale_revision) {
        pending_line_window_seek_ = false;
        pending_edit_view_text_.clear();
        pending_edit_view_match_ = false;
        if (deferred_edit_view_pending_) {
          deferred_edit_view_text_.clear();
          deferred_edit_view_pending_ = false;
          update->deferred_edit_failed = true;
        }
        update->viewport_failed = true;
      } else if (completion.error != SourceError::stale_revision) {
        pending_line_window_seek_ = false;
        if (pending_find_view_) {
          update->find_finished = true;
          pending_find_view_ = false;
          pending_document_selection_valid_ = false;
        }
        update->viewport_failed = true;
      }
      if (desired_first_line_ != requested_anchor &&
          pending_view_id_ == 0 && pending_operation_id_ == 0)
        (void)request_view();
    } else if (completion.kind == CompletionKind::source_bidi_refinement &&
               completion.request_id ==
                   source_bidi_refinement_request_id_) {
      source_bidi_refinement_request_id_ = 0;
      if (completion.error == SourceError::none &&
          completion.document_revision == revision_ &&
          completion.first_line == source_bidi_refinement_first_line_ &&
          completion.first_line == desired_first_line_ &&
          completion.first_line == viewport_first_line_ &&
          pending_view_id_ == 0 && pending_operation_id_ == 0) {
        const auto refined = std::find_if(
            completion.lines.begin(), completion.lines.end(),
            [this](const ViewLine &line) {
              return line.line_number == source_bidi_refinement_line_ &&
                     line.windowed &&
                     line.window_offset ==
                         source_bidi_refinement_window_offset_ &&
                     line.source_bidi_window_resolved &&
                     !line.source_bidi_visual_runs.empty();
            });
        if (refined != completion.lines.end()) {
          const auto visible = std::find_if(
              lines_.begin(), lines_.end(), [this](const ViewLine &line) {
                return line.line_number == source_bidi_refinement_line_ &&
                       line.windowed &&
                       line.window_offset ==
                           source_bidi_refinement_window_offset_;
              });
          if (visible != lines_.end() &&
              visible->document_byte_offset == refined->document_byte_offset &&
              visible->byte_length == refined->byte_length) {
            visible->source_bidi_window_resolved = true;
            visible->source_bidi_analysis_cancelled = false;
            visible->source_bidi_paragraph_level =
                refined->source_bidi_paragraph_level;
            visible->source_bidi_has_preceding_level =
                refined->source_bidi_has_preceding_level;
            visible->source_bidi_preceding_resolved_level =
                refined->source_bidi_preceding_resolved_level;
            visible->source_bidi_has_following_level =
                refined->source_bidi_has_following_level;
            visible->source_bidi_following_resolved_level =
                refined->source_bidi_following_resolved_level;
            visible->source_bidi_visual_runs =
                std::move(refined->source_bidi_visual_runs);
            visible->source_bidi_global_navigation_resolved =
                refined->source_bidi_global_navigation_resolved;
            visible->source_bidi_global_navigation_status =
                refined->source_bidi_global_navigation_status;
            visible->source_bidi_navigation_runs =
                std::move(refined->source_bidi_navigation_runs);
            update->viewport_changed = true;
            if (large_document_profile_enabled())
              try_log_memory_profile("source-bidi-complete", *this);
          }
        }
      }
    } else if (completion.kind ==
                   CompletionKind::source_bidi_visual_index &&
               completion.error == SourceError::none &&
               completion.document_revision == revision_ &&
               completion.first_line == desired_first_line_ &&
               completion.first_line == viewport_first_line_ &&
               pending_view_id_ == 0 && pending_operation_id_ == 0) {
      const auto refined = std::find_if(
          completion.lines.begin(), completion.lines.end(),
          [](const ViewLine &line) {
            return line.windowed &&
                   ((line.source_bidi_global_navigation_resolved &&
                     !line.source_bidi_navigation_runs.empty()) ||
                    line.source_bidi_global_navigation_terminal());
          });
      if (refined != completion.lines.end()) {
        const auto visible = std::find_if(
            lines_.begin(), lines_.end(), [&refined](const ViewLine &line) {
              return line.line_number == refined->line_number &&
                     line.windowed &&
                     line.window_offset == refined->window_offset;
            });
        if (visible != lines_.end() &&
            visible->document_byte_offset == refined->document_byte_offset &&
            visible->byte_length == refined->byte_length) {
          visible->source_bidi_global_navigation_resolved =
              refined->source_bidi_global_navigation_resolved;
          visible->source_bidi_global_navigation_status =
              refined->source_bidi_global_navigation_status;
          visible->source_bidi_navigation_runs.clear();
          if (visible->source_bidi_global_navigation_resolved)
            visible->source_bidi_navigation_runs =
                std::move(refined->source_bidi_navigation_runs);
          update->viewport_changed = true;
          if (large_document_profile_enabled())
            try_log_memory_profile("source-bidi-visual-index-complete", *this);
        }
      }
    } else if (completion.kind == CompletionKind::find_next &&
               completion.request_id == pending_find_id_) {
      pending_find_id_ = 0;
      if (completion.error != SourceError::none) {
        update->find_finished = true;
      } else if (!completion.match_found) {
        update->find_finished = true;
      } else {
        pending_document_anchor_ = completion.match_start;
        pending_document_cursor_ = completion.match_end;
        pending_document_anchor_affinity_ = kCaretAffinityLeading;
        pending_document_cursor_affinity_ = kCaretAffinityTrailing;
        pending_document_anchor_line_ = completion.match_line;
        pending_document_cursor_line_ = completion.match_line;
        pending_find_line_ = completion.match_line;
        selection_ = {};
        document_selection_valid_ = false;
        pending_document_selection_valid_ = true;
        pending_find_view_ = true;
        desired_first_line_ = completion.match_line > 5
                                  ? completion.match_line - 5
                                  : 1;
        const SourceProgress current = source_.progress();
        if (current.line_count_exact) {
          const std::uint64_t maximum_first =
              current.known_line_starts > kViewportLines
                  ? current.known_line_starts - kViewportLines + 1
                  : 1;
          desired_first_line_ =
              std::min(desired_first_line_, maximum_first);
        }
        if (request_view() != RequestStatus::queued) {
          update->find_finished = true;
          pending_find_view_ = false;
          pending_document_selection_valid_ = false;
        }
      }
    } else if (completion.kind == CompletionKind::save_as &&
               completion.request_id == pending_save_id_) {
      pending_save_id_ = 0;
      update->save_finished = true;
      update->save_result = completion.save_result;
      update->operation_succeeded = completion.save_committed;
      update->save_conflict = completion.save_conflict;
      update->source_changed = completion.source_changed;
      if (completion.save_committed) dirty_ = false;
    } else if (completion.kind == CompletionKind::stream_range &&
               completion.request_id == pending_stream_id_) {
      pending_stream_id_ = 0;
      update->stream_finished = true;
      update->stream_bytes_written = completion.stream_bytes_written;
      update->stream_succeeded =
          completion.error == SourceError::none &&
          completion.stream_bytes_written == pending_stream_length_;
      pending_stream_length_ = 0;
    } else if (completion.request_id == pending_operation_id_) {
      const bool replace_all = pending_replace_all_;
      pending_operation_id_ = 0;
      if (replace_all) {
        pending_replace_all_ = false;
        pending_find_id_ = 0;
        update->replace_all_finished = true;
        update->replace_all_match_count = completion.edit.match_count;
      }
      update->operation = completion.kind;
      update->operation_finished = true;
      update->edit_result = completion.edit.result;
      update->source_error = completion.error;
      update->operation_succeeded =
          completion.edit.result == EditResult::applied &&
          completion.error == SourceError::none;
      if (update->operation_succeeded) {
        if ((completion.kind == CompletionKind::undo ||
             completion.kind == CompletionKind::redo) &&
            pending_document_selection_valid_) {
          std::uint64_t anchor = 0;
          std::uint64_t cursor = 0;
          if (remap_offset_after_edit(pending_document_anchor_, completion.edit,
                                      &anchor) &&
              remap_offset_after_edit(pending_document_cursor_, completion.edit,
                                      &cursor)) {
            pending_document_anchor_ = anchor;
            pending_document_cursor_ = cursor;
          } else {
            pending_document_selection_valid_ = false;
          }
        }
        if ((completion.kind == CompletionKind::undo ||
             completion.kind == CompletionKind::redo) &&
            pending_history_line_count_exact_ &&
            completion.edit.line_count_exact &&
            completion.edit.line_count != pending_history_line_count_) {
          // A newline history operation can invalidate the old long-line
          // window number. Reload as placeholders so the next window request
          // uses a valid line and byte offset.
          line_window_line_ = 0;
          line_window_offset_ = 0;
          pending_document_selection_valid_ = false;
        }
        revision_ = completion.edit.document_revision;
        if (completion.kind == CompletionKind::revert) {
          dirty_ = false;
          selection_ = {};
          document_selection_valid_ = false;
          document_selection_anchor_line_ = 0;
          document_selection_cursor_line_ = 0;
          desired_first_line_ = 1;
          viewport_first_line_ = 0;
          lines_.clear();
          viewport_text_.clear();
          pending_edit_view_text_.clear();
          pending_edit_view_match_ = false;
          deferred_edit_view_text_.clear();
          deferred_edit_view_pending_ = false;
          pending_document_selection_valid_ = false;
          pending_document_range_edit_ = false;
        } else if (!completion.edit.no_op) {
          dirty_ = true;
        }
        if (completion.edit.reset_selection) {
          selection_ = {};
          document_selection_valid_ = false;
          document_selection_anchor_line_ = 0;
          document_selection_cursor_line_ = 0;
          pending_document_selection_valid_ = false;
          pending_document_range_edit_ = false;
          desired_first_line_ = 1;
          viewport_first_line_ = 0;
          line_window_line_ = 0;
          line_window_offset_ = 0;
          pending_edit_view_text_.clear();
          pending_edit_view_match_ = false;
        }
        bool attached_viewport_applied = false;
        const bool document_range_edit =
            completion.kind == CompletionKind::edit &&
            pending_document_range_edit_;
        if (completion.kind == CompletionKind::edit &&
            completion.viewport_included &&
            completion.first_line == desired_first_line_ &&
            update_viewport(completion, false)) {
          viewport_first_line_ = completion.first_line;
          update->viewport_changed = true;
          update->viewport_matches_submitted_edit =
              pending_edit_view_match_ &&
              viewport_text_ == pending_edit_view_text_;
          pending_edit_view_text_.clear();
          pending_edit_view_match_ = false;
          attached_viewport_applied = true;
        }
        if (completion.kind == CompletionKind::edit && !document_range_edit &&
            !completion.edit.reset_selection && !completion.edit.no_op) {
          selection_ = pending_selection_;
          selection_anchor_affinity_ = kCaretAffinityLeading;
          selection_cursor_affinity_ = kCaretAffinityLeading;
          selection_.anchor =
              std::min(selection_.anchor, viewport_text_.size());
          selection_.cursor =
              std::min(selection_.cursor, viewport_text_.size());
          document_selection_valid_ = false;
          document_selection_anchor_line_ = 0;
          document_selection_cursor_line_ = 0;
        }
        if (completion.kind == CompletionKind::edit && !document_range_edit &&
            !completion.edit.reset_selection && !completion.edit.no_op)
          pending_document_selection_valid_ = false;
        if (document_range_edit) pending_document_range_edit_ = false;
        if (!attached_viewport_applied && !completion.edit.no_op) {
          viewport_first_line_ = 0;
          (void)request_view();
        }
      } else {
        pending_edit_view_text_.clear();
        pending_edit_view_match_ = false;
        if (completion.kind == CompletionKind::edit &&
            pending_document_range_edit_) {
          pending_document_selection_valid_ = false;
          pending_document_range_edit_ = false;
        }
        if (completion.kind == CompletionKind::edit &&
            deferred_edit_view_pending_) {
          deferred_edit_view_text_.clear();
          deferred_edit_view_pending_ = false;
          update->deferred_edit_failed = true;
        }
        if (completion.kind == CompletionKind::edit && pending_view_id_ == 0)
          (void)request_view();
      }
    }
    completion = {};
  }
  const SourceProgress current = source_.progress();
  // Index completion wakes the session without producing a view completion.
  // Refill a partial viewport on that wakeup once the row map is exact.
  if (current.index_complete && !current.failed &&
      pending_view_id_ == 0 && pending_operation_id_ == 0 &&
      pending_save_id_ == 0 && pending_stream_id_ == 0 &&
      pending_find_id_ == 0 && !pending_find_view_ && !lines_.empty() &&
      lines_.size() < kViewportLines &&
      viewport_first_line_ == desired_first_line_ &&
      lines_.back().line_number < current.known_line_starts)
    (void)request_view();
  if (deferred_edit_view_pending_ && update->viewport_failed) {
    deferred_edit_view_text_.clear();
    deferred_edit_view_pending_ = false;
    update->deferred_edit_failed = true;
  }
  if (deferred_edit_view_pending_ && current.failed) {
    deferred_edit_view_text_.clear();
    deferred_edit_view_pending_ = false;
    update->deferred_edit_failed = true;
  }
  if (deferred_edit_view_pending_ && !current.failed &&
      pending_operation_id_ == 0 &&
      pending_view_id_ == 0 && pending_save_id_ == 0 &&
      pending_find_id_ == 0 && !pending_find_view_ && !lines_.empty() &&
      viewport_first_line_ == deferred_edit_first_line_ &&
      desired_first_line_ == deferred_edit_first_line_) {
    std::string deferred;
    deferred.swap(deferred_edit_view_text_);
    const Selection selection = deferred_edit_selection_;
    deferred_edit_view_pending_ = false;
    deferred_edit_first_line_ = 0;
    const auto replay = replace_view(deferred, selection);
    if (replay != RequestStatus::queued) {
      update->deferred_edit_failed = true;
    } else if (pending_operation_id_ != 0) {
      update->preserve_optimistic_edit = true;
    }
  }
  update->preserve_optimistic_edit =
      update->preserve_optimistic_edit || deferred_edit_view_pending_;
  update->source_failed = current.failed;
  if (current.failed) update->source_error = current.error;
  if (!received && !current.failed) return false;
  return received || current.failed;
}

}  // namespace plainroot::editor::prototype
