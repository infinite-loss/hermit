#include <cassert>
#include <cstdio>

#include "ring.hpp"

int main() {
  ring::RingBuffer<int> rb(2);
  assert(rb.empty());
  std::puts("ok");
  return 0;
}
