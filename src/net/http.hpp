// Minimal HTTP/1.1 client: one request per connection, streaming response
// bodies (Content-Length, chunked, or read-until-close). It never follows
// redirects and never talks to any host other than the one in the URL.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "net/transport.hpp"
#include "net/url.hpp"

namespace hermit {

using HeaderList = std::vector<std::pair<std::string, std::string>>;

struct HttpRequest {
  std::string method = "GET";
  Url url;
  HeaderList headers;
  std::string body;
};

struct HttpResponse {
  int status = 0;
  std::string reason;
  HeaderList headers;
  std::string body;  // empty when the body was streamed to a callback

  // Case-insensitive lookup; empty when absent.
  std::string header(std::string_view name) const;
};

// Incremental response parser. Feed it bytes as they arrive.
class HttpResponseParser {
 public:
  using BodySink = std::function<void(std::string_view)>;

  HttpResponseParser(HttpResponse& response, BodySink sink, bool headRequest = false);

  void feed(std::string_view data);
  // Call at end of stream; throws NetError if the response is incomplete.
  void finish();
  bool headersComplete() const { return state_ > State::Headers; }
  bool complete() const { return state_ == State::Done; }

 private:
  enum class State { StatusLine, Headers, BodyLength, ChunkSize, ChunkData, ChunkEnd, Trailers, BodyUntilClose, Done };
  bool takeLine(std::string_view& data, std::string& line);
  void onHeadersDone();

  HttpResponse& response_;
  BodySink sink_;
  bool headRequest_;
  State state_ = State::StatusLine;
  std::string lineBuf_;
  std::size_t headerBytes_ = 0;
  std::uint64_t remaining_ = 0;
};

class HttpClient {
 public:
  using BodyCallback = std::function<void(const HttpResponse& head, std::string_view chunk)>;

  explicit HttpClient(std::shared_ptr<TransportFactory> factory) : factory_(std::move(factory)) {}

  // With a callback the body is streamed to it; otherwise it is collected in
  // HttpResponse::body (bounded by maxBodyBytes).
  HttpResponse send(const HttpRequest& request, const ConnectOptions& options, BodyCallback onBody = nullptr,
                    std::size_t maxBodyBytes = 64u << 20);

  static std::string serialize(const HttpRequest& request);

 private:
  std::shared_ptr<TransportFactory> factory_;
};

}  // namespace hermit
