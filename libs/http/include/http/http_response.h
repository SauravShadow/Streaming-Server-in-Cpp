#pragma once

#include <ctime>
#include <string>
#include <sys/types.h>

#include "http/http_request.h"

namespace http {

struct HttpResponse {
  std::string head; // status line + headers + blank line
  std::string body; // inline body (HTML, errors)
  int file_fd = -1; // optional file body, streamed with sendfile
  off_t file_offset = 0;
  size_t file_length = 0;
  bool keep_alive = true;
};

// RFC 7231 IMF-fixdate, e.g. "Sun, 06 Nov 1994 08:49:37 GMT".
std::string httpDate(time_t t);

// Whether the connection should be kept alive after this request.
bool wantKeepAlive(const HttpRequest &req);

} // namespace http
