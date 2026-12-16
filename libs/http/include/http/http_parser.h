#pragma once

#include "http/http_request.h"
#include <string>

namespace http {
class HttpParser {
public:
  static HttpRequest parse(const std::string &raw_request);
};
} // namespace http
