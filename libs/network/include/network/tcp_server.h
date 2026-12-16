#pragma once

#include <functional>

#include "http/http_request.h"
#include "http/http_response.h"

namespace Network {

class TcpServer {
public:
  using RequestHandler =
      std::function<http::HttpResponse(const http::HttpRequest &)>;

  TcpServer(int port, int thread_count);
  ~TcpServer();

  TcpServer(const TcpServer &) = delete;
  TcpServer &operator=(const TcpServer &) = delete;

  // Starts listening and blocks forever (spawns thread_count epoll workers).
  void start();
  void setRequestHandler(RequestHandler handler);

private:
  int port_;
  int thread_count_;
  RequestHandler handler_;
};

} // namespace Network
