#include "http/http_parser.h"

#include <cctype>
#include <string_view>

namespace http {

namespace {

std::string toLower(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (char ch : sv) {
    out.push_back(static_cast<char>(
        std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

std::string_view trim(std::string_view sv) {
  while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t'))
    sv.remove_prefix(1);
  while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t'))
    sv.remove_suffix(1);
  return sv;
}

} // namespace

HttpRequest HttpParser::parse(const std::string &raw_request) {
  HttpRequest req;
  req.headers.reserve(16);

  const size_t n = raw_request.size();
  size_t pos = 0;

  // Request line
  size_t line_end = raw_request.find("\r\n", pos);
  if (line_end == std::string::npos)
    line_end = n;

  std::string_view request_line(raw_request.data() + pos, line_end - pos);
  size_t sp1 = request_line.find(' ');
  if (sp1 != std::string_view::npos) {
    req.method = std::string(request_line.substr(0, sp1));
    size_t sp2 = request_line.find(' ', sp1 + 1);
    size_t target_end = (sp2 == std::string_view::npos) ? request_line.size() : sp2;
    std::string_view target = request_line.substr(sp1 + 1, target_end - sp1 - 1);
    if (sp2 != std::string_view::npos)
      req.version = std::string(trim(request_line.substr(sp2 + 1)));

    size_t q = target.find('?');
    if (q != std::string_view::npos) {
      req.path = std::string(target.substr(0, q));
      req.query = std::string(target.substr(q + 1));
    } else {
      req.path = std::string(target);
    }
  }

  if (line_end >= n)
    return req;

  // Headers
  pos = line_end + 2;
  while (pos < n) {
    size_t eol = raw_request.find("\r\n", pos);
    if (eol == std::string::npos)
      eol = n;
    std::string_view header_line(raw_request.data() + pos, eol - pos);
    if (header_line.empty())
      break;

    size_t colon = header_line.find(':');
    if (colon != std::string_view::npos) {
      std::string key = toLower(trim(header_line.substr(0, colon)));
      std::string value(trim(header_line.substr(colon + 1)));
      if (!key.empty())
        req.headers.emplace_back(std::move(key), std::move(value));
    }

    if (eol >= n)
      break;
    pos = eol + 2;
  }

  return req;
}

} // namespace http
