// A small synchronous publish/subscribe bus.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace events {

struct Event {
  std::string topic;
  std::string payload;
};

class EventBus {
 public:
  using Handler = std::function<void(const Event&)>;
  using Token = std::uint64_t;  // never 0

  // Handlers of a topic are called in subscription order.
  Token subscribe(const std::string& topic, Handler handler);
  // A handler that unsubscribes after its first call.
  Token once(const std::string& topic, Handler handler);
  // False if the token is unknown or already unsubscribed.
  bool unsubscribe(Token token);
  // Calls the handlers of event.topic synchronously; returns how many were called.
  std::size_t publish(const Event& event);
  std::size_t subscriberCount(const std::string& topic) const;

 private:
  struct Subscription {
    Token token;
    Handler handler;
    bool active = true;
  };
  // shared_ptr: a publish in progress keeps the subscriptions it is delivering to
  // (and their handlers' captures) alive while handlers change the lists.
  std::unordered_map<std::string, std::vector<std::shared_ptr<Subscription>>> topics_;
  std::unordered_map<Token, std::string> topicOf_;
  Token next_ = 1;
};

}  // namespace events
