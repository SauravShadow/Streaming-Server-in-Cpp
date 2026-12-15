# 📽️ C++ Video Streaming Server

Live Demo: https://stream.saurav-info.xyz


A high-performance C++ backend designed for serving video content with professional optimizations. This server supports range requests (seeking), concurrent user handling via a thread pool, and zero-copy data transfer.

## 🚀 Key Features

- **🔥 Zero-Copy Streaming:** Uses non-blocking Linux `sendfile` for high-performance, low-CPU file transfers.
- **⚡ Epoll Event Loop:** Non-blocking sockets, one epoll loop per worker (`SO_REUSEPORT`), so slow clients never block other connections.
- **🔁 HTTP/1.1 Keep-Alive & Pipelining:** Reuses connections across segment/range requests; requests are read until complete headers arrive.
- **💾 HTTP Caching:** `ETag`, `Last-Modified`, `Cache-Control`, `If-None-Match` / `If-Modified-Since` (304) and `If-Range` for CDN/browser caching.
- **🧭 Smart Routing:** Automatically maps the root domain to your video library.
- **📂 Cached Library Index:** HTML directory/player pages are cached briefly instead of re-walking the disk on every request.
- **📁 Extended Format Support:** Handles `.mp4`, `.mkv`, `.webp`, `.jfif`, `.avif`, and more.
- **📏 Byte-Range Support:** Enables instant seeking and scrubbing in the browser (suffix ranges and end clamping supported).
- **🔧 Configurable:** `PORT` (default `9000`) and `WORKERS` (default = CPU count, capped at 16) environment variables.

> Runtime requirements: Linux (uses `epoll`, `sendfile`, `accept4`). Windows/macOS are no longer supported by the network layer.

---

## 🏗️ System Architecture (HLD)

```mermaid
graph TD
    subgraph "Traffic Flow"
        User([🌐 User Browser]) -->|Public URL| CF[☁️ Cloudflare Tunnel]
        CF -->|Local Port 9000| Server[🚀 C++ Streaming Server]
        Server -->|Recursive Scan| Disk[(📂 Video Storage)]
    end

    subgraph "CI/CD Pipeline"
        GitHub[🐙 GitHub Repo] -- "Push to main" --> Runner[🏃 Self-Hosted Runner]
        Runner -- "Docker Build & Deploy" --> Server
    end
```

---

## 🛠️ Getting Started

### 🐳 Run with Docker (Recommended)
The server is optimized to run inside Docker (Linux) to take advantage of `sendfile`.

1. Point your `video/` folder to your media collection.
2. Run:
   ```bash
   docker-compose up --build -d
   ```
3. Open: `http://localhost:9000/`

### 💻 Local Development (Linux)
Build with CMake and run the `server` binary from a directory that contains your `video/` folder (the server looks for `./video`, `../video`, ... relative to the working directory).

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
PORT=9000 WORKERS=4 ./build/apps/server/server
```

---

## 📂 Folder Structure
- **apps/server**: Main entry point and routing logic.
- **libs/streaming**: Content discovery, range parsing, and the cross-platform streaming engine.
- **libs/network**: Raw TCP socket server implementation.
- **libs/core**: Task-based thread pool for high concurrency.
- **libs/http**: Lightweight request parsing.

---

## 🏁 Final Goal
This server aims to mimic the core logic behind how high-scale platforms like Netflix serve content—minimizing memory copies and handling thousands of small range-based requests efficiently.
