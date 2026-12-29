// Minimal HTTP/1.1 server for the remote-control UI: one thread and one
// request per connection, with streaming responses for event streams. This is
// the only code that accepts connections, and nothing listens unless
// `hermit remote` is started.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "net/http.hpp"

namespace hermit {

// A request the server cannot accept; answered with `status`.
class HttpRequestError : public std::runtime_error {
 public:
  HttpRequestError(int status, const std::string& what) : std::runtime_error(what), status_(status) {}
  int status() const { return status_; }

 private:
  int status_;
};

struct ServerRequest {
  std::string method;
  std::string target;  // as sent: path and query
  std::string path;    // percent-decoded path
  std::vector<std::pair<std::string, std::string>> query;  // decoded
  HeaderList headers;
  std::string body;
  std::string peer;  // address of the client

  // Case-insensitive; empty when absent.
  std::string header(std::string_view name) const;
  std::string param(std::string_view name) const;
  std::string cookie(std::string_view name) const;
};

// "%41+b" -> "A b" (plus only in query strings). Invalid escapes are kept as they are.
std::string percentDecode(std::string_view text, bool plusIsSpace = false);
std::string percentEncode(std::string_view text);
const char* httpStatusText(int status);

// Incremental request parser. Feed it bytes until complete().
class HttpRequestParser {
 public:
  HttpRequestParser(ServerRequest& request, std::size_t maxBodyBytes) : request_(request), maxBody_(maxBodyBytes) {}

  // Throws HttpRequestError for requests that are malformed or too large.
  void feed(std::string_view data);
  bool complete() const { return state_ == State::Done; }

 private:
  enum class State { RequestLine, Headers, Body, Done };
  bool takeLine(std::string_view& data, std::string& line);
  void onHeadersDone();

  ServerRequest& request_;
  std::size_t maxBody_;
  State state_ = State::RequestLine;
  std::string lineBuf_;
  std::size_t headerBytes_ = 0;
  std::size_t remaining_ = 0;
};

class ServerResponse {
 public:
  virtual ~ServerResponse() = default;
  // Sends a complete response.
  virtual void send(int status, std::string_view contentType, std::string_view body, const HeaderList& headers = {}) = 0;
  // Starts a response of unknown length (an event stream); continue with write().
  virtual void begin(int status, std::string_view contentType, const HeaderList& headers = {}) = 0;
  // False once the client is gone.
  virtual bool write(std::string_view data) = 0;
};

class HttpServer {
 public:
  using Handler = std::function<void(const ServerRequest&, ServerResponse&)>;
  struct Options {
    std::size_t maxBodyBytes = 64u << 20;
    int maxConnections = 128;
    int requestTimeoutMs = 30000;  // max silence while a request is being received
  };

  explicit HttpServer(Handler handler) : HttpServer(std::move(handler), Options{}) {}
  HttpServer(Handler handler, Options options);
  ~HttpServer();
  HttpServer(const HttpServer&) = delete;
  HttpServer& operator=(const HttpServer&) = delete;

  // Binds and starts accepting. Port 0 picks a free one. Throws NetError.
  void listen(const std::string& address, std::uint16_t port);
  std::uint16_t port() const { return port_; }
  // Stops accepting, closes every connection and waits for the handlers to return.
  void stop();

 private:
  void acceptLoop();
  void serve(int fd, std::string peer);

  Handler handler_;
  Options options_;
  int listenFd_ = -1;
  std::uint16_t port_ = 0;
  std::thread acceptThread_;
  std::atomic<bool> stopping_{false};
  std::mutex mutex_;
  std::condition_variable idle_;
  std::set<int> connections_;
};

}  // namespace hermit
