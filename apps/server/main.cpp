#include "http/http_parser.h"
#include "http/http_response.h"
#include "network/tcp_server.h"
#include "streaming/video_handler.h"

#include <cstdlib>
#include <cstring>
#include <ctime>
#include <signal.h>
#include <string>
#include <thread>

namespace {

http::HttpResponse plainTextResponse(const std::string &status,
                                     const std::string &body,
                                     const http::HttpRequest &req,
                                     bool keep_alive) {
  http::HttpResponse resp;
  resp.keep_alive = keep_alive;
  resp.head.reserve(192);
  resp.head += "HTTP/1.1 " + status + "\r\n";
  resp.head += "Content-Type: text/plain\r\n";
  resp.head += "Content-Length: " + std::to_string(body.size()) + "\r\n";
  resp.head += "Date: " + http::httpDate(std::time(nullptr)) + "\r\n";
  resp.head += std::string("Connection: ") +
               (keep_alive ? "keep-alive" : "close") + "\r\n";
  resp.head += "\r\n";
  if (req.method != "HEAD")
    resp.body = body;
  return resp;
}

http::HttpResponse handleRequest(const http::HttpRequest &req) {
  const bool keep_alive = http::wantKeepAlive(req);

  if (req.method != "GET" && req.method != "HEAD") {
    http::HttpResponse resp;
    resp.keep_alive = keep_alive;
    resp.head = "HTTP/1.1 405 Method Not Allowed\r\n"
                "Allow: GET, HEAD\r\n"
                "Content-Length: 0\r\n"
                "Date: " +
                http::httpDate(std::time(nullptr)) +
                "\r\nConnection: " +
                std::string(keep_alive ? "keep-alive" : "close") + "\r\n\r\n";
    return resp;
  }

  std::string path = req.path;
  // Map root "/" to the video library by default.
  if (path == "/")
    path = "/video/";

  if (path.rfind("/video/", 0) == 0 || path == "/video" ||
      path.rfind("/watch/", 0) == 0) {
    http::HttpRequest routed = req;
    routed.path = path;
    return streaming::VideoHandler::handle(routed);
  }

  return plainTextResponse("200 OK", "Hello, World!", req, keep_alive);
}

} // namespace

int main() {
  signal(SIGPIPE, SIG_IGN);

  int port = 9000;
  if (const char *p = std::getenv("PORT")) {
    int value = std::atoi(p);
    if (value > 0 && value < 65536)
      port = value;
  }

  unsigned workers = std::thread::hardware_concurrency();
  if (workers == 0)
    workers = 4;
  if (workers > 16)
    workers = 16;
  if (const char *w = std::getenv("WORKERS")) {
    int value = std::atoi(w);
    if (value > 0 && value <= 64)
      workers = static_cast<unsigned>(value);
  }

  Network::TcpServer server(port, static_cast<int>(workers));
  server.setRequestHandler(handleRequest);
  server.start();

  return 0;
}
