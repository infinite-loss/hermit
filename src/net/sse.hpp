// Incremental Server-Sent Events parser (WHATWG event stream format).
#pragma once

#include <functional>
#include <string>
#include <string_view>

namespace hermit {

struct SseEvent {
  std::string event;
  std::string data;
};

class SseParser {
 public:
  using Handler = std::function<void(const SseEvent&)>;
  explicit SseParser(Handler handler) : handler_(std::move(handler)) {}

  void feed(std::string_view bytes);
  // Flushes a final event that was not terminated by a blank line.
  void finish();

 private:
  void processLine(std::string_view line);
  void dispatch();

  Handler handler_;
  std::string line_;
  SseEvent current_;
  bool hasData_ = false;
  bool lastWasCr_ = false;
};

}  // namespace hermit
