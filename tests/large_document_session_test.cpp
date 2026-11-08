#include "large_document_session_prototype.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <string>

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
  if (!write_normal_fixture(normal_path) ||
      !write_oversized_fixture(oversized_path)) {
    std::cerr << "unable to create session fixtures\n";
    return 1;
  }

  bool passed = false;
  {
    LargeDocumentSession session(normal_path.string(), nullptr, nullptr);
    if (!session.start() ||
        !wait_until(session, [&session] {
          return std::count(session.viewport_text().begin(),
                            session.viewport_text().end(), '\n') == 63;
        })) {
      std::cerr << "session did not assemble the 64-row viewport\n";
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
    passed = true;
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
  if (passed)
    std::cout << "large-document viewport session contract passed\n";
  return passed ? 0 : 1;
}
