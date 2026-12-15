#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

#include "bus.hpp"

int main() {
  events::EventBus bus;
  std::vector<std::string> seen;
  const auto a = bus.subscribe("t", [&](const events::Event& e) { seen.push_back("a:" + e.payload); });
  bus.subscribe("t", [&](const events::Event& e) { seen.push_back("b:" + e.payload); });
  assert(bus.publish({"t", "1"}) == 2);
  assert(bus.unsubscribe(a));
  assert(!bus.unsubscribe(a));
  assert(bus.publish({"t", "2"}) == 1);
  assert((seen == std::vector<std::string>{"a:1", "b:1", "b:2"}));
  assert(bus.publish({"other", "x"}) == 0);
  std::puts("ok");
  return 0;
}
