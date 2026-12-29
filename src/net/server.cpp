#include "net/server.hpp"

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <charconv>
#include <cstring>
#include <memory>

#include "core/util.hpp"

namespace hermit {

namespace {

constexpr std::size_t kMaxRequestHeaderBytes = 64 * 1024;

int hexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

std::string findHeader(const HeaderList& headers, std::string_view name) {
  const std::string wanted = str::toLower(name);
  for (const auto& h : headers)
    if (str::toLower(h.first) == wanted) return h.second;
  return {};
}

std::string peerName(const struct sockaddr_storage& addr) {
  char host[INET6_ADDRSTRLEN] = "";
  if (addr.ss_family == AF_INET) {
    ::inet_ntop(AF_INET, &reinterpret_cast<const struct sockaddr_in*>(&addr)->sin_addr, host, sizeof host);
  } else if (addr.ss_family == AF_INET6) {
    ::inet_ntop(AF_INET6, &reinterpret_cast<const struct sockaddr_in6*>(&addr)->sin6_addr, host, sizeof host);
  }
  std::string name = host;
  if (name.rfind("::ffff:", 0) == 0) name = name.substr(7);  // IPv4 on a dual-stack socket
  return name;
}

class SocketResponse : public ServerResponse {
 public:
  explicit SocketResponse(int fd) : fd_(fd) {}

  void send(int status, std::string_view contentType, std::string_view body, const HeaderList& headers) override {
    if (started_) return;
    std::string out = head(status, contentType, headers);
    out += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";
    out.append(body);
    started_ = true;
    writeAll(out);
  }

  void begin(int status, std::string_view contentType, const HeaderList& headers) override {
    if (started_) return;
    started_ = true;
    writeAll(head(status, contentType, headers) + "\r\n");
  }

  bool write(std::string_view data) override { return writeAll(data); }

  bool started() const { return started_; }

 private:
  static std::string head(int status, std::string_view contentType, const HeaderList& headers) {
    std::string out = "HTTP/1.1 " + std::to_string(status) + " " + httpStatusText(status) + "\r\n";
    if (!contentType.empty()) out += "Content-Type: " + std::string(contentType) + "\r\n";
    for (const auto& [name, value] : headers) {
      // Header values come from the application; never let one smuggle a line break.
      if (name.find_first_of("\r\n:") != std::string::npos || value.find_first_of("\r\n") != std::string::npos) continue;
      out += name + ": " + value + "\r\n";
    }
    out += "Connection: close\r\n";
    return out;
  }

  bool writeAll(std::string_view data) {
    if (failed_) return false;
    std::size_t off = 0;
    while (off < data.size()) {
      const ssize_t n = ::send(fd_, data.data() + off, data.size() - off, MSG_NOSIGNAL);
      if (n > 0) {
        off += static_cast<std::size_t>(n);
        continue;
      }
      if (n < 0 && errno == EINTR) continue;
      failed_ = true;  // closed, or the send timeout expired on a stalled client
      return false;
    }
    return true;
  }

  int fd_;
  bool started_ = false;
  bool failed_ = false;
};

}  // namespace

const char* httpStatusText(int status) {
  switch (status) {
    case 200: return "OK";
    case 204: return "No Content";
    case 303: return "See Other";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Content Too Large";
    case 415: return "Unsupported Media Type";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    default: return "Status";
  }
}

std::string percentDecode(std::string_view text, bool plusIsSpace) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '%' && i + 2 < text.size() && hexValue(text[i + 1]) >= 0 && hexValue(text[i + 2]) >= 0) {
      out.push_back(static_cast<char>(hexValue(text[i + 1]) * 16 + hexValue(text[i + 2])));
      i += 2;
    } else if (text[i] == '+' && plusIsSpace) {
      out.push_back(' ');
    } else {
      out.push_back(text[i]);
    }
  }
  return out;
}

std::string percentEncode(std::string_view text) {
  static const char* digits = "0123456789ABCDEF";
  std::string out;
  for (const char c : text) {
    const auto u = static_cast<unsigned char>(c);
    if ((u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || u == '-' || u == '_' || u == '.' || u == '~') {
      out.push_back(c);
    } else {
      out.push_back('%');
      out.push_back(digits[u >> 4]);
      out.push_back(digits[u & 15]);
    }
  }
  return out;
}

std::string ServerRequest::header(std::string_view name) const { return findHeader(headers, name); }

std::string ServerRequest::param(std::string_view name) const {
  for (const auto& [key, value] : query)
    if (key == name) return value;
  return {};
}

std::string ServerRequest::cookie(std::string_view name) const {
  for (const auto& [headerName, value] : headers) {
    if (str::toLower(headerName) != "cookie") continue;
    for (const auto& part : str::split(value, ';')) {
      const auto eq = part.find('=');
      if (eq == std::string::npos) continue;
      if (str::trim(part.substr(0, eq)) == name) return str::trim(part.substr(eq + 1));
    }
  }
  return {};
}

bool HttpRequestParser::takeLine(std::string_view& data, std::string& line) {
  const auto pos = data.find('\n');
  const std::size_t take = pos == std::string_view::npos ? data.size() : pos + 1;
  headerBytes_ += take;
  if (headerBytes_ > kMaxRequestHeaderBytes) throw HttpRequestError(431, "request headers too large");
  if (pos == std::string_view::npos) {
    lineBuf_.append(data);
    data = {};
    return false;
  }
  lineBuf_.append(data.substr(0, pos));
  data.remove_prefix(pos + 1);
  if (!lineBuf_.empty() && lineBuf_.back() == '\r') lineBuf_.pop_back();
  line = std::move(lineBuf_);
  lineBuf_.clear();
  return true;
}

void HttpRequestParser::onHeadersDone() {
  if (!request_.header("transfer-encoding").empty()) throw HttpRequestError(501, "chunked request bodies are not supported");
  const std::string length = str::trim(request_.header("content-length"));
  std::size_t value = 0;
  if (!length.empty()) {
    const auto r = std::from_chars(length.data(), length.data() + length.size(), value);
    if (r.ec != std::errc() || r.ptr != length.data() + length.size()) throw HttpRequestError(400, "invalid Content-Length");
  }
  if (value > maxBody_) throw HttpRequestError(413, "request body too large");
  remaining_ = value;
  request_.body.reserve(value);
  state_ = value == 0 ? State::Done : State::Body;
}

void HttpRequestParser::feed(std::string_view data) {
  std::string line;
  while (!data.empty() && state_ != State::Done) {
    switch (state_) {
      case State::RequestLine: {
        if (!takeLine(data, line)) break;
        if (line.empty()) break;  // tolerate a stray blank line
        // "GET /path?query HTTP/1.1"
        const auto sp1 = line.find(' ');
        const auto sp2 = line.rfind(' ');
        if (sp1 == std::string::npos || sp2 == sp1 || line.compare(sp2 + 1, 5, "HTTP/") != 0)
          throw HttpRequestError(400, "malformed request line");
        request_.method = line.substr(0, sp1);
        request_.target = line.substr(sp1 + 1, sp2 - sp1 - 1);
        for (const char c : request_.method)
          if (c < 'A' || c > 'Z') throw HttpRequestError(400, "malformed request method");
        if (request_.target.empty() || request_.target[0] != '/') throw HttpRequestError(400, "unsupported request target");
        const auto q = request_.target.find('?');
        request_.path = percentDecode(request_.target.substr(0, q));
        if (request_.path.find('\0') != std::string::npos) throw HttpRequestError(400, "invalid request path");
        if (q != std::string::npos) {
          for (const auto& pair : str::split(std::string_view(request_.target).substr(q + 1), '&')) {
            if (pair.empty()) continue;
            const auto eq = pair.find('=');
            request_.query.emplace_back(percentDecode(pair.substr(0, eq), true),
                                        eq == std::string::npos ? std::string() : percentDecode(pair.substr(eq + 1), true));
          }
        }
        state_ = State::Headers;
        break;
      }
      case State::Headers: {
        if (!takeLine(data, line)) break;
        if (line.empty()) {
          onHeadersDone();
          break;
        }
        const auto colon = line.find(':');
        if (colon == std::string::npos || colon == 0) throw HttpRequestError(400, "malformed header");
        request_.headers.emplace_back(str::trim(line.substr(0, colon)), str::trim(line.substr(colon + 1)));
        break;
      }
      case State::Body: {
        const std::size_t take = std::min(remaining_, data.size());
        request_.body.append(data.substr(0, take));
        data.remove_prefix(take);
        remaining_ -= take;
        if (remaining_ == 0) state_ = State::Done;
        break;
      }
      case State::Done: break;
    }
  }
}

HttpServer::HttpServer(Handler handler, Options options) : handler_(std::move(handler)), options_(options) {}

HttpServer::~HttpServer() { stop(); }

void HttpServer::listen(const std::string& address, std::uint16_t port) {
  if (listenFd_ >= 0) throw NetError("the server is already listening");
  struct addrinfo hints {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_PASSIVE;
  struct addrinfo* list = nullptr;
  const std::string service = std::to_string(port);
  const int rc = ::getaddrinfo(address.empty() ? nullptr : address.c_str(), service.c_str(), &hints, &list);
  if (rc != 0) throw NetError("cannot resolve the address to listen on (" + address + "): " + ::gai_strerror(rc));
  std::unique_ptr<struct addrinfo, void (*)(struct addrinfo*)> guard(list, ::freeaddrinfo);

  std::string lastError = "no addresses";
  for (auto* ai = list; ai; ai = ai->ai_next) {
    const int fd = ::socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
    if (fd < 0) {
      lastError = std::strerror(errno);
      continue;
    }
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (::bind(fd, ai->ai_addr, ai->ai_addrlen) != 0 || ::listen(fd, 64) != 0) {
      lastError = std::strerror(errno);
      ::close(fd);
      continue;
    }
    struct sockaddr_storage bound {};
    socklen_t len = sizeof bound;
    if (::getsockname(fd, reinterpret_cast<struct sockaddr*>(&bound), &len) == 0) {
      if (bound.ss_family == AF_INET) port_ = ntohs(reinterpret_cast<struct sockaddr_in*>(&bound)->sin_port);
      else if (bound.ss_family == AF_INET6) port_ = ntohs(reinterpret_cast<struct sockaddr_in6*>(&bound)->sin6_port);
    }
    listenFd_ = fd;
    break;
  }
  if (listenFd_ < 0) throw NetError("cannot listen on " + address + ":" + service + ": " + lastError);
  stopping_ = false;
  acceptThread_ = std::thread([this] { acceptLoop(); });
}

void HttpServer::acceptLoop() {
  while (!stopping_) {
    struct pollfd pfd {listenFd_, POLLIN, 0};
    const int r = ::poll(&pfd, 1, 200);
    if (r <= 0) continue;
    struct sockaddr_storage addr {};
    socklen_t len = sizeof addr;
    const int fd = ::accept4(listenFd_, reinterpret_cast<struct sockaddr*>(&addr), &len, SOCK_CLOEXEC);
    if (fd < 0) continue;
    {
      std::lock_guard lock(mutex_);
      if (stopping_ || static_cast<int>(connections_.size()) >= options_.maxConnections) {
        ::close(fd);
        continue;
      }
      connections_.insert(fd);
    }
    try {
      std::thread([this, fd, peer = peerName(addr)] { serve(fd, peer); }).detach();
    } catch (const std::exception&) {
      std::lock_guard lock(mutex_);
      connections_.erase(fd);
      ::close(fd);
    }
  }
}

void HttpServer::serve(int fd, std::string peer) {
  int one = 1;
  ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
  // A client that stops reading must not hold a thread for ever.
  struct timeval sendTimeout {20, 0};
  ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &sendTimeout, sizeof sendTimeout);

  SocketResponse response(fd);
  bool received = false;
  try {
    ServerRequest request;
    request.peer = std::move(peer);
    HttpRequestParser parser(request, options_.maxBodyBytes);
    char buffer[16384];
    while (!parser.complete()) {
      struct pollfd pfd {fd, POLLIN, 0};
      const int r = ::poll(&pfd, 1, options_.requestTimeoutMs);
      if (r < 0 && errno == EINTR) continue;
      if (r <= 0) throw HttpRequestError(408, "timed out");
      const ssize_t n = ::recv(fd, buffer, sizeof buffer, 0);
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) throw HttpRequestError(0, "closed");  // nothing to answer
      parser.feed(std::string_view(buffer, static_cast<std::size_t>(n)));
    }
    received = true;
    handler_(request, response);
    if (!response.started()) response.send(404, "text/plain; charset=utf-8", "not found\n", {});
  } catch (const HttpRequestError& e) {
    if (e.status() >= 400 && e.status() != 408 && !response.started())
      response.send(e.status(), "text/plain; charset=utf-8", std::string(e.what()) + "\n", {});
  } catch (const std::exception& e) {
    if (!response.started()) response.send(500, "text/plain; charset=utf-8", std::string("internal error: ") + e.what() + "\n", {});
  } catch (...) {
    if (!response.started()) response.send(500, "text/plain; charset=utf-8", "internal error\n", {});
  }

  // Let the client read the answer before the socket goes away: closing with
  // unread request data pending would reset the connection.
  ::shutdown(fd, SHUT_WR);
  if (!received) {
    char sink[4096];
    for (int i = 0; i < 64; ++i) {
      struct pollfd pfd {fd, POLLIN, 0};
      if (::poll(&pfd, 1, 250) <= 0 || ::recv(fd, sink, sizeof sink, 0) <= 0) break;
    }
  }
  {
    std::lock_guard lock(mutex_);
    connections_.erase(fd);
    ::close(fd);
    idle_.notify_all();  // under the lock: stop() may destroy the server as soon as it wakes
  }
}

void HttpServer::stop() {
  stopping_ = true;
  if (acceptThread_.joinable()) acceptThread_.join();
  std::unique_lock lock(mutex_);
  if (listenFd_ >= 0) {
    ::close(listenFd_);
    listenFd_ = -1;
  }
  // Wakes handlers blocked in recv or send; they erase and close their socket themselves.
  for (const int fd : connections_) ::shutdown(fd, SHUT_RDWR);
  idle_.wait(lock, [this] { return connections_.empty(); });
}

}  // namespace hermit
