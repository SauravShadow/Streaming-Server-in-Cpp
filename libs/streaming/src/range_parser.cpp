#include "streaming/range_parser.h"

#include <cctype>
#include <cstdint>
#include <limits>
#include <string_view>

namespace streaming {

namespace {

bool parseSize(std::string_view sv, size_t &out) {
  if (sv.empty())
    return false;
  uint64_t value = 0;
  for (char ch : sv) {
    if (ch < '0' || ch > '9')
      return false;
    value = value * 10 + static_cast<uint64_t>(ch - '0');
    if (value > static_cast<uint64_t>(std::numeric_limits<size_t>::max()))
      return false;
  }
  out = static_cast<size_t>(value);
  return true;
}

std::string_view trimView(std::string_view sv) {
  while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t'))
    sv.remove_prefix(1);
  while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t'))
    sv.remove_suffix(1);
  return sv;
}

} // namespace

Range RangeParser::parse(const std::string &range_header, size_t file_size) {
  Range r{0, file_size > 0 ? file_size - 1 : 0, false};
  if (file_size == 0 || range_header.empty())
    return r;

  std::string_view v = range_header;
  if (v.size() < 6)
    return r;

  static const char prefix[] = "bytes=";
  for (size_t i = 0; i < 6; ++i) {
    if (std::tolower(static_cast<unsigned char>(v[i])) !=
        static_cast<unsigned char>(prefix[i]))
      return r;
  }
  v.remove_prefix(6);

  size_t comma = v.find(',');
  if (comma != std::string_view::npos)
    v = v.substr(0, comma);
  v = trimView(v);

  size_t dash = v.find('-');
  if (dash == std::string_view::npos)
    return r;

  std::string_view start_str = trimView(v.substr(0, dash));
  std::string_view end_str = trimView(v.substr(dash + 1));

  size_t start = 0;
  size_t end = 0;

  if (start_str.empty()) {
    size_t suffix = 0;
    if (!parseSize(end_str, suffix) || suffix == 0)
      return r;
    start = suffix >= file_size ? 0 : file_size - suffix;
    end = file_size - 1;
  } else {
    if (!parseSize(start_str, start))
      return r;
    if (start >= file_size)
      return r;
    if (end_str.empty()) {
      end = file_size - 1;
    } else {
      if (!parseSize(end_str, end))
        return r;
      if (end >= file_size)
        end = file_size - 1;
    }
    if (start > end)
      return r;
  }

  r.start = start;
  r.end = end;
  r.valid = true;
  return r;
}

} // namespace streaming
