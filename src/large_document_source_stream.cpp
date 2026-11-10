#include "large_document_source_prototype.hpp"
#include "large_document_piece_table_prototype.hpp"

#include <array>
#include <cerrno>
#include <fcntl.h>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>

namespace plainroot::editor::prototype {

LargeDocumentStreamSink::~LargeDocumentStreamSink() {
  if (fd >= 0) close(fd);
}

RequestStatus LargeDocumentSource::request_stream_range(
    std::uint64_t offset, std::uint64_t length,
    std::uint64_t expected_revision, int output_fd,
    std::uint64_t *request_id) {
  if (request_id != nullptr) *request_id = 0;
  if (request_id == nullptr || output_fd < 0 ||
      length > static_cast<std::uint64_t>(
                   std::numeric_limits<off_t>::max()))
    return RequestStatus::invalid_argument;

  struct stat info {};
  const int flags = fcntl(output_fd, F_GETFL);
  if (flags < 0 || fstat(output_fd, &info) < 0)
    return RequestStatus::io_error;
  if (!S_ISREG(info.st_mode) || info.st_size != 0 ||
      (flags & O_ACCMODE) == O_RDONLY || (flags & O_APPEND) != 0)
    return RequestStatus::invalid_argument;

  const int duplicate = fcntl(output_fd, F_DUPFD_CLOEXEC, 0);
  if (duplicate < 0) return RequestStatus::io_error;

  Request request;
  request.kind = Request::Kind::stream_range;
  request.document_revision = expected_revision;
  request.offset = offset;
  request.range_length = length;
  try {
    request.stream_sink =
        std::make_shared<LargeDocumentStreamSink>(duplicate);
  } catch (...) {
    close(duplicate);
    return RequestStatus::out_of_memory;
  }
  return queue_request(std::move(request), request_id);
}

SourceError LargeDocumentSource::stream_range(
    const Request &request, ViewCompletion *completion) {
  if (completion == nullptr || editable_ == nullptr ||
      request.stream_sink == nullptr || request.stream_sink->fd < 0)
    return SourceError::io_error;
  if (request.offset > editable_->size_bytes() ||
      request.range_length > editable_->size_bytes() - request.offset)
    return SourceError::out_of_range;

  std::array<char, 64 * 1024> buffer{};
  while (completion->stream_bytes_written < request.range_length) {
    if (request.stream_sink->cancelled.load(std::memory_order_acquire))
      return SourceError::cancelled;
    const std::uint64_t remaining =
        request.range_length - completion->stream_bytes_written;
    const std::size_t requested = static_cast<std::size_t>(
        remaining < buffer.size() ? remaining : buffer.size());
    std::size_t bytes_read = 0;
    SourceError result = editable_->read(
        request.offset + completion->stream_bytes_written,
        std::span<char>(buffer.data(), requested), &bytes_read,
        &completion->native_error);
    if (result != SourceError::none) return result;
    if (bytes_read == 0) return SourceError::io_error;

    std::size_t chunk_written = 0;
    while (chunk_written < bytes_read) {
      if (request.stream_sink->cancelled.load(std::memory_order_acquire))
        return SourceError::cancelled;
      const auto count = pwrite(
          request.stream_sink->fd, buffer.data() + chunk_written,
          bytes_read - chunk_written,
          static_cast<off_t>(completion->stream_bytes_written));
      if (count > 0) {
        const auto accepted = static_cast<std::size_t>(count);
        chunk_written += accepted;
        completion->stream_bytes_written += accepted;
      } else if (count < 0 && errno == EINTR) {
        continue;
      } else {
        completion->native_error = errno;
        return SourceError::io_error;
      }
    }
  }
  return SourceError::none;
}

}  // namespace plainroot::editor::prototype
