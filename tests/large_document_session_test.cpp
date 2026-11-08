#include "large_document_session_prototype.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>

namespace {

using namespace std::chrono_literals;
using plainroot::editor::prototype::LargeDocumentSession;
using plainroot::editor::prototype::SessionUpdate;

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
    const std::string text(1024, static_cast<char>('a' + line));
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

bool wait_for_save(LargeDocumentSession &session, SessionUpdate *result) {
  if (result == nullptr) return false;
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (std::chrono::steady_clock::now() < deadline) {
    SessionUpdate update;
    if (session.take_update(&update) && update.save_finished) {
      *result = update;
      return true;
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

}  // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::cerr << "usage: large-document-session-test BUILD_DIR\n";
    return 2;
  }
  const std::filesystem::path build_dir(argv[1]);
  const auto normal_path = build_dir / "large-document-session.txt";
  const auto oversized_path =
      build_dir / "large-document-session-oversized.txt";
  const auto source_change_path =
      build_dir / "large-document-session-source-change.txt";
  const auto viewport_budget_path =
      build_dir / "large-document-session-viewport-budget.txt";
  const auto response_budget_path =
      build_dir / "large-document-session-response-budget.txt";
  std::string viewport_budget_expected;
  if (!write_normal_fixture(normal_path) ||
      !write_oversized_fixture(oversized_path) ||
      !write_normal_fixture(source_change_path) ||
      !write_viewport_budget_fixture(viewport_budget_path,
                                     &viewport_budget_expected) ||
      !write_response_budget_fixture(response_budget_path)) {
    std::cerr << "unable to create session fixtures\n";
    return 1;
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
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_until(session, [&session] {
          return session.dirty() && session.viewport_text().starts_with("ROW 000");
        })) {
      std::cerr << "viewport edit was not mapped to the source document\n";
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
    LargeDocumentSession session(source_change_path.string(), nullptr, nullptr);
    if (!session.start() ||
        !wait_until(session, [&session] { return session.progress().index_complete; })) {
      std::cerr << "source-change fixture was not indexed\n";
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
    if (!wait_for_save(session, &save_update) || !save_update.source_changed ||
        save_update.operation_succeeded ||
        !read_text(source_change_path, &changed_source) ||
        changed_source == external_before) {
      std::cerr << "changed source was overwritten despite stale source reads\n";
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
        session.viewport_text().size() >
            LargeDocumentSession::kMaximumViewportTextBytes) {
      std::cerr << "viewport did not enforce its rendered text byte budget\n";
      return 1;
    }
    const auto placeholder = session.viewport_text().find("\xe2\x80\xa6");
    if (placeholder == std::string::npos) {
      std::cerr << "text beyond the viewport budget lacks a placeholder\n";
      return 1;
    }
    std::string placeholder_edit = session.viewport_text();
    placeholder_edit.replace(placeholder, 3, "x");
    if (session.replace_view(placeholder_edit, {placeholder + 1,
                                                 placeholder + 1}) !=
        plainroot::editor::prototype::RequestStatus::invalid_argument) {
      std::cerr << "viewport-budget placeholder accepted an in-row edit\n";
      return 1;
    }
    if (session.navigate_to_line(9) !=
            plainroot::editor::prototype::RequestStatus::queued ||
        !wait_until(session, [&session] {
          return session.viewport_text().starts_with(std::string(1024, 'i'));
        })) {
      std::cerr << "budgeted row could not be reached by navigation\n";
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
      std::cerr << "budgeted row could not be edited and saved\n";
      return 1;
    }
    SessionUpdate saved;
    if (!wait_for_save(session, &saved) || !saved.operation_succeeded) {
      std::cerr << "budgeted document save did not complete\n";
      return 1;
    }
    viewport_budget_expected[8 * 1025] = 'I';
    std::string actual;
    if (!read_text(viewport_budget_path, &actual) ||
        actual != viewport_budget_expected) {
      std::cerr << "editing a budgeted row did not preserve hidden source bytes\n";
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

  std::error_code ignored;
  std::filesystem::remove(normal_path, ignored);
  std::filesystem::remove(oversized_path, ignored);
  std::filesystem::remove(source_change_path, ignored);
  std::filesystem::remove(viewport_budget_path, ignored);
  std::filesystem::remove(response_budget_path, ignored);
  if (passed)
    std::cout << "large-document viewport session contract passed\n";
  return passed ? 0 : 1;
}
