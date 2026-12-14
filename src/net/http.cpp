#include "net/http.hpp"

#include <charconv>

#include "core/util.hpp"

namespace hermit {

namespace {
constexpr std::size_t kMaxHeaderBytes = 256 * 1024;

void validateHeader(std::string_view name, std::string_view value) {
  if (name.empty()) throw NetError("empty HTTP header name");
  for (char c : name)
    if (static_cast<unsigned char>(c) <= 0x20 || c == ':' || c == 0x7f) throw NetError("invalid HTTP header name");
  for (char c : value)
    if (c == '\r' || c == '\n' || c == '\0') throw NetError("invalid character in HTTP header '" + std::string(name) + "'");
}
}  // namespace

std::string HttpResponse::header(std::string_view name) const {
  const std::string wanted = str::toLower(name);
  for (const auto& h : headers)
    if (str::toLower(h.first) == wanted) return h.second;
  return {};
}

HttpResponseParser::HttpResponseParser(HttpResponse& response, BodySink sink, bool headRequest)
    : response_(response), sink_(std::move(sink)), headRequest_(headRequest) {}

bool HttpResponseParser::takeLine(std::string_view& data, std::string& line) {
  auto pos = data.find('\n');
  if (pos == std::string_view::npos) {
    lineBuf_.append(data);
    headerBytes_ += data.size();
    data = {};
    if (headerBytes_ > kMaxHeaderBytes) throw NetError("HTTP response headers too large");
    return false;
  }
  lineBuf_.append(data.substr(0, pos));
  headerBytes_ += pos + 1;
  data.remove_prefix(pos + 1);
  if (headerBytes_ > kMaxHeaderBytes) throw NetError("HTTP response headers too large");
  if (!lineBuf_.empty() && lineBuf_.back() == '\r') lineBuf_.pop_back();
  line = std::move(lineBuf_);
  lineBuf_.clear();
  return true;
}

void HttpResponseParser::onHeadersDone() {
  const int status = response_.status;
  if (status >= 100 && status < 200 && status != 101) {
    // Interim response (e.g. 100 Continue): the real one follows.
    response_ = HttpResponse{};
    state_ = State::StatusLine;
    return;
  }
  headerBytes_ = 0;
  if (headRequest_ || status == 204 || status == 304) {
    state_ = State::Done;
    return;
  }
  if (str::containsNoCase(response_.header("transfer-encoding"), "chunked")) {
    state_ = State::ChunkSize;
    return;
  }
  const std::string length = str::trim(response_.header("content-length"));
  if (!length.empty()) {
    std::uint64_t value = 0;
    auto r = std::from_chars(length.data(), length.data() + length.size(), value);
    if (r.ec != std::errc() || r.ptr != length.data() + length.size()) throw NetError("invalid Content-Length header");
    remaining_ = value;
    state_ = value == 0 ? State::Done : State::BodyLength;
    return;
  }
  state_ = State::BodyUntilClose;
}

void HttpResponseParser::feed(std::string_view data) {
  std::string line;
  while (!data.empty() && state_ != State::Done) {
    switch (state_) {
      case State::StatusLine: {
        if (!takeLine(data, line)) break;
        if (line.empty()) break;  // tolerate stray blank lines
        // "HTTP/1.1 200 OK"
        if (line.size() < 12 || line.compare(0, 5, "HTTP/") != 0) throw NetError("malformed HTTP status line");
        auto sp = line.find(' ');
        if (sp == std::string::npos || sp + 4 > line.size()) throw NetError("malformed HTTP status line");
        int status = 0;
        auto r = std::from_chars(line.data() + sp + 1, line.data() + sp + 4, status);
        if (r.ec != std::errc() || status < 100 || status > 999) throw NetError("malformed HTTP status code");
        response_.status = status;
        response_.reason = line.size() > sp + 5 ? line.substr(sp + 5) : std::string();
        state_ = State::Headers;
        break;
      }
      case State::Headers: {
        if (!takeLine(data, line)) break;
        if (line.empty()) {
          onHeadersDone();
          break;
        }
        auto colon = line.find(':');
        if (colon == std::string::npos) throw NetError("malformed HTTP header");
        response_.headers.emplace_back(str::trim(line.substr(0, colon)), str::trim(line.substr(colon + 1)));
        break;
      }
      case State::BodyLength:
      case State::ChunkData: {
        std::size_t take = static_cast<std::size_t>(std::min<std::uint64_t>(remaining_, data.size()));
        if (take && sink_) sink_(data.substr(0, take));
        data.remove_prefix(take);
        remaining_ -= take;
        if (remaining_ == 0) state_ = state_ == State::BodyLength ? State::Done : State::ChunkEnd;
        break;
      }
      case State::ChunkSize: {
        if (!takeLine(data, line)) break;
        auto semi = line.find(';');
        std::string hex = str::trim(line.substr(0, semi));
        std::uint64_t size = 0;
        auto r = std::from_chars(hex.data(), hex.data() + hex.size(), size, 16);
        if (hex.empty() || r.ec != std::errc() || r.ptr != hex.data() + hex.size()) throw NetError("malformed chunk size");
        headerBytes_ = 0;
        remaining_ = size;
        state_ = size == 0 ? State::Trailers : State::ChunkData;
        break;
      }
      case State::ChunkEnd: {
        if (!takeLine(data, line)) break;
        if (!line.empty()) throw NetError("malformed chunk terminator");
        headerBytes_ = 0;
        state_ = State::ChunkSize;
        break;
      }
      case State::Trailers: {
        if (!takeLine(data, line)) break;
        if (line.empty()) state_ = State::Done;
        break;
      }
      case State::BodyUntilClose: {
        if (sink_) sink_(data);
        data = {};
        break;
      }
      case State::Done: break;
    }
  }
}

void HttpResponseParser::finish() {
  if (state_ == State::BodyUntilClose) {
    state_ = State::Done;
    return;
  }
  if (state_ == State::Done) return;
  if (state_ == State::StatusLine && response_.status == 0) throw NetError("server closed the connection without responding");
  throw NetError("connection closed before the HTTP response was complete");
}

std::string HttpClient::serialize(const HttpRequest& request) {
  for (char c : request.method)
    if (c < 'A' || c > 'Z') throw NetError("invalid HTTP method");
  std::string out = request.method + " " + request.url.target + " HTTP/1.1\r\n";
  out += "Host: " + request.url.hostHeader() + "\r\n";
  bool hasLength = false;
  for (const auto& [name, value] : request.headers) {
    validateHeader(name, value);
    const std::string lower = str::toLower(name);
    if (lower == "host" || lower == "connection" || lower == "transfer-encoding") continue;
    if (lower == "content-length") hasLength = true;
    out += name + ": " + value + "\r\n";
  }
  if (!hasLength && (!request.body.empty() || request.method == "POST" || request.method == "PUT"))
    out += "Content-Length: " + std::to_string(request.body.size()) + "\r\n";
  out += "Accept-Encoding: identity\r\nConnection: close\r\n\r\n";
  out += request.body;
  return out;
}

HttpResponse HttpClient::send(const HttpRequest& request, const ConnectOptions& options, BodyCallback onBody,
                              std::size_t maxBodyBytes) {
  const std::string wire = serialize(request);  // validate before connecting
  auto transport = factory_->connect(request.url, options);
  transport->writeAll(wire);

  HttpResponse response;
  HttpResponseParser parser(
      response,
      [&](std::string_view chunk) {
        if (onBody) {
          onBody(response, chunk);
        } else {
          if (response.body.size() + chunk.size() > maxBodyBytes) throw NetError("HTTP response body too large");
          response.body.append(chunk);
        }
      },
      request.method == "HEAD");

  char buffer[16384];
  while (!parser.complete()) {
    options.cancel.throwIfCancelled();
    std::size_t n = transport->read(buffer, sizeof buffer);
    if (n == 0) {
      parser.finish();
      break;
    }
    parser.feed(std::string_view(buffer, n));
  }
  return response;
}

}  // namespace hermit
