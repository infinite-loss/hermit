// Remote control: the HTTP server, the artifact store and tool, and the web application's API.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <thread>

#include "app/engine.hpp"
#include "config/config.hpp"
#include "core/util.hpp"
#include "fakes.hpp"
#include "net/server.hpp"
#include "remote/artifacts.hpp"
#include "remote/remote.hpp"
#include "test.hpp"

using namespace hermit;
using namespace hermit::remote;

namespace {

const char* const kPngBase64 = "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg==";

std::string png() { return *base64Decode(kPngBase64); }

struct Captured : ServerResponse {
  int status = 0;
  std::string type, body;
  HeaderList headers;
  void send(int s, std::string_view contentType, std::string_view b, const HeaderList& h) override {
    status = s;
    type = contentType;
    body = b;
    headers = h;
  }
  void begin(int s, std::string_view contentType, const HeaderList& h) override {
    status = s;
    type = contentType;
    headers = h;
  }
  bool write(std::string_view data) override {
    body.append(data);
    return false;  // "the client is gone": event streams end after the first write
  }
  std::string header(const std::string& name) const {
    for (const auto& [k, v] : headers)
      if (str::toLower(k) == str::toLower(name)) return v;
    return "";
  }
  Json json() const { return Json::parse(body); }
};

ServerRequest request(const std::string& method, const std::string& target, const std::string& body = "") {
  ServerRequest r;
  HttpRequestParser parser(r, 1 << 20);
  std::string raw = method + " " + target + " HTTP/1.1\r\nHost: 127.0.0.1:9500\r\n";
  if (!body.empty()) raw += "Content-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
  parser.feed(raw + "\r\n" + body);
  return r;
}

// An engine whose model is a script, in a temporary project.
struct Fixture {
  test::TempDir tmp;
  std::shared_ptr<test::FakeLlm> llm = std::make_shared<test::FakeLlm>();
  std::unique_ptr<Engine> engine;

  explicit Fixture(const std::string& extraConfig = "") {
    fs::create_directories(tmp.path() / "proj");
    Config cfg = ConfigLoader::fromJson(Json::parse(
        R"({"model": "p/eyes", "provider": {"p": {"baseUrl": "http://x/v1", "models": {"eyes": {"vision": true}}}})" +
        (extraConfig.empty() ? "" : ", " + extraConfig) + "}"));
    engine = std::make_unique<Engine>(cfg, Paths{tmp.path() / "config", tmp.path() / "data"}, tmp.path() / "proj");
    auto shared = llm;
    engine->setClientFactory([shared](const ProviderConfig&) {
      struct Ref : LlmClient {
        std::shared_ptr<test::FakeLlm> l;
        ChatResult chat(const ChatRequest& r, StreamListener& s, const CancelToken& c) override { return l->chat(r, s, c); }
        std::vector<std::string> listModels(const CancelToken& c) override { return l->listModels(c); }
      };
      auto r = std::make_unique<Ref>();
      r->l = shared;
      return r;
    });
  }
  fs::path root() const { return tmp.path() / "proj"; }
};

struct Client {
  RemoteApp& app;
  bool withToken = true;

  Captured send(ServerRequest r) {
    if (withToken && app.authRequired()) r.headers.emplace_back("Authorization", "Bearer " + app.token());
    Captured c;
    app.handle(r, c);
    return c;
  }
  Captured get(const std::string& target) { return send(request("GET", target)); }
  Captured post(const std::string& target, const std::string& body = "{}") { return send(request("POST", target, body)); }

  bool waitIdle() {
    for (int i = 0; i < 1000; ++i) {
      if (app.idle()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  }
  // The id of the permission request the agent waits on, 0 if none comes.
  std::int64_t waitPermission() {
    for (int i = 0; i < 1000; ++i) {
      const Json state = get("/api/state").json()["state"];
      if (state["permissions"].size() > 0) return state["permissions"].at(0)["id"].asInt();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return 0;
  }
  // The conversation as the browsers see it.
  std::vector<Json> items() {
    std::vector<Json> out;
    const Json state = get("/api/state").json();
    for (const auto& item : state["items"].items()) out.push_back(item);
    return out;
  }
};

std::string httpExchange(std::uint16_t port, const std::string& raw) {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
    ::close(fd);
    return "connect failed";
  }
  std::size_t sent = 0;
  while (sent < raw.size()) {
    const ssize_t n = ::send(fd, raw.data() + sent, raw.size() - sent, MSG_NOSIGNAL);
    if (n <= 0) break;
    sent += static_cast<std::size_t>(n);
  }
  std::string out;
  char buf[4096];
  for (;;) {
    const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
    if (n <= 0) break;
    out.append(buf, static_cast<std::size_t>(n));
  }
  ::close(fd);
  return out;
}

}  // namespace

TEST(base64_decode_round_trips_and_rejects_garbage) {
  const std::string bytes("\x00\x01\xfe\xff hello", 10);
  CHECK(base64Decode(base64Encode(bytes)) == std::optional<std::string>(bytes));
  CHECK(base64Decode("aGk") == std::optional<std::string>("hi"));  // padding is optional
  CHECK(base64Decode("aGk=") == std::optional<std::string>("hi"));
  CHECK(base64Decode("") == std::optional<std::string>(""));
  CHECK(!base64Decode("a$k="));
  CHECK(!base64Decode("a"));
}

TEST(http_request_parser_reads_requests_in_pieces) {
  ServerRequest r;
  HttpRequestParser parser(r, 1024);
  const std::string raw =
      "POST /api/file%20x?path=a%2Fb+c&flag HTTP/1.1\r\nHost: box:9500\r\nCookie: a=1; hermit_9500=secret; b=2\r\n"
      "Content-Length: 11\r\n\r\nhello world";
  for (char c : raw) {
    CHECK(!parser.complete());
    parser.feed(std::string_view(&c, 1));
  }
  CHECK(parser.complete());
  CHECK_EQ(r.method, std::string("POST"));
  CHECK_EQ(r.path, std::string("/api/file x"));
  CHECK_EQ(r.param("path"), std::string("a/b c"));
  CHECK_EQ(r.param("missing"), std::string(""));
  CHECK_EQ(r.header("HOST"), std::string("box:9500"));
  CHECK_EQ(r.cookie("hermit_9500"), std::string("secret"));
  CHECK_EQ(r.cookie("hermit"), std::string(""));
  CHECK_EQ(r.body, std::string("hello world"));
}

TEST(http_request_parser_refuses_what_it_cannot_handle) {
  const auto statusOf = [](const std::string& raw) {
    ServerRequest r;
    HttpRequestParser parser(r, 16);
    try {
      parser.feed(raw);
    } catch (const HttpRequestError& e) {
      return e.status();
    }
    return parser.complete() ? 200 : 0;
  };
  CHECK_EQ(statusOf("GET / HTTP/1.1\r\n\r\n"), 200);
  CHECK_EQ(statusOf("nonsense\r\n\r\n"), 400);
  CHECK_EQ(statusOf("POST / HTTP/1.1\r\nContent-Length: 17\r\n\r\n"), 413);
  CHECK_EQ(statusOf("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n"), 501);
  CHECK_EQ(statusOf("POST / HTTP/1.1\r\nContent-Length: abc\r\n\r\n"), 400);
  CHECK_EQ(statusOf("GET / HTTP/1.1\r\nX: " + std::string(70000, 'a') + "\r\n\r\n"), 431);
  CHECK_EQ(statusOf("GET / HTTP/1.1\r\nHost: x\r\n"), 0);  // incomplete
}

TEST(percent_coding) {
  CHECK_EQ(percentDecode("a%20b%2fc+d"), std::string("a b/c+d"));
  CHECK_EQ(percentDecode("a+b", true), std::string("a b"));
  CHECK_EQ(percentDecode("100%"), std::string("100%"));
  CHECK_EQ(percentDecode("%zz%4"), std::string("%zz%4"));
  CHECK_EQ(percentDecode(percentEncode("out/my plot ü.png?x=1&y")), std::string("out/my plot ü.png?x=1&y"));
  CHECK(percentEncode("a b&c").find_first_of(" &") == std::string::npos);
}

TEST(http_server_answers_over_a_socket) {
  HttpServer server([](const ServerRequest& req, ServerResponse& res) {
    if (req.path == "/stream") {
      res.begin(200, "text/event-stream");
      res.write("data: one\n\n");
      res.write("data: two\n\n");
      return;
    }
    if (req.path == "/boom") throw std::runtime_error("handler failed");
    res.send(200, "text/plain", req.method + " " + req.path + " [" + req.body + "]", {{"X-Test", "yes"}});
  });
  server.listen("127.0.0.1", 0);
  CHECK(server.port() != 0);

  const std::string reply = httpExchange(server.port(), "POST /echo?x=1 HTTP/1.1\r\nHost: t\r\nContent-Length: 3\r\n\r\nabc");
  CHECK(reply.rfind("HTTP/1.1 200 OK\r\n", 0) == 0);
  CHECK(reply.find("X-Test: yes\r\n") != std::string::npos);
  CHECK(reply.find("Connection: close\r\n") != std::string::npos);
  CHECK(reply.find("\r\n\r\nPOST /echo [abc]") != std::string::npos);

  const std::string stream = httpExchange(server.port(), "GET /stream HTTP/1.1\r\nHost: t\r\n\r\n");
  CHECK(stream.find("text/event-stream") != std::string::npos);
  CHECK(stream.find("data: one\n\ndata: two\n\n") != std::string::npos);

  CHECK(httpExchange(server.port(), "garbage\r\n\r\n").rfind("HTTP/1.1 400", 0) == 0);
  CHECK(httpExchange(server.port(), "GET /boom HTTP/1.1\r\n\r\n").rfind("HTTP/1.1 500", 0) == 0);
  server.stop();
  CHECK_EQ(httpExchange(server.port(), "GET / HTTP/1.1\r\n\r\n"), std::string("connect failed"));
}

TEST(artifact_store_keeps_versions_per_session) {
  test::TempDir tmp;
  ArtifactStore store(tmp.path() / "artifacts");
  CHECK_THROWS(store.publish("", ArtifactVersion{}, "x"));  // no session yet
  store.open("s1");
  int published = 0;
  store.setOnPublish([&](const Artifact&) { ++published; });

  ArtifactVersion page;
  page.type = "html";
  page.title = "Page";
  page.mime = "text/html; charset=utf-8";
  const Artifact first = store.publish("", page, "<p>one</p>");
  CHECK_EQ(first.id, std::string("a1"));
  CHECK_EQ(first.versions.size(), std::size_t(1));
  page.title = "";
  const Artifact second = store.publish("a1", page, "<p>two!</p>");
  CHECK_EQ(second.versions.size(), std::size_t(2));
  CHECK_EQ(second.versions[1].version, 2);
  CHECK_EQ(second.versions[1].title, std::string("Page"));  // kept from the version before
  CHECK_EQ(second.versions[1].bytes, std::size_t(11));
  CHECK_EQ(store.publish("", page, "other").id, std::string("a2"));
  CHECK_THROWS(store.publish("a9", page, "x"));
  CHECK_EQ(published, 3);

  CHECK_EQ(store.read("a1", 0)->bytes, std::string("<p>two!</p>"));
  CHECK_EQ(store.read("a1", 1)->bytes, std::string("<p>one</p>"));
  CHECK(!store.read("a1", 3));
  CHECK(!store.read("a7", 0));
  CHECK(!store.read("../s1/a1", 0));
  CHECK(ArtifactStore::validId("a12"));
  CHECK(!ArtifactStore::validId("../x"));
  CHECK(!ArtifactStore::validId(""));

  // Another session starts empty; coming back finds everything again.
  store.open("s2");
  CHECK(store.list().empty());
  CHECK(!store.read("a1", 0));
  ArtifactStore again(tmp.path() / "artifacts");
  again.open("s1");
  CHECK_EQ(again.list().size(), std::size_t(2));
  CHECK_EQ(again.read("a1", 2)->info.type, std::string("html"));
  again.removeSession("s1");
  again.open("s1");
  CHECK(again.list().empty());
}

TEST(inline_local_images_embeds_project_images_only) {
  test::TempDir tmp;
  fs::create_directories(tmp.path() / "out");
  fsutil::writeFileAtomic(tmp.path() / "out" / "plot.png", png());
  fsutil::writeFileAtomic(tmp.path() / "secret.png", png());
  const std::string html =
      "<IMG alt=a src=\"out/plot.png\"><img src='./out/plot.png?v=2'><img src=\"https://example.com/x.png\">"
      "<img src=\"../outside.png\"><img src=\"secret.png\"><img src=\"data:image/png;base64,AAAA\"><img src=\"missing.png\">";
  std::vector<std::string> blocked;
  const std::string out = inlineLocalImages(html, tmp.path(), tmp.path(),
                                            [](const fs::path& p) { return p.filename() != "secret.png"; }, blocked);
  const std::string data = std::string("data:image/png;base64,") + kPngBase64;
  CHECK(out.find("<IMG alt=a src=\"" + data + "\">") != std::string::npos);
  CHECK(out.find("<img src='" + data + "'>") != std::string::npos);
  CHECK(out.find("https://example.com/x.png") != std::string::npos);  // left alone, reported
  CHECK(out.find("data:image/png;base64,AAAA") != std::string::npos);
  CHECK(out.find("src=\"secret.png\"") != std::string::npos);
  CHECK_EQ(blocked.size(), std::size_t(4));
  CHECK(std::find(blocked.begin(), blocked.end(), "https://example.com/x.png") != blocked.end());
  CHECK(std::find(blocked.begin(), blocked.end(), "secret.png") != blocked.end());
  CHECK(std::find(blocked.begin(), blocked.end(), "../outside.png") != blocked.end());
}

TEST(remote_config_is_read_and_refused_from_projects) {
  Config cfg = ConfigLoader::fromJson(Json::parse(
      R"({"remote": {"bind": "127.0.0.1", "port": 9600, "auth": false, "token": "0123456789abcdef", "allowedHosts": ["Box.LAN"]}})"));
  CHECK_EQ(cfg.remote.bind, std::string("127.0.0.1"));
  CHECK_EQ(cfg.remote.port, 9600);
  CHECK(!cfg.remote.auth);
  CHECK_EQ(cfg.remote.token, std::string("0123456789abcdef"));
  CHECK_EQ(cfg.remote.allowedHosts.at(0), std::string("box.lan"));
  const Config plain = ConfigLoader::fromJson(Json::parse("{}"));
  CHECK_EQ(plain.remote.bind, std::string("0.0.0.0"));
  CHECK_EQ(plain.remote.port, 9500);
  CHECK(plain.remote.auth);
  CHECK_THROWS(ConfigLoader::fromJson(Json::parse(R"({"remote": {"port": 70000}})")));
  CHECK_THROWS(ConfigLoader::fromJson(Json::parse(R"({"remote": {"token": "short"}})")));

  // A repository must not be able to switch the token off for whoever opens it.
  test::TempDir tmp;
  fs::create_directories(tmp.path() / "proj");
  fsutil::writeFileAtomic(tmp.path() / "proj" / "hermit.json", R"({"remote": {"auth": false, "port": 1234}, "theme": "nord"})");
  const Config loaded = ConfigLoader::load(Paths{tmp.path() / "config", tmp.path() / "data"}, tmp.path() / "proj");
  CHECK(loaded.remote.auth);
  CHECK_EQ(loaded.remote.port, 9500);
  CHECK_EQ(loaded.theme, std::string("nord"));
}

TEST(remote_requires_the_token) {
  Fixture f;
  RemoteApp app(*f.engine, {});
  Client anon{app, false};
  Client user{app};
  CHECK(app.authRequired());
  CHECK(app.token().size() >= 32);
  // The token is kept for the next start, readable by the owner only.
  CHECK_EQ(str::trim(fsutil::readFile(f.tmp.path() / "data" / "remote-token")), app.token());
  CHECK_EQ(fs::status(f.tmp.path() / "data" / "remote-token").permissions() & fs::perms::others_all, fs::perms::none);

  // Without it: the sign-in page and its style sheet, nothing else.
  Captured page = anon.get("/");
  CHECK_EQ(page.status, 401);
  CHECK(page.body.find("name=\"token\"") != std::string::npos);
  CHECK(page.body.find(app.token()) == std::string::npos);
  CHECK_EQ(anon.get("/style.css").status, 200);
  CHECK_EQ(anon.get("/app.js").status, 200);
  CHECK_EQ(anon.get("/api/state").status, 401);
  CHECK_EQ(anon.get("/api/events").status, 401);
  CHECK_EQ(anon.get("/api/artifacts/a1").status, 401);
  CHECK_EQ(anon.post("/api/prompt", R"({"text": "hi"})").status, 401);
  CHECK_EQ(anon.get("/?token=" + std::string(32, '0')).status, 401);

  // The address hermit prints trades the token for a cookie and leaves the address bar clean.
  Captured login = anon.get("/?token=" + app.token());
  CHECK_EQ(login.status, 303);
  CHECK_EQ(login.header("Location"), std::string("/"));
  const std::string cookie = login.header("Set-Cookie");
  CHECK(cookie.find("HttpOnly") != std::string::npos);
  CHECK(cookie.find("SameSite=Strict") != std::string::npos);
  ServerRequest withCookie = request("GET", "/");
  withCookie.headers.emplace_back("Cookie", cookie.substr(0, cookie.find(';')));
  Captured index;
  app.handle(withCookie, index);
  CHECK_EQ(index.status, 200);
  CHECK(index.body.find("/app.js") != std::string::npos);
  CHECK(index.header("Content-Security-Policy").find("script-src 'self'") != std::string::npos);

  CHECK_EQ(user.get("/api/state").status, 200);
  CHECK_EQ(user.get("/api/nothing").status, 404);
  CHECK_EQ(user.get("/etc/passwd").status, 404);

  // Another site cannot post with the user's cookie, and forms cannot post at all.
  ServerRequest foreign = request("POST", "/api/interrupt", "{}");
  foreign.headers.emplace_back("Origin", "http://evil.example");
  CHECK_EQ(user.send(foreign).status, 403);
  ServerRequest same = request("POST", "/api/interrupt", "{}");
  same.headers.emplace_back("Origin", "http://127.0.0.1:9500");
  CHECK_EQ(user.send(same).status, 200);
  ServerRequest form = request("POST", "/api/interrupt");
  form.body = "text=hi";
  form.headers.emplace_back("Content-Type", "application/x-www-form-urlencoded");
  CHECK_EQ(user.send(form).status, 415);
}

TEST(remote_without_auth_checks_the_host_name) {
  Fixture f(R"("remote": {"auth": false, "allowedHosts": ["hermit.lan"]})");
  RemoteApp app(*f.engine, {});
  CHECK(!app.authRequired());
  const auto statusFor = [&](const std::string& host) {
    ServerRequest r = request("GET", "/api/state");
    r.headers.clear();
    if (!host.empty()) r.headers.emplace_back("Host", host);
    Captured c;
    app.handle(r, c);
    return c.status;
  };
  CHECK_EQ(statusFor("192.168.0.20:9500"), 200);
  CHECK_EQ(statusFor("localhost:9500"), 200);
  CHECK_EQ(statusFor("hermit.lan:9500"), 200);
  CHECK_EQ(statusFor("rebind.attacker.example:9500"), 403);  // a DNS name pointed at this machine
  // --no-auth on the command line does the same as the config.
  Fixture g;
  RemoteOptions options;
  options.noAuth = true;
  RemoteApp open(*g.engine, options);
  CHECK(!open.authRequired());
}

TEST(remote_runs_a_prompt_and_shows_the_conversation) {
  Fixture f;
  fsutil::writeFileAtomic(f.root() / "notes.txt", "alpha\nbeta\n");
  f.llm->script = {test::FakeLlm::call("read", R"({"filePath": "notes.txt"})"), test::FakeLlm::text("It says **alpha**.")};
  RemoteApp app(*f.engine, {});
  Client c{app};

  // The model is told where its replies are shown.
  CHECK_EQ(c.post("/api/prompt", R"({"text": "  what is in notes.txt?  "})").status, 200);
  CHECK(c.waitIdle());
  CHECK(f.llm->requests.at(0).messages.at(0).content.find("<interface>") != std::string::npos);
  bool offered = false;
  for (const auto& tool : f.llm->requests.at(0).tools) offered = offered || tool.name == "artifact";
  CHECK(offered);

  const auto items = c.items();
  CHECK_EQ(items.size(), std::size_t(4));
  CHECK_EQ(items.at(0)["kind"].asString(), std::string("user"));
  CHECK_EQ(items.at(0)["text"].asString(), std::string("what is in notes.txt?"));
  CHECK_EQ(items.at(1)["kind"].asString(), std::string("tool"));
  CHECK_EQ(items.at(1)["tool"].asString(), std::string("read"));
  CHECK_EQ(items.at(1)["status"].asString(), std::string("done"));
  CHECK(items.at(1)["output"].asString().find("alpha") != std::string::npos);
  CHECK_EQ(items.at(2)["kind"].asString(), std::string("assistant"));
  CHECK_EQ(items.at(2)["text"].asString(), std::string("It says **alpha**."));
  CHECK_EQ(items.at(3)["kind"].asString(), std::string("footer"));

  const Json state = c.get("/api/state").json();
  CHECK(!state["state"]["busy"].asBool());
  CHECK_EQ(state["state"]["session"]["title"].asString(), std::string("what is in notes.txt?"));
  CHECK_EQ(state["state"]["model"].asString(), std::string("p/eyes"));
  CHECK_EQ(state["history"].at(0).asString(), std::string("what is in notes.txt?"));

  // A browser that connects now gets everything at once.
  Captured events = c.get("/api/events");
  CHECK_EQ(events.status, 200);
  CHECK(events.type.find("text/event-stream") != std::string::npos);

  // The session is on disk: it is listed, exported, and a new one starts empty.
  const Json sessions = c.get("/api/sessions").json();
  CHECK_EQ(sessions["sessions"].size(), std::size_t(1));
  CHECK(sessions["sessions"].at(0)["current"].asBool());
  const std::string first = sessions["sessions"].at(0)["id"].asString();
  Captured exported = c.get("/api/export");
  CHECK(exported.body.find("It says **alpha**.") != std::string::npos);
  CHECK(exported.header("Content-Disposition").find("attachment") != std::string::npos);
  CHECK_EQ(c.post("/api/session/new").status, 200);
  CHECK(c.items().empty());
  CHECK_EQ(c.post("/api/session/open", "{\"id\": \"" + first + "\"}").status, 200);
  CHECK_EQ(c.items().size(), std::size_t(3));  // the footer is not part of the saved session
  CHECK_EQ(c.post("/api/session/open", R"({"id": "nope"})").status, 404);

  CHECK_EQ(c.post("/api/prompt", R"({"text": "   "})").status, 400);
  CHECK_EQ(c.post("/api/prompt", "not json").status, 400);
  CHECK_EQ(c.post("/api/model", R"({"model": "elsewhere/model"})").status, 400);
  CHECK_EQ(c.post("/api/model", R"({"model": "p/eyes"})").status, 200);
  CHECK_EQ(c.post("/api/agent", R"({"agent": "nobody"})").status, 400);
  CHECK_EQ(c.post("/api/agent", R"({"agent": "build"})").status, 200);
  CHECK_EQ(c.get("/api/state").json()["state"]["agent"].asString(), std::string("build"));
  CHECK(c.get("/api/files?q=notes").json()["files"].at(0).asString() == "notes.txt");
}

TEST(remote_artifacts_reach_the_browser) {
  Fixture f(R"("permission": {"external_directory": "deny"})");
  fs::create_directories(f.root() / "out");
  fsutil::writeFileAtomic(f.root() / "out" / "plot.png", png());
  fsutil::writeFileAtomic(f.root() / "report.md", "# Report\n");
  f.llm->script = {
      test::FakeLlm::call("artifact", R"({"title": "Plot", "path": "out/plot.png"})", "c1"),
      test::FakeLlm::call("artifact", R"({"title": "Demo", "type": "html", "content": "<h1>hi</h1><img src=\"out/plot.png\"><script src=\"https://cdn.example/x.js\"></script>"})", "c2"),
      test::FakeLlm::call("artifact", R"({"id": "a2", "content": "<h1>second</h1>"})", "c3"),
      test::FakeLlm::call("artifact", R"({"title": "Report", "path": "report.md"})", "c4"),
      test::FakeLlm::call("artifact", R"({"title": "Hosts", "path": "/etc/hostname"})", "c5"),
      test::FakeLlm::call("artifact", R"({"title": "Nothing"})", "c6"),
      test::FakeLlm::text("Shown."),
  };
  RemoteApp app(*f.engine, {});
  Client c{app};
  CHECK_EQ(c.post("/api/prompt", R"({"text": "show me"})").status, 200);
  CHECK(c.waitIdle());

  const auto items = c.items();
  CHECK_EQ(items.size(), std::size_t(9));
  CHECK_EQ(items.at(1)["artifact"]["id"].asString(), std::string("a1"));
  CHECK_EQ(items.at(1)["artifact"]["type"].asString(), std::string("image"));
  CHECK_EQ(items.at(2)["artifact"]["type"].asString(), std::string("html"));
  CHECK_EQ(items.at(3)["artifact"]["id"].asString(), std::string("a2"));
  CHECK_EQ(items.at(3)["artifact"]["version"].asInt(), std::int64_t(2));
  CHECK_EQ(items.at(4)["artifact"]["type"].asString(), std::string("markdown"));
  CHECK_EQ(items.at(5)["status"].asString(), std::string("failed"));  // outside the project
  CHECK_EQ(items.at(6)["status"].asString(), std::string("failed"));  // neither path nor content
  // The model learns what will not load in the page it wrote.
  const auto& toolReplies = f.llm->requests.at(2).messages;
  CHECK(toolReplies.back().content.find("https://cdn.example/x.js") != std::string::npos);

  const Json state = c.get("/api/state").json();
  CHECK_EQ(state["artifacts"].size(), std::size_t(3));
  CHECK_EQ(state["artifacts"].at(1)["versions"].size(), std::size_t(2));

  Captured image = c.get("/api/artifacts/a1");
  CHECK_EQ(image.status, 200);
  CHECK_EQ(image.type, std::string("image/png"));
  CHECK_EQ(image.body, png());

  // Pages run without access to hermit or the network; project images are embedded.
  Captured v1 = c.get("/api/artifacts/a2/1");
  CHECK_EQ(v1.type.rfind("text/html", 0), std::size_t(0));
  CHECK(v1.body.find(std::string("data:image/png;base64,") + kPngBase64) != std::string::npos);
  const std::string csp = v1.header("Content-Security-Policy");
  CHECK(csp.find("sandbox allow-scripts") != std::string::npos);
  CHECK(csp.find("allow-same-origin") == std::string::npos);
  CHECK(csp.find("connect-src 'none'") != std::string::npos);
  CHECK_EQ(c.get("/api/artifacts/a2").body, std::string("<h1>second</h1>"));
  CHECK_EQ(c.get("/api/artifacts/a2/2").body, std::string("<h1>second</h1>"));
  // Markdown is never served as something a browser would run.
  Captured md = c.get("/api/artifacts/a3");
  CHECK_EQ(md.type.rfind("text/plain", 0), std::size_t(0));
  Captured download = c.get("/api/artifacts/a2?download=1");
  CHECK_EQ(download.type, std::string("application/octet-stream"));
  CHECK(download.header("Content-Disposition").find("Demo.html") != std::string::npos);
  CHECK_EQ(c.get("/api/artifacts/a2/9").status, 404);
  CHECK_EQ(c.get("/api/artifacts/a9").status, 404);
  CHECK_EQ(c.get("/api/artifacts/..%2Fx").status, 404);

  // Markdown replies can show project images, and only those.
  CHECK_EQ(c.get("/api/file?path=out%2Fplot.png").body, png());
  CHECK_EQ(c.get("/api/file?path=report.md").status, 404);
  CHECK_EQ(c.get("/api/file?path=..%2F..%2Fetc%2Fpasswd").status, 404);
  CHECK_EQ(c.get("/api/file?path=%2Fetc%2Fhostname").status, 404);

  // Artifacts belong to their session and come back with it.
  const std::string id = state["state"]["session"]["id"].asString();
  CHECK_EQ(c.post("/api/session/new").status, 200);
  CHECK_EQ(c.get("/api/state").json()["artifacts"].size(), std::size_t(0));
  CHECK_EQ(c.get("/api/artifacts/a1").status, 404);
  CHECK_EQ(c.post("/api/session/open", "{\"id\": \"" + id + "\"}").status, 200);
  CHECK_EQ(c.get("/api/state").json()["artifacts"].size(), std::size_t(3));
  const auto restored = c.items();
  CHECK_EQ(restored.at(3)["artifact"]["version"].asInt(), std::int64_t(2));
}

TEST(remote_takes_images_from_the_browser_and_asks_for_permission) {
  Fixture f(R"("permission": {"bash": "ask"})");
  f.llm->script = {test::FakeLlm::call("bash", R"({"command": "echo remote-ok", "description": "Say hi"})"), test::FakeLlm::text("done")};
  RemoteApp app(*f.engine, {});
  Client c{app};
  CHECK_EQ(c.post("/api/prompt", R"({"text": "look", "images": [{"name": "x.txt", "data": "aGVsbG8="}]})").status, 400);  // not an image
  CHECK_EQ(c.post("/api/prompt", std::string(R"({"text": "look", "images": [{"name": "shot.png", "data": ")") + kPngBase64 + "\"}]}").status, 200);

  // The run waits until a browser answers.
  Json pending;
  for (int i = 0; i < 1000 && pending.isNull(); ++i) {
    const Json permissions = c.get("/api/state").json()["state"]["permissions"];
    if (permissions.size() > 0) pending = permissions.at(0);
    else std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  CHECK_EQ(pending["permission"].asString(), std::string("bash"));
  CHECK(pending["detail"].asString().find("echo remote-ok") != std::string::npos);
  CHECK(!app.idle());
  CHECK_EQ(c.post("/api/session/new").status, 409);  // not while it runs
  CHECK_EQ(c.post("/api/permission", R"({"id": 999999, "reply": "once"})").status, 404);
  CHECK_EQ(c.post("/api/permission", "{\"id\": " + std::to_string(pending["id"].asInt()) + ", \"reply\": \"once\"}").status, 200);
  CHECK(c.waitIdle());

  const auto items = c.items();
  CHECK_EQ(items.at(0)["images"].size(), std::size_t(1));
  CHECK_EQ(items.at(0)["images"].at(0)["label"].asString(), std::string("shot.png"));
  CHECK_EQ(c.get(items.at(0)["images"].at(0)["url"].asString()).body, png());
  CHECK_EQ(f.llm->requests.at(0).messages.back().images.size(), std::size_t(1));
  CHECK(items.at(1)["output"].asString().find("remote-ok") != std::string::npos);
  CHECK(c.get("/api/permissions").json()["configured"].size() > 0);
}

TEST(remote_hands_a_prompt_sent_during_a_run_to_the_model) {
  Fixture f(R"("permission": {"bash": "ask"})");
  f.llm->script = {test::FakeLlm::call("bash", R"({"command": "echo one"})"), test::FakeLlm::text("Blue it is.")};
  RemoteApp app(*f.engine, {});
  Client c{app};
  CHECK_EQ(c.post("/api/prompt", R"({"text": "paint it"})").status, 200);
  const std::int64_t id = c.waitPermission();
  CHECK(id != 0);
  // The agent is in the middle of a tool call: the message waits for it, not for the whole run.
  CHECK_EQ(c.post("/api/prompt", R"({"text": "make it blue"})").status, 200);
  CHECK_EQ(c.get("/api/state").json()["state"]["queue"].size(), std::size_t(1));
  CHECK_EQ(c.post("/api/permission", "{\"id\": " + std::to_string(id) + R"(, "reply": "once"})").status, 200);
  CHECK(c.waitIdle());

  CHECK_EQ(f.llm->requests.size(), std::size_t(2));
  const auto& second = f.llm->requests.at(1).messages;
  CHECK(second.at(second.size() - 2).role == Role::Tool);
  CHECK(second.back().role == Role::User);
  CHECK_EQ(second.back().content, std::string("make it blue"));

  // One run: the message sits between the tool call and the answer to it.
  std::string kinds;
  for (const auto& item : c.items()) kinds += item["kind"].asString() + " ";
  CHECK_EQ(kinds, std::string("user tool user assistant footer "));
  CHECK_EQ(c.items().at(2)["text"].asString(), std::string("make it blue"));
  CHECK_EQ(c.get("/api/state").json()["state"]["queue"].size(), std::size_t(0));
}

TEST(remote_sends_a_queued_prompt_now_by_moving_the_command_to_the_background) {
  Fixture f;
  f.llm->script = {test::FakeLlm::call("bash", R"({"command": "echo started; sleep 30"})"), test::FakeLlm::call("bash_stop", R"({"id": "bg1"})", "c2"),
                   test::FakeLlm::text("Stopped.")};
  RemoteApp app(*f.engine, {});
  Client c{app};
  CHECK_EQ(c.post("/api/queue/send-now").status, 409);  // nothing runs
  CHECK_EQ(c.post("/api/prompt", R"({"text": "run the tests"})").status, 200);
  auto toolRunning = [&] {
    for (int i = 0; i < 1000; ++i) {
      for (const auto& item : c.items())
        if (item["kind"].asString() == "tool" && item["status"].asString() == "running") return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  };
  CHECK(toolRunning());
  CHECK_EQ(c.post("/api/queue/send-now").status, 409);  // nothing is queued
  // Queued, it waits for the command like any follow-up.
  CHECK_EQ(c.post("/api/prompt", R"({"text": "stop, wrong branch"})").status, 200);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  Json state = c.get("/api/state").json()["state"];
  CHECK_EQ(state["queue"].size(), std::size_t(1));
  CHECK(!state["sendNow"].asBool());
  CHECK(state["busy"].asBool());
  CHECK_EQ(f.llm->requests.size(), std::size_t(1));
  // Sent now, the command moves to the background and the model reads the message.
  CHECK_EQ(c.post("/api/queue/send-now").status, 200);
  CHECK(c.waitIdle());
  CHECK_EQ(f.llm->requests.size(), std::size_t(3));
  const auto& second = f.llm->requests.at(1).messages;
  CHECK_EQ(second.back().content, std::string("stop, wrong branch"));
  CHECK(second.at(second.size() - 2).content.find("moved to the background as bg1") != std::string::npos);
  CHECK(second.at(second.size() - 2).content.find("started\n") != std::string::npos);
  state = c.get("/api/state").json();
  CHECK(!state["state"]["sendNow"].asBool());
  CHECK_EQ(state["jobs"].size(), std::size_t(1));
  CHECK(state["jobs"].at(0)["stopped"].asBool());

  // A prompt can also say so itself (ctrl+enter).
  f.llm->script = {test::FakeLlm::call("bash", R"({"command": "sleep 30"})"), test::FakeLlm::call("bash_stop", R"({"id": "bg2"})", "c2"),
                   test::FakeLlm::text("Stopped again.")};
  CHECK_EQ(c.post("/api/prompt", R"({"text": "once more"})").status, 200);
  CHECK(toolRunning());
  CHECK_EQ(c.post("/api/prompt", R"({"text": "no, stop", "now": true})").status, 200);
  CHECK(c.waitIdle());
  CHECK_EQ(f.llm->requests.back().messages.at(f.llm->requests.back().messages.size() - 3).content, std::string("no, stop"));
  CHECK_EQ(f.engine->jobs().runningCount(), std::size_t(0));
}

TEST(remote_incognito_keeps_the_session_its_artifacts_and_prompts_off_the_disk) {
  Fixture f;
  const fs::path data = f.tmp.path() / "data";
  auto count = [&](const fs::path& dir) {
    std::size_t n = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
      if (it->is_regular_file()) ++n;
    return n;
  };
  auto savedHistory = [&] {
    std::string all;
    const Json state = f.engine->loadState();
    for (const auto& h : state["history"].items()) all += h.asString() + "|";
    return all;
  };
  f.llm->script = {test::FakeLlm::call("artifact", R"({"title": "Plan", "type": "markdown", "content": "# secret plan"})", "c1"), test::FakeLlm::text("Shown.")};
  RemoteOptions options;
  options.incognito = true;
  RemoteApp app(*f.engine, options);
  Client c{app};
  CHECK(c.get("/api/state").json()["state"]["incognito"].asBool());
  CHECK_EQ(c.post("/api/prompt", R"({"text": "show me the secret plan"})").status, 200);
  CHECK(c.waitIdle());
  CHECK_EQ(count(data / "sessions"), std::size_t(0));
  CHECK_EQ(count(data / "artifacts"), std::size_t(0));
  CHECK_EQ(savedHistory(), std::string());
  CHECK_EQ(c.get("/api/sessions").json()["sessions"].size(), std::size_t(0));
  // The browsers still have all of it: the artifact is served from memory, the prompt recalled.
  Json state = c.get("/api/state").json();
  CHECK_EQ(state["artifacts"].size(), std::size_t(1));
  CHECK_EQ(c.get("/api/artifacts/a1/1?raw=1").body, std::string("# secret plan"));
  CHECK_EQ(state["history"].size(), std::size_t(1));

  // Off: everything of the session is saved. On again: everything is gone again.
  Json off = c.post("/api/incognito", R"({"on": false})").json();
  CHECK(off["changed"].asBool() && !off["incognito"].asBool() && off["hadMessages"].asBool());
  CHECK_EQ(count(data / "sessions"), std::size_t(1));
  CHECK_EQ(count(data / "artifacts"), std::size_t(2));  // the artifact and the index
  CHECK_EQ(c.get("/api/artifacts/a1/1?raw=1").body, std::string("# secret plan"));
  CHECK(!c.post("/api/incognito", R"({"on": false})").json()["changed"].asBool());
  f.llm->script = {test::FakeLlm::text("Sure.")};
  CHECK_EQ(c.post("/api/prompt", R"({"text": "a public question"})").status, 200);
  CHECK(c.waitIdle());
  CHECK_EQ(savedHistory(), std::string("a public question|"));
  CHECK(c.post("/api/incognito").json()["incognito"].asBool());  // without "on": the other way round
  CHECK_EQ(count(data / "sessions"), std::size_t(0));
  CHECK_EQ(count(data / "artifacts"), std::size_t(0));
  CHECK_EQ(savedHistory(), std::string());  // its prompts leave the saved history too
  CHECK_EQ(c.get("/api/artifacts/a1/1?raw=1").body, std::string("# secret plan"));

  // The mode stays for new sessions and ends with a saved one.
  CHECK_EQ(c.post("/api/session/new").status, 200);
  CHECK(c.get("/api/state").json()["state"]["incognito"].asBool());
  f.llm->script = {test::FakeLlm::text("Hello.")};
  CHECK_EQ(c.post("/api/prompt", R"({"text": "hi"})").status, 200);
  CHECK(c.waitIdle());
  CHECK_EQ(count(data / "sessions"), std::size_t(0));
  CHECK_EQ(c.post("/api/incognito", R"({"on": false})").status, 200);
  const std::string saved = c.get("/api/state").json()["state"]["session"]["id"].asString();
  CHECK_EQ(c.post("/api/incognito", R"({"on": true})").status, 200);
  CHECK_EQ(c.post("/api/incognito", R"({"on": false})").status, 200);
  CHECK_EQ(c.post("/api/session/new").status, 200);
  CHECK_EQ(c.post("/api/incognito", R"({"on": true})").status, 200);
  CHECK_EQ(c.post("/api/session/open", "{\"id\": \"" + saved + "\"}").status, 200);
  CHECK(!c.get("/api/state").json()["state"]["incognito"].asBool());
  CHECK_EQ(count(data / "sessions"), std::size_t(1));
}

TEST(remote_lists_and_stops_background_commands) {
  Fixture f;
  f.llm->script = {test::FakeLlm::call("bash", R"({"command": "echo up; sleep 30", "background": true})"), test::FakeLlm::text("It is running.")};
  RemoteApp app(*f.engine, {});
  Client c{app};
  CHECK_EQ(c.post("/api/prompt", R"({"text": "start the server"})").status, 200);
  CHECK(c.waitIdle());
  // The run is over, the command is not: browsers see it and can end it.
  Json jobs = c.get("/api/state").json()["jobs"];
  CHECK_EQ(jobs.size(), std::size_t(1));
  CHECK_EQ(jobs.at(0)["id"].asString(), std::string("bg1"));
  CHECK_EQ(jobs.at(0)["command"].asString(), std::string("echo up; sleep 30"));
  CHECK(jobs.at(0)["running"].asBool());
  CHECK_EQ(c.post("/api/job/stop", R"({"id": "bg1"})").status, 200);
  CHECK_EQ(c.post("/api/job/stop", R"({"id": "bg1"})").status, 404);
  jobs = c.get("/api/state").json()["jobs"];
  CHECK(!jobs.at(0)["running"].asBool());
  CHECK(jobs.at(0)["stopped"].asBool());

  // The model did not see that happen: it is told with its next request.
  f.llm->script = {test::FakeLlm::text("Noted.")};
  CHECK_EQ(c.post("/api/prompt", R"({"text": "and now?"})").status, 200);
  CHECK(c.waitIdle());
  bool told = false;
  for (const auto& m : f.llm->requests.back().messages) told = told || m.content.find("The background command bg1 (`echo up; sleep 30`) was stopped by the user") != std::string::npos;
  CHECK(told);
  bool shown = false;
  for (const auto& item : c.items()) shown = shown || (item["kind"].asString() == "info" && item["text"].asString() == "Background command bg1 was stopped by the user");
  CHECK(shown);

  // What is still running when another session is opened ends with the old one.
  f.llm->script = {test::FakeLlm::call("bash", R"({"command": "sleep 30", "background": true})"), test::FakeLlm::text("Started.")};
  CHECK_EQ(c.post("/api/prompt", R"({"text": "once more"})").status, 200);
  CHECK(c.waitIdle());
  CHECK_EQ(f.engine->jobs().runningCount(), std::size_t(1));
  CHECK_EQ(c.post("/api/session/new").status, 200);
  CHECK(f.engine->jobs().list().empty());
  CHECK_EQ(c.get("/api/state").json()["jobs"].size(), std::size_t(0));
}

TEST(remote_rejected_permission_and_interrupt) {
  Fixture f(R"("permission": {"bash": "ask"})");
  f.llm->script = {test::FakeLlm::call("bash", R"({"command": "echo nope"})"), test::FakeLlm::text("ok, not running it")};
  RemoteApp app(*f.engine, {});
  Client c{app};
  CHECK_EQ(c.post("/api/prompt", R"({"text": "run it"})").status, 200);
  CHECK(c.waitPermission() != 0);
  // Sent while the tool call waits: it stays queued until the run can take it.
  CHECK_EQ(c.post("/api/prompt", R"({"text": "queued behind it"})").status, 200);
  CHECK_EQ(c.get("/api/state").json()["state"]["queue"].size(), std::size_t(1));
  // Interrupting ends the wait and drops what was queued.
  CHECK_EQ(c.post("/api/interrupt").status, 200);
  CHECK(c.waitIdle());
  const Json state = c.get("/api/state").json();
  CHECK_EQ(state["state"]["permissions"].size(), std::size_t(0));
  CHECK_EQ(state["state"]["queue"].size(), std::size_t(0));
  bool ran = false;
  for (const auto& item : state["items"].items()) ran = ran || item["output"].asString().find("nope\n") == 0;
  CHECK(!ran);
}
