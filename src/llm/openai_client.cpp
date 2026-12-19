#include "llm/openai_client.hpp"

#include "net/sse.hpp"

namespace hermit {

std::string_view roleName(Role role) {
  switch (role) {
    case Role::System: return "system";
    case Role::User: return "user";
    case Role::Assistant: return "assistant";
    case Role::Tool: return "tool";
  }
  return "user";
}

Role roleFromName(std::string_view name) {
  if (name == "system") return Role::System;
  if (name == "assistant") return Role::Assistant;
  if (name == "tool") return Role::Tool;
  return Role::User;
}

Json Message::toJson() const {
  Json j = Json::object();
  j.set("role", roleName(role));
  j.set("content", content);
  if (!reasoning.empty()) j.set("reasoning", reasoning);
  if (!toolCalls.empty()) {
    Json calls = Json::array();
    for (const auto& c : toolCalls) calls.push(Json::object().set("id", c.id).set("name", c.name).set("arguments", c.arguments));
    j.set("toolCalls", std::move(calls));
  }
  if (!toolCallId.empty()) j.set("toolCallId", toolCallId);
  if (!meta.isNull()) j.set("meta", meta);
  if (!images.empty()) {
    Json arr = Json::array();
    for (const auto& im : images) arr.push(Json::object().set("mimeType", im.mimeType).set("data", im.data).set("label", im.label));
    j.set("images", std::move(arr));
  }
  return j;
}

Message Message::fromJson(const Json& j) {
  Message m;
  m.role = roleFromName(j["role"].asString());
  m.content = j["content"].asString();
  m.reasoning = j["reasoning"].asString();
  for (const auto& c : j["toolCalls"].items())
    m.toolCalls.push_back({c["id"].asString(), c["name"].asString(), c["arguments"].asString()});
  m.toolCallId = j["toolCallId"].asString();
  m.meta = j["meta"];
  for (const auto& im : j["images"].items())
    if (im["data"].isString() && im["mimeType"].isString())
      m.images.push_back({im["mimeType"].asString(), im["data"].asString(), im["label"].asString()});
  return m;
}

// ---------------------------------------------------------------- accumulator

void StreamAccumulator::applyMessage(const Json& delta) {
  // A delta can hold both the end of the reasoning and the start of the answer
  // (servers that emit several tokens at once); the reasoning comes first.
  for (const char* key : {"reasoning_content", "reasoning"}) {
    if (delta[key].isString() && !delta[key].asString().empty()) {
      const auto& text = delta[key].asString();
      result_.message.reasoning += text;
      listener_.onReasoningDelta(text);
      break;
    }
  }
  if (delta["content"].isString() && !delta["content"].asString().empty()) {
    const auto& text = delta["content"].asString();
    result_.message.content += text;
    listener_.onTextDelta(text);
  }
  std::int64_t position = 0;
  for (const auto& tc : delta["tool_calls"].items()) {
    const std::int64_t index = tc["index"].isNumber() ? tc["index"].asInt() : position;
    ++position;
    const bool isNew = calls_.find(index) == calls_.end();
    ToolCall& call = calls_[index];
    if (tc["id"].isString() && !tc["id"].asString().empty()) call.id = tc["id"].asString();
    const Json& fn = tc["function"];
    if (fn["name"].isString() && !fn["name"].asString().empty()) {
      const bool hadName = !call.name.empty();
      // Names arrive whole in practice; tolerate servers that stream them.
      if (isNew || !hadName) call.name += fn["name"].asString();
      if (!hadName) listener_.onToolCallStarted(call.name);
    }
    const Json& args = fn["arguments"];
    if (args.isString()) call.arguments += args.asString();
    else if (args.isObject()) call.arguments = args.dump();
  }
}

void StreamAccumulator::onChunk(const Json& chunk) {
  if (chunk["error"].isObject() || chunk["error"].isString()) {
    const Json& err = chunk["error"];
    throw LlmError(err.isString() ? err.asString() : err["message"].stringOr("the endpoint reported an error"));
  }
  if (const Json& usage = chunk["usage"]; usage.isObject()) {
    result_.usage.promptTokens = usage["prompt_tokens"].asInt();
    result_.usage.completionTokens = usage["completion_tokens"].asInt();
    result_.usage.totalTokens = usage["total_tokens"].asInt(result_.usage.promptTokens + result_.usage.completionTokens);
    result_.hasUsage = true;
  }
  const Json& choice = chunk["choices"].at(0);
  if (!choice.isObject()) return;
  if (choice["delta"].isObject()) applyMessage(choice["delta"]);
  else if (choice["message"].isObject()) applyMessage(choice["message"]);
  if (choice["finish_reason"].isString()) result_.finishReason = choice["finish_reason"].asString();
}

ChatResult StreamAccumulator::result() {
  result_.message.role = Role::Assistant;
  result_.message.toolCalls.clear();
  for (auto& [index, call] : calls_) {
    if (call.name.empty()) continue;
    if (call.id.empty()) call.id = "call_" + randomHex(8);
    if (str::trim(call.arguments).empty()) call.arguments = "{}";
    result_.message.toolCalls.push_back(call);
  }
  return result_;
}

// --------------------------------------------------------------------- client

OpenAiClient::OpenAiClient(ProviderConfig provider, std::shared_ptr<TransportFactory> transports)
    : provider_(std::move(provider)), http_(std::move(transports)) {}

HeaderList OpenAiClient::baseHeaders() const {
  HeaderList headers;
  headers.emplace_back("User-Agent", "hermit");
  if (!provider_.apiKey.empty()) headers.emplace_back("Authorization", "Bearer " + provider_.apiKey);
  for (const auto& h : provider_.headers) headers.push_back(h);
  return headers;
}

ConnectOptions OpenAiClient::connectOptions(const CancelToken& cancel) const {
  ConnectOptions opts;
  opts.ioTimeoutMs = provider_.timeoutSeconds * 1000;
  opts.tlsVerify = provider_.tlsVerify;
  opts.caFile = provider_.caFile;
  opts.cancel = cancel;
  return opts;
}

Json OpenAiClient::messageToWire(const Message& m, const std::string& reasoningField) {
  Json j = Json::object();
  j.set("role", roleName(m.role));
  switch (m.role) {
    case Role::Assistant: {
      if (m.content.empty() && !m.toolCalls.empty()) j.set("content", nullptr);
      else j.set("content", m.content);
      if (!reasoningField.empty() && !m.reasoning.empty()) j.set(reasoningField, m.reasoning);
      if (!m.toolCalls.empty()) {
        Json calls = Json::array();
        for (const auto& c : m.toolCalls) {
          calls.push(Json::object().set("id", c.id).set("type", "function").set(
              "function", Json::object().set("name", c.name).set("arguments", c.arguments)));
        }
        j.set("tool_calls", std::move(calls));
      }
      break;
    }
    case Role::Tool:
      j.set("tool_call_id", m.toolCallId);
      j.set("content", m.content);
      break;
    default:
      j.set("content", m.content);  // images are added by messagesToWire
  }
  return j;
}

void OpenAiClient::appendImageParts(Json& parts, const std::vector<ImagePart>& images, std::size_t& next,
                                    std::size_t firstKept) {
  for (const auto& im : images) {
    if (next++ < firstKept) {
      parts.push(Json::object().set("type", "text").set(
          "text", "[image" + (im.label.empty() ? std::string() : ": " + im.label) +
                      " - no longer shown; only the most recent images are kept. Read the file again if you need it.]"));
      continue;
    }
    if (!im.label.empty()) parts.push(Json::object().set("type", "text").set("text", "[image: " + im.label + "]"));
    parts.push(Json::object().set("type", "image_url").set(
        "image_url", Json::object().set("url", "data:" + im.mimeType + ";base64," + im.data)));
  }
}

Json OpenAiClient::messagesToWire(const std::vector<Message>& messages, const std::string& reasoningField, int maxImages) {
  std::size_t total = 0, next = 0, firstKept = 0;
  for (const auto& m : messages) total += m.images.size();
  if (maxImages > 0 && total > static_cast<std::size_t>(maxImages)) {
    const std::size_t batch = std::max<std::size_t>(1, static_cast<std::size_t>(maxImages) / 2);
    firstKept = (total - static_cast<std::size_t>(maxImages) + batch - 1) / batch * batch;
  }
  // The OpenAI API only allows text in tool results, so images returned by
  // tools follow the batch of tool results as one user message.
  Json out = Json::array();
  std::vector<ImagePart> pending;
  auto flush = [&] {
    if (pending.empty()) return;
    Json parts = Json::array();
    parts.push(Json::object().set("type", "text").set("text", "Images returned by the tool calls above:"));
    appendImageParts(parts, pending, next, firstKept);
    out.push(Json::object().set("role", "user").set("content", std::move(parts)));
    pending.clear();
  };
  for (const auto& m : messages) {
    if (m.role != Role::Tool) flush();
    Json wire = messageToWire(m, reasoningField);
    if (m.role == Role::Tool) {
      pending.insert(pending.end(), m.images.begin(), m.images.end());
    } else if (m.role == Role::User && !m.images.empty()) {
      Json parts = Json::array();
      if (!m.content.empty()) parts.push(Json::object().set("type", "text").set("text", m.content));
      appendImageParts(parts, m.images, next, firstKept);
      wire.set("content", std::move(parts));
    }
    out.push(std::move(wire));
  }
  flush();
  return out;
}

Json OpenAiClient::buildBody(const ChatRequest& request) const {
  Json body = provider_.options.isObject() ? provider_.options : Json::object();
  body.set("model", request.model);
  body.set("messages", messagesToWire(request.messages, provider_.reasoningField, provider_.maxImages));
  body.set("stream", true);
  if (provider_.includeUsage) body.set("stream_options", Json::object().set("include_usage", true));
  if (!request.tools.empty()) {
    Json tools = Json::array();
    for (const auto& t : request.tools) {
      tools.push(Json::object().set("type", "function").set(
          "function", Json::object().set("name", t.name).set("description", t.description).set("parameters", t.parameters)));
    }
    body.set("tools", std::move(tools));
  }
  return body;
}

std::string OpenAiClient::errorMessage(int status, std::string_view body) {
  std::string detail;
  try {
    Json j = Json::parse(body);
    if (j["error"].isObject()) detail = j["error"]["message"].asString();
    else if (j["error"].isString()) detail = j["error"].asString();
    else if (j["message"].isString()) detail = j["message"].asString();
    else if (j["detail"].isString()) detail = j["detail"].asString();
  } catch (const JsonError&) {
  }
  if (detail.empty()) detail = utf8::truncate(str::trim(body), 300);
  std::string out = "HTTP " + std::to_string(status);
  if (status == 401 || status == 403) out += " (check the API key for this provider)";
  if (status == 404) out += " (check the base URL and model name)";
  if (!detail.empty()) out += ": " + detail;
  return out;
}

ChatResult OpenAiClient::chat(const ChatRequest& request, StreamListener& listener, const CancelToken& cancel) {
  HttpRequest req;
  req.method = "POST";
  req.url = Url::parse(Url::join(provider_.baseUrl, "/chat/completions"));
  req.headers = baseHeaders();
  req.headers.emplace_back("Content-Type", "application/json");
  req.headers.emplace_back("Accept", "text/event-stream");
  req.body = buildBody(request).dump();

  StreamAccumulator acc(listener);
  SseParser sse([&](const SseEvent& event) {
    if (event.data == "[DONE]") return;
    Json chunk;
    try {
      chunk = Json::parse(event.data);
    } catch (const JsonError&) {
      return;  // tolerate keep-alives and malformed fragments
    }
    acc.onChunk(chunk);
  });

  constexpr std::size_t kMaxBuffered = 32u << 20;
  std::string buffered;  // error bodies and non-streaming JSON responses
  bool streaming = false, decided = false;
  HttpResponse response;
  try {
    response = http_.send(req, connectOptions(cancel), [&](const HttpResponse& head, std::string_view chunk) {
      if (head.status / 100 == 2 && !decided) {
        // Trust the content type, but sniff too: some servers mislabel SSE.
        buffered.append(chunk);
        const std::string start = str::trim(buffered.substr(0, 64));
        if (str::containsNoCase(head.header("content-type"), "event-stream") ||
            (!start.empty() && start[0] != '{' && start[0] != '[')) {
          streaming = decided = true;
          sse.feed(buffered);
          buffered.clear();
        } else if (!start.empty()) {
          decided = true;
        }
        return;
      }
      if (streaming) {
        sse.feed(chunk);
      } else if (buffered.size() + chunk.size() <= kMaxBuffered) {
        buffered.append(chunk);
      }
    });
  } catch (const NetError& e) {
    throw LlmError(std::string(e.what()) + " (" + req.url.scheme + "://" + req.url.hostHeader() + ")");
  }
  if (response.status / 100 != 2) throw LlmError(errorMessage(response.status, buffered), response.status);
  if (streaming) {
    sse.finish();
  } else {
    try {
      acc.onChunk(Json::parse(buffered));
    } catch (const JsonError&) {
      throw LlmError("the endpoint returned a response that is neither an event stream nor JSON");
    }
  }
  return acc.result();
}

std::vector<std::string> OpenAiClient::listModels(const CancelToken& cancel) {
  HttpRequest req;
  req.url = Url::parse(Url::join(provider_.baseUrl, "/models"));
  req.headers = baseHeaders();
  req.headers.emplace_back("Accept", "application/json");
  ConnectOptions opts = connectOptions(cancel);
  opts.ioTimeoutMs = std::min(opts.ioTimeoutMs, 20000);
  HttpResponse response;
  try {
    response = http_.send(req, opts, nullptr, 16u << 20);
  } catch (const NetError& e) {
    throw LlmError(e.what());
  }
  if (response.status / 100 != 2) throw LlmError(errorMessage(response.status, response.body), response.status);
  std::vector<std::string> out;
  try {
    Json j = Json::parse(response.body);
    const Json& list = j["data"].isArray() ? j["data"] : (j["models"].isArray() ? j["models"] : j);
    for (const auto& m : list.items()) {
      if (m.isString()) out.push_back(m.asString());
      else if (m["id"].isString()) out.push_back(m["id"].asString());
      else if (m["name"].isString()) out.push_back(m["name"].asString());
    }
  } catch (const JsonError&) {
    throw LlmError("the endpoint returned an invalid model list");
  }
  return out;
}

}  // namespace hermit
