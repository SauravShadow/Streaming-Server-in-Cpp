#pragma once

#include "http/http_request.h"
#include "http/http_response.h"

namespace streaming {

class VideoHandler {
public:
  static http::HttpResponse handle(const http::HttpRequest &req);
};

} // namespace streaming
