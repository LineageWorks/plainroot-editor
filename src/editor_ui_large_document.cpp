#include "editor_ui.hpp"
#include "large_document_profile.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/ui/widgets.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <utility>
#include <vector>

namespace plainroot::editor {
namespace {

#define _(message) plainroot_i18n_gettext_v1("plainroot-editor", message)

}  // namespace

prototype::LargeDocumentSession *EditorUi::active_large_document() const {
  return active_open_document_ == nullptr
             ? nullptr
             : active_open_document_->large_document.get();
}

plainroot_ui_result_v1 EditorUi::large_document_text_input(
    void *user_data, plainroot_ui_widget *widget, const char *utf8,
    uint32_t utf8_length, uint8_t *handled) {
  auto *self = static_cast<EditorUi *>(user_data);
  if (handled != nullptr) *handled = 0;
  if (self == nullptr || widget != self->text_area_ || handled == nullptr)
    return PLAINROOT_UI_RESULT_OK;
  auto *session = self->active_large_document();
  if (session == nullptr) return PLAINROOT_UI_RESULT_OK;
  if (self->active_open_document_ != nullptr &&
      self->active_open_document_->pending_large_clipboard_fd >= 0) {
    *handled = 1;
    return PLAINROOT_UI_RESULT_OK;
  }
  std::size_t anchor = 0;
  std::size_t cursor = 0;
  std::uint32_t anchor_affinity = prototype::kCaretAffinityLeading;
  std::uint32_t cursor_affinity = prototype::kCaretAffinityLeading;
  if (plainroot_ui_text_area_get_selection_v2(
          widget, &anchor, &cursor, &anchor_affinity, &cursor_affinity) ==
      PLAINROOT_UI_RESULT_OK)
    session->set_selection({anchor, cursor}, anchor_affinity, cursor_affinity);
  if (session->selection_extends_past_viewport() ||
      session->document_selection_is_all()) {
    *handled = 1;
    if (utf8 == nullptr) {
      self->set_status(_("This long-line selection cannot be edited yet."));
      return PLAINROOT_UI_RESULT_OK;
    }
    if (session->replace_document_selection(
            std::string_view(utf8, utf8_length)) ==
        prototype::RequestStatus::queued) {
      (void)plainroot_ui_widget_set_enabled_v1(widget, 0);
      self->set_status(
          _("Please wait for the current file operation to finish."));
    } else {
      self->set_status(_("This long-line selection cannot be edited yet."));
    }
  }
  return PLAINROOT_UI_RESULT_OK;
}

plainroot_ui_result_v1 EditorUi::large_document_scroll(
    void *user_data, plainroot_ui_widget *widget, float delta_x,
    float delta_y, uint8_t *handled) {
  (void)delta_x;
  auto *self = static_cast<EditorUi *>(user_data);
  if (handled != nullptr) *handled = 0;
  if (self == nullptr || widget != self->text_area_ || handled == nullptr ||
      delta_y == 0.0F)
    return PLAINROOT_UI_RESULT_OK;
  auto *session = self->active_large_document();
  if (session == nullptr) return PLAINROOT_UI_RESULT_OK;
  std::size_t anchor = 0;
  std::size_t cursor = 0;
  std::uint32_t anchor_affinity = prototype::kCaretAffinityLeading;
  std::uint32_t cursor_affinity = prototype::kCaretAffinityLeading;
  if (plainroot_ui_text_area_get_selection_v2(
          widget, &anchor, &cursor, &anchor_affinity, &cursor_affinity) ==
      PLAINROOT_UI_RESULT_OK)
    session->set_selection({anchor, cursor}, anchor_affinity, cursor_affinity);
  const std::uint64_t previous_first_line = session->first_line();
  const auto result = session->navigate_lines(delta_y > 0.0F ? 3 : -3);
  if (result == prototype::RequestStatus::queued) {
    *handled = 1;
    if (session->first_line() != previous_first_line)
      self->sync_large_document_text_area(false);
    if (session->first_line() != previous_first_line &&
        prototype::large_document_profile_enabled()) {
      self->active_open_document_->profile_navigation_started_at =
          prototype::LargeDocumentProfileClock::now();
      self->active_open_document_->profile_navigation_target_line =
          session->first_line();
    }
  }
  return PLAINROOT_UI_RESULT_OK;
}

void EditorUi::sync_large_document_text_area(bool sync_text) {
  auto *session = active_large_document();
  if (session == nullptr || text_area_ == nullptr) return;
  const bool profile_sync =
      sync_text && prototype::large_document_profile_enabled();
  const auto profile_started = profile_sync
                                   ? prototype::LargeDocumentProfileClock::now()
                                   : prototype::LargeDocumentProfileClock::time_point{};
  std::size_t profile_text_bytes = 0;
  std::size_t profile_summary_count = 0;
  double profile_prepare_ms = 0.0;
  double profile_set_text_ms = 0.0;
  const bool previous_syncing_text = syncing_text_;
  if (sync_text) syncing_text_ = true;
  if (sync_text) {
    const auto &text = session->viewport_text();
    profile_text_bytes = text.size();
    const auto prepare_started = profile_sync
                                     ? prototype::LargeDocumentProfileClock::now()
                                     : prototype::LargeDocumentProfileClock::time_point{};
    std::vector<plainroot_ui_text_area_paragraph_summary_v2> summaries;
    std::vector<std::uint64_t> paragraph_document_bases;
    std::vector<const prototype::ViewLine *> summary_lines;
    const auto append_summary = [&](
        plainroot_ui_text_area_paragraph_summary_v2 summary,
        std::uint64_t paragraph_document_base = 0,
        const prototype::ViewLine *line = nullptr) {
      summaries.push_back(summary);
      paragraph_document_bases.push_back(paragraph_document_base);
      summary_lines.push_back(line);
    };
    std::uint64_t line_start = 0;
    const auto &lines = session->viewport_lines();
    for (std::size_t index = 0; index < lines.size(); ++index) {
      const auto &line = lines[index];
      if (line.windowed && line.byte_length != 0 &&
          line.source_bidi_window_resolved) {
        plainroot_ui_text_area_paragraph_summary_v2 summary{};
        summary.struct_size = sizeof(summary);
        summary.summary.struct_size = sizeof(summary.summary);
        summary.summary.kind =
            PLAINROOT_UI_TEXT_AREA_PARAGRAPH_SUMMARY_BIDI_SOURCE_WINDOW_V1;
        summary.summary.line_start_utf8_byte = line_start;
        auto& paragraph = summary.summary.paragraph.direction;
        paragraph.struct_size = sizeof(paragraph);
        paragraph.direction = line.source_bidi_paragraph_level == 0
                                  ? PLAINROOT_UI_TEXT_LTR
                                  : PLAINROOT_UI_TEXT_RTL;
        paragraph.paragraph_byte_length = line.byte_length;
        paragraph.source_slice_byte_offset = line.window_offset;
        if (!line.shaping_context_utf8.empty()) {
          summary.shaping_context_utf8 = line.shaping_context_utf8.data();
          summary.shaping_context_utf8_length = static_cast<std::uint32_t>(
              line.shaping_context_utf8.size());
          summary.shaping_context_item_offset =
              line.shaping_context_item_offset;
        }
        append_summary(summary, line.document_byte_offset, &line);
      } else if (line.windowed && line.byte_length != 0 &&
                 line.shaping_context_is_complete_paragraph) {
        plainroot_ui_text_area_paragraph_summary_v2 summary{};
        summary.struct_size = sizeof(summary);
        summary.summary.struct_size = sizeof(summary.summary);
        summary.summary.kind =
            PLAINROOT_UI_TEXT_AREA_PARAGRAPH_SUMMARY_COMPLETE_CONTEXT_V1;
        summary.summary.line_start_utf8_byte = line_start;
        auto& paragraph = summary.summary.paragraph.direction;
        paragraph.struct_size = sizeof(paragraph);
        paragraph.direction = line.paragraph_summary.base_direction;
        paragraph.paragraph_byte_length = line.byte_length;
        paragraph.source_slice_byte_offset = line.window_offset;
        summary.shaping_context_utf8 = line.shaping_context_utf8.data();
        summary.shaping_context_utf8_length =
            static_cast<uint32_t>(line.shaping_context_utf8.size());
        summary.shaping_context_item_offset = line.shaping_context_item_offset;
        append_summary(summary, line.document_byte_offset, &line);
      } else if (line.windowed && line.byte_length != 0 &&
                 line.paragraph_summary.kind ==
                     prototype::ParagraphSummaryKind::simple_ltr_ascii) {
        plainroot_ui_text_area_paragraph_summary_v2 summary{};
        summary.struct_size = sizeof(summary);
        summary.summary.struct_size = sizeof(summary.summary);
        summary.summary.kind =
            PLAINROOT_UI_TEXT_AREA_PARAGRAPH_SUMMARY_ASCII_V1;
        summary.summary.line_start_utf8_byte = line_start;
        summary.summary.paragraph.ascii.struct_size =
            sizeof(summary.summary.paragraph.ascii);
        summary.summary.paragraph.ascii.kind =
            PLAINROOT_RENDER_TEXT_ASCII_SUMMARY_SIMPLE_LTR_V1;
        summary.summary.paragraph.ascii.paragraph_byte_length =
            line.byte_length;
        summary.summary.paragraph.ascii.source_slice_byte_offset =
            line.window_offset;
        summary.summary.paragraph.ascii.printable_ascii_characters[0] =
            line.paragraph_summary.printable_ascii_characters[0];
        summary.summary.paragraph.ascii.printable_ascii_characters[1] =
            line.paragraph_summary.printable_ascii_characters[1];
        append_summary(summary, 0, &line);
      } else if (line.windowed && line.byte_length != 0 &&
                 line.paragraph_summary.kind ==
                     prototype::ParagraphSummaryKind::uniform_unicode) {
        plainroot_ui_text_area_paragraph_summary_v2 summary{};
        summary.struct_size = sizeof(summary);
        summary.summary.struct_size = sizeof(summary.summary);
        summary.summary.kind =
            PLAINROOT_UI_TEXT_AREA_PARAGRAPH_SUMMARY_UNIFORM_V1;
        summary.summary.line_start_utf8_byte = line_start;
        auto& paragraph = summary.summary.paragraph.uniform;
        paragraph.struct_size = sizeof(paragraph);
        paragraph.kind =
            PLAINROOT_RENDER_TEXT_UNIFORM_PARAGRAPH_SUMMARY_V1;
        paragraph.direction = line.paragraph_summary.direction;
        paragraph.script_tag = line.paragraph_summary.script_tag;
        paragraph.paragraph_byte_length = line.byte_length;
        paragraph.source_slice_byte_offset = line.window_offset;
        paragraph.codepoint_count = line.paragraph_summary.codepoint_count;
        std::copy_n(line.paragraph_summary.codepoints.begin(),
                    paragraph.codepoint_count, paragraph.codepoints);
        if (!line.shaping_context_utf8.empty()) {
          summary.shaping_context_utf8 =
              line.shaping_context_utf8.data();
          summary.shaping_context_utf8_length = static_cast<uint32_t>(
              line.shaping_context_utf8.size());
          summary.shaping_context_item_offset =
              line.shaping_context_item_offset;
        }
        append_summary(summary, 0, &line);
      } else if (line.windowed && line.byte_length != 0 &&
                 (line.paragraph_summary.base_direction ==
                      PLAINROOT_UI_TEXT_LTR ||
                  line.paragraph_summary.base_direction ==
                      PLAINROOT_UI_TEXT_RTL)) {
        plainroot_ui_text_area_paragraph_summary_v2 summary{};
        summary.struct_size = sizeof(summary);
        summary.summary.struct_size = sizeof(summary.summary);
        summary.summary.kind =
            PLAINROOT_UI_TEXT_AREA_PARAGRAPH_SUMMARY_DIRECTION_V1;
        summary.summary.line_start_utf8_byte = line_start;
        auto& paragraph = summary.summary.paragraph.direction;
        paragraph.struct_size = sizeof(paragraph);
        paragraph.direction = line.paragraph_summary.base_direction;
        paragraph.paragraph_byte_length = line.byte_length;
        paragraph.source_slice_byte_offset = line.window_offset;
        if (!line.shaping_context_utf8.empty()) {
          summary.shaping_context_utf8 =
              line.shaping_context_utf8.data();
          summary.shaping_context_utf8_length = static_cast<uint32_t>(
              line.shaping_context_utf8.size());
          summary.shaping_context_item_offset =
              line.shaping_context_item_offset;
        }
        append_summary(summary, 0, &line);
      }
      line_start += line.oversized ? 3 : line.utf8.size();
      if (index + 1 < lines.size())
        ++line_start;
    }
    profile_summary_count = summaries.size();
    const auto set_text_started = profile_sync
                                      ? prototype::LargeDocumentProfileClock::now()
                                      : prototype::LargeDocumentProfileClock::time_point{};
    if (profile_sync)
      profile_prepare_ms =
          std::chrono::duration<double, std::milli>(set_text_started -
                                                     prepare_started)
              .count();
    std::vector<plainroot_ui_text_area_paragraph_summary_v3>
        identified_summaries;
    std::vector<plainroot_ui_text_area_paragraph_summary_v5>
        source_bidi_summaries;
    identified_summaries.reserve(summaries.size());
    source_bidi_summaries.reserve(summaries.size());
    bool has_source_bidi_summaries = false;
    bool profile_source_bidi_summary_included = false;
    auto *profile_document = active_open_document_;
    for (std::size_t index = 0; index < summaries.size(); ++index) {
      plainroot_ui_text_area_paragraph_summary_v3 identified{};
      identified.struct_size = sizeof(identified);
      identified.base = summaries[index];
      identified.document_id = session->document_id();
      identified.document_revision = session->revision();
      identified.paragraph_document_byte_base =
          paragraph_document_bases[index];
      identified_summaries.push_back(identified);

      plainroot_ui_text_area_paragraph_summary_v5 source_bidi{};
      source_bidi.struct_size = sizeof(source_bidi);
      source_bidi.base.struct_size = sizeof(source_bidi.base);
      source_bidi.base.base = identified;
      const auto *line = summary_lines[index];
      if (line != nullptr && line->source_bidi_window_resolved) {
        source_bidi.base.source_window_byte_offset = line->window_offset;
        source_bidi.base.visual_runs =
            line->source_bidi_visual_runs.data();
        source_bidi.base.visual_run_count =
            line->source_bidi_visual_runs.size();
        source_bidi.base.output_budget_bytes = 8 * 1024 * 1024;
        source_bidi.has_preceding_level =
            line->source_bidi_has_preceding_level ? 1U : 0U;
        source_bidi.preceding_resolved_level =
            line->source_bidi_preceding_resolved_level;
        source_bidi.has_following_level =
            line->source_bidi_has_following_level ? 1U : 0U;
        source_bidi.following_resolved_level =
            line->source_bidi_following_resolved_level;
        has_source_bidi_summaries = true;
        if (profile_document != nullptr &&
            profile_document->profile_line_window_enabled &&
            profile_document->profile_line_window_require_source_bidi &&
            summaries[index].summary.line_start_utf8_byte ==
                profile_document->profile_line_window_row_start)
          profile_source_bidi_summary_included = true;
      }
      source_bidi_summaries.push_back(source_bidi);
    }
    const auto text_result = summaries.empty()
        ? plainroot_ui_widget_set_text_v1(
              text_area_, text.data(), static_cast<std::uint32_t>(text.size()))
        : has_source_bidi_summaries
              ? plainroot_ui_text_area_set_text_with_paragraph_summaries_v5(
                    text_area_, text.data(),
                    static_cast<std::uint32_t>(text.size()),
                    source_bidi_summaries.data(),
                    source_bidi_summaries.size())
              : plainroot_ui_text_area_set_text_with_paragraph_summaries_v3(
                    text_area_, text.data(),
                    static_cast<std::uint32_t>(text.size()),
                    identified_summaries.data(), identified_summaries.size());
    if (profile_sync)
      profile_set_text_ms =
          std::chrono::duration<double, std::milli>(
              prototype::LargeDocumentProfileClock::now() - set_text_started)
              .count();
    if (text_result != PLAINROOT_UI_RESULT_OK) {
      if (prototype::large_document_profile_enabled()) {
        std::fprintf(stderr,
                     "plainroot-editor-large-profile "
                     "op=viewport-text-sync success=0 result=%u "
                     "text_bytes=%zu summaries=%zu "
                     "source_bidi_summaries=%u\n",
                     static_cast<unsigned>(text_result), profile_text_bytes,
                     summaries.size(), has_source_bidi_summaries ? 1U : 0U);
      }
      (void)plainroot_ui_widget_set_text_v1(text_area_, "", 0);
      (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
      syncing_text_ = previous_syncing_text;
      set_status(_("Unable to display the document."));
      return;
    }
    if (profile_source_bidi_summary_included && profile_document != nullptr)
      profile_document->profile_line_window_source_bidi_summary_installed =
          true;
  }
  const Selection selection = session->selection();
  (void)plainroot_ui_text_area_set_selection_v2(
      text_area_, selection.anchor, selection.cursor,
      session->selection_anchor_affinity(),
      session->selection_cursor_affinity());
  (void)plainroot_ui_widget_set_enabled_v1(
      text_area_, session->viewport_ready() &&
                      session->can_accept_view_edits() &&
                      !session->save_pending() && !session->search_pending()
                  ? 1
                  : 0);
  syncing_text_ = previous_syncing_text;
  if (session->viewport_ready() && !session->operation_pending() &&
      !session->save_pending() && active_open_document_ != nullptr &&
      active_open_document_->large_document_restore_focus_after_edit) {
    (void)plainroot_ui_widget_accessibility_perform_action_v1(
        text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
    active_open_document_->large_document_restore_focus_after_edit = false;
  }
  if (profile_sync) {
    const double total_ms =
        std::chrono::duration<double, std::milli>(
            prototype::LargeDocumentProfileClock::now() - profile_started)
            .count();
    std::fprintf(stderr,
                 "plainroot-editor-large-profile op=viewport-text-sync "
                 "text_bytes=%zu summaries=%zu prepare_ms=%.3f "
                 "widget_set_text_ms=%.3f total_ms=%.3f\n",
                 profile_text_bytes, profile_summary_count, profile_prepare_ms,
                 profile_set_text_ms, total_ms);
  }
  sync_large_document_line_seek();
}

bool EditorUi::replace_large_document_selection(
    std::string_view needle, std::string_view replacement) {
  auto *session = active_large_document();
  auto *opened = active_open_document_;
  if (session == nullptr || opened == nullptr || needle.empty()) return false;

  std::size_t anchor = 0;
  std::size_t cursor = 0;
  std::uint32_t anchor_affinity = prototype::kCaretAffinityLeading;
  std::uint32_t cursor_affinity = prototype::kCaretAffinityLeading;
  if (plainroot_ui_text_area_get_selection_v2(
          text_area_, &anchor, &cursor, &anchor_affinity, &cursor_affinity) !=
      PLAINROOT_UI_RESULT_OK)
    return false;
  session->set_selection({anchor, cursor}, anchor_affinity, cursor_affinity);
  if (session->selection_extends_past_viewport()) {
    restore_large_document_replace_controls(*opened);
    set_status(_("Copy and Replace Current are not available for selections "
                 "beyond the visible text window yet."));
    return true;
  }
  const auto selection = session->selection();
  const std::size_t begin = std::min(selection.anchor, selection.cursor);
  const std::size_t end = std::max(selection.anchor, selection.cursor);
  const std::string_view visible = session->viewport_text();
  if (begin == end || end > visible.size() || end - begin != needle.size() ||
      visible.substr(begin, end - begin) != needle)
    return false;

  if (replacement == needle) {
    restore_large_document_replace_controls(*opened);
    set_status(_("Match selected."));
    return true;
  }

  std::string updated;
  try {
    updated.reserve(visible.size() - needle.size() + replacement.size());
    updated.append(visible.substr(0, begin));
    updated.append(replacement);
    updated.append(visible.substr(end));
  } catch (...) {
    return false;
  }

  const Selection next{begin + replacement.size(), begin + replacement.size()};
  const bool previous_syncing_text = syncing_text_;
  syncing_text_ = true;
  const auto text_result = plainroot_ui_widget_set_text_v1(
      text_area_, updated.data(), static_cast<std::uint32_t>(updated.size()));
  syncing_text_ = previous_syncing_text;
  if (text_result != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_text_area_set_selection_v1(
          text_area_, next.anchor, next.cursor) != PLAINROOT_UI_RESULT_OK) {
    sync_large_document_text_area();
    return false;
  }

  if (session->replace_view(updated, next) !=
      prototype::RequestStatus::queued) {
    sync_large_document_text_area();
    return false;
  }

  opened->large_replace_state = LargeReplaceState::applying;
  (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
  (void)plainroot_ui_widget_set_enabled_v1(find_next_button_, 0);
  (void)plainroot_ui_widget_set_enabled_v1(replace_field_, 0);
  (void)plainroot_ui_widget_set_enabled_v1(replace_current_button_, 0);
  set_status(_("Please wait for the current file operation to finish."));
  return true;
}

void EditorUi::restore_large_document_replace_controls(OpenDocument& opened) {
  opened.large_replace_state = LargeReplaceState::none;
  opened.large_replace_needle.clear();
  opened.large_replace_text.clear();
  if (&opened != active_open_document_) return;
  sync_large_document_text_area(false);
  (void)plainroot_ui_widget_set_enabled_v1(find_next_button_, 1);
  (void)plainroot_ui_widget_set_enabled_v1(replace_field_, 1);
  (void)plainroot_ui_widget_set_enabled_v1(replace_current_button_, 1);
  (void)plainroot_ui_widget_set_enabled_v1(replace_all_button_, 1);
}

void EditorUi::finish_large_document_replace(OpenDocument& opened,
                                             bool success) {
  if (!success && &opened == active_open_document_)
    sync_large_document_text_area();
  restore_large_document_replace_controls(opened);
  if (&opened == active_open_document_)
    set_status(success ? _("Text replaced.")
                       : _("The replacement could not be applied."));
}

bool EditorUi::save_large_document_to(std::string path,
                                      bool allow_overwrite) {
  auto *session = active_large_document();
  if (session == nullptr || document_ == nullptr ||
      active_open_document_ == nullptr || path.empty())
    return false;
  if (session->save_pending() || session->operation_pending()) {
    set_status(_("Please wait for the current file operation to finish."));
    return false;
  }
  const auto result = session->save_as(path, allow_overwrite);
  if (result != prototype::RequestStatus::queued) {
    set_status(_("Unable to save this file."));
    return false;
  }
  active_open_document_->pending_large_save_path = std::move(path);
  if (prototype::large_document_profile_enabled())
    active_open_document_->profile_save_started_at =
        prototype::LargeDocumentProfileClock::now();
  (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
  set_status(_("Please wait for the current file operation to finish."));
  return true;
}

void EditorUi::dispatch_large_document_completions() {
  bool perform_action_after_revert = false;
  bool advance_queued_opens = false;
  for (const auto &opened : open_documents_) {
    auto *session = opened->large_document.get();
    if (session == nullptr) continue;
    const bool is_active = opened.get() == active_open_document_;
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
    if (opened->profile_index_started_at.has_value()) {
      const auto progress = session->progress();
      if (progress.index_complete || progress.failed) {
        prototype::log_large_document_profile(
            "open-to-index-complete",
            *opened->profile_index_started_at,
            progress.indexed_line_starts, progress.source_size_bytes,
            !progress.failed);
        prototype::log_large_document_memory_profile(
            progress.failed ? "index-failed" : "index-complete",
            session->memory_profile());
        opened->profile_index_started_at.reset();
      }
    }
#endif
    prototype::SessionUpdate update;
    if (!session->take_update(&update)) {
      const auto progress = session->progress();
      if (is_active && !opened->large_search_cancel_requested &&
          session->search_cancellable() && progress.search_active &&
          progress.search_bytes_total != 0) {
        const long double fraction =
            static_cast<long double>(progress.search_bytes_scanned) * 100.0L /
            static_cast<long double>(progress.search_bytes_total);
        const auto percent = static_cast<std::uint32_t>(
            std::clamp(fraction, 0.0L, 100.0L));
        if (!opened->large_search_progress_shown ||
            opened->large_search_progress_percent != percent) {
          opened->large_search_progress_percent = percent;
          opened->large_search_progress_shown = true;
          std::string status = _("Searching");
          status.append(" ");
          status.append(std::to_string(percent));
          status.append("%");
          set_status(status.c_str());
        }
      }
      update_large_document_interaction_profile(*opened, *session, nullptr);
      update_large_document_search_cancel_profile(*opened, *session, nullptr);
      update_large_document_line_window_profile(*opened, *session);
      continue;
    }

    if ((update.viewport_changed || update.viewport_failed) &&
        opened->large_document_line_seek_in_flight)
      opened->large_document_line_seek_in_flight = false;

    if (is_active && !session->search_cancellable()) {
      (void)plainroot_ui_widget_set_visible_v1(find_cancel_search_button_, 0);
      (void)plainroot_ui_widget_set_enabled_v1(find_cancel_search_button_, 0);
      opened->large_search_progress_shown = false;
      if (session->search_pending() &&
          !opened->large_search_result_loading) {
        opened->large_search_result_loading = true;
        set_status(_("Loading search result..."));
      }
    }

    if (update.viewport_changed && is_active) {
      const bool sync_viewport = !update.preserve_optimistic_edit;
      const bool profile_first_view =
          sync_viewport &&
          prototype::large_document_profile_presentations_enabled() &&
          opened->profile_open_started_monotonic_ns != 0 &&
          opened->profile_first_view_started_at.has_value() &&
          window_ != nullptr;
      const bool profile_line_window_presentation =
          sync_viewport && opened->profile_line_window_require_presentations &&
          opened->profile_line_window_action_started_monotonic_ns != 0 &&
          window_ != nullptr;
      const std::uint64_t frame_baseline =
          profile_first_view
              ? plainroot_toolkit_window_last_frame_sequence_v1(window_)
              : 0;
      const std::uint64_t line_window_frame_baseline =
          profile_line_window_presentation
              ? plainroot_toolkit_window_last_frame_sequence_v1(window_)
              : 0;
      const bool initial_view =
          sync_viewport && opened->large_document_initial_view_pending;
      if (initial_view) {
        sync_text_area();
        if (text_area_ != nullptr)
          (void)plainroot_ui_widget_accessibility_perform_action_v1(
              text_area_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
        finish_initial_large_document_open();
        advance_queued_opens = true;
      } else if (sync_viewport) {
        sync_large_document_text_area(
            !update.viewport_matches_submitted_edit);
      }
      if (prototype::large_document_profile_enabled()) {
        const auto &viewport = session->viewport_text();
        const auto newline_count = static_cast<std::size_t>(
            std::count(viewport.begin(), viewport.end(), '\n'));
        const auto first_byte = viewport.empty()
                                    ? 0U
                                    : static_cast<unsigned char>(viewport[0]);
        std::fprintf(stderr,
                     "plainroot-editor-large-profile op=viewport-content "
                     "bytes=%zu newlines=%zu first_byte=%u\n",
                     viewport.size(), newline_count, first_byte);
      }
      if (!update.preserve_optimistic_edit) update_status_position();
      if (profile_first_view) {
        opened->profile_first_view_presentation_baseline = frame_baseline;
        opened->profile_first_view_synced_monotonic_ns =
            prototype::large_document_profile_monotonic_ns();
        opened->profile_first_view_source_size_bytes =
            session->progress().source_size_bytes;
        opened->profile_first_view_line = session->first_line();
        opened->profile_first_view_waiting_for_presentation = true;
      }
      if (profile_line_window_presentation)
        opened->profile_line_window_presentation_baseline =
            line_window_frame_baseline;
      if (opened->profile_first_view_started_at.has_value()) {
        prototype::log_large_document_profile(
            "open-to-first-viewport-sync",
            *opened->profile_first_view_started_at, session->first_line(),
            session->progress().source_size_bytes);
        opened->profile_first_view_started_at.reset();
      }
      if (opened->profile_navigation_started_at.has_value() &&
          opened->profile_navigation_target_line == session->first_line()) {
        prototype::log_large_document_profile(
            "navigation-to-viewport-sync",
            *opened->profile_navigation_started_at, session->first_line(),
            session->progress().source_size_bytes);
        opened->profile_navigation_started_at.reset();
        opened->profile_navigation_target_line = 0;
      }
      if (opened->large_replace_state == LargeReplaceState::awaiting_view)
        finish_large_document_replace(*opened,
                                      update.viewport_matches_submitted_edit);
    }
    if (update.viewport_failed && is_active) {
      if (opened->large_replace_state == LargeReplaceState::awaiting_view)
        finish_large_document_replace(*opened, false);
      if (opened->large_document_initial_view_pending) {
        sync_text_area();
        finish_initial_large_document_open();
        advance_queued_opens = true;
      } else {
        sync_large_document_text_area();
      }
      set_status(_("Unable to display the document."));
    }
    if (update.stream_finished)
      complete_large_document_clipboard(*opened, update);
    if (update.operation_finished && is_active) {
      if (!update.operation_succeeded) {
        set_status(_("The document change could not be recorded."));
        if (update.operation == prototype::CompletionKind::edit &&
            !update.preserve_optimistic_edit)
          sync_large_document_text_area();
        if (update.operation == prototype::CompletionKind::revert &&
            resume_deferred_action_after_revert_)
          clear_deferred_action();
      } else if (update.operation == prototype::CompletionKind::undo) {
        set_status(_("Edit undone."));
      } else if (update.operation == prototype::CompletionKind::redo) {
        set_status(_("Edit redone."));
      } else if (update.operation == prototype::CompletionKind::revert) {
        set_status(_("Changes reverted."));
        discard_active_draft();
        if (resume_deferred_action_after_revert_) {
          resume_deferred_action_after_revert_ = false;
          perform_action_after_revert = true;
        }
      }
      update_title();
      update_status_position();
      refresh_open_documents();
      if (update.operation == prototype::CompletionKind::edit &&
          opened->profile_edit_started_at.has_value()) {
        prototype::log_large_document_profile(
            "edit-to-worker-completion",
            *opened->profile_edit_started_at, session->first_line(),
            session->progress().source_size_bytes,
            update.operation_succeeded);
        opened->profile_edit_started_at.reset();
      }
      if (opened->large_replace_state == LargeReplaceState::applying &&
          update.operation == prototype::CompletionKind::edit) {
        if (!update.operation_succeeded) {
          finish_large_document_replace(*opened, false);
        } else {
          opened->large_replace_state = LargeReplaceState::awaiting_view;
          if (update.viewport_changed)
            finish_large_document_replace(
                *opened, update.viewport_matches_submitted_edit);
        }
      }
      if (opened->large_replace_state == LargeReplaceState::replacing_all &&
          update.replace_all_finished &&
          update.operation == prototype::CompletionKind::edit) {
        restore_large_document_replace_controls(*opened);
        if (!update.operation_succeeded) {
          set_status(update.source_error == prototype::SourceError::cancelled
                         ? _("Search cancelled.")
                         : _("The replacements could not be applied."));
        } else if (update.replace_all_match_count == 0) {
          set_status(_("No match found."));
        } else {
          char message[128]{};
          std::snprintf(message, sizeof(message), _("Replaced %zu matches."),
                        static_cast<std::size_t>(
                            update.replace_all_match_count));
          set_status(message);
        }
      }
    }
    if (update.operation_finished &&
        opened->pending_large_clipboard_cut_edit &&
        update.operation == prototype::CompletionKind::edit) {
      opened->pending_large_clipboard_cut_edit = false;
      if (is_active) {
        sync_large_document_text_area(false);
        set_status(update.operation_succeeded ? _("Selection cut.")
                                               : _("Unable to cut the selection."));
      }
    }
    if (update.deferred_edit_failed && is_active) {
      sync_large_document_text_area();
      set_status(_("The latest document change could not be recorded."));
    }
#ifdef PLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED
    if (update.save_finished && prototype::large_document_profile_enabled()) {
      std::fprintf(stderr,
                   "plainroot-editor-large-profile op=save-result "
                   "result=%u committed=%u conflict=%u source_changed=%u "
                   "dirty=%u path=%s\n",
                   static_cast<unsigned>(update.save_result),
                   update.operation_succeeded ? 1U : 0U,
                   update.save_conflict ? 1U : 0U,
                   update.source_changed ? 1U : 0U,
                   session->dirty() ? 1U : 0U,
                   opened->pending_large_save_path.c_str());
    }
#endif
    if (update.save_finished && update.save_conflict) {
      const std::string conflict_path =
          std::move(opened->pending_large_save_path);
      opened->pending_large_save_path.clear();
      opened->pending_overwrite_path = conflict_path;
      if (is_active) {
        update_title();
        set_status(_("File changed on disk. Press Overwrite to replace it."));
        sync_large_document_text_area();
      }
      if (resume_deferred_action_after_save_) clear_deferred_action();
    } else if (update.save_finished && update.source_changed) {
      opened->pending_large_save_path.clear();
      if (is_active) {
        (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
        set_status(_("The source file changed in place. Reopen it before saving."));
      }
      if (resume_deferred_action_after_save_) clear_deferred_action();
    } else if (update.save_finished) {
      std::string saved_path =
          std::move(opened->pending_large_save_path);
      opened->pending_large_save_path.clear();
      bool saved_path_ready = false;
      if (opened->profile_save_started_at.has_value()) {
        prototype::log_large_document_profile(
            "save-to-ui-completion", *opened->profile_save_started_at,
            session->first_line(), session->progress().source_size_bytes,
            update.operation_succeeded);
        opened->profile_save_started_at.reset();
      }
      if (update.operation_succeeded) {
        Document saved_document;
        const auto result = saved_document.open_loaded_utf8(saved_path, {});
        if (result == PLAINROOT_CORE_FS_OK) {
          saved_path_ready = true;
          if (is_active) stop_file_watch();
          opened->document = std::move(saved_document);
          opened->external_change_detected = false;
          opened->pending_overwrite_path.clear();
          if (is_active) {
            document_ = &opened->document;
            start_file_watch(opened->document.path());
          }
          if (update.save_result == PLAINROOT_CORE_FS_OK) {
            if (is_active) set_status(_("File saved."));
          } else if (is_active) {
            set_status(_("File was saved, but disk durability could not be confirmed."));
          }
        } else {
          if (is_active) set_status(_("Unable to save this file."));
        }
      } else if (update.save_result ==
                 PLAINROOT_CORE_FS_COMMITTED_NOT_DURABLE) {
        if (is_active)
          set_status(_("File was saved, but disk durability could not be confirmed."));
      } else {
        if (is_active) report_file_error(update.save_result, "save", 0);
      }
      if (is_active) sync_text_area();
      if (resume_deferred_action_after_save_) {
        if (update.save_result == PLAINROOT_CORE_FS_OK &&
            update.operation_succeeded && saved_path_ready && is_active)
          perform_deferred_action();
        else
          clear_deferred_action();
      }
    }
    if (update.source_failed && is_active) {
      if (opened->large_replace_state != LargeReplaceState::none)
        finish_large_document_replace(*opened, false);
      (void)plainroot_ui_widget_set_enabled_v1(text_area_, 0);
      if (update.source_error == prototype::SourceError::source_changed)
        set_status(_("The source file changed in place. Reopen it before saving."));
      else
        set_status(_("Unable to display the document."));
    }
    if (update.find_finished) {
      const bool cancelled =
          update.source_error == prototype::SourceError::cancelled;
      opened->large_search_progress_shown = false;
      opened->large_search_cancel_requested = false;
      opened->large_search_result_loading = false;
      if (is_active) {
        (void)plainroot_ui_widget_set_visible_v1(find_cancel_search_button_, 0);
        (void)plainroot_ui_widget_set_enabled_v1(find_cancel_search_button_, 0);
        sync_large_document_text_area(false);
        if (opened->large_replace_state == LargeReplaceState::finding) {
          if (update.find_found && !update.find_match_not_displayable &&
              update.source_error == prototype::SourceError::none) {
            const bool queued = replace_large_document_selection(
                opened->large_replace_needle, opened->large_replace_text);
            if (!queued) finish_large_document_replace(*opened, false);
          } else {
            restore_large_document_replace_controls(*opened);
            if (cancelled)
              set_status(_("Search cancelled."));
            else if (!update.find_match_not_displayable &&
                     update.source_error == prototype::SourceError::none)
              set_status(_("No match found."));
            else
              set_status(_("Unable to display the document."));
          }
        } else {
          (void)plainroot_ui_widget_set_enabled_v1(find_next_button_, 1);
          (void)plainroot_ui_widget_set_enabled_v1(replace_field_, 1);
          (void)plainroot_ui_widget_set_enabled_v1(replace_current_button_, 1);
          (void)plainroot_ui_widget_set_enabled_v1(replace_all_button_, 1);
          if (cancelled)
            set_status(_("Search cancelled."));
          else if (update.find_found)
            set_status(_("Match selected."));
          else if (!update.find_match_not_displayable &&
                   update.source_error == prototype::SourceError::none)
            set_status(_("No match found."));
          else
            set_status(_("Unable to display the document."));
        }
      }
    }
    if (is_active && opened->pending_large_document_line_seek &&
        !opened->large_document_line_seek_in_flight)
      flush_large_document_line_seek(*opened);
    update_large_document_interaction_profile(*opened, *session, &update);
    update_large_document_search_cancel_profile(*opened, *session, &update);
    update_large_document_line_window_profile(*opened, *session);
  }
  if (perform_action_after_revert)
    perform_deferred_action();
  if (advance_queued_opens) open_next_queued_path();
}

}  // namespace plainroot::editor
