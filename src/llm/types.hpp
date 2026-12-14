// Provider-neutral chat types and the LlmClient interface the agent uses.
#pragma once

#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "core/json.hpp"
#include "core/util.hpp"

namespace hermit {

enum class Role { System, User, Assistant, Tool };

std::string_view roleName(Role role);
Role roleFromName(std::string_view name);

struct ToolCall {
  std::string id;
  std::string name;
  std::string arguments;  // raw JSON text as produced by the model
};

// An image sent to the model (data is base64, mimeType e.g. "image/png").
struct ImagePart {
  std::string mimeType;
  std::string data;
  std::string label;  // e.g. the file it came from; shown to the model as text
  bool operator==(const ImagePart&) const = default;
};

struct Message {
  Role role = Role::User;
  std::string content;
  std::string reasoning;            // assistant "thinking" text, never sent back
  std::vector<ToolCall> toolCalls;  // assistant only
  std::string toolCallId;           // tool only
  Json meta;                        // local display data, never sent to the endpoint
  std::vector<ImagePart> images{};  // user and tool messages

  Json toJson() const;  // persistence format
  static Message fromJson(const Json& j);
};

struct ToolSpec {
  std::string name;
  std::string description;
  Json parameters;  // JSON schema
};

struct Usage {
  std::int64_t promptTokens = 0;
  std::int64_t completionTokens = 0;
  std::int64_t totalTokens = 0;
};

struct ChatRequest {
  std::string model;
  std::vector<Message> messages;
  std::vector<ToolSpec> tools;
};

struct ChatResult {
  Message message;
  std::string finishReason;
  Usage usage;
  bool hasUsage = false;
};

class LlmError : public std::runtime_error {
 public:
  LlmError(const std::string& what, int status = 0) : std::runtime_error(what), status_(status) {}
  int status() const { return status_; }

 private:
  int status_;
};

// Receives streamed output while a completion is in flight.
class StreamListener {
 public:
  virtual ~StreamListener() = default;
  virtual void onTextDelta(std::string_view text) = 0;
  virtual void onReasoningDelta(std::string_view text) = 0;
  // Fired when the model starts emitting a tool call (name known).
  virtual void onToolCallStarted(const std::string& name) { (void)name; }
};

class LlmClient {
 public:
  virtual ~LlmClient() = default;
  virtual ChatResult chat(const ChatRequest& request, StreamListener& listener, const CancelToken& cancel) = 0;
  virtual std::vector<std::string> listModels(const CancelToken& cancel) = 0;
};

}  // namespace hermit
