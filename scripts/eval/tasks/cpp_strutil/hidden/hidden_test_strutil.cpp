#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "slug.hpp"
#include "strutil.hpp"

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); std::exit(1); } } while (0)
using V = std::vector<std::string>;

int main() {
  using strutil::slugify;
  using strutil::split;
  CHECK(slugify("  Hello, W\xc3\xb6rld!! 2024 ") == "hello-w-rld-2024");
  CHECK(slugify("!!!") == "");
  CHECK(slugify("") == "");
  CHECK(slugify("ABC") == "abc");
  CHECK(slugify("a--b__c") == "a-b-c");
  CHECK(slugify("-x-") == "x");
  CHECK(slugify("v1.2.3") == "v1-2-3");
  CHECK(split("a,,b,", ',') == (V{"a", "", "b", ""}));
  CHECK(split("", ',') == (V{""}));
  CHECK(split("abc", ',') == (V{"abc"}));
  CHECK(split(",", ',') == (V{"", ""}));
  CHECK(split("x y", ' ') == (V{"x", "y"}));
  CHECK(strutil::trim("  t ") == "t");
  std::puts("hidden ok");
}
