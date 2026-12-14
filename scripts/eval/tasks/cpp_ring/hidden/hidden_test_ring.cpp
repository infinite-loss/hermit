#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>

#include "ring.hpp"

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); std::exit(1); } } while (0)

struct NoDefault {
  explicit NoDefault(int v) : v(v) {}
  int v;
};

int main() {
  bool threw = false;
  try { ring::RingBuffer<int> bad(0); } catch (const std::invalid_argument&) { threw = true; }
  CHECK(threw);

  ring::RingBuffer<int> rb(3);
  CHECK(rb.empty() && !rb.full() && rb.size() == 0 && rb.capacity() == 3);
  threw = false;
  try { (void)rb.front(); } catch (const std::out_of_range&) { threw = true; }
  CHECK(threw);
  CHECK(!rb.pop().has_value());
  CHECK(rb.push(1) && rb.push(2) && rb.push(3));
  CHECK(rb.full() && !rb.push(4) && rb.size() == 3);
  CHECK(rb.front() == 1);
  CHECK(*rb.pop() == 1);
  CHECK(rb.push(4));  // wraps around
  CHECK(*rb.pop() == 2 && *rb.pop() == 3 && *rb.pop() == 4 && rb.empty());
  for (int i = 0; i < 10; ++i) rb.push_overwrite(i);
  CHECK(rb.size() == 3 && rb.front() == 7);
  CHECK(*rb.pop() == 7 && *rb.pop() == 8 && *rb.pop() == 9);
  rb.push(5);
  rb.clear();
  CHECK(rb.empty() && rb.size() == 0);
  CHECK(rb.push(6) && rb.front() == 6);

  ring::RingBuffer<NoDefault> nd(2);
  CHECK(nd.push(NoDefault(1)) && nd.push(NoDefault(2)));
  nd.push_overwrite(NoDefault(3));
  CHECK(nd.front().v == 2);
  CHECK(nd.pop()->v == 2 && nd.pop()->v == 3);

  ring::RingBuffer<std::unique_ptr<int>> up(2);
  CHECK(up.push(std::make_unique<int>(1)));
  up.push_overwrite(std::make_unique<int>(2));
  up.push_overwrite(std::make_unique<int>(3));
  CHECK(**up.pop() == 2 && **up.pop() == 3 && !up.pop());

  ring::RingBuffer<std::string> s(1);
  s.push("a");
  s.push_overwrite("b");
  CHECK(s.front() == "b");
  std::puts("hidden ok");
  return 0;
}
