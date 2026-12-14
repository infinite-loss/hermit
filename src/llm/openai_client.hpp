// Client for OpenAI-compatible /chat/completions and /models endpoints.
#pragma once

#include <map>
#include <memory>

#include "config/config.hpp"
#include "llm/types.hpp"
#include "net/http.hpp"

namespace hermit {

// Folds streamed chunks (or one complete response) into a ChatResult.
class StreamAccumulator {
 public:
  explicit StreamAccumulator(StreamListener& listener) : listener_(listener) {}
  void onChunk(const Json& chunk);  // throws LlmError on in-band errors
  ChatResult result();

 private:
  void applyMessage(const Json& delta);
  StreamListener& listener_;
  ChatResult result_;
  std::map<std::int64_t, ToolCall> calls_;
};

class OpenAiClient : public LlmClient {
 public:
  OpenAiClient(ProviderConfig provider, std::shared_ptr<TransportFactory> transports);

  ChatResult chat(const ChatRequest& request, StreamListener& listener, const CancelToken& cancel) override;
  std::vector<std::string> listModels(const CancelToken& cancel) override;

  // Exposed for tests.
  Json buildBody(const ChatRequest& request) const;
  // reasoningField: where an assistant message's reasoning goes ("" = dropped).
  static Json messageToWire(const Message& message, const std::string& reasoningField = {});
  static Json messagesToWire(const std::vector<Message>& messages, const std::string& reasoningField = {});
  static void appendImageParts(Json& parts, const std::vector<ImagePart>& images);
  static std::string errorMessage(int status, std::string_view body);

 private:
  HeaderList baseHeaders() const;
  ConnectOptions connectOptions(const CancelToken& cancel) const;

  ProviderConfig provider_;
  HttpClient http_;
};

}  // namespace hermit
