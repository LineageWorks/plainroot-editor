#include "document.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <system_error>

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

  std::error_code cleanup_error;
  std::filesystem::remove_all(directory, cleanup_error);
  require(!cleanup_error, "remove the temporary test directory");
  return EXIT_SUCCESS;
}
