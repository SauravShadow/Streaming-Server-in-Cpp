#include "streaming/file_streamer.h"

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/sendfile.h>
#endif

namespace streaming {

ssize_t FileStreamer::sendChunk(int client_fd, int file_fd, off_t &offset,
                                size_t &remaining) {
#if defined(__linux__)
  while (true) {
    ssize_t n = sendfile(client_fd, file_fd, &offset, remaining);
    if (n > 0) {
      remaining -= static_cast<size_t>(n);
      return n;
    }
    if (n == 0)
      return -1;
    if (errno == EINTR)
      continue;
    if (errno == EAGAIN || errno == EWOULDBLOCK)
      return 0;
    return -1;
  }
#else
  // Portable fallback: read then send. Only used on non-Linux builds.
  char buffer[65536];
  size_t to_read = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
  while (true) {
    ssize_t r = pread(file_fd, buffer, to_read, offset);
    if (r < 0) {
      if (errno == EINTR)
        continue;
      return -1;
    }
    if (r == 0)
      return -1;
    ssize_t sent = send(client_fd, buffer, static_cast<size_t>(r), 0);
    if (sent < 0) {
      if (errno == EINTR)
        continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK)
        return 0;
      return -1;
    }
    offset += sent;
    remaining -= static_cast<size_t>(sent);
    return sent;
  }
#endif
}

bool FileStreamer::stream(int client_fd, const std::string &file_path,
                          size_t start, size_t end) {
  int fd = open(file_path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return false;

  off_t offset = static_cast<off_t>(start);
  size_t remaining = end - start + 1;
  bool success = true;

  while (remaining > 0) {
    ssize_t n = sendChunk(client_fd, fd, offset, remaining);
    if (n > 0)
      continue;
    if (n == 0) {
      // Blocking socket should not return EAGAIN, treat as failure.
      success = false;
      break;
    }
    if (errno != EPIPE && errno != ENOTCONN && errno != ECONNRESET)
      perror("sendfile failed");
    success = false;
    break;
  }

  close(fd);
  return success;
}

} // namespace streaming
