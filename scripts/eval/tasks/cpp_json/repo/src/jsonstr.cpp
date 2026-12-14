#include "jsonstr.hpp"

#include <cstdio>
#include <stdexcept>

namespace jsonstr {

std::string json_escape(std::string_view s) {
  std::string out;
  for (char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\n': out += "\\n"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\u%04X", c);
          out += buf;
        } else {
          out += c;
        }
    }
  }
  return out;
}

std::string json_unescape(std::string_view s) {
  (void)s;
  throw std::logic_error("not implemented");
}

}  // namespace jsonstr
