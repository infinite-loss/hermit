// Demo: a chat room where some listeners come and go while messages are delivered.
#include <cstdio>
#include <string>

#include "bus.hpp"

int main() {
  events::EventBus bus;
  int greeted = 0;
  bus.once("join", [&](const events::Event& e) { std::printf("first visitor: %s\n", e.payload.c_str()); });
  bus.subscribe("join", [&](const events::Event& e) {
    ++greeted;
    // Every visitor gets a private listener for messages.
    std::string name = e.payload;
    bus.subscribe("msg", [name](const events::Event& m) { std::printf("  [%s sees] %s\n", name.c_str(), m.payload.c_str()); });
  });
  for (const char* who : {"ann", "bob", "cy", "dee", "eve"}) bus.publish({"join", who});
  bus.publish({"msg", "hello"});
  std::printf("greeted %d\n", greeted);
  return 0;
}
