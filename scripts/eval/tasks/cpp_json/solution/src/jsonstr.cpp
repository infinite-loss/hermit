#include "jsonstr.hpp"

#include <cstdint>
#include <cstdio>
#include <stdexcept>

namespace jsonstr {

std::string json_escape(std::string_view s) {
  std::string out;
  for (char c : s) {
    const auto u = static_cast<unsigned char>(c);
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\t': out += "\\t"; break;
      case '\r': out += "\\r"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      default:
        if (u < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\u%04x", u);
          out += buf;
        } else {
          out += c;
        }
    }
  }
  return out;
}

namespace {
unsigned hex4(std::string_view s, std::size_t i) {
  if (i + 4 > s.size()) throw std::invalid_argument("truncated \\u escape");
  unsigned v = 0;
  for (std::size_t k = i; k < i + 4; ++k) {
    const char c = s[k];
    v <<= 4;
    if (c >= '0' && c <= '9') v |= static_cast<unsigned>(c - '0');
    else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') v |= static_cast<unsigned>(c - 'A' + 10);
    else throw std::invalid_argument("bad hex digit");
  }
  return v;
}
void utf8(std::string& out, std::uint32_t cp) {
  if (cp < 0x80) out += static_cast<char>(cp);
  else if (cp < 0x800) { out += static_cast<char>(0xC0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
  else if (cp < 0x10000) { out += static_cast<char>(0xE0 | (cp >> 12)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
  else { out += static_cast<char>(0xF0 | (cp >> 18)); out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
}
}  // namespace

std::string json_unescape(std::string_view s) {
  std::string out;
  for (std::size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (static_cast<unsigned char>(c) < 0x20) throw std::invalid_argument("raw control character");
    if (c != '\\') { out += c; continue; }
    if (++i >= s.size()) throw std::invalid_argument("truncated escape");
    switch (s[i]) {
      case '"': out += '"'; break;
      case '\\': out += '\\'; break;
      case '/': out += '/'; break;
      case 'n': out += '\n'; break;
      case 't': out += '\t'; break;
      case 'r': out += '\r'; break;
      case 'b': out += '\b'; break;
      case 'f': out += '\f'; break;
      case 'u': {
        std::uint32_t cp = hex4(s, i + 1);
        i += 4;
        if (cp >= 0xDC00 && cp <= 0xDFFF) throw std::invalid_argument("lone low surrogate");
        if (cp >= 0xD800 && cp <= 0xDBFF) {
          if (i + 2 >= s.size() || s[i + 1] != '\\' || s[i + 2] != 'u') throw std::invalid_argument("unpaired surrogate");
          const std::uint32_t lo = hex4(s, i + 3);
          if (lo < 0xDC00 || lo > 0xDFFF) throw std::invalid_argument("bad low surrogate");
          cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          i += 6;
        }
        utf8(out, cp);
        break;
      }
      default: throw std::invalid_argument("unknown escape");
    }
  }
  return out;
}

}  // namespace jsonstr
