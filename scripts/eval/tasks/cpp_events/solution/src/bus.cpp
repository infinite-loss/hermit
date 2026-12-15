#include "bus.hpp"

#include <algorithm>
#include <memory>

namespace events {

EventBus::Token EventBus::subscribe(const std::string& topic, Handler handler) {
  const Token token = next_++;
  topics_[topic].push_back(std::make_shared<Subscription>(Subscription{token, std::move(handler)}));
  topicOf_[token] = topic;
  return token;
}

EventBus::Token EventBus::once(const std::string& topic, Handler handler) {
  auto token = std::make_shared<Token>(0);
  *token = subscribe(topic, [this, token, handler = std::move(handler)](const Event& e) {
    unsubscribe(*token);
    handler(e);
  });
  return *token;
}

bool EventBus::unsubscribe(Token token) {
  auto it = topicOf_.find(token);
  if (it == topicOf_.end()) return false;
  auto& subs = topics_[it->second];
  for (auto& s : subs)
    if (s->token == token) s->active = false;
  subs.erase(std::remove_if(subs.begin(), subs.end(), [&](const auto& s) { return s->token == token; }), subs.end());
  topicOf_.erase(it);
  return true;
}

std::size_t EventBus::publish(const Event& event) {
  auto found = topics_.find(event.topic);
  if (found == topics_.end()) return 0;
  // Deliver to the subscribers at the time of publishing; handlers may change the lists.
  const std::vector<std::shared_ptr<Subscription>> snapshot = found->second;
  std::size_t called = 0;
  for (const auto& sub : snapshot) {
    if (!sub->active) continue;
    sub->handler(event);
    ++called;
  }
  return called;
}

std::size_t EventBus::subscriberCount(const std::string& topic) const {
  auto it = topics_.find(topic);
  return it == topics_.end() ? 0 : it->second.size();
}

}  // namespace events
