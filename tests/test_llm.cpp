#include "fakes.hpp"
#include "llm/openai_client.hpp"
#include "test.hpp"

using namespace hermit;

namespace {
struct Collect : StreamListener {
  std::string text, reasoning;
  std::vector<std::string> tools;
  void onTextDelta(std::string_view t) override { text += t; }
  void onReasoningDelta(std::string_view t) override { reasoning += t; }
  void onToolCallStarted(const std::string& name) override { tools.push_back(name); }
};

ProviderConfig provider(const std::string& key = "") {
  ProviderConfig p;
  p.id = "test";
  p.baseUrl = "http://llm.test:8000/v1/";
  p.apiKey = key;
  return p;
}

std::string sse(std::initializer_list<const char*> events) {
  std::string body;
  for (const char* e : events) body += std::string("data: ") + e + "\n\n";
  return test::httpResponse(200, "text/event-stream", body);
}
}  // namespace

TEST(accumulator_merges_text_reasoning_and_tool_calls) {
  Collect c;
  StreamAccumulator acc(c);
  acc.onChunk(Json::parse(R"({"choices":[{"delta":{"role":"assistant","content":"Hel"}}]})"));
  acc.onChunk(Json::parse(R"({"choices":[{"delta":{"content":"lo","reasoning_content":"hm"}}]})"));
  acc.onChunk(Json::parse(R"({"choices":[{"delta":{"tool_calls":[{"index":0,"id":"c1","function":{"name":"read","arguments":"{\"file"}}]}}]})"));
  acc.onChunk(Json::parse(R"({"choices":[{"delta":{"tool_calls":[{"index":0,"function":{"arguments":"Path\":\"a\"}"}},{"index":1,"function":{"name":"list","arguments":""}}]}}]})"));
  acc.onChunk(Json::parse(R"({"choices":[{"delta":{},"finish_reason":"tool_calls"}]})"));
  acc.onChunk(Json::parse(R"({"choices":[],"usage":{"prompt_tokens":10,"completion_tokens":5,"total_tokens":15}})"));
  ChatResult r = acc.result();
  CHECK_EQ(r.message.content, std::string("Hello"));
  CHECK_EQ(r.message.reasoning, std::string("hm"));
  CHECK_EQ(c.text, std::string("Hello"));
  CHECK_EQ(r.message.toolCalls.size(), std::size_t(2));
  CHECK_EQ(r.message.toolCalls[0].id, std::string("c1"));
  CHECK_EQ(r.message.toolCalls[0].arguments, std::string("{\"filePath\":\"a\"}"));
  CHECK_EQ(r.message.toolCalls[1].name, std::string("list"));
  CHECK_EQ(r.message.toolCalls[1].arguments, std::string("{}"));  // empty -> valid JSON
  CHECK(!r.message.toolCalls[1].id.empty());                      // generated id
  CHECK_EQ(c.tools.size(), std::size_t(2));
  CHECK_EQ(r.finishReason, std::string("tool_calls"));
  CHECK(r.hasUsage);
  CHECK_EQ(r.usage.totalTokens, std::int64_t(15));
}

TEST(accumulator_reports_reasoning_before_text_of_the_same_delta) {
  struct Order : Collect {
    std::string order;
    void onTextDelta(std::string_view t) override { order += "T:" + std::string(t) + ";"; }
    void onReasoningDelta(std::string_view t) override { order += "R:" + std::string(t) + ";"; }
  } c;
  StreamAccumulator acc(c);
  acc.onChunk(Json::parse(R"({"choices":[{"delta":{"reasoning":"Respond"}}]})"));
  acc.onChunk(Json::parse(R"({"choices":[{"delta":{"content":"Hi","reasoning":"."}}]})"));
  acc.onChunk(Json::parse(R"({"choices":[{"delta":{"content":"!"}}]})"));
  CHECK_EQ(c.order, std::string("R:Respond;R:.;T:Hi;T:!;"));
}

TEST(accumulator_accepts_object_arguments_and_reports_errors) {
  Collect c;
  StreamAccumulator acc(c);
  acc.onChunk(Json::parse(R"({"choices":[{"message":{"content":"","tool_calls":[{"function":{"name":"bash","arguments":{"command":"ls"}}}]}}]})"));
  CHECK_EQ(acc.result().message.toolCalls[0].arguments, std::string("{\"command\":\"ls\"}"));
  CHECK_THROWS(acc.onChunk(Json::parse(R"({"error":{"message":"overloaded"}})")));
}

TEST(client_builds_request_and_parses_stream) {
  auto factory = std::make_shared<test::ScriptedFactory>();
  factory->response = sse({R"({"choices":[{"delta":{"content":"Hi"}}]})", R"({"choices":[{"delta":{"content":" there"},"finish_reason":"stop"}]})",
                           "not json", "[DONE]"});
  OpenAiClient client(provider("sk-secret"), factory);
  ChatRequest req;
  req.model = "m1";
  req.messages.push_back(Message{Role::System, "sys", {}, {}, {}, {}});
  req.messages.push_back(Message{Role::User, "hello", {}, {}, {}, Json::object().set("display", "local only")});
  req.tools.push_back({"read", "Read a file", Json::object().set("type", "object")});
  Collect c;
  ChatResult r = client.chat(req, c, CancelToken());
  CHECK_EQ(r.message.content, std::string("Hi there"));
  CHECK_EQ(r.finishReason, std::string("stop"));

  CHECK(factory->sent.find("POST /v1/chat/completions HTTP/1.1") == 0);
  CHECK(factory->sent.find("Host: llm.test:8000") != std::string::npos);
  CHECK(factory->sent.find("Authorization: Bearer sk-secret") != std::string::npos);
  Json body = Json::parse(factory->sent.substr(factory->sent.find("\r\n\r\n") + 4));
  CHECK_EQ(body["model"].asString(), std::string("m1"));
  CHECK(body["stream"].asBool());
  CHECK(body["stream_options"]["include_usage"].asBool());
  CHECK_EQ(body["messages"].size(), std::size_t(2));
  CHECK_EQ(body["messages"].at(1)["content"].asString(), std::string("hello"));
  CHECK(!body["messages"].at(1).contains("meta"));  // local metadata never leaves
  CHECK_EQ(body["tools"].at(0)["function"]["name"].asString(), std::string("read"));
}

TEST(client_omits_authorization_without_key) {
  auto factory = std::make_shared<test::ScriptedFactory>();
  factory->response = sse({R"({"choices":[{"delta":{"content":"x"}}]})"});
  OpenAiClient client(provider(), factory);
  ChatRequest req;
  req.model = "m";
  Collect c;
  client.chat(req, c, CancelToken());
  CHECK(factory->sent.find("Authorization") == std::string::npos);
}

TEST(client_wire_format_for_tool_round_trip) {
  Message assistant;
  assistant.role = Role::Assistant;
  assistant.reasoning = "private thoughts";
  assistant.toolCalls.push_back({"c1", "bash", "{\"command\":\"ls\"}"});
  Json a = OpenAiClient::messageToWire(assistant);
  CHECK(a["content"].isNull());
  CHECK_EQ(a["tool_calls"].at(0)["type"].asString(), std::string("function"));
  CHECK_EQ(a["tool_calls"].at(0)["function"]["arguments"].asString(), std::string("{\"command\":\"ls\"}"));
  CHECK(!a.contains("reasoning"));
  CHECK(!a.contains("reasoning_content"));
  // Sent back when asked, so the model keeps its train of thought across tool calls.
  CHECK_EQ(OpenAiClient::messageToWire(assistant, "reasoning_content")["reasoning_content"].asString(),
           std::string("private thoughts"));
  Message tool;
  tool.role = Role::Tool;
  tool.toolCallId = "c1";
  tool.content = "out";
  Json t = OpenAiClient::messageToWire(tool);
  CHECK_EQ(t["role"].asString(), std::string("tool"));
  CHECK_EQ(t["tool_call_id"].asString(), std::string("c1"));
}

TEST(client_handles_non_streaming_and_mislabelled_responses) {
  auto factory = std::make_shared<test::ScriptedFactory>();
  OpenAiClient client(provider(), factory);
  ChatRequest req;
  req.model = "m";
  Collect c;
  factory->response = test::httpResponse(200, "application/json", R"({"choices":[{"message":{"role":"assistant","content":"whole"},"finish_reason":"stop"}]})");
  CHECK_EQ(client.chat(req, c, CancelToken()).message.content, std::string("whole"));
  // SSE served with the wrong content type.
  factory->response = test::httpResponse(200, "text/plain", "data: {\"choices\":[{\"delta\":{\"content\":\"sniffed\"}}]}\n\ndata: [DONE]\n\n");
  CHECK_EQ(client.chat(req, c, CancelToken()).message.content, std::string("sniffed"));
  factory->response = test::httpResponse(200, "text/html", "<html>login</html>");
  CHECK_EQ(client.chat(req, c, CancelToken()).message.content, std::string(""));
}

TEST(client_surfaces_http_errors) {
  auto factory = std::make_shared<test::ScriptedFactory>();
  OpenAiClient client(provider(), factory);
  ChatRequest req;
  req.model = "m";
  Collect c;
  factory->response = test::httpResponse(401, "application/json", R"({"error":{"message":"bad key"}})");
  try {
    client.chat(req, c, CancelToken());
    CHECK(false);
  } catch (const LlmError& e) {
    CHECK_EQ(e.status(), 401);
    CHECK(std::string(e.what()).find("bad key") != std::string::npos);
    CHECK(std::string(e.what()).find("API key") != std::string::npos);
  }
  factory->response = test::httpResponse(500, "text/plain", "upstream exploded");
  try {
    client.chat(req, c, CancelToken());
    CHECK(false);
  } catch (const LlmError& e) {
    CHECK(std::string(e.what()).find("upstream exploded") != std::string::npos);
  }
  factory->response = sse({R"({"error":{"message":"context length exceeded"}})"});
  CHECK_THROWS(client.chat(req, c, CancelToken()));
}

TEST(client_lists_models_in_common_shapes) {
  auto factory = std::make_shared<test::ScriptedFactory>();
  OpenAiClient client(provider(), factory);
  factory->response = test::httpResponse(200, "application/json", R"({"data":[{"id":"a"},{"id":"b"}]})");
  CHECK_EQ(client.listModels(CancelToken()).size(), std::size_t(2));
  CHECK(factory->sent.find("GET /v1/models HTTP/1.1") == 0);
  factory->response = test::httpResponse(200, "application/json", R"({"models":[{"name":"x"}]})");
  CHECK_EQ(client.listModels(CancelToken()).at(0), std::string("x"));
  factory->response = test::httpResponse(200, "application/json", "garbage");
  CHECK_THROWS(client.listModels(CancelToken()));
}

TEST(client_merges_provider_options_and_tls_settings) {
  auto factory = std::make_shared<test::ScriptedFactory>();
  ProviderConfig p = provider();
  p.options = Json::object().set("temperature", 0.2).set("model", "ignored");
  p.includeUsage = false;
  p.tlsVerify = false;
  p.caFile = "/tmp/ca.pem";
  OpenAiClient client(p, factory);
  ChatRequest req;
  req.model = "real";
  Json body = client.buildBody(req);
  CHECK_EQ(body["temperature"].asDouble(), 0.2);
  CHECK_EQ(body["model"].asString(), std::string("real"));
  CHECK(!body.contains("stream_options"));
  CHECK(!body.contains("tools"));
  factory->response = sse({R"({"choices":[{"delta":{"content":"x"}}]})"});
  Collect c;
  client.chat(req, c, CancelToken());
  CHECK(!factory->lastOptions.tlsVerify);
  CHECK_EQ(factory->lastOptions.caFile, std::string("/tmp/ca.pem"));
}

TEST(message_persistence_round_trip) {
  Message m;
  m.role = Role::Assistant;
  m.content = "text";
  m.reasoning = "why";
  m.toolCalls.push_back({"id1", "edit", "{}"});
  m.meta = Json::object().set("k", 1);
  Message back = Message::fromJson(Json::parse(m.toJson().dump()));
  CHECK(back.role == Role::Assistant);
  CHECK_EQ(back.content, m.content);
  CHECK_EQ(back.reasoning, m.reasoning);
  CHECK_EQ(back.toolCalls.at(0).name, std::string("edit"));
  CHECK_EQ(back.meta["k"].asInt(), 1);
}
