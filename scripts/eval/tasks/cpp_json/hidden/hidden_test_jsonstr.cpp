#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>

#include "jsonstr.hpp"

using namespace jsonstr;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); std::exit(1); } } while (0)

static bool throws(const std::string& s) {
  try { json_unescape(s); } catch (const std::invalid_argument&) { return true; } catch (...) { return false; }
  return false;
}

int main() {
  CHECK(json_escape("plain/text") == "plain/text");
  CHECK(json_escape("q\"b\\") == "q\\\"b\\\\");
  CHECK(json_escape("\n\t\r\b\f") == "\\n\\t\\r\\b\\f");
  CHECK(json_escape(std::string("\x01\x1f", 2)) == "\\u0001\\u001f");
  CHECK(json_escape(std::string("a\0b", 3)) == "a\\u0000b");
  CHECK(json_escape("h\xc3\xa9llo \xe2\x82\xac \xf0\x9f\x98\x80") == "h\xc3\xa9llo \xe2\x82\xac \xf0\x9f\x98\x80");
  CHECK(json_escape("\x7f") == "\x7f");

  CHECK(json_unescape("plain") == "plain");
  CHECK(json_unescape("q\\\"b\\\\\\/") == "q\"b\\/");
  CHECK(json_unescape("\\n\\t\\r\\b\\f") == "\n\t\r\b\f");
  CHECK(json_unescape("\\u0041\\u00e9\\u00E9") == "A\xc3\xa9\xc3\xa9");
  CHECK(json_unescape("\\u20ac") == "\xe2\x82\xac");
  CHECK(json_unescape("\\ud83d\\ude00") == "\xf0\x9f\x98\x80");
  CHECK(json_unescape("\\u0000") == std::string("\0", 1));
  CHECK(json_unescape("h\xc3\xa9") == "h\xc3\xa9");
  for (const char* s : {"\\x", "\\", "\\u12", "\\u12g4", "\\ud83d", "\\ud83dx", "\\ude00", "\\ud83d\\u0041", "a\nb"}) {
    if (!throws(s)) { std::fprintf(stderr, "FAIL: expected invalid_argument for %s\n", s); return 1; }
  }
  for (const std::string& s : {std::string("x\"\\\n\x01\xc3\xa9"), std::string("\x1f/\t")}) CHECK(json_unescape(json_escape(s)) == s);
  std::puts("hidden ok");
}
