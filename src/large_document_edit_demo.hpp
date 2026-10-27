#pragma once

#include "large_document_source_prototype.hpp"

#include <cstdint>

namespace plainroot::editor::prototype {

bool run_edit_demo(LargeDocumentSource &source,
                   std::uint64_t initial_revision);

} // namespace plainroot::editor::prototype
