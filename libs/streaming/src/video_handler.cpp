#include "streaming/video_handler.h"
#include "streaming/file_streamer.h"
#include "streaming/range_parser.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

namespace streaming {

namespace {

int hexValue(char ch) {
  if (ch >= '0' && ch <= '9')
    return ch - '0';
  if (ch >= 'a' && ch <= 'f')
    return ch - 'a' + 10;
  if (ch >= 'A' && ch <= 'F')
    return ch - 'A' + 10;
  return -1;
}

std::string decodeUrlPath(const std::string &path) {
  std::string decoded;
  decoded.reserve(path.size());

  for (size_t i = 0; i < path.size(); ++i) {
    if (path[i] == '%' && i + 2 < path.size()) {
      int hi = hexValue(path[i + 1]);
      int lo = hexValue(path[i + 2]);
      if (hi >= 0 && lo >= 0) {
        decoded.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    if (path[i] == '+') {
      decoded.push_back(' ');
    } else {
      decoded.push_back(path[i]);
    }
  }

  return decoded;
}

std::string encodeUrlPath(const std::string &path) {
  static const char digits[] = "0123456789ABCDEF";
  std::string encoded;
  encoded.reserve(path.size() + 8);

  for (unsigned char ch : path) {
    if (std::isalnum(ch) || ch == '/' || ch == '-' || ch == '_' || ch == '.' ||
        ch == '~') {
      encoded.push_back(static_cast<char>(ch));
    } else {
      encoded.push_back('%');
      encoded.push_back(digits[ch >> 4]);
      encoded.push_back(digits[ch & 15]);
    }
  }

  return encoded;
}

std::string escapeHtml(const std::string &text) {
  std::string escaped;

  for (char ch : text) {
    switch (ch) {
    case '&':
      escaped += "&amp;";
      break;
    case '<':
      escaped += "&lt;";
      break;
    case '>':
      escaped += "&gt;";
      break;
    case '"':
      escaped += "&quot;";
      break;
    default:
      escaped.push_back(ch);
      break;
    }
  }

  return escaped;
}

std::string getContentType(const std::string &file_path) {
  std::filesystem::path path(file_path);
  std::string ext = path.extension().string();

  for (char &ch : ext) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }

  if (ext == ".mp4")
    return "video/mp4";
  if (ext == ".mkv")
    return "video/webm";
  if (ext == ".webm")
    return "video/webm";
  if (ext == ".mov")
    return "video/quicktime";
  if (ext == ".avi")
    return "video/x-msvideo";
  if (ext == ".webp")
    return "image/webp";
  if (ext == ".jpg" || ext == ".jpeg" || ext == ".jfif")
    return "image/jpeg";
  if (ext == ".png")
    return "image/png";
  if (ext == ".avif")
    return "image/avif";

  return "application/octet-stream";
}

bool hasParentTraversal(const std::string &path) {
  size_t pos = 0;
  while (pos <= path.size()) {
    size_t slash = path.find('/', pos);
    size_t end = (slash == std::string::npos) ? path.size() : slash;
    if (end - pos == 2 && path[pos] == '.' && path[pos + 1] == '.')
      return true;
    if (slash == std::string::npos)
      break;
    pos = slash + 1;
  }
  return false;
}

// Resolve the media root once instead of stat()ing four candidate paths on
// every request.
const std::string &mediaRootPrefix() {
  static const std::string prefix = []() {
    static const char *bases[] = {".", "..", "../..", "../../.."};
    for (const char *base : bases) {
      std::string candidate = std::string(base) + "/video";
      struct stat st;
      if (stat(candidate.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
        return std::string(base);
    }
    return std::string(".");
  }();
  return prefix;
}

std::string resolveVideoPath(const std::string &request_path) {
  return mediaRootPrefix() + request_path;
}

bool isVideoFile(const std::filesystem::path &path) {
  std::string ext = path.extension().string();

  for (char &ch : ext) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }

  return ext == ".mp4" || ext == ".mkv" || ext == ".webm" || ext == ".mov" ||
         ext == ".avi";
}

bool isImageFile(const std::filesystem::path &path) {
  std::string ext = path.extension().string();

  for (char &ch : ext) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }

  return ext == ".webp" || ext == ".jpg" || ext == ".jpeg" || ext == ".png" ||
         ext == ".jfif" || ext == ".avif";
}

std::string displayTitle(const std::string &name) {
  std::string title = name;
  std::replace(title.begin(), title.end(), '_', ' ');
  if (title.length() > 4 && title.substr(title.length() - 4) == ".mkv") title = title.substr(0, title.length() - 4);
  if (title.length() > 4 && title.substr(title.length() - 4) == ".mp4") title = title.substr(0, title.length() - 4);
  return title;
}

std::string getSeriesDescription(const std::filesystem::path &series_path) {
  std::error_code ec;
  if (std::filesystem::is_directory(series_path, ec)) {
    for (const auto &entry : std::filesystem::directory_iterator(
             series_path,
             std::filesystem::directory_options::skip_permission_denied, ec)) {
      if (entry.is_regular_file() && entry.path().extension() == ".txt") {
        std::ifstream ifs(entry.path());
        if (ifs.good()) {
          std::string content((std::istreambuf_iterator<char>(ifs)),
                              std::istreambuf_iterator<char>());
          if (!content.empty()) return content;
        }
      }
    }
  }
  return "A high-performance media shelf powered by C++.";
}

std::string findCoverForDirectory(const std::filesystem::path &dir_path) {
  std::error_code ec;
  if (!std::filesystem::is_directory(dir_path, ec))
    return "";
  for (const auto &entry : std::filesystem::directory_iterator(
           dir_path,
           std::filesystem::directory_options::skip_permission_denied, ec)) {
    if (entry.is_regular_file() && isImageFile(entry.path())) {
      return entry.path().string();
    }
  }
  return "";
}

std::string findCoverForSeries(const std::filesystem::path &series_path) {
  std::error_code ec;
  if (!std::filesystem::is_directory(series_path, ec))
    return "";

  // Prefer a cover living directly in the series directory (cheap); only fall
  // back to a recursive scan when none is found.
  for (const auto &entry : std::filesystem::directory_iterator(
           series_path,
           std::filesystem::directory_options::skip_permission_denied, ec)) {
    if (entry.is_regular_file() && isImageFile(entry.path())) {
      return entry.path().string();
    }
  }

  for (const auto &entry : std::filesystem::recursive_directory_iterator(
           series_path,
           std::filesystem::directory_options::skip_permission_denied, ec)) {
    if (entry.is_regular_file() && isImageFile(entry.path())) {
      return entry.path().string();
    }
  }

  return "";
}

std::string makeVideoUrl(const std::string &request_path,
                         const std::string &relative_path) {
  std::string href = request_path;

  if (!href.empty() && href.back() != '/')
    href += "/";

  href += encodeUrlPath(relative_path);
  return href;
}

std::string makeAssetUrl(const std::string &request_path,
                         const std::filesystem::path &directory_path,
                         const std::filesystem::path &asset_path) {
  std::string relative_path =
      asset_path.lexically_relative(directory_path).string();
  return makeVideoUrl(request_path, relative_path);
}

std::string getTopLevelFolder(const std::filesystem::path &relative_path) {
  if (!relative_path.has_parent_path())
    return "Library";

  auto it = relative_path.begin();
  return it->string();
}

struct SeriesSection {
  std::string name;
  std::string cover_url;
  std::string description;
  std::vector<std::string> videos;
};

// Small TTL cache for rendered pages/pages-with-directory-listings so that
// repeated requests do not re-walk the filesystem.
struct CachedPage {
  std::shared_ptr<const std::string> body;
  int64_t created_ms;
};

std::mutex page_cache_mutex;
std::unordered_map<std::string, CachedPage> page_cache;
constexpr int64_t kPageCacheTtlMs = 2000;
constexpr size_t kPageCacheMaxEntries = 128;

int64_t steadyNowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch())
      .count();
}

std::shared_ptr<const std::string> getCachedPage(const std::string &key) {
  std::lock_guard<std::mutex> lock(page_cache_mutex);
  auto it = page_cache.find(key);
  if (it == page_cache.end())
    return nullptr;
  if (steadyNowMs() - it->second.created_ms > kPageCacheTtlMs) {
    page_cache.erase(it);
    return nullptr;
  }
  return it->second.body;
}

void putCachedPage(const std::string &key,
                   std::shared_ptr<const std::string> body) {
  std::lock_guard<std::mutex> lock(page_cache_mutex);
  int64_t now = steadyNowMs();
  if (page_cache.size() >= kPageCacheMaxEntries) {
    for (auto it = page_cache.begin(); it != page_cache.end();) {
      if (now - it->second.created_ms > kPageCacheTtlMs)
        it = page_cache.erase(it);
      else
        ++it;
    }
    if (page_cache.size() >= kPageCacheMaxEntries)
      page_cache.clear();
  }
  page_cache[key] = CachedPage{std::move(body), now};
}

std::string connectionHeader(bool keep_alive) {
  return std::string("Connection: ") +
         (keep_alive ? "keep-alive" : "close") + "\r\n";
}

http::HttpResponse htmlResponse(const http::HttpRequest &req,
                                const std::string &body, bool keep_alive) {
  http::HttpResponse resp;
  resp.keep_alive = keep_alive;
  resp.head.reserve(256);
  resp.head += "HTTP/1.1 200 OK\r\n";
  resp.head += "Content-Type: text/html; charset=utf-8\r\n";
  resp.head += "Content-Length: " + std::to_string(body.size()) + "\r\n";
  resp.head += "Cache-Control: no-cache\r\n";
  resp.head += "Date: " + http::httpDate(std::time(nullptr)) + "\r\n";
  resp.head += connectionHeader(keep_alive);
  resp.head += "\r\n";
  if (req.method != "HEAD")
    resp.body = body;
  return resp;
}

http::HttpResponse errorResponse(int status, const char *reason,
                                 const std::string &extra_headers,
                                 bool keep_alive) {
  http::HttpResponse resp;
  resp.keep_alive = keep_alive;
  resp.head.reserve(256);
  resp.head += "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\n";
  resp.head += extra_headers;
  resp.head += "Content-Length: 0\r\n";
  resp.head += "Date: " + http::httpDate(std::time(nullptr)) + "\r\n";
  resp.head += connectionHeader(keep_alive);
  resp.head += "\r\n";
  return resp;
}

std::string formatEtag(const struct stat &st) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "\"%llx-%llx\"",
                static_cast<unsigned long long>(st.st_mtime),
                static_cast<unsigned long long>(st.st_size));
  return std::string(buf);
}

bool parseHttpDate(const std::string &value, time_t &out) {
  struct tm tmv{};
  if (strptime(value.c_str(), "%a, %d %b %Y %H:%M:%S GMT", &tmv) == nullptr)
    return false;
  out = timegm(&tmv);
  return true;
}

std::string_view trimView(std::string_view sv) {
  while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t'))
    sv.remove_prefix(1);
  while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t'))
    sv.remove_suffix(1);
  return sv;
}

bool etagTokenMatches(std::string_view token, const std::string &etag,
                      bool weak_compare) {
  token = trimView(token);
  if (token.empty())
    return false;
  if (token == "*")
    return true;
  const bool weak = token.size() >= 2 && token[0] == 'W' && token[1] == '/';
  if (weak) {
    if (!weak_compare)
      return false; // weak ETags never strong-match (If-Range)
    token.remove_prefix(2);
  }
  return token == etag;
}

bool etagListMatches(const std::string &header_value, const std::string &etag,
                     bool weak_compare) {
  std::string_view sv = header_value;
  while (!sv.empty()) {
    size_t comma = sv.find(',');
    std::string_view token =
        (comma == std::string_view::npos) ? sv : sv.substr(0, comma);
    if (etagTokenMatches(token, etag, weak_compare))
      return true;
    if (comma == std::string_view::npos)
      break;
    sv.remove_prefix(comma + 1);
  }
  return false;
}

std::string buildPlayerPage(const http::HttpRequest &req, const std::string &video_path) {
  std::string video_url = video_path; // this is the direct URL to the video file, e.g. /video/Oregairu/01.mkv
  std::string encoded_video_url = encodeUrlPath(video_path);
  
  // Find next episode logic
  std::string fs_path = resolveVideoPath(video_path);
  std::string next_episode_url = "";
  
  if (!fs_path.empty()) {
    std::filesystem::path p(fs_path);
    if (std::filesystem::exists(p.parent_path())) {
      std::vector<std::string> episodes;
      for (const auto &entry : std::filesystem::directory_iterator(p.parent_path())) {
        if (entry.is_regular_file() && isVideoFile(entry.path())) {
           episodes.push_back(entry.path().filename().string());
        }
      }
      std::sort(episodes.begin(), episodes.end());
      
      std::string current_filename = p.filename().string();
      for (size_t i = 0; i < episodes.size(); ++i) {
        if (episodes[i] == current_filename && i + 1 < episodes.size()) {
          // Found next episode!
          std::string base_req_path = req.path; // e.g. /watch/video/Oregairu/01.mkv
          // We need to replace the last part.
          size_t last_slash = base_req_path.find_last_of('/');
          if (last_slash != std::string::npos) {
              next_episode_url = base_req_path.substr(0, last_slash + 1) + encodeUrlPath(episodes[i+1]);
          }
          break;
        }
      }
    }
  }

  std::ostringstream body;
  body << R"(<!doctype html><html><head><meta charset="utf-8">)"
       << R"(<meta name="viewport" content="width=device-width, initial-scale=1">)"
       << R"(<title>Player</title><style>)"
       << R"(:root{color-scheme:dark;--bg:#0b0b0b;--panel:#171717;--text:#f3efe6;--accent:#e3483b;--line:#3a342d;}*{box-sizing:border-box}body{margin:0;font-family:Inter,Arial,sans-serif;background:var(--bg);color:var(--text);display:flex;flex-direction:column;height:100vh;}a{color:inherit}.topbar{display:flex;justify-content:space-between;padding:15px 30px;border-bottom:1px solid var(--line);background:#000;}.brand{font-weight:bold;text-decoration:none;}.btn{background:var(--accent);color:#fff;padding:8px 16px;border-radius:4px;text-decoration:none;font-weight:bold;}.player-container{flex:1;display:flex;justify-content:center;align-items:center;padding:20px;background:#050505;}video{width:100%;max-width:1200px;max-height:100%;border-radius:8px;background:#000;box-shadow: 0 10px 40px rgba(0,0,0,0.8);}.bottom-bar{padding:20px 30px;display:flex;justify-content:space-between;align-items:center;background:#111;border-top:1px solid var(--line);}.title{font-size:24px;font-weight:bold;}.subtitle{color:#888;font-size:14px;margin-top:4px;})"
       << R"(</style></head><body>)"
       << R"(<header class="topbar"><a href="/" class="brand">&larr; Back to Library</a></header>)"
       << R"(<div class="player-container"><video controls autoplay>)"
       << R"(<source src=")" << encoded_video_url << R"(" type=")" << getContentType(fs_path) << R"("></video></div>)"
       << R"(<div class="bottom-bar"><div><div class="title">)" << escapeHtml(displayTitle(std::filesystem::path(fs_path).filename().string())) << R"(</div></div>)";
  
  if (!next_episode_url.empty()) {
        body << R"(<a href=")" << next_episode_url << R"(" class="btn">Next Episode &rarr;</a>)";
  }
  
  body << R"(</div></body></html>)";

  return body.str();
}

std::string buildLibraryPage(const http::HttpRequest &req,
                             const std::string &directory_path) {
  
  bool is_root = (req.path == "/" || req.path == "/video" || req.path == "/video/");

  struct VideoEntry {
    std::string relative;
    std::filesystem::path full_path;
  };
  std::vector<VideoEntry> videos;
  const std::filesystem::path dir_path(directory_path);

  for (const auto &entry : std::filesystem::recursive_directory_iterator(
           dir_path,
           std::filesystem::directory_options::skip_permission_denied)) {
    if (entry.is_regular_file() && isVideoFile(entry.path())) {
      std::string rel = entry.path().lexically_relative(dir_path).string();
      videos.push_back(VideoEntry{std::move(rel), entry.path()});
    }
  }

  std::sort(videos.begin(), videos.end(),
            [](const VideoEntry &left, const VideoEntry &right) {
              return left.relative < right.relative;
            });

  std::vector<SeriesSection> sections;

  for (const auto &video : videos) {
    std::filesystem::path relative_path(video.relative);
    std::string section_name;
    if (is_root) {
        section_name = getTopLevelFolder(relative_path);
    } else {
        if (relative_path.has_parent_path()) {
            section_name = getTopLevelFolder(relative_path);
        } else {
            section_name = "Extras"; 
        }
    }

    auto existing = std::find_if(
        sections.begin(), sections.end(),
        [&section_name](const SeriesSection &section) {
          return section.name == section_name;
        });

    if (existing == sections.end()) {
      SeriesSection section;
      section.name = section_name;

      std::filesystem::path series_dir = dir_path / section_name;

      std::filesystem::path cover_path = findCoverForSeries(series_dir);
      if (!cover_path.empty()) {
         section.cover_url = makeAssetUrl(req.path, dir_path, cover_path);
      }

      section.description = getSeriesDescription(series_dir);
      section.videos.push_back(video.relative);
      sections.push_back(std::move(section));
    } else {
      existing->videos.push_back(video.relative);
    }
  }

  std::ostringstream body;
  body << R"(<!doctype html><html><head><meta charset="utf-8">)"
       << R"(<meta name="viewport" content="width=device-width, initial-scale=1">)"
       << R"(<title>Streaming Library</title><style>)"
       << R"(:root{color-scheme:dark;--bg:#0b0b0b;--panel:#171717;--panel-2:#202020;--text:#f3efe6;--muted:#b7aea2;--line:#3a342d;--accent:#e3483b;--accent-2:#65c18c;}*{box-sizing:border-box}body{margin:0;font-family:Inter,Arial,sans-serif;background:var(--bg);color:var(--text);}a{color:inherit;text-decoration:none}.shell{min-height:100vh;background:linear-gradient(180deg,rgba(227,72,59,.16),rgba(11,11,11,.2) 360px),#0b0b0b}.topbar{display:flex;justify-content:space-between;gap:16px;align-items:center;padding:20px clamp(16px,4%,56px);border-bottom:1px solid var(--line);background:rgba(11,11,11,.92);position:sticky;top:0;z-index:10}.brand{font-weight:800;letter-spacing:0;text-transform:uppercase}.navlink{border:1px solid var(--line);padding:10px 14px;border-radius:8px;color:var(--muted)}.hero{display:grid;grid-template-columns:minmax(0,1.1fr) minmax(260px,.9fr);gap:32px;align-items:end;padding:48px clamp(16px,4%,56px) 28px}.eyebrow{color:var(--accent-2);font-weight:700;text-transform:uppercase;font-size:13px;letter-spacing:0}.hero h1{font-size:44px;line-height:1.05;margin:12px 0 10px;max-width:820px}.hero h2{font-size:24px;line-height:1.2;margin:0 0 18px;color:var(--accent);font-weight:800}.hero p{font-size:18px;line-height:1.65;color:var(--muted);max-width:820px}.hero-cover{width:100%;max-height:420px;object-fit:cover;border-radius:8px;border:1px solid var(--line);box-shadow:0 24px 80px rgba(0,0,0,.5)}.library{padding:20px clamp(16px,4%,56px) 56px}.section{border-top:1px solid var(--line);padding:28px 0}.section-head{display:grid;grid-template-columns:150px minmax(0,1fr);gap:20px;align-items:start}.poster{width:100%;aspect-ratio:2/3;object-fit:cover;border-radius:8px;border:1px solid var(--line);background:var(--panel-2)}.poster-fallback{width:100%;aspect-ratio:2/3;border-radius:8px;border:1px solid var(--line);background:linear-gradient(135deg,#191919,#2a1f1f);display:grid;place-items:center;color:var(--muted);font-weight:800}.section h2{font-size:28px;margin:0 0 10px}.section p{margin:0;color:var(--muted);line-height:1.6}.episodes{display:grid;grid-template-columns:repeat(auto-fill,minmax(200px,1fr));gap:24px;margin-top:22px}.episode{display:block;background:var(--panel);border:1px solid var(--line);border-radius:8px;padding:14px 16px;color:var(--text);transition:0.2s}.episode:hover{border-color:var(--accent);background:#211817;transform:translateY(-2px);}.episode small{display:block;color:var(--accent-2);margin-top:8px}.series-card{display:flex;flex-direction:column;gap:12px;transition:0.2s;}.series-card:hover{transform:translateY(-4px);}.series-card-title{font-weight:bold;font-size:18px;text-align:center}.empty{padding:32px;border:1px solid var(--line);border-radius:8px;background:var(--panel);color:var(--muted)}@media (max-width:760px){.hero{grid-template-columns:1fr;padding-top:32px}.hero h1{font-size:34px}.section-head{grid-template-columns:96px minmax(0,1fr)}})"
       << R"(</style></head><body><main class="shell">)"
       << R"(<header class="topbar"><a href="/" class="brand">Saurav Subaru Stream</a><a class="navlink" href="/video/how-it-works">How it works</a></header>)";

  if (is_root) {
      std::string root_cover = findCoverForDirectory(directory_path);
      std::string hero_cover_url;
      if (!root_cover.empty()) {
          hero_cover_url = makeAssetUrl(req.path, directory_path, root_cover);
      }
      
      body << R"(<section class="hero"><div><div class="eyebrow">Now streaming</div><h1>Subaru welcomes you to this page</h1>)"
           << R"(<p>A high-performance media shelf powered by C++.</p></div>)";
           
      if (!hero_cover_url.empty()) {
          body << R"(<img class="hero-cover" src=")" << hero_cover_url << R"(" alt="Hero cover">)";
      }
      body << R"(</section>)";

      body << R"(<section class="library">)";
      if (sections.empty()) {
          body << R"(<div class="empty">No videos found yet. Add Media inside the video folder.</div>)";
      } else {
          body << R"(<h2>Library</h2><div class="episodes" style="grid-template-columns:repeat(auto-fill,minmax(180px,1fr));">)";
          for (const SeriesSection &section : sections) {
              std::string series_href = req.path;
              if (!series_href.empty() && series_href.back() != '/') series_href += "/";
              series_href += encodeUrlPath(section.name);
              
              body << R"(<a class="series-card" href=")" << series_href << R"("><div>)";
              if (!section.cover_url.empty()) {
                  body << R"(<img class="poster" src=")" << section.cover_url << R"(" alt="cover">)";
              } else {
                  body << R"(<div class="poster-fallback"></div>)";
              }
              body << R"(</div><div class="series-card-title">)" << escapeHtml(displayTitle(section.name)) << R"(</div></a>)";
          }
          body << R"(</div>)";
      }
      body << R"(</section>)";
  } else {
      // In a series directory
      std::string series_name = std::filesystem::path(directory_path).filename().string();
      std::string series_desc = getSeriesDescription(directory_path);
      
      std::string series_cover;
      std::filesystem::path cover_path = findCoverForSeries(directory_path);
      if (!cover_path.empty()) {
         series_cover = makeAssetUrl(req.path, directory_path, cover_path);
      }

      body << R"(<section class="hero"><div><div class="eyebrow">Series</div><h1>)" << escapeHtml(displayTitle(series_name)) << R"(</h1><p>)" << escapeHtml(series_desc) << R"(</p></div>)";
      if (!series_cover.empty()) {
          body << R"(<img class="hero-cover" style="width:250px;aspect-ratio:2/3;object-fit:cover;" src=")" << series_cover << R"(" alt="cover">)";
      } else {
          // If no global cover found, fallback
          // We can use an empty div if preferred.
      }
      body << R"(</section>)";
      
      body << R"(<section class="library">)";
      
      for (const SeriesSection &section : sections) {
          body << R"(<div style="margin-bottom: 36px;">)";
          body << R"(<h2 style="font-size:22px;color:var(--text);border-bottom:1px solid var(--line);padding-bottom:12px;margin-bottom:16px;">)" << escapeHtml(displayTitle(section.name)) << R"(</h2>)";
          body << R"(<div class="episodes" style="grid-template-columns:repeat(auto-fill,minmax(300px,1fr));gap:12px;margin-top:0;">)";
          
          for (const auto &relative_path : section.videos) {
              // Relative to directory_path, make absolute URL for player
              // Then encode.
              std::string video_href = makeVideoUrl(req.path, relative_path);
              if (video_href.find("/video/") == 0) {
                 video_href = "/watch" + video_href;
              }

              std::string label = std::filesystem::path(relative_path).filename().string();
              
              body << R"(<a class="episode" href=")" << video_href << R"(">)"
                   << escapeHtml(displayTitle(label)) << R"(</a>)";
          }
          body << R"(</div></div>)";
      }
      body << R"(</section>)";
  }

  body << R"(</main></body></html>)";
  return body.str();
}

std::string buildHowItWorksPage() {
  return R"HTML(<!doctype html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1"><title>How It Works</title><style>:root{color-scheme:dark;--bg:#0b0b0b;--panel:#171717;--panel-2:#202020;--text:#f3efe6;--muted:#b7aea2;--line:#3a342d;--accent:#e3483b;--accent-2:#65c18c}*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--text);font-family:Inter,Arial,sans-serif}.page{max-width:1100px;margin:0 auto;padding:32px 18px 72px}.nav-container{display:flex;justify-content:space-between;align-items:center;margin-bottom:32px}.nav{display:inline-block;color:var(--muted);text-decoration:none;border:1px solid var(--line);border-radius:8px;padding:10px 14px}.nav:hover{border-color:var(--accent);color:var(--text)}.eyebrow{color:var(--accent-2);font-weight:800;text-transform:uppercase;font-size:13px}h1{font-size:56px;line-height:1.05;margin:10px 0 18px;font-weight:900;background:linear-gradient(90deg, #f3efe6, #e3483b);-webkit-background-clip:text;-webkit-text-fill-color:transparent}h2{font-size:24px;margin:12px 0 12px}p,li{color:var(--muted);line-height:1.7;font-size:17px}.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(280px,1fr));gap:16px}.panel{border:1px solid var(--line);border-radius:8px;background:var(--panel);padding:22px;margin-top:18px}.wide{margin-top:22px}code{color:var(--accent-2)}strong{color:var(--text)}pre{overflow:auto;background:#090909;border:1px solid var(--line);border-radius:8px;padding:16px;color:var(--muted);line-height:1.5}</style><script type="module">import mermaid from 'https://cdn.jsdelivr.net/npm/mermaid@10/dist/mermaid.esm.min.mjs';mermaid.initialize({ startOnLoad: true, theme: 'dark' });</script></head><body><main class="page"><div class="nav-container"><a class="nav" href="/">Back to library</a><a class="nav" href="https://github.com/SauravShadow/Streaming-Server-in-Cpp" target="_blank" style="background:var(--accent);color:#fff;border:none">View on GitHub &nearr;</a></div><div class="eyebrow">Project details</div><h1>Under the Hood:<br>Subaru's Streaming Engine</h1><p>This project is a high-performance C++ video streaming backend. It bypasses heavy frameworks to interface directly with Linux's networking stack for maximum throughput.</p><section class="panel wide"><h2>High-Level Design (HLD)</h2><p style="margin-bottom:20px">The overall infrastructure and traffic flow, showing how requests move from the public internet to the internal streaming engine.</p><div class="mermaid">
graph TD
    subgraph "Public Traffic"
        User([🌐 User Browser]) -->|Public URL| CF[☁️ Cloudflare Network]
        CF -->|Secure Tunnel| T[🔒 Cloudflared Service]
    end

    subgraph "Infrastructure"
        T -->|Port 9000| Server[🚀 C++ Streaming Server]
        Server -->|Recursive Scanning| Disk[(📂 Media Storage)]
    end

    subgraph "Automation"
        GitHub[🐙 GitHub Repo] -- "Push Event" --> Runner[⚙️ Self-Hosted Runner]
        Runner -- "Docker Build & Deploy" --> Server
    end
    
    style Server fill:#e3483b,color:#fff
</div></section><section class="panel wide"><h2>Low-Level Design (LLD)</h2><p style="margin-bottom:20px">The diagram below shows how a single request propagates through the internal C++ architecture, from socket acceptance to zero-copy data transmission.</p><div class="mermaid">
graph TD
    Client[🌐 Web Browser] -->|HTTP GET /video/ep1.mp4| Server[🚀 C++ Server App]
    
    subgraph "Core Infrastructure"
        Server -->|Accept| TCP[📡 Network: TcpServer]
        TCP -->|Hand off| Pool[⚙️ Core: ThreadPool]
    end
    
    subgraph "Request Processing"
        Pool -->|Parse Sync| Parser[📝 HTTP: Parser]
        Parser -->|Map Path| Handler[🎥 Streaming: VideoHandler]
    end
    
    subgraph "Streaming Engine"
        Handler -->|Recursive Scan| Disk[(📂 Disk: /app/video/)]
        Handler -->|Initialize| Streamer[🔥 Streaming: FileStreamer]
        Streamer -->|syscall: sendfile| Kernel[🐧 Linux Kernel]
        Kernel -->|Direct DMA| NIC[🔌 Network Interface]
    end
    
    style Streamer fill:#e3483b,color:#fff
    style Kernel fill:#171717,stroke:#65c18c
</div></section><section class="panel wide"><h2>Internal Module Breakdown</h2><div class="grid" style="margin-top:0"><div style="border-right:1px solid var(--line);padding-right:20px"><h3>libs/network</h3><p>A wrapper around <code>socket()</code>, <code>bind()</code>, and <code>listen()</code>. It uses a non-blocking model to accept connections before handing them to workers.</p></div><div style="border-right:1px solid var(--line);padding-right:20px"><h3>libs/http</h3><p>A zero-allocation parser that extracts <code>Byte-Range</code> headers. Essential for allowing users to jump to any part of the video instantly.</p></div><div><h3>libs/streaming</h3><p>The heart of the project. It handles filesystem traversal and triggers <code>sendfile()</code> for true zero-copy performance.</p></div></div></section><section class="panel wide"><h2>Why C++ for Streaming?</h2><p>Serving video is I/O intensive. By using C++, we avoid the overhead of garbage collection and virtual machines. This server can saturated a 1Gbps link with less than 2% CPU usage by letting the kernel handle data movements directly.</p></section></main></body></html>)HTML";
}

const std::string &howItWorksPage() {
  static const std::string page = buildHowItWorksPage();
  return page;
}

} // namespace

http::HttpResponse VideoHandler::handle(const http::HttpRequest &req) {
  const bool keep_alive = http::wantKeepAlive(req);
  const bool head_only = (req.method == "HEAD");

  if (req.method != "GET" && !head_only) {
    return errorResponse(405, "Method Not Allowed", "Allow: GET, HEAD\r\n",
                         keep_alive);
  }

  std::string decoded_path = decodeUrlPath(req.path);
  if (hasParentTraversal(decoded_path) ||
      decoded_path.find('\0') != std::string::npos) {
    return errorResponse(400, "Bad Request", "", false);
  }

  if (decoded_path == "/video/how-it-works" ||
      decoded_path == "/video/how-it-works/") {
    return htmlResponse(req, howItWorksPage(), keep_alive);
  }

  if (decoded_path.rfind("/watch/", 0) == 0) {
    std::string internal_video_path = "/" + decoded_path.substr(7);
    const std::string cache_key = "watch:" + req.path + "|" + req.method;
    auto cached = getCachedPage(cache_key);
    if (!cached) {
      try {
        auto html = std::make_shared<std::string>(
            buildPlayerPage(req, internal_video_path));
        putCachedPage(cache_key, html);
        cached = std::move(html);
      } catch (const std::exception &) {
        return errorResponse(500, "Internal Server Error", "", keep_alive);
      }
    }
    return htmlResponse(req, *cached, keep_alive);
  }

  std::string file_path = resolveVideoPath(decoded_path);

  struct stat st;
  if (stat(file_path.c_str(), &st) < 0) {
    return errorResponse(404, "Not Found", "", keep_alive);
  }

  if (S_ISDIR(st.st_mode)) {
    const std::string cache_key =
        "dir:" + file_path + "|" + req.path + "|" + req.method;
    auto cached = getCachedPage(cache_key);
    if (!cached) {
      try {
        auto html = std::make_shared<std::string>(
            buildLibraryPage(req, file_path));
        putCachedPage(cache_key, html);
        cached = std::move(html);
      } catch (const std::exception &) {
        return errorResponse(500, "Internal Server Error", "", keep_alive);
      }
    }
    return htmlResponse(req, *cached, keep_alive);
  }

  int fd = open(file_path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    return errorResponse(404, "Not Found", "", keep_alive);
  }
  struct stat fst;
  if (fstat(fd, &fst) < 0 || !S_ISREG(fst.st_mode)) {
    ::close(fd);
    return errorResponse(404, "Not Found", "", keep_alive);
  }
  st = fst;

#ifdef POSIX_FADV_SEQUENTIAL
  if (st.st_size > 1024 * 1024)
    posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
#endif

  const size_t file_size = static_cast<size_t>(st.st_size);
  const std::string etag = formatEtag(st);
  const std::string last_modified = http::httpDate(st.st_mtime);

  // Conditional GET / HEAD: If-None-Match takes precedence.
  bool not_modified = false;
  if (const std::string *inm = req.find("If-None-Match")) {
    not_modified = etagListMatches(*inm, etag, true);
  } else if (const std::string *ims = req.find("If-Modified-Since")) {
    time_t t = 0;
    if (parseHttpDate(*ims, t))
      not_modified = (st.st_mtime <= t);
  }
  if (not_modified) {
    ::close(fd);
    http::HttpResponse resp;
    resp.keep_alive = keep_alive;
    resp.head = "HTTP/1.1 304 Not Modified\r\n"
                "ETag: " + etag + "\r\n"
                "Last-Modified: " + last_modified + "\r\n"
                "Cache-Control: public, max-age=31536000, immutable\r\n"
                "Date: " + http::httpDate(std::time(nullptr)) + "\r\n" +
                connectionHeader(keep_alive) +
                "\r\n";
    return resp;
  }

  std::string range_header;
  if (const std::string *rng = req.find("Range"))
    range_header = *rng;

  bool range_allowed = true;
  if (!range_header.empty()) {
    if (const std::string *if_range = req.find("If-Range")) {
      std::string value = *if_range;
      while (!value.empty() &&
             (value.back() == ' ' || value.back() == '\t'))
        value.pop_back();
      if (!value.empty() &&
          (value[0] == '"' ||
           (value.size() > 2 && value[0] == 'W' && value[1] == '/'))) {
        range_allowed = etagListMatches(value, etag, false);
      } else {
        time_t t = 0;
        range_allowed = parseHttpDate(value, t) && (st.st_mtime == t);
      }
    }
  }

  bool partial = false;
  size_t start = 0;
  size_t end = file_size == 0 ? 0 : file_size - 1;
  size_t content_length = file_size;

  if (!range_header.empty() && range_allowed) {
    Range r = RangeParser::parse(range_header, file_size);
    if (!r.valid) {
      ::close(fd);
      return errorResponse(
          416, "Range Not Satisfiable",
          "Content-Range: bytes */" + std::to_string(file_size) + "\r\n",
          keep_alive);
    }
    start = r.start;
    end = r.end;
    content_length = end - start + 1;
    partial = true;
  }

  if (content_length == 0) {
    ::close(fd);
    fd = -1;
  }

  std::string head;
  head.reserve(512);
  head += partial ? "HTTP/1.1 206 Partial Content\r\n" : "HTTP/1.1 200 OK\r\n";
  head += "Content-Type: " + getContentType(file_path) + "\r\n";
  head += "Content-Length: " + std::to_string(content_length) + "\r\n";
  head += "Accept-Ranges: bytes\r\n";
  head += "Cache-Control: public, max-age=31536000, immutable\r\n";
  head += "ETag: " + etag + "\r\n";
  head += "Last-Modified: " + last_modified + "\r\n";
  head += "Date: " + http::httpDate(std::time(nullptr)) + "\r\n";
  head += "X-Content-Type-Options: nosniff\r\n";
  if (partial) {
    head += "Content-Range: bytes " + std::to_string(start) + "-" +
            std::to_string(end) + "/" + std::to_string(file_size) + "\r\n";
  }
  head += connectionHeader(keep_alive);
  head += "\r\n";

  http::HttpResponse resp;
  resp.keep_alive = keep_alive;
  resp.head = std::move(head);
  if (head_only || fd < 0) {
    if (fd >= 0)
      ::close(fd);
    return resp;
  }
  resp.file_fd = fd;
  resp.file_offset = static_cast<off_t>(start);
  resp.file_length = content_length;
  return resp;
}

} // namespace streaming
