#include "app/engine.hpp"
#include "fakes.hpp"
#include "llm/openai_client.hpp"
#include "test.hpp"

using namespace hermit;

namespace {

// A 1x1 PNG.
std::string bytes(std::initializer_list<int> v) {
  std::string s;
  for (int c : v) s.push_back(static_cast<char>(c));
  return s;
}
const std::string kPng =
    bytes({0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a, 0, 0, 0, 0x0d, 'I', 'H', 'D', 'R', 0, 0, 0, 1, 0, 0, 0, 1, 8, 2, 0, 0, 0,
           0x90, 0x77, 0x53, 0xde, 0, 0, 0, 0x0c, 'I', 'D', 'A', 'T', 0x78, 0x9c, 0x63, 0xf8, 0xcf, 0xc0, 0, 0, 3, 1, 1, 0, 0xc9,
           0xfe, 0x92, 0xef, 0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xae, 0x42, 0x60, 0x82});

}  // namespace

TEST(image_helpers_detect_types) {
  CHECK_EQ(imageMimeType("a/B.PNG"), std::string("image/png"));
  CHECK_EQ(imageMimeType("x.jpeg"), std::string("image/jpeg"));
  CHECK_EQ(imageMimeType("x.webp"), std::string("image/webp"));
  CHECK_EQ(imageMimeType("x.svg"), std::string());
  CHECK_EQ(imageMimeFromBytes(kPng), std::string("image/png"));
  CHECK_EQ(imageMimeFromBytes(std::string("\xff\xd8\xff\xe0", 4)), std::string("image/jpeg"));
  CHECK_EQ(imageMimeFromBytes("GIF89a..."), std::string("image/gif"));
  CHECK_EQ(imageMimeFromBytes(std::string("RIFF\x10\0\0\0WEBPVP8 ", 16)), std::string("image/webp"));
  CHECK_EQ(imageMimeFromBytes("not an image"), std::string());
  CHECK_EQ(base64Encode("hello!?"), std::string("aGVsbG8hPw=="));
}

TEST(images_wire_format_and_persistence) {
  Message user{Role::User, "what is this?", {}, {}, {}, {}};
  user.images.push_back({"image/png", "QUJD", "shot.png"});
  Message call{Role::Assistant, "", {}, {{"c1", "read", "{}"}, {"c2", "read", "{}"}}, {}, {}};
  Message t1{Role::Tool, "Image a.png is attached below.", {}, {}, "c1", {}};
  t1.images.push_back({"image/jpeg", "REVG", "a.png"});
  Message t2{Role::Tool, "text", {}, {}, "c2", {}};
  Message next{Role::Assistant, "It is red.", {}, {}, {}, {}};

  const Json wire = OpenAiClient::messagesToWire({user, call, t1, t2, next});
  CHECK_EQ(wire.size(), std::size_t(6));
  const Json& u = wire.at(0)["content"];
  CHECK(u.isArray());
  CHECK_EQ(u.at(0)["text"].asString(), std::string("what is this?"));
  CHECK_EQ(u.at(2)["image_url"]["url"].asString(), std::string("data:image/png;base64,QUJD"));
  // Tool results stay plain text; their images follow all of them in one user message.
  CHECK(wire.at(2)["content"].isString());
  CHECK(wire.at(3)["content"].isString());
  CHECK_EQ(wire.at(4)["role"].asString(), std::string("user"));
  CHECK(wire.at(4)["content"].dump().find("data:image/jpeg;base64,REVG") != std::string::npos);
  CHECK(wire.at(4)["content"].dump().find("a.png") != std::string::npos);
  CHECK_EQ(wire.at(5)["role"].asString(), std::string("assistant"));
  // Images at the end of the history are flushed too; plain messages stay strings.
  const Json tail = OpenAiClient::messagesToWire({call, t1});
  CHECK_EQ(tail.size(), std::size_t(3));
  CHECK(OpenAiClient::messagesToWire({next}).at(0)["content"].isString());

  // Only the newest images are sent; older ones go in batches and leave a note.
  std::vector<Message> many;
  for (int i = 0; i < 9; ++i) {
    Message m = user;
    m.images[0].label = "shot" + std::to_string(i) + ".png";
    many.push_back(m);
  }
  auto sent = [&](const Json& w) {
    std::string kept;
    for (std::size_t i = 0; i < w.size(); ++i) kept += w.at(i)["content"].dump().find("image_url") != std::string::npos ? '1' : '0';
    return kept;
  };
  CHECK_EQ(sent(OpenAiClient::messagesToWire(many)), std::string("111111111"));
  many.pop_back();
  CHECK_EQ(sent(OpenAiClient::messagesToWire(many, {}, 8)), std::string("11111111"));
  many.push_back(user);
  const Json limited = OpenAiClient::messagesToWire(many, {}, 8);
  CHECK_EQ(sent(limited), std::string("000011111"));
  CHECK(limited.at(0)["content"].dump().find("shot0.png - no longer shown") != std::string::npos);
  for (int i = 0; i < 3; ++i) many.push_back(user);
  CHECK_EQ(sent(OpenAiClient::messagesToWire(many, {}, 8)), std::string("000011111111"));  // same prefix
  many.push_back(user);
  CHECK_EQ(sent(OpenAiClient::messagesToWire(many, {}, 8)), std::string("0000000011111"));

  const Message back = Message::fromJson(t1.toJson());
  CHECK(back.images == t1.images);
  CHECK(Message::fromJson(next.toJson()).images.empty());
}

TEST(read_tool_returns_images_only_for_vision_models) {
  test::TempDir tmp;
  fsutil::writeFileAtomic(tmp.path() / "shot.png", kPng);
  fsutil::writeFileAtomic(tmp.path() / "fake.png", "just text");
  ToolRegistry tools = ToolRegistry::withBuiltins();
  ToolContext ctx;
  ctx.root = tmp.path();
  Tool* read = tools.find("read");
  CHECK_THROWS(read->execute(Json::parse(R"({"filePath": "shot.png"})"), ctx));
  ctx.vision = true;
  ToolResult r = read->execute(Json::parse(R"({"filePath": "shot.png"})"), ctx);
  CHECK_EQ(r.images.size(), std::size_t(1));
  CHECK_EQ(r.images[0].mimeType, std::string("image/png"));
  CHECK_EQ(r.images[0].data, base64Encode(kPng));
  CHECK(r.output.find("attached") != std::string::npos);
  CHECK_THROWS(read->execute(Json::parse(R"({"filePath": "fake.png"})"), ctx));
}

TEST(agent_forwards_tool_images_and_mentions_attach_images) {
  test::TempDir tmp;
  fsutil::writeFileAtomic(tmp.path() / "shot.png", kPng);
  Paths paths{tmp.path() / "config", tmp.path() / "data"};
  Config cfg = ConfigLoader::fromJson(Json::parse(R"({
    "provider": {"p": {"baseUrl": "http://x/v1", "models": {"eyes": {"vision": true}, "blind": {}}}}
  })"));
  Engine engine(cfg, paths, tmp.path());
  auto llm = std::make_shared<test::FakeLlm>();
  engine.setClientFactory([llm](const ProviderConfig&) {
    struct Ref : LlmClient {
      std::shared_ptr<test::FakeLlm> l;
      ChatResult chat(const ChatRequest& r, StreamListener& s, const CancelToken& c) override { return l->chat(r, s, c); }
      std::vector<std::string> listModels(const CancelToken& c) override { return l->listModels(c); }
    };
    auto r = std::make_unique<Ref>();
    r->l = llm;
    return r;
  });
  struct Quiet : AgentListener {
    void onTextDelta(std::string_view) override {}
    void onReasoningDelta(std::string_view) override {}
    void onToolStart(const ToolCall&, const std::string&) override {}
    void onToolEnd(const ToolCall&, const ToolResult&) override {}
  } listener;

  // Vision model: the mention becomes an image, and read results carry images.
  llm->script = {test::FakeLlm::call("read", R"({"filePath": "shot.png"})"), test::FakeLlm::text("red")};
  Session s = Session::create(tmp.path().string());
  engine.run(s, "look at @shot.png", "build", ModelRef{"p", "eyes"}, listener, CancelToken());
  CHECK_EQ(s.messages[0].images.size(), std::size_t(1));
  CHECK_EQ(s.messages[0].images[0].label, std::string("shot.png"));
  CHECK_EQ(s.messages[2].images.size(), std::size_t(1));
  CHECK(llm->requests[1].messages.back().images.size() == 1);

  // Other models: no images anywhere, the read tool explains why.
  llm->requests.clear();
  llm->script = {test::FakeLlm::call("read", R"({"filePath": "shot.png"})"), test::FakeLlm::text("ok")};
  Session b = Session::create(tmp.path().string());
  engine.run(b, "look at @shot.png", "build", ModelRef{"p", "blind"}, listener, CancelToken());
  CHECK(b.messages[0].images.empty());
  CHECK(b.messages[2].images.empty());
  CHECK(b.messages[2].content.find("vision") != std::string::npos);
}
