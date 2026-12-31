// Test doubles shared by several test files.
#pragma once

#include <algorithm>
#include <deque>
#include <memory>
#include <string>

#include "llm/types.hpp"
#include "net/transport.hpp"
#include "permission/permission.hpp"

namespace hermit::test {

// Replays a canned HTTP response in small pieces and records the request.
class ScriptedFactory : public TransportFactory {
 public:
  std::string response;               // used when `responses` is empty
  std::deque<std::string> responses;  // one per connection, in order
  std::vector<std::string> requests;  // what each connection sent
  std::string sent;
  Url lastUrl;
  ConnectOptions lastOptions;
  std::size_t chunk = 7;
  int connects = 0;

  std::unique_ptr<Transport> connect(const Url& url, const ConnectOptions& options) override {
    lastUrl = url;
    lastOptions = options;
    ++connects;
    if (!responses.empty()) {
      response = responses.front();
      responses.pop_front();
    }
    requests.emplace_back();
    return std::make_unique<T>(*this, requests.size() - 1);
  }

 private:
  struct T : Transport {
    T(ScriptedFactory& f, std::size_t index) : f_(f), data_(f.response), index_(index) {}
    std::size_t read(char* buffer, std::size_t capacity) override {
      std::size_t n = std::min({capacity, f_.chunk, data_.size() - pos_});
      data_.copy(buffer, n, pos_);
      pos_ += n;
      return n;
    }
    void writeAll(std::string_view data) override {
      f_.sent.append(data);
      f_.requests[index_].append(data);
    }
    ScriptedFactory& f_;
    std::string data_;
    std::size_t index_;
    std::size_t pos_ = 0;
  };
};

inline std::string httpResponse(int status, const std::string& contentType, const std::string& body) {
  return "HTTP/1.1 " + std::to_string(status) + " X\r\nContent-Type: " + contentType + "\r\nContent-Length: " +
         std::to_string(body.size()) + "\r\n\r\n" + body;
}

// LLM client that returns queued results and records requests.
class FakeLlm : public LlmClient {
 public:
  std::deque<ChatResult> script;
  std::vector<ChatRequest> requests;
  std::string failWith;

  ChatResult chat(const ChatRequest& request, StreamListener& listener, const CancelToken& cancel) override {
    cancel.throwIfCancelled();
    requests.push_back(request);
    if (!failWith.empty()) throw LlmError(failWith);
    if (script.empty()) throw LlmError("script exhausted");
    ChatResult r = script.front();
    script.pop_front();
    if (r.finishReason == "error") throw LlmError(r.message.content);
    if (!r.message.content.empty()) listener.onTextDelta(r.message.content);
    return r;
  }
  std::vector<std::string> listModels(const CancelToken&) override { return {"fake-model"}; }

  static ChatResult text(const std::string& content) {
    ChatResult r;
    r.message.role = Role::Assistant;
    r.message.content = content;
    r.finishReason = "stop";
    return r;
  }
  // A request that the endpoint refuses with this message.
  static ChatResult error(const std::string& message) {
    ChatResult r = text(message);
    r.finishReason = "error";
    return r;
  }
  // Reports that the response brought the conversation to `totalTokens`.
  static ChatResult used(ChatResult r, std::int64_t totalTokens) {
    r.usage = Usage{totalTokens - 10, 10, totalTokens};
    r.hasUsage = true;
    return r;
  }
  static ChatResult call(const std::string& tool, const std::string& args, const std::string& id = "call_1") {
    ChatResult r;
    r.message.role = Role::Assistant;
    r.message.toolCalls.push_back({id, tool, args});
    r.finishReason = "tool_calls";
    return r;
  }
};

class FixedReply : public PermissionPrompter {
 public:
  explicit FixedReply(Reply reply) : reply_(reply) {}
  Reply ask(const PermissionRequest& request) override {
    asked.push_back(request);
    return reply_;
  }
  std::vector<PermissionRequest> asked;

 private:
  Reply reply_;
};

}  // namespace hermit::test
