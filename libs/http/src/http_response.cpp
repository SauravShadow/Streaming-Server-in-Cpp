#include "http/http_response.h"

#include <algorithm>
#include <cctype>
#include <string>

namespace http {

std::string httpDate(time_t t) {
  char buf[64];
  struct tm tmv;
  gmtime_r(&t, &tmv);
  size_t len = strftime(buf, sizeof(buf), "%a, %d %b %Y %H:%M:%S GMT", &tmv);
  return std::string(buf, len);
}

bool wantKeepAlive(const HttpRequest &req) {
  bool is_http11 = (req.version == "HTTP/1.1");
  const std::string *conn = req.find("Connection");
  if (conn) {
    std::string value = *conn;
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    if (value.find("close") != std::string::npos)
      return false;
    if (value.find("keep-alive") != std::string::npos)
      return true;
  }
  return is_http11;
}

} // namespace http
