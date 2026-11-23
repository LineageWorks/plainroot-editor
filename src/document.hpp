#pragma once

#include <plainroot/core/filesystem.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace plainroot::editor {

struct Selection final {
  std::size_t anchor = 0;
  std::size_t cursor = 0;
};

struct Match final {
  std::size_t start = 0;
  std::size_t end = 0;
};

class Document final {
 public:
  static constexpr std::uint64_t kMaximumFileBytes =
      PLAINROOT_CORE_FS_DEFAULT_MAX_READ_BYTES;

  Document() = default;
  Document(const Document&) = delete;
  Document& operator=(const Document&) = delete;
  Document(Document&&) noexcept = default;
  Document& operator=(Document&&) noexcept = default;

  const std::string& text() const { return text_; }
  const std::string& path() const { return path_; }
  bool dirty() const { return text_ != saved_text_; }
  bool has_path() const { return !path_.empty(); }
  bool ascii_only() const;

  plainroot_core_fs_result_v1 open(std::string path,
                                   std::int32_t* native_error = nullptr,
                                   std::uint64_t maximum_bytes = kMaximumFileBytes);
  plainroot_core_fs_result_v1 open_loaded_utf8(
      std::string path, std::string_view contents,
      std::int32_t* native_error = nullptr);
  plainroot_core_fs_result_v1 open_recovered_draft(
      std::string_view contents);
  void new_document();
  void revert();
  bool holds_filesystem_mount() const;

  /* Import one edit made by the text-area widget. The widget remains the
   * interactive editing surface; this model owns file state and history. */
  bool accept_widget_edit(std::string_view next_text, Selection next_selection);
  bool replace_range(std::size_t begin, std::size_t end,
                     std::string_view replacement,
                     Selection next_selection);
  bool replace_all(std::string_view needle, std::string_view replacement,
                   Selection next_selection, std::size_t* replaced_count);
  bool undo(Selection* selection);
  bool redo(Selection* selection);
  void set_selection(Selection selection) { selection_ = selection; }
  Selection selection() const { return selection_; }

  bool find_next(std::string_view needle, std::size_t from,
                 Match* match) const;
  bool line_start(std::size_t one_based_line, std::size_t* byte_offset) const;
  void line_column(std::size_t byte_offset, std::size_t* one_based_line,
                   std::size_t* one_based_column) const;

  plainroot_core_fs_result_v1 save(std::string_view destination,
                                   bool overwrite_external,
                                   std::int32_t* native_error = nullptr);
  const std::string& last_saved_text() const { return saved_text_; }

 private:
  class MountLease final {
   public:
    MountLease() = default;
    ~MountLease();
    MountLease(const MountLease&) = delete;
    MountLease& operator=(const MountLease&) = delete;
    MountLease(MountLease&& other) noexcept;
    MountLease& operator=(MountLease&& other) noexcept;

    bool acquire_for_file(std::string_view path, std::int32_t* native_error);
    bool active() const { return directory_fd_ >= 0; }

   private:
    int directory_fd_ = -1;
  };

  struct Edit final {
    std::size_t start = 0;
    std::string removed;
    std::string inserted;
    Selection before;
    Selection after;
    std::chrono::steady_clock::time_point time;
  };

  static bool decode(std::string_view bytes, std::string* text,
                     bool* has_bom, std::string* newline);
  std::string serialize() const;
  bool record_edit(Edit edit);
  void clear_history();

  std::string path_;
  std::string text_;
  std::string saved_text_;
  std::string saved_bytes_;
  std::string newline_ = "\n";
  Selection selection_{};
  std::vector<Edit> undo_;
  std::vector<Edit> redo_;
  bool has_bom_ = false;
  bool saved_file_exists_ = false;
  /* Keep the source filesystem mounted for the lifetime of an open document. */
  MountLease mount_lease_;
};

}  // namespace plainroot::editor
