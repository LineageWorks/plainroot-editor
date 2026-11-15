#include "large_document_piece_table_prototype.hpp"
#include "large_document_session_prototype.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <sys/resource.h>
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

bool test_indexed_full_document_replace_skips_old_content_scan() {
  const std::string original = "first\nsecond\r\nthird";
  const std::string replacement = "new\r\nrow\nlast\r\n";
  std::uint64_t original_bytes_read = 0;
  LargeDocumentPieceTable table(
      original.size(),
      [&original, &original_bytes_read](std::uint64_t offset,
                                        std::span<char> output,
                                        std::size_t *bytes_read,
                                        std::int32_t *) {
        if (bytes_read == nullptr || offset > original.size())
          return plainroot::editor::prototype::SourceError::out_of_range;
        const std::size_t count = std::min<std::size_t>(
            output.size(), original.size() - static_cast<std::size_t>(offset));
        std::memcpy(output.data(), original.data() + offset, count);
        *bytes_read = count;
        original_bytes_read += count;
        return plainroot::editor::prototype::SourceError::none;
      });
  table.set_line_count(3);
  const auto replaced = table.replace(0, original.size(), replacement, 1);
  if (!check(replaced.result == EditResult::applied &&
                 table.line_count_exact() && table.line_count() == 4 &&
                 original_bytes_read == 0,
             "indexed whole-document replacement scanned old content or "
             "miscounted CRLF/CR/LF lines"))
    return false;
  return check(read_table(table) == replacement && original_bytes_read == 0,
               "indexed whole-document replacement did not preserve bytes "
               "without rereading the original");
}

bool test_append_history_retention() {
  const std::string original = "seed";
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

  constexpr std::size_t edit_count = 1000;
  for (std::size_t edit = 0; edit < edit_count; ++edit) {
    const auto inserted = table.replace(table.size_bytes(), 0, "x",
                                        table.revision());
    if (!check(inserted.result == EditResult::applied && inserted.undoable,
               "An append edit was rejected or not recorded in history"))
      return false;
  }
  if (!check(table.undo_count() == edit_count,
             "Append edits consumed history budget through empty removals"))
    return false;

  for (std::size_t edit = 0; edit < edit_count; ++edit) {
    const auto undone = table.undo(table.revision());
    if (!check(undone.result == EditResult::applied,
               "An append edit could not be undone"))
      return false;
  }
  if (!check(read_table(table) == original,
             "Undoing appended edits did not restore the source"))
    return false;

  for (std::size_t edit = 0; edit < edit_count; ++edit) {
    const auto redone = table.redo(table.revision());
    if (!check(redone.result == EditResult::applied,
               "An append edit could not be redone"))
      return false;
  }
  return check(read_table(table) == original + std::string(edit_count, 'x'),
               "Redoing appended edits did not restore the edited text");
}

bool test_mixed_history_retention_on_large_source() {
  constexpr std::uint64_t source_bytes = 256ull * 1024 * 1024;
  constexpr std::size_t cycles = 1000;
  constexpr std::uint64_t marker_offset = source_bytes / 2;
  const auto read_original = [](std::uint64_t offset,
                                std::span<char> output,
                                std::size_t *bytes_read, std::int32_t *) {
    if (bytes_read == nullptr || offset > source_bytes)
      return plainroot::editor::prototype::SourceError::out_of_range;
    const std::size_t count = static_cast<std::size_t>(
        std::min<std::uint64_t>(output.size(), source_bytes - offset));
    std::fill_n(output.data(), count, 'a');
    *bytes_read = count;
    return plainroot::editor::prototype::SourceError::none;
  };
  LargeDocumentPieceTable table(source_bytes, read_original);
  table.set_line_count(1);

  struct State final {
    std::uint64_t bytes;
    char marker;
    char tail;
  };
  std::vector<State> states;
  states.reserve(cycles * 3 + 1);
  states.push_back({source_bytes, 'a', 'a'});

  const auto state_matches = [&table](const State &state) {
    if (table.size_bytes() != state.bytes) return false;
    char marker = 0;
    char tail = 0;
    std::size_t bytes_read = 0;
    std::int32_t native_error = 0;
    if (table.read(marker_offset, std::span<char>(&marker, 1), &bytes_read,
                   &native_error) !=
            plainroot::editor::prototype::SourceError::none ||
        bytes_read != 1)
      return false;
    if (table.read(state.bytes - 1, std::span<char>(&tail, 1), &bytes_read,
                   &native_error) !=
            plainroot::editor::prototype::SourceError::none ||
        bytes_read != 1)
      return false;
    return marker == state.marker && tail == state.tail;
  };

  for (std::size_t cycle = 0; cycle < cycles; ++cycle) {
    const auto appended = table.replace(table.size_bytes(), 0, "x",
                                        table.revision());
    if (!check(appended.result == EditResult::applied && appended.undoable,
               "A mixed-history append was not retained"))
      return false;
    states.push_back({source_bytes + 1, states.back().marker, 'x'});

    const char replacement = cycle % 2 == 0 ? 'A' : 'a';
    const auto replaced = table.replace(
        marker_offset, 1, std::string_view(&replacement, 1), table.revision());
    if (!check(replaced.result == EditResult::applied && replaced.undoable,
               "A mixed-history replacement was not retained"))
      return false;
    states.push_back({source_bytes + 1, replacement, 'x'});

    const auto deleted = table.replace(table.size_bytes() - 1, 1, {},
                                       table.revision());
    if (!check(deleted.result == EditResult::applied && deleted.undoable,
               "A mixed-history deletion was not retained"))
      return false;
    states.push_back({source_bytes, replacement, 'a'});
  }

  constexpr std::size_t operation_count = cycles * 3;
  if (!check(table.undo_count() == operation_count &&
                 table.history_bytes() <=
                     LargeDocumentPieceTable::kHistoryBudgetBytes &&
                 state_matches(states.back()),
             "Mixed edits exceeded the history budget or changed wrong bytes"))
    return false;

  for (std::size_t state = states.size() - 1; state > 0; --state) {
    const auto undone = table.undo(table.revision());
    if (!check(undone.result == EditResult::applied &&
                   state_matches(states[state - 1]),
               "Undo did not restore the preceding mixed-edit state"))
      return false;
  }
  if (!check(table.undo_count() == 0 && table.redo_count() == operation_count,
             "Undo did not transfer the complete mixed history to redo"))
    return false;

  for (std::size_t state = 1; state < states.size(); ++state) {
    const auto redone = table.redo(table.revision());
    if (!check(redone.result == EditResult::applied &&
                   state_matches(states[state]),
               "Redo did not restore the following mixed-edit state"))
      return false;
  }
  return check(table.undo_count() == operation_count && table.redo_count() == 0,
               "Redo did not restore all mixed history entries");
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
  const bool received_replace =
      wait_operation(session, CompletionKind::edit, &replaced);
  const bool replace_completed_cleanly =
      received_replace && replaced.operation_succeeded &&
      replaced.replace_all_finished &&
      replaced.replace_all_match_count == match_positions.size() &&
      !session.selection_extends_past_viewport();
  if (!check(replace_completed_cleanly,
             "Asynchronous Replace All did not complete cleanly")) {
    std::cerr << "  received=" << received_replace
              << " succeeded=" << replaced.operation_succeeded
              << " finished=" << replaced.replace_all_finished
              << " matches=" << replaced.replace_all_match_count
              << " expected=" << match_positions.size()
              << " selection_extends="
              << session.selection_extends_past_viewport() << '\n';
    return false;
  }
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

bool test_256_mib_streaming_replace_all(
    const std::filesystem::path &build_dir) {
  constexpr std::size_t match_count = 32768;
  constexpr std::size_t source_cycle_bytes = 8192;
  constexpr std::size_t marker_bytes = 5;
  constexpr std::size_t padding_bytes = source_cycle_bytes - marker_bytes;
  constexpr std::size_t output_cycle_bytes = padding_bytes + 2;
  constexpr std::uint64_t source_bytes =
      static_cast<std::uint64_t>(source_cycle_bytes) * match_count;
  constexpr std::uint64_t output_bytes =
      static_cast<std::uint64_t>(output_cycle_bytes) * match_count;

  const auto source_path = build_dir / "large-document-replace-all-256m.txt";
  const auto output_path =
      build_dir / "large-document-replace-all-256m-output.txt";
  struct FixtureFiles final {
    std::filesystem::path source;
    std::filesystem::path output;
    ~FixtureFiles() {
      std::error_code ignored;
      std::filesystem::remove(source, ignored);
      std::filesystem::remove(output, ignored);
    }
  } cleanup{source_path, output_path};

  std::array<char, padding_bytes> padding{};
  padding.fill('a');
  {
    std::ofstream output(source_path, std::ios::binary | std::ios::trunc);
    if (!output) return false;
    for (std::size_t index = 0; index < match_count; ++index) {
      output.write("MATCH", marker_bytes);
      output.write(padding.data(), padding.size());
    }
    if (!output) return false;
  }

  const auto open_started = std::chrono::steady_clock::now();
  LargeDocumentSession session(source_path.string(), nullptr, nullptr);
  if (!check(session.start() && wait_ready(session),
             "The 256 MiB Replace All profile did not finish indexing"))
    return false;
  const auto open_finished = std::chrono::steady_clock::now();

  if (!check(session.replace_all("MATCH", "OK") ==
                 plainroot::editor::prototype::RequestStatus::queued,
             "The 256 MiB Replace All profile was not queued"))
    return false;
  SessionUpdate replaced;
  if (!check(wait_operation(session, CompletionKind::edit, &replaced) &&
                 replaced.operation_succeeded && replaced.replace_all_finished &&
                 replaced.replace_all_match_count == match_count,
             "The 256 MiB Replace All profile did not replace every marker"))
    return false;
  const auto replaced_finished = std::chrono::steady_clock::now();

  if (!check(wait_ready(session) && save_session(session, output_path),
             "The 256 MiB Replace All result could not be saved"))
    return false;
  const auto saved_finished = std::chrono::steady_clock::now();
  std::error_code file_size_error;
  if (!check(std::filesystem::file_size(output_path, file_size_error) ==
                     output_bytes &&
                 !file_size_error,
             "The 256 MiB Replace All output has the wrong length"))
    return false;

  std::ifstream actual(output_path, std::ios::binary);
  if (!check(static_cast<bool>(actual),
             "The 256 MiB Replace All output could not be opened"))
    return false;
  std::array<char, 64 * 1024> actual_chunk{};
  std::uint64_t verified_bytes = 0;
  while (verified_bytes < output_bytes) {
    const std::size_t requested = static_cast<std::size_t>(
        std::min<std::uint64_t>(actual_chunk.size(),
                                output_bytes - verified_bytes));
    actual.read(actual_chunk.data(), static_cast<std::streamsize>(requested));
    if (!check(static_cast<std::size_t>(actual.gcount()) == requested,
               "The 256 MiB Replace All output ended early"))
      return false;
    for (std::size_t index = 0; index < requested; ++index) {
      const std::uint64_t cycle_offset =
          (verified_bytes + index) % output_cycle_bytes;
      const char expected = cycle_offset == 0 ? 'O'
                            : cycle_offset == 1 ? 'K'
                                                : 'a';
      if (actual_chunk[index] != expected) {
        std::cerr << "FAIL: incorrect 256 MiB Replace All byte at offset "
                  << (verified_bytes + index) << '\n';
        return false;
      }
    }
    verified_bytes += requested;
  }
  char trailing = 0;
  if (!check(!actual.get(trailing),
             "The 256 MiB Replace All output contains trailing bytes"))
    return false;

  const auto milliseconds = [](auto begin, auto end) {
    return std::chrono::duration<double, std::milli>(end - begin).count();
  };
  struct rusage usage {};
  if (!check(getrusage(RUSAGE_SELF, &usage) == 0,
             "Unable to read process high-water memory"))
    return false;
  std::cout << "256 MiB streaming Replace All profile passed: source="
            << source_bytes << " output=" << output_bytes
            << " matches=" << match_count
            << " max_rss_kib=" << usage.ru_maxrss
            << " index_ms=" << milliseconds(open_started, open_finished)
            << " replace_and_reindex_ms="
            << milliseconds(open_finished, replaced_finished)
            << " save_ms="
            << milliseconds(replaced_finished, saved_finished) << '\n';
  return true;
}
}  // namespace

int main(int argc, char **argv) {
  if (argc == 3 && std::string_view(argv[2]) == "--256m-profile")
    return test_256_mib_streaming_replace_all(argv[1]) ? 0 : 1;
  if (argc != 2) {
    std::cerr << "usage: large-document-replace-all-test BUILD_DIR "
                 "[--256m-profile]\n";
    return 2;
  }
  if (!test_piece_table_snapshots() ||
      !test_indexed_full_document_replace_skips_old_content_scan() ||
      !test_append_history_retention() ||
      !test_mixed_history_retention_on_large_source() ||
      !test_async_chunk_boundary(std::filesystem::path(argv[1])))
    return 1;
  std::cout << "large-document atomic Replace All contract passed\n";
  return 0;
}
