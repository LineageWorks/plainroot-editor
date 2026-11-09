#include "large_document_piece_table_prototype.hpp"
#include "large_document_session_prototype.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace std::chrono_literals;
using plainroot::editor::prototype::CompletionKind;
using plainroot::editor::prototype::EditResult;
using plainroot::editor::prototype::LargeDocumentPieceTable;
using plainroot::editor::prototype::LargeDocumentSession;
using plainroot::editor::prototype::SessionUpdate;

bool check(bool condition, const char *message) {
  if (condition) return true;
  std::cerr << message << '\n';
  return false;
}

std::string read_table(LargeDocumentPieceTable &table) {
  std::string result(static_cast<std::size_t>(table.size_bytes()), '\0');
  std::size_t bytes_read = 0;
  std::int32_t native_error = 0;
  if (table.read(0, result, &bytes_read, &native_error) !=
          plainroot::editor::prototype::SourceError::none ||
      bytes_read != result.size())
    return {};
  return result;
}

bool read_file(const std::filesystem::path &path, std::string *contents) {
  if (contents == nullptr) return false;
  std::ifstream input(path, std::ios::binary);
  if (!input) return false;
  contents->assign(std::istreambuf_iterator<char>(input), {});
  return input.good() || input.eof();
}

bool save_session(LargeDocumentSession &session,
                  const std::filesystem::path &path) {
  if (session.save_as(path.string()) !=
      plainroot::editor::prototype::RequestStatus::queued)
    return false;
  const auto deadline = std::chrono::steady_clock::now() + 20s;
  while (std::chrono::steady_clock::now() < deadline) {
    SessionUpdate update;
    if (session.take_update(&update) && update.save_finished)
      return update.operation_succeeded;
    (void)session.wait_for_update(5ms);
  }
  return false;
}

bool wait_ready(LargeDocumentSession &session) {
  const auto deadline = std::chrono::steady_clock::now() + 20s;
  while (std::chrono::steady_clock::now() < deadline) {
    SessionUpdate update;
    while (session.take_update(&update)) {
      if (update.source_failed) return false;
    }
    if (session.progress().index_complete && session.viewport_ready() &&
        !session.viewport_pending())
      return true;
    (void)session.wait_for_update(5ms);
  }
  return false;
}

bool wait_operation(LargeDocumentSession &session, CompletionKind kind,
                   SessionUpdate *result) {
  if (result == nullptr) return false;
  const auto deadline = std::chrono::steady_clock::now() + 20s;
  while (std::chrono::steady_clock::now() < deadline) {
    SessionUpdate update;
    if (session.take_update(&update) && update.operation_finished &&
        update.operation == kind) {
      *result = update;
      return true;
    }
    (void)session.wait_for_update(5ms);
  }
  return false;
}

bool test_piece_table_snapshots() {
  const std::string original = "cat\ncat\ncat";
  LargeDocumentPieceTable table(
      original.size(),
      [&original](std::uint64_t offset, std::span<char> output,
                  std::size_t *bytes_read, std::int32_t *) {
        if (bytes_read == nullptr || offset > original.size())
          return plainroot::editor::prototype::SourceError::out_of_range;
        const std::size_t count = std::min<std::size_t>(
            output.size(), original.size() - static_cast<std::size_t>(offset));
        std::memcpy(output.data(), original.data() + offset, count);
        *bytes_read = count;
        return plainroot::editor::prototype::SourceError::none;
      });
  table.set_line_count(3);
  const auto replaced = table.replace_all("cat", "owl", 1);
  if (!check(replaced.result == EditResult::applied && replaced.undoable &&
                 replaced.match_count == 3 &&
                 table.revision() == 2 && read_table(table) ==
                     "owl\nowl\nowl",
             "Replace All did not atomically update the piece table"))
    return false;

  const auto undone = table.undo(replaced.document_revision);
  if (!check(undone.result == EditResult::applied && undone.reset_selection &&
                 table.revision() == 3 && read_table(table) == original,
             "Replace All was not restored as one undo step"))
    return false;
  const auto redone = table.redo(undone.document_revision);
  if (!check(redone.result == EditResult::applied && redone.reset_selection &&
                 table.revision() == 4 && read_table(table) ==
                     "owl\nowl\nowl",
             "Replace All snapshot could not be redone"))
    return false;

  const auto unchanged =
      table.replace_all("not-present", "fox", redone.document_revision);
  if (!check(unchanged.result == EditResult::applied && unchanged.no_op &&
                 !unchanged.undoable && table.revision() == 4 &&
                 read_table(table) == "owl\nowl\nowl",
             "A zero-match Replace All changed document state"))
    return false;

  std::string many_match_source(32768, 'x');
  LargeDocumentPieceTable many_matches(
      many_match_source.size(),
      [&many_match_source](std::uint64_t offset, std::span<char> output,
                           std::size_t *bytes_read, std::int32_t *) {
        if (bytes_read == nullptr || offset > many_match_source.size())
          return plainroot::editor::prototype::SourceError::out_of_range;
        const std::size_t count = std::min<std::size_t>(
            output.size(),
            many_match_source.size() - static_cast<std::size_t>(offset));
        std::memcpy(output.data(), many_match_source.data() + offset, count);
        *bytes_read = count;
        return plainroot::editor::prototype::SourceError::none;
      });
  const auto replaced_many = many_matches.replace_all("x", "y", 1);
  if (!check(replaced_many.result == EditResult::applied &&
                 replaced_many.match_count == many_match_source.size() &&
                 many_matches.revision() == 2 &&
                 read_table(many_matches) ==
                     std::string(many_match_source.size(), 'y'),
             "Replace All retained the previous 32,767-match ceiling"))
    return false;

  std::string too_many_pieces_source(
      LargeDocumentPieceTable::kMaximumPieces + 1, 'x');
  LargeDocumentPieceTable too_many_pieces(
      too_many_pieces_source.size(),
      [&too_many_pieces_source](std::uint64_t offset,
                                std::span<char> output,
                                std::size_t *bytes_read, std::int32_t *) {
        if (bytes_read == nullptr || offset > too_many_pieces_source.size())
          return plainroot::editor::prototype::SourceError::out_of_range;
        const std::size_t count = std::min<std::size_t>(
            output.size(), too_many_pieces_source.size() -
                              static_cast<std::size_t>(offset));
        std::memcpy(output.data(), too_many_pieces_source.data() + offset,
                    count);
        *bytes_read = count;
        return plainroot::editor::prototype::SourceError::none;
      });
  const auto rejected = too_many_pieces.replace_all("x", "y", 1);
  if (!check(rejected.result == EditResult::limit_exceeded &&
                 too_many_pieces.revision() == 1 &&
                 read_table(too_many_pieces) == too_many_pieces_source,
             "A piece-limit Replace All partially modified the document"))
    return false;

  bool cancelled = false;
  std::string cancel_source(2 * 64 * 1024, 'q');
  LargeDocumentPieceTable cancelled_table(
      cancel_source.size(),
      [&cancel_source](std::uint64_t offset, std::span<char> output,
                       std::size_t *bytes_read, std::int32_t *) {
        if (bytes_read == nullptr || offset > cancel_source.size())
          return plainroot::editor::prototype::SourceError::out_of_range;
        const std::size_t count = std::min<std::size_t>(
            output.size(), cancel_source.size() -
                              static_cast<std::size_t>(offset));
        std::memcpy(output.data(), cancel_source.data() + offset, count);
        *bytes_read = count;
        return plainroot::editor::prototype::SourceError::none;
      });
  const auto cancelled_result = cancelled_table.replace_all(
      "q", "r", 1,
      [](std::uint64_t scanned, std::uint64_t) { return scanned == 0; }, {},
      &cancelled);
  if (!check(cancelled && cancelled_result.result == EditResult::not_ready &&
                 cancelled_table.revision() == 1 &&
                 read_table(cancelled_table) == cancel_source,
             "Cancelled streaming Replace All changed the document"))
    return false;
  return true;
}

bool test_async_chunk_boundary(const std::filesystem::path &build_dir) {
  const auto source_path = build_dir / "large-document-replace-all.txt";
  const auto replaced_path = build_dir / "large-document-replace-all-saved.txt";
  const auto undone_path = build_dir / "large-document-replace-all-undone.txt";
  const auto redone_path = build_dir / "large-document-replace-all-redone.txt";
  std::string original(128 * 1024, 'q');
  constexpr std::size_t chunk_boundary = 64 * 1024;
  const std::vector<std::size_t> match_positions{100, chunk_boundary - 2,
                                                 100000};
  for (const std::size_t offset : match_positions)
    original.replace(offset, 5, "match");
  {
    std::ofstream output(source_path, std::ios::binary | std::ios::trunc);
    output.write(original.data(), static_cast<std::streamsize>(original.size()));
    if (!output) return false;
  }
  std::string expected = original;
  for (auto it = match_positions.rbegin(); it != match_positions.rend(); ++it)
    expected.replace(*it, 5, "replacement");

  LargeDocumentSession session(source_path.string(), nullptr, nullptr);
  if (!check(session.start() && wait_ready(session),
             "The large-document session did not finish its initial index"))
    return false;
  if (!check(session.replace_all("match", "replacement") ==
                 plainroot::editor::prototype::RequestStatus::queued,
             "Asynchronous Replace All was not queued"))
    return false;
  SessionUpdate replaced;
  if (!check(wait_operation(session, CompletionKind::edit, &replaced) &&
                 replaced.operation_succeeded && replaced.replace_all_finished &&
                 replaced.replace_all_match_count == match_positions.size() &&
                 !session.selection_extends_past_viewport(),
             "Asynchronous Replace All did not complete cleanly"))
    return false;
  if (!check(wait_ready(session) && save_session(session, replaced_path),
             "Replace All output could not be saved"))
    return false;
  std::string actual;
  if (!check(read_file(replaced_path, &actual) && actual == expected,
             "Replace All missed a match spanning the scan chunk boundary"))
    return false;

  const auto selection_before_no_match = session.selection();
  if (!check(session.replace_all("not-present", "x") ==
                 plainroot::editor::prototype::RequestStatus::queued,
             "Zero-match Replace All was not queued"))
    return false;
  SessionUpdate no_match;
  if (!check(wait_operation(session, CompletionKind::edit, &no_match) &&
                 no_match.operation_succeeded &&
                 no_match.replace_all_match_count == 0 && !session.dirty() &&
                 session.selection().anchor == selection_before_no_match.anchor &&
                 session.selection().cursor == selection_before_no_match.cursor,
             "Zero-match Replace All changed session state"))
    return false;

  if (!check(session.undo() ==
                 plainroot::editor::prototype::RequestStatus::queued,
             "The atomic Replace All snapshot could not be undone"))
    return false;
  SessionUpdate undone;
  if (!check(wait_operation(session, CompletionKind::undo, &undone) &&
                 undone.operation_succeeded && wait_ready(session) &&
                 save_session(session, undone_path),
             "Replace All undo did not restore the source"))
    return false;
  if (!check(read_file(undone_path, &actual) && actual == original,
             "Replace All undo changed the original bytes"))
    return false;

  if (!check(session.redo() ==
                 plainroot::editor::prototype::RequestStatus::queued,
             "The atomic Replace All snapshot could not be redone"))
    return false;
  SessionUpdate redone;
  if (!check(wait_operation(session, CompletionKind::redo, &redone) &&
                 redone.operation_succeeded && wait_ready(session) &&
                 save_session(session, redone_path),
             "Replace All redo did not restore the edited bytes"))
    return false;
  if (!check(read_file(redone_path, &actual) && actual == expected,
             "Replace All redo produced unexpected bytes"))
    return false;

  std::error_code ignored;
  std::filesystem::remove(source_path, ignored);
  std::filesystem::remove(replaced_path, ignored);
  std::filesystem::remove(undone_path, ignored);
  std::filesystem::remove(redone_path, ignored);
  return true;
}
}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::cerr << "usage: large-document-replace-all-test BUILD_DIR\n";
    return 2;
  }
  if (!test_piece_table_snapshots() ||
      !test_async_chunk_boundary(std::filesystem::path(argv[1])))
    return 1;
  std::cout << "large-document atomic Replace All contract passed\n";
  return 0;
}
