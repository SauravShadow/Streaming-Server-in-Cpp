#include "network/tcp_server.h"

#include "http/http_parser.h"
#include "streaming/file_streamer.h"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <memory>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <string>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace Network {

namespace {

using RequestHandler = TcpServer::RequestHandler;

constexpr size_t kMaxHeaderBytes = 64 * 1024;
constexpr size_t kReadChunk = 16 * 1024;
constexpr int64_t kIdleTimeoutMs = 30 * 1000;
constexpr int64_t kWriteTimeoutMs = 120 * 1000;

int64_t nowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch())
      .count();
}

struct Connection {
  int fd;
  std::string in;
  std::string out;
  size_t out_off = 0;
  int file_fd = -1;
  off_t file_off = 0;
  size_t file_rem = 0;
  bool keep_alive = true;
  bool writing = false;
  bool peer_eof = false;
  int64_t last_active;

  explicit Connection(int f) : fd(f), last_active(nowMs()) {}

  ~Connection() {
    closeFile();
    if (fd >= 0)
      ::close(fd);
  }

  void closeFile() {
    if (file_fd >= 0) {
      ::close(file_fd);
      file_fd = -1;
    }
  }
};

class Worker {
public:
  Worker(int port, int thread_count, RequestHandler handler)
      : port_(port), thread_count_(thread_count), handler_(std::move(handler)) {}

  ~Worker() {
    if (epoll_fd_ >= 0)
      ::close(epoll_fd_);
    if (listen_fd_ >= 0)
      ::close(listen_fd_);
  }

  void run() {
    listen_fd_ = setupListener();
    epoll_fd_ = epoll_create1(EPOLL_CLOEXEC);
    if (epoll_fd_ < 0) {
      perror("epoll_create1");
      return;
    }
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.ptr = nullptr;
    if (epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, listen_fd_, &ev) < 0) {
      perror("epoll_ctl add listener");
      return;
    }

    std::vector<epoll_event> events(128);
    int64_t last_sweep = nowMs();

    while (true) {
      int n = epoll_wait(epoll_fd_, events.data(),
                         static_cast<int>(events.size()), 1000);
      if (n < 0) {
        if (errno == EINTR)
          continue;
        perror("epoll_wait");
        break;
      }
      for (int i = 0; i < n; ++i) {
        void *ptr = events[i].data.ptr;
        if (ptr == nullptr) {
          acceptNew();
          continue;
        }
        onEvent(static_cast<Connection *>(ptr), events[i].events);
      }
      int64_t now = nowMs();
      if (now - last_sweep >= 1000) {
        sweepTimeouts(now);
        last_sweep = now;
      }
    }
  }

private:
  enum class FlushResult { Done, Blocked, Error };

  int setupListener() {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
      perror("socket");
      exit(EXIT_FAILURE);
    }
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
#ifdef SO_REUSEPORT
    if (thread_count_ > 1)
      setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt));
#endif
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(static_cast<uint16_t>(port_));
    if (bind(fd, reinterpret_cast<struct sockaddr *>(&address),
             sizeof(address)) < 0) {
      perror("bind failed");
      exit(EXIT_FAILURE);
    }
    if (listen(fd, SOMAXCONN) < 0) {
      perror("listen failed");
      exit(EXIT_FAILURE);
    }
    return fd;
  }

  void acceptNew() {
    while (true) {
      int fd = accept4(listen_fd_, nullptr, nullptr,
                       SOCK_NONBLOCK | SOCK_CLOEXEC);
      if (fd < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK)
          break;
        if (errno == EINTR)
          continue;
        if (errno == EMFILE || errno == ENFILE) {
          // Out of descriptors: back off briefly so we don't spin.
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
          break;
        }
        break;
      }
      int opt = 1;
      setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));
      setsockopt(fd, IPPROTO_TCP, TCP_QUICKACK, &opt, sizeof(opt));
      setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &opt, sizeof(opt));

      auto conn = std::make_unique<Connection>(fd);
      epoll_event ev{};
      ev.events = EPOLLIN | EPOLLRDHUP;
      ev.data.ptr = conn.get();
      if (epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, fd, &ev) < 0) {
        continue; // conn destructor closes fd
      }
      conns_.emplace(fd, std::move(conn));
    }
  }

  void onEvent(Connection *c, uint32_t events) {
    if (events & EPOLLERR) {
      closeConn(c);
      return;
    }
    if (c->writing) {
      if (!(events & (EPOLLOUT | EPOLLHUP)))
        return;
      if (events & EPOLLHUP) {
        closeConn(c);
        return;
      }
      FlushResult r = flush(*c);
      if (r == FlushResult::Error) {
        closeConn(c);
        return;
      }
      if (r == FlushResult::Blocked)
        return; // still waiting for EPOLLOUT
      // Done
      if (!c->keep_alive) {
        closeConn(c);
        return;
      }
      updateEvents(*c, EPOLLIN | EPOLLRDHUP);
      if (!processRequests(*c)) {
        closeConn(c);
        return;
      }
      return;
    }
    if (events & (EPOLLIN | EPOLLRDHUP | EPOLLHUP)) {
      if (!handleRead(*c)) {
        closeConn(c);
        return;
      }
    }
  }

  bool handleRead(Connection &c) {
    char buf[kReadChunk];
    while (true) {
      ssize_t n = ::recv(c.fd, buf, sizeof(buf), 0);
      if (n > 0) {
        c.in.append(buf, static_cast<size_t>(n));
        c.last_active = nowMs();
        if (c.in.size() > kMaxHeaderBytes)
          return false;
      } else if (n == 0) {
        c.peer_eof = true;
        break;
      } else {
        if (errno == EINTR)
          continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK)
          break;
        return false;
      }
    }

    if (!processRequests(c))
      return false;

    if (c.writing) {
      if (c.peer_eof)
        c.keep_alive = false; // finish the response, then close
      return true;
    }
    if (c.peer_eof)
      return false;
    return true;
  }

  bool processRequests(Connection &c) {
    while (!c.writing) {
      size_t pos = c.in.find("\r\n\r\n");
      if (pos == std::string::npos) {
        if (c.in.size() > kMaxHeaderBytes)
          return false;
        return true;
      }
      std::string head = c.in.substr(0, pos + 4);
      c.in.erase(0, pos + 4);

      http::HttpRequest req = http::HttpParser::parse(head);
      if (req.method.empty() || req.path.empty() ||
          req.version.rfind("HTTP/", 0) != 0) {
        sendErrorAndClose(c, "400 Bad Request");
        return false;
      }

      http::HttpResponse resp = handler_(req);
      c.out.clear();
      c.out.reserve(resp.head.size() + resp.body.size());
      c.out.append(resp.head);
      c.out.append(resp.body);
      c.out_off = 0;
      c.keep_alive = resp.keep_alive;
      c.closeFile();
      c.file_fd = resp.file_fd;
      c.file_off = resp.file_offset;
      c.file_rem = resp.file_length;
      c.writing = true;
      c.last_active = nowMs();

      FlushResult r = flush(c);
      if (r == FlushResult::Error)
        return false;
      if (r == FlushResult::Blocked) {
        updateEvents(c, EPOLLOUT);
        return true;
      }
      // Fully written synchronously.
      if (!c.keep_alive)
        return false;
    }
    return true;
  }

  FlushResult flush(Connection &c) {
    while (c.out_off < c.out.size()) {
      size_t left = c.out.size() - c.out_off;
      int flags = MSG_NOSIGNAL;
      if (c.file_rem > 0)
        flags |= MSG_MORE; // coalesce headers with the first file chunk
      ssize_t n = ::send(c.fd, c.out.data() + c.out_off, left, flags);
      if (n > 0) {
        c.out_off += static_cast<size_t>(n);
        c.last_active = nowMs();
        continue;
      }
      if (n < 0) {
        if (errno == EINTR)
          continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK)
          return FlushResult::Blocked;
        return FlushResult::Error;
      }
      return FlushResult::Error;
    }

    while (c.file_rem > 0) {
      if (c.file_fd < 0)
        return FlushResult::Error;
      ssize_t n = streaming::FileStreamer::sendChunk(
          c.fd, c.file_fd, c.file_off, c.file_rem);
      if (n > 0) {
        c.last_active = nowMs();
        continue;
      }
      if (n == 0)
        return FlushResult::Blocked;
      return FlushResult::Error;
    }

    c.out.clear();
    c.out_off = 0;
    c.closeFile();
    c.writing = false;
    return FlushResult::Done;
  }

  void updateEvents(Connection &c, uint32_t events) {
    epoll_event ev{};
    ev.events = events;
    ev.data.ptr = &c;
    epoll_ctl(epoll_fd_, EPOLL_CTL_MOD, c.fd, &ev);
  }

  void closeConn(Connection *c) {
    int fd = c->fd;
    epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr);
    conns_.erase(fd); // destructor closes fd/file
  }

  void sendErrorAndClose(Connection &c, const char *status) {
    std::string msg = std::string("HTTP/1.1 ") + status +
                      "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    ::send(c.fd, msg.data(), msg.size(), MSG_NOSIGNAL);
  }

  void sweepTimeouts(int64_t now) {
    for (auto it = conns_.begin(); it != conns_.end();) {
      Connection *c = it->second.get();
      int64_t limit = c->writing ? kWriteTimeoutMs : kIdleTimeoutMs;
      if (now - c->last_active > limit) {
        epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, c->fd, nullptr);
        it = conns_.erase(it);
      } else {
        ++it;
      }
    }
  }

  int port_;
  int thread_count_;
  RequestHandler handler_;
  int epoll_fd_ = -1;
  int listen_fd_ = -1;
  std::unordered_map<int, std::unique_ptr<Connection>> conns_;
};

} // namespace

TcpServer::TcpServer(int port, int thread_count)
    : port_(port), thread_count_(thread_count < 1 ? 1 : thread_count) {}

TcpServer::~TcpServer() = default;

void TcpServer::setRequestHandler(RequestHandler handler) {
  handler_ = std::move(handler);
}

void TcpServer::start() {
  std::cout << "Server listening on port " << port_ << " (" << thread_count_
            << " epoll worker" << (thread_count_ == 1 ? "" : "s") << ")"
            << std::endl;
  std::vector<std::thread> threads;
  threads.reserve(static_cast<size_t>(thread_count_));
  for (int i = 0; i < thread_count_; ++i) {
    RequestHandler handler = handler_;
    threads.emplace_back([this, handler = std::move(handler)]() {
      Worker worker(port_, thread_count_, handler);
      worker.run();
    });
  }
  for (auto &t : threads)
    t.join();
}

} // namespace Network
