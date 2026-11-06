#include "document.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <system_error>
#include <utility>

#include <cstdlib>

namespace {

void require(bool condition, const char* message) {
  if (condition) return;
  std::cerr << "FAIL: " << message << '\n';
  std::exit(EXIT_FAILURE);
}

bool write_file(const std::filesystem::path& path, const std::string& text) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output.write(text.data(), static_cast<std::streamsize>(text.size()));
  return output.good();
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}

}  // namespace

int main() {
  char temporary_directory[] = "/tmp/plainroot-editor-save-XXXXXX";
  const char* created = mkdtemp(temporary_directory);
  require(created != nullptr, "create a temporary directory");

  const std::filesystem::path directory(created);
  const std::filesystem::path destination = directory / "existing.txt";
  require(write_file(destination, "original contents\n"),
          "prepare an existing destination");

  const std::filesystem::path opened_path = directory / "opened.txt";
  require(write_file(opened_path, "opened contents\n"),
          "prepare a file-backed document");
  plainroot::editor::Document opened_document;
  require(opened_document.open_loaded_utf8(opened_path.native(),
                                            "opened contents\n") ==
              PLAINROOT_CORE_FS_OK,
          "adopt a loaded file-backed document");
  require(opened_document.holds_filesystem_mount(),
          "pin the containing filesystem while the document is open");
  plainroot::editor::Document moved_document;
  moved_document = std::move(opened_document);
  require(!opened_document.holds_filesystem_mount() &&
              moved_document.holds_filesystem_mount(),
          "transfer the filesystem pin with a moved document");
  require(moved_document.open_recovered_draft("draft contents\n") ==
              PLAINROOT_CORE_FS_OK,
          "replace the file-backed document with a recovery draft");
  require(!moved_document.holds_filesystem_mount(),
          "release the filesystem pin when replacing a document with a draft");

  plainroot::editor::Document document;
  require(document.open_recovered_draft("replacement contents\n") ==
              PLAINROOT_CORE_FS_OK,
          "prepare a draft document for Save As");

  require(document.save(destination.native(), false) ==
              PLAINROOT_CORE_FS_BUSY,
          "refuse to replace an existing file without confirmation");
  require(read_file(destination) == "original contents\n",
          "keep the existing file unchanged before confirmation");

  require(document.save(destination.native(), true) == PLAINROOT_CORE_FS_OK,
          "replace an existing destination after chooser confirmation");
  require(read_file(destination) == "replacement contents\n",
          "write the draft contents to the confirmed destination");
  require(document.path() == destination.native() && !document.dirty(),
          "adopt the saved destination and clear the dirty state");
  require(document.holds_filesystem_mount(),
          "pin the destination filesystem after Save As");
  document.new_document();
  require(!document.holds_filesystem_mount(),
          "release the filesystem pin when the document closes");

  std::error_code cleanup_error;
  std::filesystem::remove_all(directory, cleanup_error);
  require(!cleanup_error, "remove the temporary test directory");
  return EXIT_SUCCESS;
}
