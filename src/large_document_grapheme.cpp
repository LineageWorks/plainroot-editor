#include "large_document_grapheme.hpp"

#include <unicode/ubrk.h>
#include <unicode/uchar.h>
#include <unicode/utext.h>
#include <unicode/utf8.h>

#include <algorithm>
#include <iterator>
#include <memory>

namespace plainroot::editor::prototype::detail {
namespace {

struct UTextCloser final {
  void operator()(UText *text) const noexcept {
    if (text != nullptr)
      utext_close(text);
  }
};

}  // namespace

bool grapheme_boundaries(std::string_view utf8,
                         std::vector<std::size_t> *boundaries) {
  if (boundaries == nullptr ||
      utf8.size() > static_cast<std::size_t>(INT32_MAX))
    return false;
  boundaries->clear();

  UErrorCode status = U_ZERO_ERROR;
  std::unique_ptr<UBreakIterator, decltype(&ubrk_close)> iterator(
      ubrk_open(UBRK_CHARACTER, "root", nullptr, 0, &status), ubrk_close);
  if (U_FAILURE(status) || iterator == nullptr)
    return false;

  UText initial = UTEXT_INITIALIZER;
  std::unique_ptr<UText, UTextCloser> text(utext_openUTF8(
      &initial, utf8.data(), static_cast<std::int64_t>(utf8.size()), &status));
  if (U_FAILURE(status) || text == nullptr)
    return false;
  ubrk_setUText(iterator.get(), text.get(), &status);
  if (U_FAILURE(status))
    return false;

  try {
    for (std::int32_t offset = ubrk_first(iterator.get()); offset != UBRK_DONE;
         offset = ubrk_next(iterator.get())) {
      if (offset < 0 || static_cast<std::size_t>(offset) > utf8.size())
        return false;
      boundaries->push_back(static_cast<std::size_t>(offset));
    }
  } catch (...) {
    return false;
  }
  return !boundaries->empty() && boundaries->front() == 0 &&
         boundaries->back() == utf8.size();
}

bool adjacent_grapheme_boundary(std::string_view utf8, std::size_t offset,
                                int direction, std::size_t *boundary) {
  if (boundary == nullptr || offset > utf8.size() ||
      (direction != -1 && direction != 1))
    return false;
  std::vector<std::size_t> boundaries;
  if (!grapheme_boundaries(utf8, &boundaries))
    return false;

  if (direction > 0) {
    const auto next = std::upper_bound(boundaries.begin(), boundaries.end(),
                                       offset);
    *boundary = next == boundaries.end() ? offset : *next;
  } else {
    const auto current =
        std::lower_bound(boundaries.begin(), boundaries.end(), offset);
    *boundary = current == boundaries.begin() ? 0 : *std::prev(current);
  }
  return true;
}

bool nearest_grapheme_boundary(std::string_view utf8, std::size_t offset,
                               std::size_t *boundary) {
  if (boundary == nullptr || offset > utf8.size())
    return false;
  std::vector<std::size_t> boundaries;
  if (!grapheme_boundaries(utf8, &boundaries))
    return false;

  const auto after =
      std::lower_bound(boundaries.begin(), boundaries.end(), offset);
  if (after == boundaries.end()) {
    *boundary = boundaries.back();
    return true;
  }
  if (*after == offset || after == boundaries.begin()) {
    *boundary = *after;
    return true;
  }
  const std::size_t before = *std::prev(after);
  *boundary = offset - before <= *after - offset ? before : *after;
  return true;
}

bool is_grapheme_context_reset(std::uint32_t codepoint) {
  return u_getIntPropertyValue(static_cast<UChar32>(codepoint),
                               UCHAR_GRAPHEME_CLUSTER_BREAK) == U_GCB_OTHER &&
         u_getIntPropertyValue(static_cast<UChar32>(codepoint),
                               UCHAR_INDIC_CONJUNCT_BREAK) == U_INCB_NONE &&
         !u_hasBinaryProperty(static_cast<UChar32>(codepoint),
                              UCHAR_EXTENDED_PICTOGRAPHIC);
}

}  // namespace plainroot::editor::prototype::detail
