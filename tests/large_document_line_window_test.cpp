#include "large_document_session_prototype.hpp"
#include "large_document_source_prototype.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <string_view>

namespace {

using namespace std::chrono_literals;
using plainroot::editor::prototype::CompletionKind;
using plainroot::editor::prototype::DocumentSelection;
using plainroot::editor::prototype::LargeDocumentSession;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::RequestStatus;
using plainroot::editor::prototype::SessionUpdate;
using plainroot::editor::prototype::SourceError;
using plainroot::editor::prototype::ViewCompletion;
using plainroot::editor::Selection;

bool check(bool condition, std::string_view message) {
  if (!condition) std::cerr << "FAIL: " << message << '\n';
  return condition;
}

bool wait_for_update(LargeDocumentSession& session,
                     const std::function<bool()>& predicate) {
  const auto deadline = std::chrono::steady_clock::now() + 15s;
  while (std::chrono::steady_clock::now() < deadline) {
    SessionUpdate update;
    if (session.take_update(&update) && update.source_failed) return false;
    if (predicate()) return true;
    (void)session.wait_for_update(10ms);
  }
  return predicate();
}

bool wait_for_source_request(LargeDocumentSource &source,
                             std::uint64_t request_id, ViewCompletion *result) {
  if (result == nullptr)
    return false;
  const auto deadline = std::chrono::steady_clock::now() + 15s;
  while (std::chrono::steady_clock::now() < deadline) {
    (void)source.wait_for_completion(100ms);
    ViewCompletion completion;
    while (source.take_completion(&completion)) {
      if (completion.request_id == request_id) {
        *result = std::move(completion);
        return true;
      }
    }
  }
  return false;
}

std::string second_line(std::string_view text) {
  const std::size_t first = text.find('\n');
  if (first == std::string_view::npos) return {};
  const std::size_t second = text.find('\n', first + 1);
  if (second == std::string_view::npos) return std::string(text.substr(first + 1));
  return std::string(text.substr(first + 1, second - first - 1));
}

std::string third_line(std::string_view text) {
  const std::size_t first = text.find('\n');
  if (first == std::string_view::npos) return {};
  const std::size_t second = text.find('\n', first + 1);
  if (second == std::string_view::npos) return {};
  const std::size_t third = text.find('\n', second + 1);
  if (third == std::string_view::npos)
    return std::string(text.substr(second + 1));
  return std::string(text.substr(second + 1, third - second - 1));
}

std::size_t codepoint_length(std::string_view text, std::size_t offset) {
  if (offset >= text.size()) return 0;
  const auto lead = static_cast<unsigned char>(text[offset]);
  if ((lead & 0xe0U) == 0xc0U) return 2;
  if ((lead & 0xf0U) == 0xe0U) return 3;
  if ((lead & 0xf8U) == 0xf0U) return 4;
  return 1;
}

std::size_t previous_codepoint_length(std::string_view text,
                                      std::size_t offset) {
  if (offset == 0 || offset > text.size()) return 0;
  std::size_t start = offset - 1;
  while (start > 0 &&
         (static_cast<unsigned char>(text[start]) & 0xc0U) == 0x80U)
    --start;
  return offset - start;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) return 2;
  const std::filesystem::path grapheme_path =
      std::filesystem::path(argv[1]) / "large-document-grapheme-window.txt";
  std::string grapheme_line(LargeDocumentSource::kMaximumLineBytes - 1, 'x');
  grapheme_line.append("e\xcc\x81");
  while (grapheme_line.size() < 2 * LargeDocumentSource::kMaximumLineBytes - 1)
    grapheme_line.push_back('y');
  constexpr std::string_view zwj_cluster =
      "\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x92\xbb";
  const std::size_t zwj_cluster_offset = grapheme_line.size();
  grapheme_line.append(zwj_cluster);
  grapheme_line.append(8192, 'z');
  {
    std::ofstream output(grapheme_path, std::ios::binary | std::ios::trunc);
    output << grapheme_line;
    if (!output.good())
      return 1;
  }

  LargeDocumentSource grapheme_source(grapheme_path.string());
  if (!check(grapheme_source.start(), "start grapheme boundary source") ||
      !check(grapheme_source.wait_for_index(15s) &&
                 grapheme_source.progress().index_complete,
             "index the grapheme boundary fixture"))
    return 1;
  const auto request_grapheme_window = [&](std::uint64_t requested_offset,
                                           ViewCompletion *completion) {
    std::uint64_t request_id = 0;
    return grapheme_source.request_line_window(1, 1, 1, requested_offset, 1,
                                               &request_id) ==
               RequestStatus::queued &&
           wait_for_source_request(grapheme_source, request_id, completion);
  };

  ViewCompletion accent_window;
  if (!check(request_grapheme_window(LargeDocumentSource::kMaximumLineBytes,
                                     &accent_window),
             "read a window requested inside a combining grapheme"))
    return 1;
  const bool accent_grapheme_retained =
      accent_window.error == SourceError::none &&
      accent_window.lines.size() == 1 &&
      accent_window.lines[0].window_offset ==
          LargeDocumentSource::kMaximumLineBytes - 1 &&
      accent_window.lines[0].utf8.starts_with("e\xcc\x81");
  if (!check(accent_grapheme_retained,
             "long-line window backs up to and retains the whole combining "
             "grapheme")) {
    if (accent_window.lines.size() == 1) {
      std::cerr << "  error=" << static_cast<int>(accent_window.error)
                << " offset=" << accent_window.lines[0].window_offset
                << " bytes=" << accent_window.lines[0].utf8.size()
                << " starts_accent="
                << accent_window.lines[0].utf8.starts_with("e\xcc\x81")
                << " first_byte="
                << static_cast<unsigned int>(static_cast<unsigned char>(
                       accent_window.lines[0].utf8.empty()
                           ? '\0'
                           : accent_window.lines[0].utf8[0]))
                << '\n';
    }
    return 1;
  }
  if (!check(accent_window.lines[0].shaping_context_is_complete_paragraph &&
                 accent_window.lines[0].shaping_context_utf8 == grapheme_line &&
                 accent_window.lines[0].shaping_context_item_offset ==
                     accent_window.lines[0].window_offset,
             "bounded complete-line context retains exact paragraph offsets"))
    return 1;

  ViewCompletion zwj_window;
  if (!check(request_grapheme_window(zwj_cluster_offset + 1, &zwj_window),
             "read a window requested inside an emoji ZWJ sequence"))
    return 1;
  if (!check(zwj_window.error == SourceError::none &&
                 zwj_window.lines.size() == 1 &&
                 zwj_window.lines[0].window_offset == zwj_cluster_offset &&
                 zwj_window.lines[0].utf8.starts_with(zwj_cluster),
             "long-line window backs up to and retains the whole emoji ZWJ "
             "grapheme"))
    return 1;
  if (!check(zwj_window.lines[0].shaping_context_is_complete_paragraph &&
                 zwj_window.lines[0].shaping_context_utf8 == grapheme_line &&
                 zwj_window.lines[0].shaping_context_item_offset ==
                     zwj_window.lines[0].window_offset,
             "complete context remains stable for a later grapheme window"))
    return 1;
  grapheme_source.stop();

  const std::filesystem::path ascii_path =
      std::filesystem::path(argv[1]) / "large-document-unbroken-ascii.txt";
  const std::string ascii_line(512 * 1024, 'a');
  {
    std::ofstream output(ascii_path, std::ios::binary | std::ios::trunc);
    output << ascii_line;
    if (!output.good()) return 1;
  }

  LargeDocumentSource ascii_source(ascii_path.string());
  if (!check(ascii_source.start(), "start unbroken ASCII source") ||
      !check(ascii_source.wait_for_index(15s) &&
                 ascii_source.progress().index_complete,
             "index the unbroken ASCII paragraph"))
    return 1;
  constexpr std::uint64_t ascii_window_offset = 256 * 1024;
  std::uint64_t ascii_request_id = 0;
  if (!check(ascii_source.request_line_window(
                 1, 1, 1, ascii_window_offset, 1, &ascii_request_id) ==
                 RequestStatus::queued,
             "queue a window deep inside unbroken ASCII text"))
    return 1;
  ViewCompletion ascii_window;
  if (!check(wait_for_source_request(ascii_source, ascii_request_id,
                                    &ascii_window),
             "read the unbroken ASCII window"))
    return 1;
  if (!check(ascii_window.error == SourceError::none &&
                 ascii_window.lines.size() == 1 &&
                 ascii_window.lines[0].windowed &&
                 ascii_window.lines[0].window_offset == ascii_window_offset &&
                 ascii_window.lines[0].utf8 ==
                     ascii_line.substr(ascii_window_offset,
                                       ascii_window.lines[0].utf8.size()) &&
                 ascii_window.lines[0].paragraph_summary.kind ==
                     plainroot::editor::prototype::ParagraphSummaryKind::
                         simple_ltr_ascii,
             "deep windows in an unbroken ASCII paragraph preserve content"))
    return 1;
  if (!check(ascii_window.lines[0].shaping_context_utf8.size() <=
                     160 * 1024 &&
                 ascii_window.lines[0].shaping_context_item_offset ==
                     1 &&
                 !ascii_window.lines[0].shaping_context_is_complete_paragraph,
             "unbroken ASCII windows keep bounded shaping context"))
    return 1;
  ascii_source.stop();

  const std::filesystem::path unicode_path =
      std::filesystem::path(argv[1]) / "large-document-deep-unicode-line.txt";
  constexpr std::string_view arabic_alef = "\xd8\xa7";
  std::string unicode_line;
  unicode_line.reserve(300'000);
  for (std::size_t index = 0; index < 150'000; ++index)
    unicode_line.append(arabic_alef);
  {
    std::ofstream output(unicode_path, std::ios::binary | std::ios::trunc);
    output << unicode_line;
    if (!output.good()) return 1;
  }

  LargeDocumentSource unicode_source(unicode_path.string());
  if (!check(unicode_source.start(), "start deep Unicode source") ||
      !check(unicode_source.wait_for_index(15s) &&
                 unicode_source.progress().index_complete,
             "index the deep Unicode paragraph"))
    return 1;
  std::uint64_t unicode_request_id = 0;
  constexpr std::uint64_t unicode_requested_offset = 200'001;
  if (!check(unicode_source.request_line_window(
                 1, 1, 1, unicode_requested_offset, 1,
                 &unicode_request_id) == RequestStatus::queued,
             "queue a window deep inside an oversized Unicode paragraph"))
    return 1;
  ViewCompletion unicode_window;
  if (!check(wait_for_source_request(unicode_source, unicode_request_id,
                                    &unicode_window),
             "read the deep Unicode window"))
    return 1;
  if (!check(unicode_window.error == SourceError::none &&
                 unicode_window.lines.size() == 1 &&
                 unicode_window.lines[0].windowed &&
                 unicode_window.lines[0].window_offset == 200'000 &&
                 unicode_window.lines[0].utf8.starts_with(arabic_alef) &&
                 unicode_window.lines[0].utf8.size() <=
                     LargeDocumentSource::kMaximumLineBytes &&
                 unicode_window.lines[0].paragraph_summary.kind ==
                     plainroot::editor::prototype::ParagraphSummaryKind::
                         uniform_unicode &&
                 unicode_window.lines[0].shaping_context_utf8.size() <=
                     160 * 1024 &&
                 unicode_window.lines[0].shaping_context_item_offset <=
                     unicode_window.lines[0].shaping_context_utf8.size() &&
                 std::string_view(
                     unicode_window.lines[0].shaping_context_utf8)
                         .substr(unicode_window.lines[0]
                                     .shaping_context_item_offset,
                                 unicode_window.lines[0].utf8.size()) ==
                     unicode_window.lines[0].utf8 &&
                 !unicode_window.lines[0]
                      .shaping_context_is_complete_paragraph,
             "deep Unicode windows retain grapheme boundaries and bounded "
             "context"))
    return 1;
  unicode_source.stop();

  const std::filesystem::path navigation_path =
      std::filesystem::path(argv[1]) / "large-document-grapheme-navigation.txt";
  std::string navigation_line(LargeDocumentSource::kMaximumLineBytes - 1, 'x');
  navigation_line.append("e\xcc\x81");
  navigation_line.append(8192, 'y');
  {
    std::ofstream output(navigation_path,
                         std::ios::binary | std::ios::trunc);
    output << navigation_line;
    if (!output.good())
      return 1;
  }
  LargeDocumentSession navigation_session(navigation_path.string(), nullptr,
                                          nullptr);
  if (!check(navigation_session.start(), "start grapheme navigation session") ||
      !check(wait_for_update(navigation_session, [&] {
               return navigation_session.viewport_ready() &&
                      !navigation_session.viewport_pending();
             }),
             "load the grapheme navigation viewport"))
    return 1;
  navigation_session.set_selection({0, 0});
  if (!check(navigation_session.navigate_line_window(0, 0) ==
                 RequestStatus::queued,
             "materialize the first grapheme navigation window"))
    return 1;
  if (!check(wait_for_update(navigation_session, [&] {
               return !navigation_session.viewport_pending() &&
                      navigation_session.viewport_text() != "\xe2\x80\xa6";
             }),
             "load the first grapheme navigation window"))
    return 1;
  const std::string first_navigation_window =
      navigation_session.viewport_text();
  const std::size_t first_navigation_end = first_navigation_window.size();
  navigation_session.set_selection(
      {first_navigation_end, first_navigation_end});
  DocumentSelection navigation_anchor;
  if (!check(navigation_session.document_selection(&navigation_anchor) &&
                 navigation_anchor.cursor == first_navigation_end,
             "map the grapheme navigation anchor"))
    return 1;
  if (!check(navigation_session.navigate_line_window(
                 first_navigation_end, 1, true) == RequestStatus::queued,
             "extend selection over a grapheme at the window edge"))
    return 1;
  if (!check(wait_for_update(navigation_session, [&] {
               return !navigation_session.viewport_pending() &&
                      navigation_session.viewport_text() !=
                          first_navigation_window;
             }),
             "load the next grapheme navigation window"))
    return 1;
  DocumentSelection navigation_result;
  if (!check(navigation_session.document_selection(&navigation_result) &&
                 navigation_result.anchor == navigation_anchor.cursor &&
                 navigation_result.cursor == first_navigation_end + 3 &&
                 navigation_session.selection().cursor == 3,
             "cross-window selection advances over the whole combining grapheme"))
    return 1;

  const std::filesystem::path backward_navigation_path =
      std::filesystem::path(argv[1]) /
      "large-document-grapheme-backward-navigation.txt";
  std::string backward_navigation_line(
      LargeDocumentSource::kMaximumLineBytes - 3, 'x');
  backward_navigation_line.append("e\xcc\x81");
  backward_navigation_line.append(8192, 'y');
  {
    std::ofstream output(backward_navigation_path,
                         std::ios::binary | std::ios::trunc);
    output << backward_navigation_line;
    if (!output.good())
      return 1;
  }
  LargeDocumentSession backward_navigation_session(
      backward_navigation_path.string(), nullptr, nullptr);
  if (!check(backward_navigation_session.start(),
             "start backward grapheme navigation session") ||
      !check(wait_for_update(backward_navigation_session, [&] {
               return backward_navigation_session.viewport_ready() &&
                      !backward_navigation_session.viewport_pending();
             }),
             "load the backward grapheme navigation viewport"))
    return 1;
  backward_navigation_session.set_selection({0, 0});
  if (!check(backward_navigation_session.navigate_line_window(0, 0) ==
                 RequestStatus::queued,
             "materialize the first backward grapheme window") ||
      !check(wait_for_update(backward_navigation_session, [&] {
               return !backward_navigation_session.viewport_pending() &&
                      backward_navigation_session.viewport_text() !=
                          "\xe2\x80\xa6";
             }),
             "load the first backward grapheme window"))
    return 1;
  const std::string backward_first_window =
      backward_navigation_session.viewport_text();
  const std::size_t backward_first_end = backward_first_window.size();
  backward_navigation_session.set_selection(
      {backward_first_end, backward_first_end});
  if (!check(backward_first_end == LargeDocumentSource::kMaximumLineBytes,
             "keep the complete combining grapheme in the first window") ||
      !check(backward_navigation_session.navigate_line_window(
                 backward_first_end, 1) == RequestStatus::queued,
             "open the next window before backward selection"))
    return 1;
  if (!check(wait_for_update(backward_navigation_session, [&] {
               return !backward_navigation_session.viewport_pending() &&
                      backward_navigation_session.viewport_text() !=
                          backward_first_window;
             }),
             "load the next backward grapheme window"))
    return 1;
  const std::string backward_second_window =
      backward_navigation_session.viewport_text();
  backward_navigation_session.set_selection({0, 0});
  DocumentSelection backward_anchor;
  if (!check(backward_navigation_session.document_selection(&backward_anchor) &&
                 backward_anchor.cursor == backward_first_end,
             "map the backward grapheme anchor") ||
      !check(backward_navigation_session.navigate_line_window(0, -1, true) ==
                 RequestStatus::queued,
             "extend selection over a grapheme at the previous window edge"))
    return 1;
  if (!check(wait_for_update(backward_navigation_session, [&] {
               return !backward_navigation_session.viewport_pending() &&
                      backward_navigation_session.viewport_text() !=
                          backward_second_window;
             }),
             "load the previous grapheme navigation window"))
    return 1;
  DocumentSelection backward_result;
  if (!check(backward_navigation_session.document_selection(&backward_result) &&
                 backward_result.anchor == backward_anchor.cursor &&
                 backward_result.cursor == backward_first_end - 3 &&
                 backward_navigation_session.selection().cursor ==
                     backward_first_end - 3 - 4,
             "cross-window selection moves over the whole combining grapheme"))
    return 1;

  const std::filesystem::path path =
      std::filesystem::path(argv[1]) / "large-document-line-window.txt";
  std::string long_line = "x";
  for (std::size_t index = 0; index < 10000; ++index) {
    long_line.append("\xf0\x9f\x8c\x8d");
    if (index % 256 == 0)
      long_line.push_back(static_cast<char>('a' + (index / 256) % 26));
  }
  long_line.append("ab");
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << "prefix\n" << long_line << "\nfollowing row";
    if (!output.good()) return 1;
  }

  LargeDocumentSession session(path.string(), nullptr, nullptr);
  if (!check(session.start(), "start large-document session")) return 1;
  if (!check(wait_for_update(session, [&] {
               return session.viewport_ready() && !session.viewport_pending();
             }),
             "load the initial viewport"))
    return 1;
  const std::string initial = session.viewport_text();
  const std::size_t row_start = initial.find('\n') + 1;
  if (!check(second_line(initial) == "\xe2\x80\xa6",
             "oversized line starts as a bounded placeholder"))
    return 1;
  if (!check(!session.line_window_active_at(row_start),
             "placeholder is not treated as an editable line window"))
    return 1;

  session.set_selection({row_start, row_start});
  DocumentSelection initial_line_selection;
  if (!check(session.document_selection(&initial_line_selection),
             "map the long-line placeholder to its document offset"))
    return 1;
  const std::uint64_t physical_line_start = initial_line_selection.anchor;
  const RequestStatus first_window_request =
      session.navigate_line_window(row_start, 0);
  if (!check(first_window_request == RequestStatus::queued,
             "request the first bounded window of the long line")) {
    const auto selection = session.selection();
    std::cerr << "status=" << static_cast<unsigned>(first_window_request)
              << " viewport_pending=" << session.viewport_pending()
              << " viewport_editable=" << session.viewport_editable()
              << " line_window_active="
              << session.line_window_active_at(row_start)
              << " selection=" << selection.anchor << ',' << selection.cursor
              << " row_start=" << row_start << '\n';
    return 1;
  }
  if (!check(wait_for_update(session, [&] {
               return !session.viewport_pending() &&
                      second_line(session.viewport_text()) != "\xe2\x80\xa6";
             }),
             "materialize the first long-line window"))
    return 1;

  const std::string first_window = second_line(session.viewport_text());
  if (!check(!first_window.empty() &&
                 first_window.size() <=
                     LargeDocumentSession::kMaximumEditableLineBytes &&
                 long_line.starts_with(first_window),
             "first window is a UTF-8-safe prefix of the physical line"))
    return 1;
  const std::size_t stable_row_start = session.viewport_text().find('\n') + 1;
  if (!check(session.line_window_active_at(stable_row_start),
             "materialized long row is recognized as a line window"))
    return 1;

  session.set_selection({stable_row_start + 10, stable_row_start + 10});
  if (!check(session.navigate_line_window_boundary(
                 stable_row_start + 10, true) == RequestStatus::queued,
             "End requests the last bounded window of an oversized line"))
    return 1;
  if (!check(wait_for_update(session, [&] {
               return !session.viewport_pending() &&
                      second_line(session.viewport_text()) != first_window;
             }),
             "load the final window for long-line End"))
    return 1;
  const std::size_t final_row_start = session.viewport_text().find('\n') + 1;
  const std::string final_window = second_line(session.viewport_text());
  DocumentSelection end_selection;
  if (!check(session.document_selection(&end_selection) &&
                 end_selection.anchor == physical_line_start + long_line.size() &&
                 end_selection.cursor == physical_line_start + long_line.size() &&
                 final_window.ends_with("ab") &&
                 session.selection().cursor == final_row_start + final_window.size(),
             "End places the caret at the logical line end"))
    return 1;

  session.set_selection({final_row_start + final_window.size(),
                         final_row_start + final_window.size()});
  if (!check(session.navigate_line_window_boundary(
                 final_row_start + final_window.size(), false) ==
                 RequestStatus::queued,
             "Home requests the first bounded window of an oversized line"))
    return 1;
  if (!check(wait_for_update(session, [&] {
               return !session.viewport_pending() &&
                      second_line(session.viewport_text()) == first_window;
             }),
             "load the first window for long-line Home"))
    return 1;
  DocumentSelection home_selection;
  if (!check(session.document_selection(&home_selection) &&
                 home_selection.anchor == physical_line_start &&
                 home_selection.cursor == physical_line_start,
             "Home places the caret at the logical line start"))
    return 1;

  session.set_selection({stable_row_start + 32, stable_row_start + 32});
  DocumentSelection shift_anchor;
  if (!check(session.document_selection(&shift_anchor) &&
                 session.navigate_line_window_boundary(
                     stable_row_start + 32, true, true) ==
                     RequestStatus::queued,
             "Shift+End extends the selection to the logical line end"))
    return 1;
  if (!check(wait_for_update(session, [&] {
               return !session.viewport_pending() &&
                      second_line(session.viewport_text()) != first_window;
             }),
             "load the final window for Shift+End"))
    return 1;
  DocumentSelection shift_end_selection;
  if (!check(session.document_selection(&shift_end_selection) &&
                 shift_end_selection.anchor == shift_anchor.anchor &&
                 shift_end_selection.cursor ==
                     physical_line_start + long_line.size(),
             "Shift+End preserves the original absolute selection anchor"))
    return 1;

  const std::size_t shift_end_row_start =
      session.viewport_text().find('\n') + 1;
  const std::size_t shift_end_row_end =
      shift_end_row_start + second_line(session.viewport_text()).size();
  session.set_selection({shift_end_row_end, shift_end_row_end});
  if (!check(session.navigate_line_window_boundary(shift_end_row_end, false) ==
                 RequestStatus::queued,
             "Home returns to the first window after Shift+End"))
    return 1;
  if (!check(wait_for_update(session, [&] {
               return !session.viewport_pending() &&
                      second_line(session.viewport_text()) == first_window;
             }),
             "reload the first window after Shift+End"))
    return 1;

  session.set_selection({stable_row_start + 32, stable_row_start + 32});
  DocumentSelection selection_before_pointer_edge;
  if (!check(session.document_selection(&selection_before_pointer_edge),
             "map the pointer drag anchor before crossing a window edge"))
    return 1;
  const std::size_t pointer_edge_step =
      codepoint_length(long_line, first_window.size());
  if (!check(pointer_edge_step != 0 &&
                 session.navigate_line_window_edge(1, true) ==
                     RequestStatus::queued,
             "extend a selection from inside the line to its next window"))
    return 1;
  if (!check(wait_for_update(session, [&] {
               return !session.viewport_pending() &&
                      second_line(session.viewport_text()) != first_window;
             }),
             "materialize the second long-line window"))
    return 1;

  DocumentSelection selection_after_pointer_edge;
  if (!check(session.document_selection(&selection_after_pointer_edge) &&
                 selection_after_pointer_edge.anchor ==
                     selection_before_pointer_edge.anchor &&
                 selection_after_pointer_edge.cursor ==
                     physical_line_start + first_window.size() +
                         pointer_edge_step &&
                 session.selection_extends_past_viewport(),
             "preserve the pointer anchor across a forward line-window edge"))
    return 1;

  const std::string second_window = second_line(session.viewport_text());
  const auto find_window_offset = [&session](std::string_view text,
                                              std::uint64_t *offset) {
    if (offset == nullptr) return false;
    for (const auto &line : session.viewport_lines()) {
      if (line.windowed && line.utf8 == text) {
        *offset = line.window_offset;
        return true;
      }
    }
    return false;
  };
  std::uint64_t second_window_source_offset = 0;
  if (!check(!second_window.empty() &&
                 second_window.size() <=
                     LargeDocumentSession::kMaximumEditableLineBytes &&
                 find_window_offset(second_window,
                                    &second_window_source_offset) &&
                 second_window_source_offset <= first_window.size() &&
                 second_window.size() >=
                     first_window.size() - second_window_source_offset &&
                 long_line.compare(
                     static_cast<std::size_t>(second_window_source_offset),
                     second_window.size(), second_window) == 0,
             "second window follows the first without a UTF-8 gap"))
    return 1;

  const std::size_t second_window_start =
      session.viewport_text().find('\n') + 1;
  const std::size_t second_window_end =
      second_window_start + second_window.size();
  const auto &window_lines = session.viewport_lines();
  const auto *active_window_model =
      window_lines.size() > 1 ? &window_lines[1] : nullptr;
  std::size_t pointer_local_offset = 0;
  for (int index = 0; index < 8; ++index)
    pointer_local_offset +=
        codepoint_length(second_window, pointer_local_offset);
  const std::size_t pointer_view_offset =
      second_window_start + pointer_local_offset;
  if (!check(active_window_model != nullptr &&
                 active_window_model->windowed &&
                 active_window_model->document_byte_offset ==
                     physical_line_start &&
                 active_window_model->window_offset > 0 &&
                 pointer_local_offset < second_window.size(),
             "pointer target belongs to a nonzero bounded source window"))
    return 1;
  session.set_selection(
      {pointer_view_offset, pointer_view_offset},
      plainroot::editor::prototype::kCaretAffinityTrailing,
      plainroot::editor::prototype::kCaretAffinityTrailing);
  DocumentSelection pointer_selection;
  const std::uint64_t expected_pointer_document_offset =
      physical_line_start + active_window_model->window_offset +
      pointer_local_offset;
  if (!check(session.document_selection(&pointer_selection) &&
                 pointer_selection.anchor ==
                     expected_pointer_document_offset &&
                 pointer_selection.cursor ==
                     expected_pointer_document_offset &&
                 session.selection_anchor_affinity() ==
                     plainroot::editor::prototype::kCaretAffinityTrailing &&
                 session.selection_cursor_affinity() ==
                     plainroot::editor::prototype::kCaretAffinityTrailing,
             "map an in-window pointer caret and affinity to the document "
             "byte offset"))
    return 1;

  session.set_selection({second_window_start + 32, second_window_end});
  DocumentSelection selection_before_forward;
  if (!check(session.document_selection(&selection_before_forward),
             "track the long-line selection in document byte offsets"))
    return 1;
  const std::size_t forward_offset = static_cast<std::size_t>(
      selection_before_forward.cursor - physical_line_start);
  const std::size_t forward_step = codepoint_length(long_line, forward_offset);
  if (!check(forward_step != 0 &&
                 session.navigate_line_window(second_window_end, 1, true) ==
                     RequestStatus::queued,
             "extend a selection across the forward window boundary"))
    return 1;
  if (!check(wait_for_update(session, [&] {
               return !session.viewport_pending() &&
                      second_line(session.viewport_text()) != second_window;
             }),
             "load the next window for the extended selection"))
    return 1;
  DocumentSelection selection_after_forward;
  const std::size_t forward_view_start =
      session.viewport_text().find('\n') + 1;
  const Selection forward_view_selection = session.selection();
  if (!check(session.document_selection(&selection_after_forward) &&
                 selection_after_forward.anchor ==
                     selection_before_forward.anchor &&
                 selection_after_forward.cursor ==
                     selection_before_forward.cursor + forward_step &&
                 forward_view_selection.anchor == forward_view_start &&
                 forward_view_selection.cursor ==
                     forward_view_start + forward_step &&
                 session.selection_extends_past_viewport(),
             "retain the absolute anchor and expose the visible selected bytes"))
    return 1;
  std::string unsafe_partial_edit = session.viewport_text();
  unsafe_partial_edit.replace(forward_view_start, 4, "YYYY");
  if (!check(session.replace_view(unsafe_partial_edit,
                                  {forward_view_start + 4,
                                   forward_view_start + 4}) ==
                 RequestStatus::invalid_argument,
             "reject a partial edit of a selection extending offscreen"))
    return 1;

  const std::size_t third_window_start = forward_view_start;
  const std::string third_window = second_line(session.viewport_text());
  std::uint64_t third_window_source_offset = 0;
  if (!check(find_window_offset(third_window, &third_window_source_offset),
             "track the third window's source offset"))
    return 1;
  session.set_selection({third_window_start + 10,
                         third_window_start + 20});
  DocumentSelection selection_before_backward;
  if (!check(session.document_selection(&selection_before_backward),
             "track a reverse selection at the window start"))
    return 1;
  const std::uint64_t backward_boundary =
      selection_before_backward.cursor - 20;
  const std::size_t backward_offset = static_cast<std::size_t>(
      backward_boundary - physical_line_start);
  const std::size_t backward_step =
      previous_codepoint_length(long_line, backward_offset);
  if (!check(backward_step != 0 &&
                 session.navigate_line_window_edge(-1, true) ==
                     RequestStatus::queued,
             "extend a selection from inside the line to its previous window"))
    return 1;
  const bool backward_window_loaded = wait_for_update(session, [&] {
    return !session.viewport_pending() &&
           second_line(session.viewport_text()) != third_window;
  });
  const std::string backward_window = second_line(session.viewport_text());
  std::uint64_t backward_window_source_offset = 0;
  const bool backward_offset_found =
      find_window_offset(backward_window, &backward_window_source_offset);
  const bool backward_window_matches_source =
      backward_offset_found &&
      backward_window_source_offset <= long_line.size() &&
      backward_window.size() <=
          long_line.size() - backward_window_source_offset &&
      long_line.compare(static_cast<std::size_t>(backward_window_source_offset),
                        backward_window.size(), backward_window) == 0;
  const bool backward_window_has_no_gap =
      backward_offset_found &&
      backward_window_source_offset <= third_window_source_offset &&
      backward_window.size() >=
          third_window_source_offset - backward_window_source_offset;
  if (!check(backward_window_loaded && backward_window_matches_source &&
                 backward_window_has_no_gap,
             "load the previous window without a Unicode or byte gap")) {
    std::cerr << "  previous offset=" << backward_window_source_offset
              << " bytes=" << backward_window.size()
              << " next offset=" << third_window_source_offset << '\n';
    return 1;
  }
  DocumentSelection selection_after_backward;
  if (!check(session.document_selection(&selection_after_backward) &&
                 selection_after_backward.anchor ==
                     selection_before_backward.anchor &&
                 selection_after_backward.cursor ==
                     backward_boundary - backward_step &&
                 session.selection_extends_past_viewport(),
             "preserve the pointer anchor across a backward line-window edge"))
    return 1;

  const std::size_t next_row_start = session.viewport_text().find('\n') + 1;
  session.set_selection({next_row_start, next_row_start});
  if (!check(session.navigate_line_window(next_row_start, -1) ==
                 RequestStatus::queued,
             "navigate backward using a bounded overlap"))
    return 1;
  if (!check(wait_for_update(session, [&] {
               return !session.viewport_pending() &&
                      second_line(session.viewport_text()) != second_window;
             }),
             "materialize the preceding window"))
    return 1;
  const std::string previous_window = second_line(session.viewport_text());
  const std::size_t cursor = session.selection().cursor;
  if (!check(!previous_window.empty() &&
                 previous_window.size() <=
                     LargeDocumentSession::kMaximumEditableLineBytes &&
                 cursor >= next_row_start &&
                 cursor <= next_row_start + previous_window.size(),
             "backward navigation retains the same document cursor"))
    return 1;

  const std::string original_view = session.viewport_text();
  std::string edited = original_view;
  // Editing at the first visible byte must map to the current window's source
  // offset, not the beginning of the oversized physical line.
  std::size_t insertion = next_row_start;
  while (insertion < edited.size() &&
         (static_cast<unsigned char>(edited[insertion]) & 0xc0U) == 0x80U)
    ++insertion;
  edited.insert(insertion, "Z");
  if (!check(session.replace_view(edited, {insertion + 1, insertion + 1}) ==
                 RequestStatus::queued,
             "edit text inside the bounded long-line window"))
    return 1;
  bool edit_finished = false;
  bool edit_reported = false;
  SessionUpdate edit_update;
  const auto edit_deadline = std::chrono::steady_clock::now() + 15s;
  while (std::chrono::steady_clock::now() < edit_deadline) {
    SessionUpdate update;
    if (session.take_update(&update) && update.operation_finished) {
      edit_update = update;
      edit_reported = true;
    }
    if (!session.operation_pending() && !session.viewport_pending() &&
        session.dirty() && edit_reported && edit_update.operation_succeeded) {
      edit_finished = true;
      break;
    }
    (void)session.wait_for_update(10ms);
  }
  if (!edit_finished) {
    const auto progress = session.progress();
    std::cerr << "edit state: operation_pending=" << session.operation_pending()
              << " viewport_pending=" << session.viewport_pending()
              << " dirty=" << session.dirty()
              << " revision=" << session.revision()
              << " source_revision=" << progress.document_revision
              << " failed=" << progress.failed
              << " operation_reported=" << edit_reported
              << " operation_succeeded=" << edit_update.operation_succeeded
              << " edit_result=" << static_cast<int>(edit_update.edit_result)
              << " source_error=" << static_cast<int>(edit_update.source_error)
              << '\n';
  }
  if (!check(edit_finished, "complete the long-line edit"))
    return 1;
  std::string expected = edited;
  const std::size_t edited_row_end = expected.find('\n', next_row_start);
  std::string edited_window = expected.substr(
      next_row_start, edited_row_end - next_row_start);
  std::size_t retained_bytes = std::min<std::size_t>(
      edited_window.size(), LargeDocumentSession::kMaximumEditableLineBytes);
  while (retained_bytes > 0 && retained_bytes < edited_window.size() &&
         (static_cast<unsigned char>(edited_window[retained_bytes]) & 0xc0U) ==
             0x80U)
    --retained_bytes;
  expected.replace(next_row_start, edited_row_end - next_row_start,
                   edited_window.substr(0, retained_bytes));
  if (!check(session.viewport_text() == expected,
             "long-line edit returns the exact updated bounded viewport"))
    return 1;

  const auto wait_for_history = [&](CompletionKind operation,
                                    std::string_view expected_view) {
    bool operation_succeeded = false;
    const auto deadline = std::chrono::steady_clock::now() + 15s;
    while (std::chrono::steady_clock::now() < deadline) {
      SessionUpdate update;
      if (session.take_update(&update)) {
        if (update.source_failed) return false;
        if (update.operation_finished && update.operation == operation) {
          if (!update.operation_succeeded) return false;
          operation_succeeded = true;
        }
      }
      if (operation_succeeded && !session.operation_pending() &&
          !session.viewport_pending() &&
          session.viewport_text() == expected_view)
        return true;
      (void)session.wait_for_update(10ms);
    }
    return false;
  };
  if (!check(session.undo() == RequestStatus::queued,
             "queue undo for a windowed oversized-line edit"))
    return 1;
  const bool undo_view_restored =
      wait_for_history(CompletionKind::undo, original_view);
  const Selection undo_selection = session.selection();
  if (!undo_view_restored ||
      !session.line_window_active_at(next_row_start) ||
      undo_selection.anchor != insertion ||
      undo_selection.cursor != insertion) {
    std::cerr << "undo state: view_restored=" << undo_view_restored
              << " window_active="
              << session.line_window_active_at(next_row_start)
              << " anchor=" << undo_selection.anchor
              << " cursor=" << undo_selection.cursor
              << " reindex_bytes="
              << session.progress().last_edit_reindex_bytes
              << " expected=" << insertion << '\n';
  }
  if (!check(undo_view_restored &&
                 session.line_window_active_at(next_row_start) &&
                 undo_selection.anchor == insertion &&
                 undo_selection.cursor == insertion &&
                 session.progress().last_edit_reindex_bytes == 0,
             "undo restores caret without rescanning the oversized line"))
    return 1;
  if (!check(session.redo() == RequestStatus::queued,
             "queue redo for a windowed oversized-line edit"))
    return 1;
  if (!check(wait_for_history(CompletionKind::redo, expected) &&
                 session.line_window_active_at(next_row_start) &&
                 session.selection().anchor == insertion + 1 &&
                 session.selection().cursor == insertion + 1 &&
                 session.progress().last_edit_reindex_bytes == 0,
             "redo restores caret without rescanning the oversized line"))
    return 1;

  const std::string before_range_edit = session.viewport_text();
  const std::size_t range_view_start = before_range_edit.find('\n') + 1;
  const std::size_t range_view_end = before_range_edit.find('\n',
                                                           range_view_start);
  if (!check(range_view_start != 0 && range_view_end != std::string::npos &&
                 range_view_end > range_view_start + 32,
             "locate the active long-line window for range editing"))
    return 1;

  session.set_selection(session.selection());
  DocumentSelection caret_before_range_edit;
  if (!check(session.document_selection(&caret_before_range_edit) &&
                 caret_before_range_edit.cursor > physical_line_start,
             "map the edited caret to its absolute document position"))
    return 1;
  const std::size_t inserted_byte = static_cast<std::size_t>(
      caret_before_range_edit.cursor - physical_line_start - 1);
  std::string expected_long_line = long_line;
  expected_long_line.insert(inserted_byte, "Z");

  std::size_t range_anchor = range_view_start + 32;
  while (range_anchor < range_view_end &&
         (static_cast<unsigned char>(before_range_edit[range_anchor]) &
          0xc0U) == 0x80U)
    ++range_anchor;
  if (!check(range_anchor < range_view_end,
             "choose a UTF-8 boundary inside the visible window"))
    return 1;
  session.set_selection({range_anchor, range_view_end});
  DocumentSelection range_before;
  if (!check(session.document_selection(&range_before),
             "map the visible part of a long-line selection"))
    return 1;
  if (!check(session.navigate_line_window(range_view_end, 1, true) ==
                 RequestStatus::queued,
             "extend the selection across a long-line window boundary"))
    return 1;
  if (!check(wait_for_update(session, [&] {
               return !session.viewport_pending() &&
                      session.selection_extends_past_viewport();
             }),
             "load the offscreen portion of the selected range"))
    return 1;
  DocumentSelection offscreen_range;
  if (!check(session.document_selection(&offscreen_range) &&
                 offscreen_range.anchor == range_before.anchor &&
                 offscreen_range.cursor > range_before.cursor &&
                 session.progress().index_complete,
             "retain a complete indexed selection across the window edge"))
    return 1;

  const std::uint64_t range_begin =
      std::min(offscreen_range.anchor, offscreen_range.cursor);
  const std::uint64_t range_end =
      std::max(offscreen_range.anchor, offscreen_range.cursor);
  if (!check(range_begin >= physical_line_start &&
                 range_end <= physical_line_start + expected_long_line.size(),
             "keep the selected range within its physical long line"))
    return 1;
  expected_long_line.erase(
      static_cast<std::size_t>(range_begin - physical_line_start),
      static_cast<std::size_t>(range_end - range_begin));
  if (!check(session.replace_document_selection({}) == RequestStatus::queued,
             "delete a cross-window long-line selection"))
    return 1;

  bool range_edit_reported = false;
  bool range_edit_succeeded = false;
  const auto range_edit_deadline = std::chrono::steady_clock::now() + 15s;
  while (std::chrono::steady_clock::now() < range_edit_deadline) {
    SessionUpdate update;
    if (session.take_update(&update)) {
      if (update.source_failed) return 1;
      if (update.operation_finished &&
          update.operation == CompletionKind::edit) {
        range_edit_reported = true;
        range_edit_succeeded = update.operation_succeeded;
      }
    }
    if (range_edit_reported && range_edit_succeeded &&
        !session.operation_pending() && !session.viewport_pending())
      break;
    (void)session.wait_for_update(10ms);
  }
  const std::string range_edited_view = session.viewport_text();
  const std::size_t edited_row_start = range_edited_view.find('\n') + 1;
  const std::string edited_row = second_line(range_edited_view);
  DocumentSelection collapsed_selection;
  if (!check(range_edit_reported && range_edit_succeeded &&
                 !session.operation_pending() && !session.viewport_pending() &&
                 session.document_selection(&collapsed_selection) &&
                 collapsed_selection.anchor == range_begin &&
                 collapsed_selection.cursor == range_begin &&
                 session.line_window_active_at(edited_row_start) &&
                 expected_long_line
                     .substr(static_cast<std::size_t>(range_begin -
                                                      physical_line_start))
                     .starts_with(edited_row),
             "apply the range edit and keep its caret in the bounded window"))
    return 1;

  const std::string before_split_view = session.viewport_text();
  std::size_t split_view_row_start = before_split_view.find('\n') + 1;
  std::size_t split_view_row_end =
      before_split_view.find('\n', split_view_row_start);
  if (!check(split_view_row_start != 0 &&
                 split_view_row_end != std::string::npos &&
                 session.line_window_active_at(split_view_row_start),
             "locate the active long-line window for newline replacement"))
    return 1;
  for (int attempt = 0; attempt < 4; ++attempt) {
    session.set_selection({split_view_row_start, split_view_row_start});
    DocumentSelection window_start;
    if (!check(session.document_selection(&window_start),
               "map the active long-line window start"))
      return 1;
    if (window_start.cursor - physical_line_start >
        LargeDocumentSession::kMaximumEditableLineBytes + 64)
      break;

    const std::string old_window_view = session.viewport_text();
    session.set_selection({split_view_row_end, split_view_row_end});
    if (!check(session.navigate_line_window(split_view_row_end, 1) ==
                   RequestStatus::queued,
               "advance to a later long-line window before splitting"))
      return 1;
    if (!check(wait_for_update(session, [&] {
                 return !session.viewport_pending() &&
                        session.viewport_text() != old_window_view;
               }),
               "load a later window before splitting the long line"))
      return 1;
    const std::string later_window_view = session.viewport_text();
    split_view_row_start = later_window_view.find('\n') + 1;
    split_view_row_end = later_window_view.find('\n', split_view_row_start);
    if (!check(split_view_row_end != std::string::npos &&
                   session.line_window_active_at(split_view_row_start),
               "keep the later long-line window active"))
      return 1;
  }
  const std::string active_split_view = session.viewport_text();
  std::size_t split_anchor = split_view_row_start + 32;
  while (split_anchor < split_view_row_end &&
         (static_cast<unsigned char>(active_split_view[split_anchor]) &
          0xc0U) == 0x80U)
    ++split_anchor;
  if (!check(split_anchor < split_view_row_end,
             "choose a UTF-8 boundary for the newline selection"))
    return 1;
  session.set_selection({split_anchor, split_view_row_end});
  DocumentSelection visible_split_selection;
  if (!check(session.document_selection(&visible_split_selection) &&
                 session.navigate_line_window(split_view_row_end, 1, true) ==
                     RequestStatus::queued,
             "extend the newline selection across a window edge"))
    return 1;
  if (!check(wait_for_update(session, [&] {
               return !session.viewport_pending() &&
                      session.selection_extends_past_viewport();
             }),
             "load the offscreen newline selection range"))
    return 1;
  DocumentSelection split_selection;
  if (!check(session.document_selection(&split_selection) &&
                 split_selection.anchor == visible_split_selection.anchor &&
                 split_selection.cursor > visible_split_selection.cursor,
             "retain the absolute selection for newline replacement"))
    return 1;
  const std::uint64_t split_begin =
      std::min(split_selection.anchor, split_selection.cursor);
  const std::uint64_t split_end =
      std::max(split_selection.anchor, split_selection.cursor);
  if (!check(split_begin > physical_line_start &&
                 split_end < physical_line_start + expected_long_line.size() &&
                 split_begin - physical_line_start >
                     LargeDocumentSession::kMaximumEditableLineBytes &&
                 physical_line_start + expected_long_line.size() - split_end >
                     LargeDocumentSession::kMaximumEditableLineBytes,
             "keep both resulting rows larger than the viewport limit"))
    return 1;
  const std::size_t split_relative_begin =
      static_cast<std::size_t>(split_begin - physical_line_start);
  const std::size_t split_removed_bytes =
      static_cast<std::size_t>(split_end - split_begin);
  expected_long_line.replace(split_relative_begin, split_removed_bytes,
                             "\r\n");
  if (!check(session.replace_document_selection("\r\n") ==
                 RequestStatus::queued,
             "replace a cross-window range with a CRLF newline"))
    return 1;
  bool split_edit_reported = false;
  bool split_edit_succeeded = false;
  const auto split_edit_deadline = std::chrono::steady_clock::now() + 15s;
  while (std::chrono::steady_clock::now() < split_edit_deadline) {
    SessionUpdate update;
    if (session.take_update(&update)) {
      if (update.source_failed) return 1;
      if (update.operation_finished &&
          update.operation == CompletionKind::edit) {
        split_edit_reported = true;
        split_edit_succeeded = update.operation_succeeded;
      }
    }
    if (split_edit_reported && split_edit_succeeded &&
        !session.operation_pending() && !session.viewport_pending())
      break;
    (void)session.wait_for_update(10ms);
  }
  const std::string split_view = session.viewport_text();
  const std::size_t split_first_separator = split_view.find('\n');
  const std::size_t split_second_separator =
      split_first_separator == std::string::npos
          ? std::string::npos
          : split_view.find('\n', split_first_separator + 1);
  const std::size_t split_third_separator =
      split_second_separator == std::string::npos
          ? std::string::npos
          : split_view.find('\n', split_second_separator + 1);
  const std::size_t split_result_row_start =
      split_second_separator == std::string::npos
          ? std::string::npos
          : split_second_separator + 1;
  DocumentSelection split_caret;
  const bool has_split_caret = session.document_selection(&split_caret);
  const bool split_postconditions =
      split_edit_reported && split_edit_succeeded &&
      session.progress().line_count_exact &&
      session.progress().known_line_starts == 4 &&
      session.progress().last_edit_reindex_bytes == 0 &&
      split_result_row_start != std::string::npos &&
      split_third_separator != std::string::npos &&
      session.line_window_active_at(split_result_row_start) &&
      expected_long_line.substr(split_relative_begin + 2)
          .starts_with(third_line(split_view)) &&
      has_split_caret && split_caret.anchor == split_begin + 2 &&
      split_caret.cursor == split_begin + 2;
  if (!split_postconditions) {
    const auto progress = session.progress();
    std::cerr << "split state: reported=" << split_edit_reported
              << " succeeded=" << split_edit_succeeded
              << " lines=" << progress.known_line_starts
              << " exact=" << progress.line_count_exact
              << " reindex=" << progress.last_edit_reindex_bytes
              << " row_start=" << split_result_row_start
              << " active="
              << (split_result_row_start != std::string::npos &&
                  session.line_window_active_at(split_result_row_start))
              << " row3_prefix="
              << expected_long_line.substr(split_relative_begin + 2)
                     .starts_with(third_line(split_view))
              << " has_caret=" << has_split_caret
              << " caret=" << split_caret.anchor << ',' << split_caret.cursor
              << " expected=" << split_begin + 2 << '\n';
  }
  if (!check(split_postconditions,
             "split the long line and repair metadata without rescanning"))
    return 1;

  const auto wait_for_history_count = [&](CompletionKind operation,
                                          std::uint64_t expected_lines) {
    bool operation_succeeded = false;
    const auto deadline = std::chrono::steady_clock::now() + 15s;
    while (std::chrono::steady_clock::now() < deadline) {
      SessionUpdate update;
      if (session.take_update(&update)) {
        if (update.source_failed) return false;
        if (update.operation_finished && update.operation == operation) {
          if (!update.operation_succeeded) return false;
          operation_succeeded = true;
        }
      }
      if (operation_succeeded && !session.operation_pending() &&
          !session.viewport_pending() &&
          session.progress().known_line_starts == expected_lines)
        return true;
      (void)session.wait_for_update(10ms);
    }
    return false;
  };
  if (!check(session.undo() == RequestStatus::queued &&
                 wait_for_history_count(CompletionKind::undo, 3) &&
                 session.progress().last_edit_reindex_bytes == 0 &&
                 second_line(session.viewport_text()) == "\xe2\x80\xa6",
             "undo rejoins the oversized rows without rescanning"))
    return 1;
  if (!check(session.redo() == RequestStatus::queued &&
                 wait_for_history_count(CompletionKind::redo, 4) &&
                 session.progress().last_edit_reindex_bytes == 0,
             "redo splits the oversized row without rescanning"))
    return 1;

  const std::uint64_t short_merge_limit =
      split_relative_begin >
              2 * LargeDocumentSession::kMaximumEditableLineBytes
          ? split_relative_begin -
                2 * LargeDocumentSession::kMaximumEditableLineBytes
          : 0;
  std::string split_again_view = session.viewport_text();
  std::size_t split_again_row_start = split_again_view.find('\n') + 1;
  if (!check(split_again_row_start != 0,
             "locate the first oversized row after redo"))
    return 1;
  session.set_selection({split_again_row_start, split_again_row_start});
  if (!check(session.navigate_line_window(split_again_row_start, 0) ==
                 RequestStatus::queued,
             "reopen the first oversized row after redo"))
    return 1;
  if (!check(wait_for_update(session, [&] {
               return !session.viewport_pending() &&
                      session.line_window_active_at(split_again_row_start);
             }),
             "load the first oversized row after redo"))
    return 1;

  bool reached_short_merge_window = false;
  for (int attempt = 0; attempt < 5; ++attempt) {
    split_again_view = session.viewport_text();
    split_again_row_start = split_again_view.find('\n') + 1;
    const std::size_t row_end =
        split_again_view.find('\n', split_again_row_start);
    if (!check(row_end != std::string::npos,
               "locate the active row while preparing a short merge"))
      return 1;
    session.set_selection({split_again_row_start, split_again_row_start});
    DocumentSelection window_start;
    if (!check(session.document_selection(&window_start),
               "map the current window for the short merge"))
      return 1;
    if (window_start.cursor - physical_line_start >= short_merge_limit) {
      reached_short_merge_window = true;
      break;
    }

    const std::string old_window = split_again_view;
    session.set_selection({row_end, row_end});
    if (!check(session.navigate_line_window(row_end, 1) ==
                   RequestStatus::queued,
               "advance to the window before the short suffix"))
      return 1;
    if (!check(wait_for_update(session, [&] {
                 return !session.viewport_pending() &&
                        session.viewport_text() != old_window;
               }),
               "load the window before the short suffix"))
      return 1;
  }
  if (!check(reached_short_merge_window,
             "reach the window whose split leaves a short second row"))
    return 1;

  split_again_view = session.viewport_text();
  split_again_row_start = split_again_view.find('\n') + 1;
  std::size_t short_split_anchor = split_again_row_start + 32;
  const std::size_t short_split_view_end =
      split_again_view.find('\n', split_again_row_start);
  while (short_split_anchor < short_split_view_end &&
         (static_cast<unsigned char>(split_again_view[short_split_anchor]) &
          0xc0U) == 0x80U)
    ++short_split_anchor;
  if (!check(short_split_view_end != std::string::npos &&
                 short_split_anchor < short_split_view_end,
             "choose a UTF-8 boundary before the short suffix"))
    return 1;
  session.set_selection({short_split_anchor, short_split_view_end});
  DocumentSelection short_visible_selection;
  if (!check(session.document_selection(&short_visible_selection) &&
                 session.navigate_line_window(short_split_view_end, 1, true) ==
                     RequestStatus::queued,
             "extend a second selection across its window boundary"))
    return 1;
  if (!check(wait_for_update(session, [&] {
               return !session.viewport_pending() &&
                      session.selection_extends_past_viewport();
             }),
             "load the selection that leaves a short row"))
    return 1;
  DocumentSelection short_selection;
  if (!check(session.document_selection(&short_selection),
             "read the absolute short-row selection"))
    return 1;
  const std::uint64_t short_begin =
      std::min(short_selection.anchor, short_selection.cursor);
  const std::uint64_t short_end =
      std::max(short_selection.anchor, short_selection.cursor);
  if (!check(short_begin > physical_line_start &&
                 short_end < physical_line_start + split_relative_begin &&
                 short_begin - physical_line_start >
                     LargeDocumentSession::kMaximumEditableLineBytes &&
                 physical_line_start + split_relative_begin - short_end <
                     LargeDocumentSession::kMaximumEditableLineBytes,
             "make the second result short enough for the normal line index"))
    return 1;
  const std::size_t short_relative_begin =
      static_cast<std::size_t>(short_begin - physical_line_start);
  std::string expected_first_segment =
      expected_long_line.substr(0, split_relative_begin);
  expected_first_segment.replace(
      short_relative_begin,
      static_cast<std::size_t>(short_end - short_begin), "\n");
  if (!check(session.replace_document_selection("\n") ==
                 RequestStatus::queued,
             "split an oversized row with a short suffix"))
    return 1;
  bool short_split_reported = false;
  bool short_split_succeeded = false;
  const auto short_split_deadline = std::chrono::steady_clock::now() + 15s;
  while (std::chrono::steady_clock::now() < short_split_deadline) {
    SessionUpdate update;
    if (session.take_update(&update)) {
      if (update.source_failed) return 1;
      if (update.operation_finished &&
          update.operation == CompletionKind::edit) {
        short_split_reported = true;
        short_split_succeeded = update.operation_succeeded;
      }
    }
    if (short_split_reported && short_split_succeeded &&
        !session.operation_pending() && !session.viewport_pending())
      break;
    (void)session.wait_for_update(10ms);
  }
  const std::string short_split_view = session.viewport_text();
  if (!check(short_split_reported && short_split_succeeded &&
                 session.progress().known_line_starts == 5 &&
                 session.progress().last_edit_reindex_bytes == 0 &&
                 expected_first_segment
                     .substr(short_relative_begin + 1)
                     .starts_with(third_line(short_split_view)),
             "split with a short suffix without rescanning the source row"))
    return 1;
  const RequestStatus short_undo_status = session.undo();
  const bool short_undo_recovered =
      short_undo_status == RequestStatus::queued &&
      wait_for_history_count(CompletionKind::undo, 4);
  const auto short_undo_progress = session.progress();
  if (!short_undo_recovered ||
      short_undo_progress.last_edit_reindex_bytes != 0) {
    std::cerr << "short undo state: status="
              << static_cast<int>(short_undo_status)
              << " lines=" << short_undo_progress.known_line_starts
              << " exact=" << short_undo_progress.line_count_exact
              << " reindex="
              << short_undo_progress.last_edit_reindex_bytes
              << " failed=" << short_undo_progress.failed
              << " error=" << static_cast<int>(short_undo_progress.error)
              << " pending=" << session.operation_pending() << ','
              << session.viewport_pending() << '\n';
  }
  if (!check(short_undo_recovered &&
                 short_undo_progress.last_edit_reindex_bytes == 0,
             "undo merges a short row without rescanning the source row"))
    return 1;
  if (!check(session.redo() == RequestStatus::queued &&
                 wait_for_history_count(CompletionKind::redo, 5) &&
                 session.progress().last_edit_reindex_bytes == 0,
             "redo restores a split with a short row without rescanning"))
    return 1;

  const std::filesystem::path rtl_window_path =
      std::filesystem::path(argv[1]) / "large-document-rtl-window.txt";
  constexpr std::string_view hebrew_letter = "\xd7\x90";
  std::string rtl_line;
  for (std::size_t bytes = 0;
       bytes < LargeDocumentSource::kMaximumLineBytes;
       bytes += hebrew_letter.size())
    rtl_line.append(hebrew_letter);
  rtl_line.append(300 * 1024, 'a');
  {
    std::ofstream output(rtl_window_path, std::ios::binary | std::ios::trunc);
    output << rtl_line;
    if (!output.good()) return 1;
  }
  LargeDocumentSession rtl_window_session(rtl_window_path.string(), nullptr,
                                          nullptr);
  if (!check(rtl_window_session.start(), "start RTL line window session") ||
      !check(wait_for_update(rtl_window_session, [&] {
               return rtl_window_session.viewport_ready() &&
                      !rtl_window_session.viewport_pending() &&
                      rtl_window_session.progress().index_complete;
             }),
             "index the mixed-script long line and load its placeholder"))
    return 1;
  rtl_window_session.set_selection({0, 0});
  if (!check(rtl_window_session.navigate_line_window(0, 0) ==
                 RequestStatus::queued,
             "open the first RTL line window"))
    return 1;
  const bool first_mixed_window_ready = wait_for_update(
      rtl_window_session, [&] {
               return !rtl_window_session.viewport_pending() &&
                      rtl_window_session.viewport_text() != "\xe2\x80\xa6" &&
                      rtl_window_session.viewport_lines().size() == 1 &&
                      rtl_window_session.viewport_lines()[0]
                          .source_bidi_window_resolved;
             });
  if (!first_mixed_window_ready) {
    const auto &lines = rtl_window_session.viewport_lines();
    std::cerr << "mixed window state: pending="
              << rtl_window_session.viewport_pending()
              << " bidi_pending="
              << rtl_window_session.source_bidi_refinement_pending()
              << " lines=" << lines.size();
    if (!lines.empty())
      std::cerr << " windowed=" << lines[0].windowed
                << " byte_length=" << lines[0].byte_length
                << " window_offset=" << lines[0].window_offset
                << " complete_context="
                << lines[0].shaping_context_is_complete_paragraph
                << " summary="
                << static_cast<int>(lines[0].paragraph_summary.kind)
                << " bidi_resolved=" << lines[0].source_bidi_window_resolved
                << " bidi_cancelled="
                << lines[0].source_bidi_analysis_cancelled;
    std::cerr << '\n';
    std::cerr << "FAIL: load and resolve bidi for the first mixed-script window\n";
    return 1;
  }
  const auto &rtl_first_line = rtl_window_session.viewport_lines()[0];
  const auto last_first_run = std::max_element(
      rtl_first_line.source_bidi_visual_runs.begin(),
      rtl_first_line.source_bidi_visual_runs.end(),
      [](const auto &left, const auto &right) {
        return left.byte_end < right.byte_end;
      });
  if (!check(!rtl_first_line.source_bidi_visual_runs.empty() &&
                 rtl_first_line.source_bidi_has_following_level &&
                 ((rtl_first_line.source_bidi_following_resolved_level ^
                   last_first_run->resolved_level) &
                  1U) != 0,
             "retain opposite-direction metadata at the first clipped edge"))
    return 1;
  const std::size_t rtl_first_window_end =
      rtl_window_session.viewport_text().size();
  rtl_window_session.set_selection(
      {rtl_first_window_end, rtl_first_window_end},
      plainroot::editor::prototype::kCaretAffinityTrailing,
      plainroot::editor::prototype::kCaretAffinityTrailing);
  if (!check(rtl_window_session.navigate_line_window(
                 rtl_first_window_end, 1) == RequestStatus::queued,
             "advance to the next logical RTL line window") ||
      !check(wait_for_update(rtl_window_session, [&] {
               return !rtl_window_session.viewport_pending() &&
                      rtl_window_session.viewport_lines().size() == 1 &&
                      rtl_window_session.viewport_lines()[0].window_offset > 0 &&
                      rtl_window_session.viewport_lines()[0]
                          .source_bidi_window_resolved;
             }),
             "load and resolve bidi for the next logical RTL window"))
    return 1;
  const auto &rtl_second_line = rtl_window_session.viewport_lines()[0];
  const auto first_second_run = std::min_element(
      rtl_second_line.source_bidi_visual_runs.begin(),
      rtl_second_line.source_bidi_visual_runs.end(),
      [](const auto &left, const auto &right) {
        return left.byte_start < right.byte_start;
      });
  if (!check(!rtl_second_line.source_bidi_visual_runs.empty() &&
                 rtl_second_line.source_bidi_has_preceding_level &&
                 ((rtl_second_line.source_bidi_preceding_resolved_level ^
                   first_second_run->resolved_level) &
                  1U) != 0,
             "retain opposite-direction metadata at the second clipped edge"))
    return 1;
  if (!check(rtl_window_session.selection_cursor_affinity() ==
                 plainroot::editor::prototype::kCaretAffinityTrailing,
             "preserve the caret affinity across a forward RTL window swap"))
    return 1;
  const std::uint64_t rtl_second_window_offset =
      rtl_window_session.viewport_lines()[0].window_offset;
  rtl_window_session.set_selection(
      {0, 0}, plainroot::editor::prototype::kCaretAffinityTrailing,
      plainroot::editor::prototype::kCaretAffinityTrailing);
  if (!check(rtl_window_session.paragraph_is_rtl_at(0, false),
             "recognize the indexed RTL paragraph direction") ||
      !check(rtl_window_session.navigate_line_window_horizontal(
                 0, true, false) == RequestStatus::queued,
             "visual Right requests the previous logical RTL window") ||
      !check(wait_for_update(rtl_window_session, [&] {
               return !rtl_window_session.viewport_pending() &&
                      rtl_window_session.viewport_lines().size() == 1 &&
                      rtl_window_session.viewport_lines()[0].window_offset <
                          rtl_second_window_offset &&
                      rtl_window_session.viewport_lines()[0]
                          .source_bidi_window_resolved;
             }),
             "load the previous mixed-script RTL line window"))
    return 1;
  if (!check(rtl_window_session.selection_cursor_affinity() ==
                 plainroot::editor::prototype::kCaretAffinityTrailing,
             "preserve the caret affinity across a backward RTL window swap"))
    return 1;
  rtl_window_session.stop();

  session.stop();
  return 0;
}
