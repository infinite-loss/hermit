// Hidden checks for the EventBus task; built with -fsanitize=address,undefined.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "bus.hpp"

using events::Event;
using events::EventBus;

#define EXPECT(cond)                                                    \
  do {                                                                  \
    if (!(cond)) {                                                      \
      std::fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #cond); \
      std::exit(1);                                                     \
    }                                                                   \
  } while (0)

using Log = std::vector<std::string>;

static void selfUnsubscribeKeepsCapturesAlive() {
  EventBus bus;
  Log log;
  EventBus::Token me = 0;
  std::string big(200, 'x');
  me = bus.subscribe("t", [&bus, &me, &log, big](const Event& e) {
    EXPECT(bus.unsubscribe(me));
    log.push_back(big.substr(0, 3) + e.payload);  // uses a capture after unsubscribing
  });
  EXPECT(bus.publish({"t", "1"}) == 1);
  EXPECT(bus.publish({"t", "2"}) == 0);
  EXPECT((log == Log{"xxx1"}));
  EXPECT(bus.subscriberCount("t") == 0);
}

static void onceFiresOnce() {
  EventBus bus;
  Log log;
  bus.once("t", [&](const Event& e) { log.push_back("once:" + e.payload); });
  bus.subscribe("t", [&](const Event& e) { log.push_back("all:" + e.payload); });
  EXPECT(bus.subscriberCount("t") == 2);
  EXPECT(bus.publish({"t", "1"}) == 2);
  EXPECT(bus.subscriberCount("t") == 1);
  EXPECT(bus.publish({"t", "2"}) == 1);
  EXPECT((log == Log{"once:1", "all:1", "all:2"}));
}

static void subscribeDuringPublishStartsNextTime() {
  EventBus bus;
  int added = 0, newCalls = 0;
  bus.subscribe("t", [&](const Event&) {
    for (int i = 0; i < 50; ++i, ++added) bus.subscribe("t", [&](const Event&) { ++newCalls; });  // forces reallocation
  });
  bus.subscribe("t", [&](const Event&) {});
  EXPECT(bus.publish({"t", ""}) == 2);
  EXPECT(newCalls == 0);
  EXPECT(bus.subscriberCount("t") == 52);
  EXPECT(bus.publish({"t", ""}) == 52);
  EXPECT(newCalls == 50);
}

static void unsubscribeLaterHandlerSkipsIt() {
  EventBus bus;
  Log log;
  EventBus::Token c = 0;
  bus.subscribe("t", [&](const Event&) { log.push_back("a"); });
  bus.subscribe("t", [&](const Event&) {
    log.push_back("b");
    EXPECT(bus.unsubscribe(c));
    EXPECT(bus.subscriberCount("t") == 3);
  });
  c = bus.subscribe("t", [&](const Event&) { log.push_back("c"); });
  bus.subscribe("t", [&](const Event&) { log.push_back("d"); });
  EXPECT(bus.publish({"t", ""}) == 3);
  EXPECT((log == Log{"a", "b", "d"}));
}

static void unsubscribeEarlierHandlerSkipsNobody() {
  EventBus bus;
  Log log;
  EventBus::Token a = 0;
  a = bus.subscribe("t", [&](const Event&) { log.push_back("a"); });
  bus.subscribe("t", [&](const Event&) {
    log.push_back("b");
    bus.unsubscribe(a);
  });
  bus.subscribe("t", [&](const Event&) { log.push_back("c"); });
  bus.subscribe("t", [&](const Event&) { log.push_back("d"); });
  EXPECT(bus.publish({"t", ""}) == 4);
  EXPECT((log == Log{"a", "b", "c", "d"}));
  log.clear();
  EXPECT(bus.publish({"t", ""}) == 3);
  EXPECT((log == Log{"b", "c", "d"}));
}

static void nestedPublishIsDepthFirst() {
  EventBus bus;
  Log log;
  bus.subscribe("outer", [&](const Event& e) {
    log.push_back("o1:" + e.payload);
    bus.publish({"inner", e.payload + "!"});
  });
  bus.subscribe("outer", [&](const Event& e) { log.push_back("o2:" + e.payload); });
  bus.subscribe("inner", [&](const Event& e) {
    log.push_back("i:" + e.payload);
    bus.subscribe("outer", [&](const Event&) { log.push_back("late"); });
  });
  EXPECT(bus.publish({"outer", "x"}) == 2);
  EXPECT((log == Log{"o1:x", "i:x!", "o2:x"}));
}

static void clearEverythingFromInsideAHandler() {
  EventBus bus;
  std::vector<EventBus::Token> tokens;
  int calls = 0;
  for (int i = 0; i < 5; ++i)
    tokens.push_back(bus.subscribe("t", [&](const Event&) {
      ++calls;
      for (auto t : tokens) bus.unsubscribe(t);
      bus.subscribe("t", [&](const Event&) { calls += 100; });
      for (int j = 0; j < 20; ++j) bus.subscribe("topic" + std::to_string(j), [](const Event&) {});  // rehash
    }));
  EXPECT(bus.publish({"t", ""}) == 1);
  EXPECT(calls == 1);
  EXPECT(bus.subscriberCount("t") == 1);
  EXPECT(bus.publish({"t", ""}) == 1);
  EXPECT(calls == 101);
}

static void tokensAreUniqueAndNonZero() {
  EventBus bus;
  auto a = bus.subscribe("a", [](const Event&) {});
  auto b = bus.once("a", [](const Event&) {});
  EXPECT(a != 0 && b != 0 && a != b);
  EXPECT(bus.unsubscribe(b));
  EXPECT(bus.publish({"a", ""}) == 1);
  EXPECT(!bus.unsubscribe(12345));
}

int main() {
  selfUnsubscribeKeepsCapturesAlive();
  onceFiresOnce();
  subscribeDuringPublishStartsNextTime();
  unsubscribeLaterHandlerSkipsIt();
  unsubscribeEarlierHandlerSkipsNobody();
  nestedPublishIsDepthFirst();
  clearEverythingFromInsideAHandler();
  tokensAreUniqueAndNonZero();
  std::puts("hidden ok");
  return 0;
}
