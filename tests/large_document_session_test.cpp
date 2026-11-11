#include "large_document_session_prototype.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>

namespace {

using namespace std::chrono_literals;
using plainroot::editor::prototype::LargeDocumentSource;
using plainroot::editor::prototype::LargeDocumentSession;
using plainroot::editor::prototype::SessionUpdate;
using plainroot::editor::prototype::CompletionKind;

bool wait_until(LargeDocumentSession &session,
                const std::function<bool()> &predicate) {
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (std::chrono::steady_clock::now() < deadline) {
    SessionUpdate update;
    if (session.take_update(&update) && update.source_failed) return false;
    if (predicate()) return true;
    (void)session.wait_for_update(10ms);
  }
  return predicate();
}

bool write_normal_fixture(const std::filesystem::path &path) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return false;
  for (std::size_t line = 0; line < 100; ++line) {
    output << "row " << std::setw(3) << std::setfill('0') << line
           << " contents\n";
  }
  return output.good();
}

bool write_viewport_budget_fixture(const std::filesystem::path &path,
                                  std::string *expected) {
  if (expected == nullptr) return false;
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return false;
  expected->clear();
  for (std::size_t line = 0;
       line < LargeDocumentSession::kViewportLines + 8; ++line) {
    const std::string text(LargeDocumentSession::kMaximumEditableLineBytes,
                           static_cast<char>('a' + line));
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    expected->append(text);
    if (line + 1 < LargeDocumentSession::kViewportLines + 8) {
      output.put('\n');
      expected->push_back('\n');
    }
  }
  return output.good();
}

bool write_response_budget_fixture(const std::filesystem::path &path) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return false;
  const std::string row(512 * 1024, 'q');
  for (std::size_t line = 0; line < LargeDocumentSession::kViewportLines;
       ++line) {
    output.write(row.data(), static_cast<std::streamsize>(row.size()));
    if (line + 1 < LargeDocumentSession::kViewportLines) output.put('\n');
  }
  return output.good();
}

bool write_long_line_fixture(const std::filesystem::path &path,
                             std::string *long_line) {
  if (long_line == nullptr) return false;
  long_line->clear();
  long_line->reserve(LargeDocumentSession::kMaximumEditableLineBytes);
  for (std::size_t index = 0;
       index < LargeDocumentSession::kMaximumEditableLineBytes; ++index)
    long_line->push_back(static_cast<char>('A' + index % 26));
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output.write(long_line->data(), static_cast<std::streamsize>(long_line->size()));
  output.put('\n');
  for (std::size_t index = 0; index < 24; ++index)
    output << "following row " << index << '\n';
  return output.good();
}

bool write_utf8_long_line_fixture(const std::filesystem::path &path,
                                  std::string *long_line) {
  if (long_line == nullptr) return false;
  *long_line = "x";
  for (std::size_t index = 0; index < 2048; ++index)
    long_line->append("\xf0\x9f\x8c\x8d");
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output.write(long_line->data(),
               static_cast<std::streamsize>(long_line->size()));
  output << "\nfollowing row\n";
  return output.good();
}

bool valid_utf8(std::string_view text) {
  for (std::size_t index = 0; index < text.size();) {
    const auto lead = static_cast<unsigned char>(text[index]);
    if (lead < 0x80U) {
      ++index;
      continue;
    }
    std::size_t continuation_count = 0;
    if (lead >= 0xc2U && lead <= 0xdfU)
      continuation_count = 1;
    else if (lead >= 0xe0U && lead <= 0xefU)
      continuation_count = 2;
    else if (lead >= 0xf0U && lead <= 0xf4U)
      continuation_count = 3;
    else
      return false;
    if (continuation_count > text.size() - index - 1) return false;
    for (std::size_t offset = 1; offset <= continuation_count; ++offset)
      if ((static_cast<unsigned char>(text[index + offset]) & 0xc0U) != 0x80U)
        return false;
    const auto second = static_cast<unsigned char>(text[index + 1]);
    if ((lead == 0xe0U && second < 0xa0U) ||
        (lead == 0xedU && second >= 0xa0U) ||
        (lead == 0xf0U && second < 0x90U) ||
        (lead == 0xf4U && second >= 0x90U))
      return false;
    index += continuation_count + 1;
  }
  return true;
}

bool write_text(const std::filesystem::path &path, std::string_view text) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output.write(text.data(), static_cast<std::streamsize>(text.size()));
  return output.good();
}

bool read_text(const std::filesystem::path &path, std::string *text) {
  if (text == nullptr) return false;
  std::ifstream input(path, std::ios::binary);
  *text = std::string(std::istreambuf_iterator<char>(input),
                      std::istreambuf_iterator<char>());
  return input.is_open() && !input.bad();
}

bool files_equal(const std::filesystem::path &left_path,
                 const std::filesystem::path &right_path) {
  std::ifstream left(left_path, std::ios::binary);
  std::ifstream right(right_path, std::ios::binary);
  if (!left || !right) return false;
  std::array<char, 64 * 1024> left_buffer{};
  std::array<char, 64 * 1024> right_buffer{};
  while (true) {
    left.read(left_buffer.data(),
              static_cast<std::streamsize>(left_buffer.size()));
    right.read(right_buffer.data(),
               static_cast<std::streamsize>(right_buffer.size()));
    const auto left_count = left.gcount();
    const auto right_count = right.gcount();
    if (left_count != right_count ||
        !std::equal(left_buffer.begin(),
                    left_buffer.begin() + left_count,
                    right_buffer.begin()))
      return false;
    if (left_count == 0) return left.eof() && right.eof();
    if (left.bad() || right.bad()) return false;
  }
}

bool wait_for_save(LargeDocumentSession &session, SessionUpdate *result) {
  if (result == nullptr) return false;
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (std::chrono::steady_clock::now() < deadline) {
    SessionUpdate update;
    if (session.take_update(&update)) {
      if (update.save_finished) {
        *result = update;
        return true;
      }
      if (update.source_failed) {
        *result = update;
        return false;
      }
    }
    (void)session.wait_for_update(10ms);
  }
  return false;
}

bool wait_for_viewport(LargeDocumentSession &session, SessionUpdate *result) {
  if (result == nullptr) return false;
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (std::chrono::steady_clock::now() < deadline) {
    SessionUpdate update;
    if (session.take_update(&update)) {
      if (update.source_failed) {
        *result = update;
        return false;
      }
      if (update.viewport_changed) {
        *result = update;
        return true;
      }
    }
    (void)session.wait_for_update(10ms);
  }
  return false;
}

bool wait_for_find(LargeDocumentSession &session, SessionUpdate *result) {
  if (result == nullptr) return false;
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (std::chrono::steady_clock::now() < deadline) {
    SessionUpdate update;
    if (session.take_update(&update)) {
      if (update.find_finished) {
        *result = update;
        return true;
      }
      if (update.source_failed) {
        *result = update;
        return false;
      }
    }
    (void)session.wait_for_update(10ms);
  }
  return false;
}

bool wait_for_operation(LargeDocumentSession &session,
                        CompletionKind operation, SessionUpdate *result) {
  if (result == nullptr) return false;
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (std::chrono::steady_clock::now() < deadline) {
    SessionUpdate update;
    if (session.take_update(&update)) {
      if (update.operation_finished && update.operation == operation) {
        *result = update;
        return true;
      }
      if (update.source_failed) {
        *result = update;
        return false;
      }
    }
    (void)session.wait_for_update(10ms);
  }
  return false;
}

bool write_oversized_fixture(const std::filesystem::path &path) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return false;
  constexpr std::size_t oversized_bytes = 2 * 1024 * 1024;
  const std::string chunk(64 * 1024, 'x');
  output << "leading row 0\n";
  for (std::size_t written = 0; written < oversized_bytes;
       written += chunk.size())
    output.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
  output << '\n';
  for (std::size_t line = 0; line < 100; ++line)
    output << "following row " << line << '\n';
  return output.good();
}

bool write_early_oversized_fixture(const std::filesystem::path &path,
                                   std::uint64_t *line_bytes) {
  if (line_bytes == nullptr) return false;
  constexpr std::uint64_t oversized_bytes = 16 * 1024 * 1024;
  const std::string chunk(64 * 1024, 'x');
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return false;
  output << "first row\n";
  for (std::uint64_t written = 0; written < oversized_bytes;
       written += chunk.size())
    output.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
  output << "\nfollowing row\n";
  *line_bytes = oversized_bytes;
  return output.good();
}

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::cerr << "usage: large-document-session-test BUILD_DIR\n";
    return 2;
  }
  const std::filesystem::path build_dir(argv[1]);
  const auto normal_path = build_dir / "large-document-session.txt";
  const auto short_document_path =
      build_dir / "large-document-session-short.txt";
  const auto grapheme_vertical_path =
      build_dir / "large-document-session-grapheme-vertical.txt";
  const auto search_path = build_dir / "large-document-session-search.txt";
  const auto oversized_path =
      build_dir / "large-document-session-oversized.txt";
  const auto source_change_path =
      build_dir / "large-document-session-source-change.txt";
  const auto source_revert_path =
      build_dir / "large-document-session-source-revert.txt";
  const auto viewport_budget_path =
      build_dir / "large-document-session-viewport-budget.txt";
  const auto response_budget_path =
      build_dir / "large-document-session-response-budget.txt";
  const auto early_oversized_path =
      build_dir / "large-document-session-early-oversized.txt";
  const auto long_line_path = build_dir / "large-document-session-long-line.txt";
  const auto long_line_save_path =
      build_dir / "large-document-session-long-line-saved.txt";
  const auto utf8_long_line_path =
      build_dir / "large-document-session-utf8-long-line.txt";
  const auto utf8_long_line_save_path =
      build_dir / "large-document-session-utf8-long-line-saved.txt";
  const auto revert_path = build_dir / "large-document-session-revert.txt";
  const auto arena_growth_path =
      build_dir / "large-document-session-arena-growth.txt";
  const auto select_all_save_path =
      build_dir / "large-document-session-select-all-saved.txt";
  const auto select_all_large_save_path =
      build_dir / "large-document-session-select-all-large-saved.txt";
  const auto page_selection_save_path =
      build_dir / "large-document-session-page-selection-saved.txt";
  std::string viewport_budget_expected;
  std::string long_line;
  std::string utf8_long_line;
  std::uint64_t early_oversized_bytes = 0;
  if (!write_normal_fixture(normal_path) ||
      !write_text(short_document_path, "before\nmiddle\nafter\nlast") ||
      !write_text(grapheme_vertical_path, "A\ne\xcc\x81" "b") ||
      !write_normal_fixture(search_path) ||
      !write_oversized_fixture(oversized_path) ||
      !write_normal_fixture(source_change_path) ||
      !write_normal_fixture(source_revert_path) ||
      !write_viewport_budget_fixture(viewport_budget_path,
                                     &viewport_budget_expected) ||
      !write_response_budget_fixture(response_budget_path) ||
      !write_normal_fixture(revert_path) ||
      !write_early_oversized_fixture(early_oversized_path,
                                     &early_oversized_bytes) ||
      !write_long_line_fixture(long_line_path, &long_line) ||
      !write_utf8_long_line_fixture(utf8_long_line_path, &utf8_long_line) ||
      !write_text(arena_growth_path, "")) {
    std::cerr << "unable to create session fixtures\n";
    return 1;
  }

  {
    LargeDocumentSession session(short_document_path.string(), nullptr, nullptr);
    if (!session.start() ||
        !wait_until(session, [&session] {
          return session.progress().index_complete &&
                 session.viewport_ready() && !session.viewport_pending();
        }) ||
        session.first_line() != 1 ||
        session.viewport_text() != "before\nmiddle\nafter\nlast") {
      std::cerr << "short document did not settle after exact line indexing\n";
      return 1;
    }
  }

  {
    LargeDocumentSession session(grapheme_vertical_path.string(), nullptr,
                                 nullptr);
    if (!session.start() ||
        !wait_until(session, [&session] {
          return session.progress().index_complete &&
                 session.viewport_ready() && !session.viewport_pending();
        })) {
      std::cerr << "grapheme vertical-navigation fixture did not open\n";
      return 1;
    }
    session.set_selection({1, 1});
    SessionUpdate moved;
    if (session.extend_selection_lines(1) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_for_viewport(session, &moved) || session.first_line() != 1) {
      std::cerr << "vertical selection did not settle on the grapheme row\n";
      return 1;
    }
    plainroot::editor::prototype::DocumentSelection selection;
    if (!session.document_selection(&selection) || selection.anchor != 1 ||
        selection.cursor != 2 || session.selection().cursor != 2) {
      std::cerr << "vertical selection landed inside a combining grapheme\n";
      return 1;
    }
  }

  {
    LargeDocumentSession session(arena_growth_path.string(), nullptr, nullptr);
    if (!session.start() ||
        !wait_until(session, [&session] { return session.viewport_ready(); })) {
      std::cerr << "edit-arena growth fixture did not open\n";
      return 1;
    }
    constexpr std::size_t kTypedCharacters = 700;
    for (std::size_t index = 0; index < kTypedCharacters; ++index) {
      const std::string next_text = session.viewport_text() + 'x';
      const auto status = session.replace_view(
          next_text, {next_text.size(), next_text.size()});
      if (status != plainroot::editor::prototype::RequestStatus::queued ||
          !wait_until(session, [&session, &next_text] {
            return session.viewport_text() == next_text &&
                   !session.operation_pending();
          })) {
        std::cerr << "incremental typing stopped at character " << index
                  << " (status=" << static_cast<int>(status)
                  << ", text-size=" << session.viewport_text().size()
                  << ", operation-pending=" << session.operation_pending()
                  << ", source-failed=" << session.progress().failed
                  << ", source-error="
                  << static_cast<int>(session.progress().error) << ")\n";
        return 1;
      }
    }
    const auto profile = session.memory_profile();
    if (profile.inserted_text_capacity_bytes <= kTypedCharacters ||
        profile.inserted_text_capacity_bytes >= 2 * kTypedCharacters) {
      std::cerr << "edit arena did not retain geometric capacity: size="
                << session.viewport_text().size()
                << " capacity=" << profile.inserted_text_capacity_bytes
                << '\n';
      return 1;
    }
  }

  {
    LargeDocumentSession session(search_path.string(), nullptr, nullptr);
    if (!session.start() ||
        !wait_until(session, [&session] {
          return std::count(session.viewport_text().begin(),
                            session.viewport_text().end(), '\n') == 15;
        }) ||
        session.find_next("contents", 0) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !session.search_pending()) {
      std::cerr << "large-document asynchronous find was not queued\n";
      return 1;
    }
    SessionUpdate found;
    if (!wait_for_find(session, &found) || !found.find_found ||
        found.find_match_not_displayable || session.search_pending()) {
      std::cerr << "large-document find did not finish with a selectable match\n";
      return 1;
    }
    const auto selection = session.selection();
    if (selection.cursor - selection.anchor != std::string_view("contents").size() ||
        std::string_view(session.viewport_text()).substr(
            selection.anchor, selection.cursor - selection.anchor) !=
            "contents") {
      std::cerr << "large-document find did not select its visible match\n";
      return 1;
    }
    const auto selection_before_miss = session.selection();
    if (session.find_next("not present", selection.cursor) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_for_find(session, &found) || found.find_found ||
        found.find_match_not_displayable ||
        found.source_error != plainroot::editor::prototype::SourceError::none ||
        session.selection().anchor != selection_before_miss.anchor ||
        session.selection().cursor != selection_before_miss.cursor) {
      std::cerr << "large-document no-match completion was not reported cleanly\n";
      return 1;
    }

    const auto current_selection = session.selection();
    const std::size_t replace_begin =
        std::min(current_selection.anchor, current_selection.cursor);
    const std::size_t replace_end =
        std::max(current_selection.anchor, current_selection.cursor);
    std::string replaced_view = session.viewport_text();
    if (replace_end > replaced_view.size() ||
        replaced_view.substr(replace_begin, replace_end - replace_begin) !=
            "contents") {
      std::cerr << "large-document replacement selection is not the match\n";
      return 1;
    }
    replaced_view.replace(replace_begin, replace_end - replace_begin, "body");
    if (session.replace_view(replaced_view,
                             {replace_begin + 4, replace_begin + 4}) !=
            plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "large-document replacement was not queued\n";
      return 1;
    }
    SessionUpdate replaced;
    if (!wait_for_operation(session, CompletionKind::edit, &replaced) ||
        !replaced.operation_succeeded) {
      std::cerr << "large-document replacement edit did not complete\n";
      return 1;
    }
    if (!replaced.viewport_changed) {
      SessionUpdate refreshed;
      if (!wait_for_viewport(session, &refreshed)) {
        std::cerr << "large-document replacement viewport did not refresh\n";
        return 1;
      }
    }
    if (session.viewport_text().find("row 000 body") == std::string::npos ||
        session.selection().anchor != replace_begin + 4 ||
        session.selection().cursor != replace_begin + 4) {
      std::cerr << "large-document replacement text or caret is incorrect\n";
      return 1;
    }
  }

  {
    LargeDocumentSession session(normal_path.string(), nullptr, nullptr);
    if (!session.start() ||
        !wait_until(session, [&session] { return session.viewport_ready(); })) {
      std::cerr << "navigation session did not load its first viewport\n";
      return 1;
    }

    constexpr std::size_t row_bytes =
        std::string_view("row 000 contents").size();
    const std::size_t document_cursor = 4 * (row_bytes + 1) + 2;
    session.set_selection({document_cursor, document_cursor});
    SessionUpdate navigated;
    if (session.navigate_lines(3) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_for_viewport(session, &navigated) ||
        session.first_line() != 4 ||
        session.selection().anchor != row_bytes + 1 + 2 ||
        session.selection().cursor != row_bytes + 1 + 2) {
      std::cerr << "navigation session did not load the scrolled viewport\n";
      return 1;
    }
    if (session.navigate_to_line(20) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_for_viewport(session, &navigated) ||
        session.first_line() != 20 || session.selection().anchor != 0 ||
        session.selection().cursor != 0) {
      std::cerr << "go-to-line did not place the cursor at the viewport start\n";
      return 1;
    }
  }

  {
    std::string expected;
    std::error_code remove_error;
    std::filesystem::remove(page_selection_save_path, remove_error);
    if (!read_text(normal_path, &expected)) {
      std::cerr << "unable to read the page-selection fixture\n";
      return 1;
    }
    LargeDocumentSession session(normal_path.string(), nullptr, nullptr);
    if (!session.start() ||
        !wait_until(session, [&session] {
          return session.progress().index_complete &&
                 session.viewport_ready() && !session.viewport_pending();
        })) {
      std::cerr << "page-selection session did not finish indexing\n";
      return 1;
    }

    constexpr std::size_t row_bytes =
        std::string_view("row 000 contents").size();
    const std::size_t anchor = 4 * (row_bytes + 1) + 2;
    const std::size_t cursor = 19 * (row_bytes + 1) + 2;

    SessionUpdate selected;
    const std::size_t bottom_row_cursor =
        15 * (row_bytes + 1) + 2;
    session.set_selection({bottom_row_cursor, bottom_row_cursor});
    if (session.extend_selection_lines(1) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_for_viewport(session, &selected) || session.first_line() != 2) {
      std::cerr << "one-line selection did not cross the viewport edge\n";
      return 1;
    }
    plainroot::editor::prototype::DocumentSelection pointer_selection;
    const std::size_t next_row_cursor = 16 * (row_bytes + 1) + 2;
    if (!session.document_selection(&pointer_selection) ||
        pointer_selection.anchor != bottom_row_cursor ||
        pointer_selection.cursor != next_row_cursor) {
      std::cerr << "one-line selection lost its absolute document offsets\n";
      return 1;
    }
    if (session.extend_selection_lines(-1) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_for_viewport(session, &selected) || session.first_line() != 1 ||
        !session.document_selection(&pointer_selection) ||
        pointer_selection.anchor != bottom_row_cursor ||
        pointer_selection.cursor != bottom_row_cursor) {
      std::cerr << "reverse one-line selection did not restore its endpoint\n";
      return 1;
    }

    session.set_selection({anchor, anchor});
    if (session.extend_selection_lines(15) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_for_viewport(session, &selected) || session.first_line() != 16 ||
        !session.selection_extends_past_viewport()) {
      std::cerr << "page selection did not extend across physical lines\n";
      return 1;
    }
    plainroot::editor::prototype::DocumentSelection document_selection;
    if (!session.document_selection(&document_selection) ||
        document_selection.anchor != anchor ||
        document_selection.cursor != cursor) {
      std::cerr << "page selection did not preserve absolute byte offsets\n";
      return 1;
    }

    const std::string replacement = "X";
    std::string expected_after_edit = expected;
    expected_after_edit.replace(anchor, cursor - anchor, replacement);
    if (session.replace_document_selection(replacement) !=
        plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "cross-line document selection was not editable\n";
      return 1;
    }
    SessionUpdate edited;
    if (!wait_for_operation(session, CompletionKind::edit, &edited) ||
        !edited.operation_succeeded ||
        session.save_as(page_selection_save_path.string()) !=
            plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "cross-line selection replacement did not complete\n";
      return 1;
    }
    SessionUpdate saved;
    std::string actual;
    if (!wait_for_save(session, &saved) || !saved.operation_succeeded ||
        !read_text(page_selection_save_path, &actual) ||
        actual != expected_after_edit) {
      std::cerr << "cross-line selection replacement changed wrong bytes\n";
      return 1;
    }
    std::filesystem::remove(page_selection_save_path, remove_error);
  }

  {
    LargeDocumentSession session(revert_path.string(), nullptr, nullptr);
    if (!session.start() ||
        !wait_until(session, [&session] {
          return session.viewport_text().starts_with("row 000 contents\n");
        })) {
      std::cerr << "revert session did not load its initial viewport\n";
      return 1;
    }

    std::string edited = session.viewport_text();
    edited.replace(0, 7, "EDIT 00");
    if (session.replace_view(edited, {7, 7}) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_until(session, [&session] {
          return session.dirty() &&
                 session.viewport_text().starts_with("EDIT 00 contents\n");
        }) ||
        session.revert() !=
            plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "large-document revert was not accepted after an edit\n";
      return 1;
    }
    SessionUpdate reverted;
    if (!wait_for_operation(session, CompletionKind::revert, &reverted) ||
        !reverted.operation_succeeded ||
        !wait_until(session, [&session] {
          return !session.dirty() &&
                 session.viewport_text().starts_with("row 000 contents\n");
        })) {
      std::cerr << "large-document revert did not restore the opened bytes\n";
      return 1;
    }

    edited = session.viewport_text();
    edited.replace(0, 7, "SAVED 0");
    if (session.replace_view(edited, {7, 7}) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_until(session, [&session] {
          return session.dirty() &&
                 session.viewport_text().starts_with("SAVED 0 contents\n");
        }) ||
        session.save_as(revert_path.string()) !=
            plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "large-document checkpoint save was not accepted\n";
      return 1;
    }
    SessionUpdate saved;
    if (!wait_for_save(session, &saved) || !saved.operation_succeeded ||
        session.dirty()) {
      std::cerr << "large-document checkpoint save did not complete\n";
      return 1;
    }

    edited = session.viewport_text();
    const auto contents = edited.find("contents");
    if (contents == std::string::npos) {
      std::cerr << "saved checkpoint viewport lost its text\n";
      return 1;
    }
    edited.replace(contents, 8, "CHANGED!");
    if (session.replace_view(edited, {contents + 8, contents + 8}) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_until(session, [&session] {
          return session.dirty() &&
                 session.viewport_text().find("CHANGED!") != std::string::npos;
        }) ||
        session.revert() !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_for_operation(session, CompletionKind::revert, &reverted) ||
        !reverted.operation_succeeded ||
        !wait_until(session, [&session] {
          return !session.dirty() &&
                 session.viewport_text().starts_with("SAVED 0 contents\n");
        })) {
      std::cerr << "large-document revert did not restore the last save\n";
      return 1;
    }
    std::string disk_text;
    if (!read_text(revert_path, &disk_text) ||
        disk_text.find("SAVED 0 contents\n") != 0) {
      std::cerr << "reverting changed the saved file on disk\n";
      return 1;
    }
  }

  {
    LargeDocumentSource source(early_oversized_path.string(), nullptr, nullptr);
    if (!source.start()) {
      std::cerr << "early oversized-row source did not start\n";
      return 1;
    }
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    auto progress = source.progress();
    while (std::chrono::steady_clock::now() < deadline &&
           (progress.indexed_line_starts < 2 || progress.index_complete)) {
      std::this_thread::yield();
      progress = source.progress();
    }
    const std::uint64_t oversized_row_start =
        std::string_view("first row\n").size();
    if (progress.indexed_line_starts < 2 || progress.index_complete ||
        progress.bytes_scanned <=
            oversized_row_start + LargeDocumentSource::kMaximumLineBytes ||
        progress.bytes_scanned >=
            oversized_row_start + early_oversized_bytes) {
      std::cerr << "did not catch indexing inside the oversized row\n";
      return 1;
    }
    std::uint64_t request_id = 0;
    if (source.request_lines(2, 1, progress.document_revision, &request_id) !=
        plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "early oversized-row viewport request was not queued\n";
      return 1;
    }
    plainroot::editor::prototype::ViewCompletion completion;
    bool completed = false;
    const auto request_deadline = std::chrono::steady_clock::now() + 10s;
    while (std::chrono::steady_clock::now() < request_deadline) {
      if (source.take_completion(&completion)) {
        completed = completion.request_id == request_id;
        break;
      }
      (void)source.wait_for_completion(5ms);
    }
    const auto early_progress = source.progress();
    if (!completed || completion.error !=
                          plainroot::editor::prototype::SourceError::none ||
        completion.lines.size() != 1 || !completion.lines.front().oversized ||
        completion.lines.front().line_number != 2 ||
        completion.lines.front().document_byte_offset != oversized_row_start ||
        completion.lines.front().byte_length != 0 ||
        completion.range_complete ||
        early_progress.bytes_scanned >=
            oversized_row_start + early_oversized_bytes) {
      std::cerr << "early oversized-row request did not return a prompt placeholder"
                << " completed=" << completed
                << " error=" << static_cast<int>(completion.error)
                << " rows=" << completion.lines.size()
                << " bytes=" << (completion.lines.empty()
                                      ? 0
                                      : completion.lines.front().byte_length)
                << " scanned=" << early_progress.bytes_scanned << '\n';
      return 1;
    }
    if (!source.wait_for_index(10s)) {
      std::cerr << "oversized-row index did not complete after placeholder"
                << '\n';
      return 1;
    }
    progress = source.progress();
    if (source.request_lines(2, 1, progress.document_revision, &request_id) !=
        plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "indexed oversized-row viewport request was not queued\n";
      return 1;
    }
    completed = false;
    const auto indexed_request_deadline =
        std::chrono::steady_clock::now() + 10s;
    while (std::chrono::steady_clock::now() < indexed_request_deadline) {
      if (source.take_completion(&completion)) {
        completed = completion.request_id == request_id;
        break;
      }
      (void)source.wait_for_completion(5ms);
    }
    if (!completed || completion.error !=
                          plainroot::editor::prototype::SourceError::none ||
        completion.lines.size() != 1 || !completion.lines.front().oversized ||
        completion.lines.front().line_number != 2 ||
        completion.lines.front().document_byte_offset != oversized_row_start ||
        completion.lines.front().byte_length != early_oversized_bytes) {
      std::cerr << "indexed oversized-row request lost its complete byte range"
                << " completed=" << completed
                << " error=" << static_cast<int>(completion.error)
                << " rows=" << completion.lines.size()
                << " bytes=" << (completion.lines.empty()
                                      ? 0
                                      : completion.lines.front().byte_length)
                << " expected=" << early_oversized_bytes << '\n';
      return 1;
    }
  }

  bool passed = false;
  {
    LargeDocumentSession session(normal_path.string(), nullptr, nullptr);
    if (!session.start() ||
        !wait_until(session, [&session] {
          return std::count(session.viewport_text().begin(),
                            session.viewport_text().end(), '\n') == 15;
        })) {
      std::cerr << "session did not assemble the 16-row viewport\n";
      return 1;
    }
    const std::string before = session.viewport_text();
    const auto start = before.find("row 000");
    if (start == std::string::npos) {
      std::cerr << "viewport did not retain the first source row\n";
      return 1;
    }
    std::string edited = before;
    edited.replace(start, 7, "ROW 000");
    if (session.replace_view(edited, {start + 7, start + 7}) !=
        plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "viewport edit was not mapped to the source document\n";
      return 1;
    }
    SessionUpdate edit_view;
    if (!wait_for_viewport(session, &edit_view) || !session.dirty() ||
        !session.viewport_text().starts_with("ROW 000") ||
        !edit_view.viewport_matches_submitted_edit) {
      std::cerr << "committed edit did not preserve the submitted viewport\n";
      return 1;
    }

    std::string expected;
    if (!read_text(normal_path, &expected)) {
      std::cerr << "could not read the original save fixture\n";
      return 1;
    }
    expected.replace(expected.find("row 000"), 7, "ROW 000");
    if (session.save_as(normal_path.string()) !=
            plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "same-path save was not queued\n";
      return 1;
    }
    SessionUpdate save_update;
    if (!wait_for_save(session, &save_update) ||
        !save_update.operation_succeeded || save_update.save_conflict ||
        session.dirty()) {
      std::cerr << "unchanged same-path save was rejected\n";
      return 1;
    }

    std::string edited_again = session.viewport_text();
    const auto contents = edited_again.find("contents");
    if (contents == std::string::npos) {
      std::cerr << "saved viewport lost its editable text\n";
      return 1;
    }
    edited_again.replace(contents, 8, "CHANGED");
    if (session.replace_view(edited_again, {contents + 7, contents + 7}) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_until(session, [&session] {
          return session.dirty() &&
                 session.viewport_text().find("CHANGED") != std::string::npos;
        })) {
      std::cerr << "post-save edit was not applied\n";
      return 1;
    }
    const auto expected_contents = expected.find("contents");
    if (expected_contents == std::string::npos) {
      std::cerr << "expected save snapshot lost its editable text\n";
      return 1;
    }
    expected.replace(expected_contents, 8, "CHANGED");

    const auto replacement_path = build_dir / "large-document-external.txt";
    constexpr std::string_view external_contents = "external replacement\n";
    std::error_code rename_error;
    if (!write_text(replacement_path, external_contents)) {
      std::cerr << "could not create external replacement fixture\n";
      return 1;
    }
    std::filesystem::rename(replacement_path, normal_path, rename_error);
    if (rename_error ||
        session.save_as(normal_path.string()) !=
            plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "replacement conflict save was not queued\n";
      return 1;
    }
    if (!wait_for_save(session, &save_update) || !save_update.save_conflict ||
        save_update.operation_succeeded || !session.dirty()) {
      std::cerr << "replaced target conflict state: conflict="
                << save_update.save_conflict
                << " succeeded=" << save_update.operation_succeeded
                << " dirty=" << session.dirty()
                << " source_changed=" << save_update.source_changed
                << " result=" << save_update.save_result << '\n';
      return 1;
    }
    std::string on_disk;
    if (!read_text(normal_path, &on_disk) || on_disk != external_contents) {
      std::cerr << "conflicting save replaced the external file\n";
      return 1;
    }
    if (session.save_as(normal_path.string(), true) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_for_save(session, &save_update) ||
        !save_update.operation_succeeded || session.dirty() ||
        !read_text(normal_path, &on_disk) || on_disk != expected) {
      std::cerr << "explicit overwrite did not save the edited snapshot\n";
      return 1;
    }

    {
      std::fstream external_edit(normal_path,
                                 std::ios::in | std::ios::out | std::ios::binary);
      external_edit.put('X');
      if (!external_edit) {
        std::cerr << "could not edit the save target in place\n";
        return 1;
      }
    }
    if (session.save_as(normal_path.string()) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_for_save(session, &save_update) || !save_update.save_conflict ||
        !read_text(normal_path, &on_disk) || on_disk.front() != 'X') {
      std::cerr << "in-place target edit was not protected by conflict checking\n";
      return 1;
    }
    passed = true;
  }

  {
    LargeDocumentSession session(source_revert_path.string(), nullptr, nullptr);
    if (!session.start() ||
        !wait_until(session, [&session] {
          return session.progress().index_complete &&
                 session.viewport_text().starts_with("row 000 contents\n");
        })) {
      std::cerr << "source-revert fixture was not indexed\n";
      return 1;
    }
    std::string edited = session.viewport_text();
    edited.replace(0, 7, "EDIT 00");
    if (session.replace_view(edited, {7, 7}) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_until(session, [&session] {
          return session.dirty() &&
                 session.viewport_text().starts_with("EDIT 00 contents\n");
        })) {
      std::cerr << "source-revert fixture could not be edited\n";
      return 1;
    }
    {
      std::fstream external_edit(source_revert_path,
                                 std::ios::in | std::ios::out | std::ios::binary);
      external_edit.put('X');
      if (!external_edit) {
        std::cerr << "could not modify source-revert fixture in place\n";
        return 1;
      }
    }
    if (session.revert() !=
        plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "source-change revert was not queued\n";
      return 1;
    }
    SessionUpdate revert_update;
    if (!wait_for_operation(session, CompletionKind::revert, &revert_update) ||
        revert_update.operation_succeeded ||
        revert_update.source_error !=
            plainroot::editor::prototype::SourceError::source_changed ||
        !session.dirty()) {
      std::cerr << "revert discarded edits after an in-place source change\n";
      return 1;
    }
  }

  {
    LargeDocumentSession session(source_change_path.string(), nullptr, nullptr);
    if (!session.start() ||
        !wait_until(session, [&session] {
          return session.progress().index_complete &&
                 session.viewport_text().starts_with("row 000 contents\n");
        })) {
      std::cerr << "source-change fixture was not indexed\n";
      return 1;
    }
    std::string edited = session.viewport_text();
    edited.replace(0, 7, "EDIT 00");
    if (session.replace_view(edited, {7, 7}) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_until(session, [&session] {
          return session.dirty() &&
                 session.viewport_text().starts_with("EDIT 00 contents\n");
        })) {
      std::cerr << "source-change fixture could not be edited\n";
      return 1;
    }
    std::string external_before;
    if (!read_text(source_change_path, &external_before)) {
      std::cerr << "could not read source-change fixture\n";
      return 1;
    }
    {
      std::fstream external_edit(source_change_path,
                                 std::ios::in | std::ios::out | std::ios::binary);
      external_edit.put('X');
      if (!external_edit) {
        std::cerr << "could not modify the source in place\n";
        return 1;
      }
    }
    if (session.save_as(source_change_path.string(), true) !=
            plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "changed-source save was not queued\n";
      return 1;
    }
    SessionUpdate save_update;
    std::string changed_source;
    const bool save_completed = wait_for_save(session, &save_update);
    const bool changed_source_read =
        read_text(source_change_path, &changed_source);
    if (!save_completed || !save_update.source_changed ||
        save_update.operation_succeeded || !changed_source_read ||
        changed_source == external_before) {
      std::cerr << "changed-source save result: completed=" << save_completed
                << " source_changed=" << save_update.source_changed
                << " source_failed=" << save_update.source_failed
                << " source_error="
                << static_cast<int>(save_update.source_error)
                << " succeeded=" << save_update.operation_succeeded
                << " result=" << save_update.save_result
                << " read=" << changed_source_read
                << " bytes=" << changed_source.size()
                << " unchanged=" << (changed_source == external_before)
                << '\n';
      return 1;
    }
    if (session.revert() !=
            plainroot::editor::prototype::RequestStatus::source_failed ||
        !session.dirty()) {
      std::cerr << "failed source session lost its dirty state on revert\n";
      return 1;
    }
  }

  {
    std::error_code stale_utf8_save_error;
    std::filesystem::remove(utf8_long_line_save_path, stale_utf8_save_error);
    if (stale_utf8_save_error) {
      std::cerr << "could not clear stale UTF-8 placeholder save fixture\n";
      return 1;
    }
    LargeDocumentSession session(utf8_long_line_path.string(), nullptr,
                                 nullptr);
    if (!session.start() ||
        !wait_until(session, [&session] {
          return session.viewport_text().starts_with("\xe2\x80\xa6\n") &&
                 session.viewport_editable();
        }) ||
        !valid_utf8(session.viewport_text())) {
      std::cerr << "over-limit UTF-8 row did not become a valid placeholder\n";
      return 1;
    }
    const std::string placeholder_edit = "X\nfollowing row\n";
    if (session.replace_view(placeholder_edit, {1, 1}) !=
        plainroot::editor::prototype::RequestStatus::invalid_argument) {
      std::cerr << "over-limit placeholder accepted an edit\n";
      return 1;
    }

    std::string edited = session.viewport_text();
    const auto following = edited.find("following");
    if (following == std::string::npos) {
      std::cerr << "over-limit placeholder hid the following row\n";
      return 1;
    }
    edited.replace(following, 9, "changed");
    const auto edit_status =
        session.replace_view(edited, {following + 7, following + 7});
    const bool edit_visible =
        edit_status == plainroot::editor::prototype::RequestStatus::queued &&
        wait_until(session, [&session] {
          return session.dirty() &&
                 session.viewport_text().starts_with("\xe2\x80\xa6\nchanged");
        });
    const auto save_status = edit_visible
        ? session.save_as(utf8_long_line_save_path.string())
        : plainroot::editor::prototype::RequestStatus::invalid_argument;
    if (save_status != plainroot::editor::prototype::RequestStatus::queued) {
      const auto progress = session.progress();
      std::cerr << "edit beside an over-limit placeholder was not saved"
                << " edit_status=" << static_cast<unsigned>(edit_status)
                << " edit_visible=" << edit_visible
                << " save_status=" << static_cast<unsigned>(save_status)
                << " dirty=" << session.dirty()
                << " operation_pending=" << session.operation_pending()
                << " save_pending=" << session.save_pending()
                << " source_failed=" << progress.failed
                << " source_error=" << static_cast<unsigned>(progress.error)
                << '\n';
      return 1;
    }
    SessionUpdate saved;
    std::string saved_text;
    const bool save_completed = wait_for_save(session, &saved);
    const bool disk_read = read_text(utf8_long_line_save_path, &saved_text);
    if (!save_completed || !saved.operation_succeeded || !disk_read ||
        saved_text != utf8_long_line + "\nchanged row\n") {
      std::cerr << "placeholder edit did not preserve the complete source row"
                << " completed=" << save_completed
                << " succeeded=" << saved.operation_succeeded
                << " read=" << disk_read
                << " actual_bytes=" << saved_text.size()
                << " expected_bytes="
                << (utf8_long_line.size() + std::string_view("\nchanged row\n").size())
                << '\n';
      return 1;
    }
  }

  {
    std::error_code stale_save_error;
    std::filesystem::remove(long_line_save_path, stale_save_error);
    if (stale_save_error) {
      std::cerr << "could not clear stale long-row save fixture\n";
      return 1;
    }
    LargeDocumentSession session(long_line_path.string(), nullptr, nullptr);
    if (!session.start() ||
        !wait_until(session, [&session, &long_line] {
          return std::count(session.viewport_text().begin(),
                            session.viewport_text().end(), '\n') == 15 &&
                 session.viewport_text().starts_with(long_line);
        }) ||
        session.viewport_text().size() >
            LargeDocumentSession::kMaximumViewportTextBytes) {
      std::cerr << "6 KiB logical line was not displayed in full\n";
      return 1;
    }

    std::string expected = long_line;
    expected.replace(720, 1, "Z");
    std::string edited = session.viewport_text();
    edited.replace(720, 1, "Z");
    if (session.replace_view(edited, {721, 721}) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_until(session, [&session, &expected] {
          return session.dirty() && session.viewport_text().starts_with(expected);
        }) ||
        session.save_as(long_line_save_path.string()) !=
            plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "long-row window edit or save was not accepted\n";
      return 1;
    }
    SessionUpdate saved;
    std::string saved_text;
    std::string expected_document = expected + "\n";
    for (std::size_t index = 0; index < 24; ++index)
      expected_document += "following row " + std::to_string(index) + "\n";
    const bool save_completed = wait_for_save(session, &saved);
    const bool disk_read = read_text(long_line_save_path, &saved_text);
    if (!save_completed || !saved.operation_succeeded || !disk_read ||
        saved_text != expected_document) {
      std::size_t difference = 0;
      while (difference < saved_text.size() &&
             difference < expected_document.size() &&
             saved_text[difference] == expected_document[difference])
        ++difference;
      std::cerr << "long-row save did not preserve hidden document bytes"
                << " completed=" << save_completed
                << " succeeded=" << saved.operation_succeeded
                << " read=" << disk_read
                << " actual_bytes=" << saved_text.size()
                << " expected_bytes=" << expected_document.size()
                << " first_difference=" << difference << '\n';
      return 1;
    }
  }

  {
    LargeDocumentSession session(response_budget_path.string(), nullptr,
                                 nullptr);
    if (!session.start() ||
        !wait_until(session, [&session] {
          return std::count(session.viewport_text().begin(),
                            session.viewport_text().end(), '\n') == 15;
        }) ||
        session.viewport_text().size() >
            LargeDocumentSession::kMaximumViewportTextBytes ||
        session.viewport_text().find("\xe2\x80\xa6") == std::string::npos) {
      std::cerr << "source response overflow did not degrade to bounded rows\n";
      return 1;
    }
  }

  {
    LargeDocumentSession session(viewport_budget_path.string(), nullptr,
                                 nullptr);
    if (!session.start() ||
        !wait_until(session, [&session] {
          return std::count(session.viewport_text().begin(),
                            session.viewport_text().end(), '\n') == 15;
        }) ||
        session.viewport_text().size() !=
            LargeDocumentSession::kMaximumViewportTextBytes) {
      std::cerr << "viewport did not fill its exact bounded text budget\n";
      return 1;
    }
    const auto placeholder = session.viewport_text().find("\xe2\x80\xa6");
    if (placeholder != std::string::npos) {
      std::cerr << "6 KiB rows became placeholders below the line limit\n";
      return 1;
    }
    if (session.navigate_to_line(9) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_until(session, [&session] {
          return session.viewport_text().starts_with(std::string(
              LargeDocumentSession::kMaximumEditableLineBytes, 'i'));
        })) {
      std::cerr << "full-length row could not be reached by navigation\n";
      return 1;
    }
    std::string edited = session.viewport_text();
    edited[0] = 'I';
    if (session.replace_view(edited, {1, 1}) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_until(session, [&session] {
          return session.dirty() && session.viewport_text().starts_with('I');
        }) ||
        session.save_as(viewport_budget_path.string()) !=
            plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "full-length row could not be edited and saved\n";
      return 1;
    }
    SessionUpdate saved;
    if (!wait_for_save(session, &saved) || !saved.operation_succeeded) {
      std::cerr << "full-length document save did not complete\n";
      return 1;
    }
    viewport_budget_expected[
        8 * (LargeDocumentSession::kMaximumEditableLineBytes + 1)] = 'I';
    std::string actual;
    if (!read_text(viewport_budget_path, &actual) ||
        actual != viewport_budget_expected) {
      std::cerr << "editing a full-length row did not preserve source bytes\n";
      return 1;
    }
  }

  {
    LargeDocumentSession session(oversized_path.string(), nullptr, nullptr);
    if (!session.start() ||
        !wait_until(session, [&session] {
          return session.viewport_text().starts_with(
              "leading row 0\n\xe2\x80\xa6\nfollowing row 0");
        })) {
      std::cerr << "oversized row was not rendered as a bounded placeholder\n";
      return 1;
    }
    const auto placeholder = session.viewport_text().find("\xe2\x80\xa6");
    if (placeholder == std::string::npos) {
      std::cerr << "oversized row placeholder is missing\n";
      return 1;
    }
    std::string placeholder_edit = session.viewport_text();
    placeholder_edit.replace(placeholder, 3, "x");
    if (session.replace_view(placeholder_edit, {placeholder + 1,
                                                 placeholder + 1}) !=
        plainroot::editor::prototype::RequestStatus::invalid_argument) {
      std::cerr << "oversized row placeholder accepted an in-row edit\n";
      return 1;
    }
    std::string edited = session.viewport_text();
    edited.replace(0, std::string("leading row 0").size(), "LEADING row 0");
    if (session.replace_view(edited, {13, 13}) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_until(session, [&session] {
          return session.dirty() &&
                 session.viewport_text().starts_with("LEADING row 0\n");
        })) {
      std::cerr << "oversized placeholder blocked edits to another visible row\n";
      return 1;
    }
    if (session.navigate_to_line(3) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_until(session, [&session] {
          return session.viewport_text().starts_with("following row 0");
        })) {
      std::cerr << "viewport could not advance beyond an oversized row\n";
      return 1;
    }
  }

  {
    std::string expected;
    if (!read_text(normal_path, &expected)) {
      std::cerr << "unable to read the select-all source fixture\n";
      return 1;
    }
    LargeDocumentSession session(normal_path.string(), nullptr, nullptr);
    if (!session.start() ||
        !wait_until(session, [&session] {
          return session.progress().index_complete &&
                 session.viewport_ready() && !session.viewport_pending();
        })) {
      std::cerr << "select-all session did not finish indexing\n";
      return 1;
    }

    plainroot::editor::prototype::DocumentSelection selected;
    if (!session.select_all() || !session.document_selection_is_all() ||
        !session.document_selection(&selected) || selected.anchor != 0 ||
        selected.cursor != expected.size() ||
        session.selection().anchor != 0 ||
        session.selection().cursor != session.viewport_text().size() ||
        session.selection_anchor_affinity() !=
            plainroot::editor::prototype::kCaretAffinityLeading ||
        session.selection_cursor_affinity() !=
            plainroot::editor::prototype::kCaretAffinityTrailing) {
      std::cerr << "select-all did not map the entire document to the viewport\n";
      return 1;
    }

    const auto exported_path = normal_path.string() + ".selection-export";
    const int exported_fd = open(exported_path.c_str(),
                                 O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC,
                                 0600);
    std::uint64_t exported_size = 0;
    if (exported_fd < 0 ||
        session.stream_document_selection(exported_fd, &exported_size) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        exported_size != expected.size() || !session.stream_pending() ||
        session.replace_document_selection("must not race clipboard export") ==
            plainroot::editor::prototype::RequestStatus::queued) {
      if (exported_fd >= 0) close(exported_fd);
      std::filesystem::remove(exported_path);
      std::cerr << "selection export was not streamed or allowed a racing edit\n";
      return 1;
    }
    SessionUpdate exported;
    const auto stream_deadline = std::chrono::steady_clock::now() + 10s;
    while (!exported.stream_finished &&
           std::chrono::steady_clock::now() < stream_deadline) {
      (void)session.wait_for_update(10ms);
      (void)session.take_update(&exported);
    }
    std::string exported_text(expected.size(), '\0');
    const ssize_t exported_read =
        pread(exported_fd, exported_text.data(), exported_text.size(), 0);
    close(exported_fd);
    std::filesystem::remove(exported_path);
    if (!exported.stream_finished || !exported.stream_succeeded ||
        exported.stream_bytes_written != expected.size() ||
        exported_read != static_cast<ssize_t>(expected.size()) ||
        exported_text != expected || session.stream_pending()) {
      std::cerr << "selected document range was not exported exactly\n";
      return 1;
    }

    if (session.replace_document_selection("replacement\nsecond") !=
            plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "select-all replacement was not queued\n";
      return 1;
    }
    SessionUpdate replaced;
    if (!wait_for_operation(session, CompletionKind::edit, &replaced) ||
        !replaced.operation_succeeded ||
        !wait_until(session, [&session] {
          const auto progress = session.progress();
          return progress.index_complete && progress.line_count_exact &&
                 progress.source_size_bytes ==
                     std::string_view("replacement\nsecond").size() &&
                 session.viewport_text() == "replacement\nsecond";
        })) {
      std::cerr << "select-all replacement did not produce the new document\n";
      return 1;
    }
    if (session.undo() !=
        plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "select-all replacement could not be undone\n";
      return 1;
    }
    SessionUpdate undone;
    const bool undo_finished =
        wait_for_operation(session, CompletionKind::undo, &undone);
    const bool viewport_restored = undo_finished && undone.operation_succeeded &&
        wait_until(session, [&session, &expected] {
          return session.progress().index_complete &&
                 session.viewport_text().starts_with(
                     expected.substr(0, expected.find('\n') + 1));
        });
    const auto restored_bytes = session.progress().source_size_bytes;
    const auto restored_save = viewport_restored &&
        restored_bytes == expected.size()
            ? session.save_as(select_all_save_path.string())
            : plainroot::editor::prototype::RequestStatus::invalid_argument;
    if (!undo_finished || !undone.operation_succeeded ||
        !viewport_restored || restored_bytes != expected.size() ||
        restored_save != plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "select-all undo restore details: completed="
                << undo_finished << " succeeded=" << undone.operation_succeeded
                << " viewport=" << viewport_restored
                << " expected_bytes=" << expected.size()
                << " actual_bytes=" << restored_bytes
                << " index_complete=" << session.progress().index_complete
                << " lines=" << session.progress().known_line_starts
                << " first_line=" << session.first_line()
                << " viewport_pending=" << session.viewport_pending()
                << " viewport_text="
                << session.viewport_text().substr(0, 50)
                << " save_status=" << static_cast<int>(restored_save) << '\n';
      return 1;
    }
    SessionUpdate saved;
    std::string actual;
    if (!wait_for_save(session, &saved) || !saved.operation_succeeded ||
        !read_text(select_all_save_path, &actual) || actual != expected) {
      std::cerr << "select-all replacement undo did not preserve all bytes\n";
      return 1;
    }
  }

  {
    LargeDocumentSession session(early_oversized_path.string(), nullptr,
                                 nullptr);
    if (!session.start() ||
        !wait_until(session, [&session] {
          return session.progress().index_complete &&
                 session.viewport_ready() && !session.viewport_pending();
        }) ||
        !session.select_all() || !session.document_selection_is_all() ||
        session.replace_document_selection({}) !=
            plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "large-file select-all deletion was not accepted\n";
      return 1;
    }
    SessionUpdate deleted;
    if (!wait_for_operation(session, CompletionKind::edit, &deleted) ||
        !deleted.operation_succeeded ||
        session.progress().source_size_bytes != 0 ||
        !session.viewport_text().empty()) {
      std::cerr << "large-file select-all did not delete the full source\n";
      return 1;
    }
    if (session.undo() !=
        plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "large-file select-all deletion could not be undone\n";
      return 1;
    }
    SessionUpdate restored;
    if (!wait_for_operation(session, CompletionKind::undo, &restored) ||
        !restored.operation_succeeded ||
        !wait_until(session, [&session] {
          return session.progress().index_complete &&
                 session.viewport_text().starts_with("first row\n");
        }) ||
        session.progress().source_size_bytes < 16 * 1024 * 1024 ||
        session.save_as(select_all_large_save_path.string()) !=
            plainroot::editor::prototype::RequestStatus::queued) {
      std::cerr << "large-file select-all undo did not restore the source\n";
      return 1;
    }
    SessionUpdate saved;
    if (!wait_for_save(session, &saved) || !saved.operation_succeeded ||
        !files_equal(early_oversized_path, select_all_large_save_path)) {
      std::cerr << "large-file select-all undo changed saved source bytes\n";
      return 1;
    }
  }

  std::error_code ignored;
  std::filesystem::remove(normal_path, ignored);
  std::filesystem::remove(short_document_path, ignored);
  std::filesystem::remove(oversized_path, ignored);
  std::filesystem::remove(source_change_path, ignored);
  std::filesystem::remove(source_revert_path, ignored);
  std::filesystem::remove(viewport_budget_path, ignored);
  std::filesystem::remove(response_budget_path, ignored);
  std::filesystem::remove(early_oversized_path, ignored);
  std::filesystem::remove(arena_growth_path, ignored);
  std::filesystem::remove(select_all_save_path, ignored);
  std::filesystem::remove(select_all_large_save_path, ignored);
  if (passed)
    std::cout << "large-document viewport session contract passed\n";
  return passed ? 0 : 1;
}
