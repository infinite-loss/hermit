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
  // At most `maxImages` images are sent (0: no limit): the newest ones. Older
  // ones are replaced by a note, a batch at a time so the prompt prefix (and
  // with it the endpoint's cache) changes rarely.
  static Json messagesToWire(const std::vector<Message>& messages, const std::string& reasoningField = {}, int maxImages = 0);
  // Images whose index (`next`, counted across the conversation) is below `firstKept` become a note.
  static void appendImageParts(Json& parts, const std::vector<ImagePart>& images, std::size_t& next, std::size_t firstKept);
  static std::string errorMessage(int status, std::string_view body);

 private:
  HeaderList baseHeaders() const;
  ConnectOptions connectOptions(const CancelToken& cancel) const;

  ProviderConfig provider_;
  HttpClient http_;
};

}  // namespace hermit
