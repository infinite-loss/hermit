#include <cassert>
#include <cstdio>

#include "jsonstr.hpp"

int main() {
  assert(jsonstr::json_escape("a\"b") == "a\\\"b");
  std::puts("ok");
}
