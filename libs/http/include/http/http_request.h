#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace http {

struct HttpRequest {
  std::string method;
  std::string path;
  std::string version;
  std::string query;

  // Header names are stored lowercased, in arrival order.
  std::vector<std::pair<std::string, std::string>> headers;

  // Case-insensitive lookup (name may be given in any case).
  const std::string *find(std::string_view name) const {
    for (const auto &h : headers) {
      if (h.first.size() != name.size())
        continue;
      bool equal = true;
      for (size_t i = 0; i < name.size(); ++i) {
        unsigned char a = static_cast<unsigned char>(h.first[i]);
        unsigned char b = static_cast<unsigned char>(name[i]);
        if (a >= 'A' && a <= 'Z')
          a = static_cast<unsigned char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z')
          b = static_cast<unsigned char>(b - 'A' + 'a');
        if (a != b) {
          equal = false;
          break;
        }
      }
      if (equal)
        return &h.second;
    }
    return nullptr;
  }

  bool has(std::string_view name) const { return find(name) != nullptr; }
};

} // namespace http
