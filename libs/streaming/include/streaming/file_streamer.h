#pragma once

#include <cstddef>
#include <string>
#include <sys/types.h>

namespace streaming {

class FileStreamer {
public:
  // Non-blocking send of file bytes to client_fd.
  // Returns >0 bytes sent, 0 if the socket would block (EAGAIN/EWOULDBLOCK),
  // -1 on error.
  static ssize_t sendChunk(int client_fd, int file_fd, off_t &offset,
                           size_t &remaining);

  // Legacy blocking helper (kept for API compatibility).
  static bool stream(int client_fd, const std::string &file_path, size_t start,
                     size_t end);
};

} // namespace streaming
