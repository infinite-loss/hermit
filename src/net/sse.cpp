#include "net/sse.hpp"

namespace hermit {

void SseParser::feed(std::string_view bytes) {
  for (char c : bytes) {
    if (lastWasCr_ && c == '\n') {
      lastWasCr_ = false;
      continue;
    }
    lastWasCr_ = false;
    if (c == '\n' || c == '\r') {
      lastWasCr_ = c == '\r';
      processLine(line_);
      line_.clear();
    } else {
      line_.push_back(c);
      if (line_.size() > (64u << 20)) {  // refuse unbounded lines
        line_.clear();
      }
    }
  }
}

void SseParser::finish() {
  if (!line_.empty()) {
    processLine(line_);
    line_.clear();
  }
  dispatch();
}

void SseParser::processLine(std::string_view line) {
  if (line.empty()) {
    dispatch();
    return;
  }
  if (line[0] == ':') return;  // comment / keep-alive
  auto colon = line.find(':');
  std::string_view field = line.substr(0, colon);
  std::string_view value = colon == std::string_view::npos ? std::string_view{} : line.substr(colon + 1);
  if (!value.empty() && value[0] == ' ') value.remove_prefix(1);
  if (field == "data") {
    if (hasData_) current_.data.push_back('\n');
    current_.data.append(value);
    hasData_ = true;
  } else if (field == "event") {
    current_.event = std::string(value);
  }
}

void SseParser::dispatch() {
  if (hasData_ && handler_) handler_(current_);
  current_ = SseEvent{};
  hasData_ = false;
}

}  // namespace hermit
