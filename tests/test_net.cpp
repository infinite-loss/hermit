#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <thread>

#include "fakes.hpp"
#include "net/http.hpp"
#include "net/sse.hpp"
#include "test.hpp"

using namespace hermit;

TEST(url_parses_http_and_https) {
  Url u = Url::parse("http://localhost:11434/v1");
  CHECK_EQ(u.scheme, std::string("http"));
  CHECK_EQ(u.host, std::string("localhost"));
  CHECK_EQ(u.port, std::uint16_t(11434));
  CHECK_EQ(u.target, std::string("/v1"));
  CHECK(!u.tls());
  Url s = Url::parse("HTTPS://api.example.com/v1/chat?x=1#frag");
  CHECK(s.tls());
  CHECK_EQ(s.port, std::uint16_t(443));
  CHECK_EQ(s.target, std::string("/v1/chat?x=1"));
  CHECK_EQ(s.hostHeader(), std::string("api.example.com"));
  Url v6 = Url::parse("http://[::1]:8080");
  CHECK_EQ(v6.host, std::string("::1"));
  CHECK_EQ(v6.hostHeader(), std::string("[::1]:8080"));
  CHECK_EQ(v6.target, std::string("/"));
}

TEST(url_rejects_bad_input) {
  for (const char* bad : {"localhost:8080", "ftp://x", "http://", "http://host:0", "http://host:99999", "http://host:abc",
                          "http://user:pw@host/", "http://ho st/", "http://host/a b", "file:///etc/passwd"})
    CHECK_THROWS(Url::parse(bad));
}

TEST(url_join) {
  CHECK_EQ(Url::join("http://h/v1/", "/models"), std::string("http://h/v1/models"));
  CHECK_EQ(Url::join("http://h/v1", "models"), std::string("http://h/v1/models"));
}

namespace {
struct Parsed {
  HttpResponse response;
  std::string body;
  bool complete = false;
};
Parsed parseIn(const std::string& wire, std::size_t step) {
  Parsed p;
  HttpResponseParser parser(p.response, [&](std::string_view chunk) { p.body.append(chunk); });
  for (std::size_t i = 0; i < wire.size(); i += step) parser.feed(std::string_view(wire).substr(i, step));
  parser.finish();
  p.complete = parser.complete();
  return p;
}
}  // namespace

TEST(http_parser_content_length_at_any_fragmentation) {
  const std::string wire = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\ncontent-length: 11\r\n\r\nhello world";
  for (std::size_t step : {std::size_t(1), std::size_t(2), std::size_t(5), std::size_t(1000)}) {
    Parsed p = parseIn(wire, step);
    CHECK(p.complete);
    CHECK_EQ(p.response.status, 200);
    CHECK_EQ(p.response.reason, std::string("OK"));
    CHECK_EQ(p.response.header("Content-Type"), std::string("text/plain"));
    CHECK_EQ(p.body, std::string("hello world"));
  }
}

TEST(http_parser_chunked_with_extensions_and_trailers) {
  const std::string wire =
      "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5;ext=1\r\nhello\r\n6\r\n world\r\n0\r\nX-Trailer: 1\r\n\r\n";
  for (std::size_t step : {std::size_t(1), std::size_t(3), std::size_t(1000)}) {
    Parsed p = parseIn(wire, step);
    CHECK(p.complete);
    CHECK_EQ(p.body, std::string("hello world"));
  }
}

TEST(http_parser_body_until_close_and_no_body_statuses) {
  Parsed p = parseIn("HTTP/1.0 200 OK\r\n\r\nstream until eof", 4);
  CHECK(p.complete);
  CHECK_EQ(p.body, std::string("stream until eof"));
  Parsed n = parseIn("HTTP/1.1 204 No Content\r\n\r\n", 100);
  CHECK(n.complete);
  CHECK_EQ(n.response.status, 204);
}

TEST(http_parser_skips_interim_responses) {
  Parsed p = parseIn("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 201 Created\r\nContent-Length: 2\r\n\r\nok", 3);
  CHECK_EQ(p.response.status, 201);
  CHECK_EQ(p.body, std::string("ok"));
}

TEST(http_parser_rejects_malformed_and_truncated) {
  CHECK_THROWS(parseIn("NOPE 200 OK\r\n\r\n", 100));
  CHECK_THROWS(parseIn("HTTP/1.1 abc OK\r\n\r\n", 100));
  CHECK_THROWS(parseIn("HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nshort", 100));
  CHECK_THROWS(parseIn("HTTP/1.1 200 OK\r\nContent-Length: x\r\n\r\n", 100));
  CHECK_THROWS(parseIn("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n", 100));
  CHECK_THROWS(parseIn("HTTP/1.1 200 OK\r\nbroken header\r\n\r\n", 100));
  CHECK_THROWS(parseIn("", 100));
  CHECK_THROWS(parseIn("HTTP/1.1 200 OK\r\nX: " + std::string(300000, 'a') + "\r\n\r\n", 4096));
}

TEST(http_client_sends_well_formed_request) {
  auto factory = std::make_shared<test::ScriptedFactory>();
  factory->response = test::httpResponse(200, "application/json", "{\"ok\":true}");
  HttpClient client(factory);
  HttpRequest req;
  req.method = "POST";
  req.url = Url::parse("http://example.test:8080/v1/chat/completions");
  req.headers = {{"Authorization", "Bearer k"}, {"Content-Type", "application/json"}};
  req.body = "{}";
  HttpResponse res = client.send(req, ConnectOptions{});
  CHECK_EQ(res.status, 200);
  CHECK_EQ(res.body, std::string("{\"ok\":true}"));
  CHECK(factory->sent.find("POST /v1/chat/completions HTTP/1.1\r\n") == 0);
  CHECK(factory->sent.find("Host: example.test:8080\r\n") != std::string::npos);
  CHECK(factory->sent.find("Authorization: Bearer k\r\n") != std::string::npos);
  CHECK(factory->sent.find("Content-Length: 2\r\n") != std::string::npos);
  CHECK(factory->sent.find("Connection: close\r\n") != std::string::npos);
  CHECK(factory->sent.size() >= 2 && factory->sent.substr(factory->sent.size() - 6) == "\r\n\r\n{}");
}

TEST(http_client_refuses_header_injection_before_connecting) {
  auto factory = std::make_shared<test::ScriptedFactory>();
  HttpClient client(factory);
  HttpRequest req;
  req.url = Url::parse("http://example.test/");
  req.headers = {{"Authorization", "Bearer k\r\nX-Evil: 1"}};
  CHECK_THROWS(client.send(req, ConnectOptions{}));
  CHECK_EQ(factory->connects, 0);
}

TEST(http_client_streams_and_limits_bodies) {
  auto factory = std::make_shared<test::ScriptedFactory>();
  factory->response = test::httpResponse(200, "text/plain", std::string(5000, 'x'));
  HttpClient client(factory);
  HttpRequest req;
  req.url = Url::parse("http://example.test/");
  std::size_t streamed = 0;
  HttpResponse res = client.send(req, ConnectOptions{}, [&](const HttpResponse& head, std::string_view chunk) {
    CHECK_EQ(head.status, 200);
    streamed += chunk.size();
  });
  CHECK_EQ(streamed, std::size_t(5000));
  CHECK(res.body.empty());
  CHECK_THROWS(client.send(req, ConnectOptions{}, nullptr, 100));
}

TEST(http_client_honours_cancellation) {
  auto factory = std::make_shared<test::ScriptedFactory>();
  factory->response = test::httpResponse(200, "text/plain", "x");
  HttpClient client(factory);
  HttpRequest req;
  req.url = Url::parse("http://example.test/");
  ConnectOptions opts;
  opts.cancel.cancel();
  bool cancelled = false;
  try {
    client.send(req, opts);
  } catch (const CancelledError&) {
    cancelled = true;
  }
  CHECK(cancelled);
}

TEST(http_over_real_loopback_socket) {
  int listener = ::socket(AF_INET, SOCK_STREAM, 0);
  CHECK(listener >= 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  CHECK_EQ(::bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr), 0);
  CHECK_EQ(::listen(listener, 1), 0);
  socklen_t len = sizeof addr;
  ::getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &len);
  const int port = ntohs(addr.sin_port);

  std::string received;
  std::thread server([&] {
    int fd = ::accept(listener, nullptr, nullptr);
    char buf[4096];
    while (received.find("\r\n\r\n") == std::string::npos) {
      ssize_t n = ::read(fd, buf, sizeof buf);
      if (n <= 0) break;
      received.append(buf, static_cast<std::size_t>(n));
    }
    const std::string reply = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4\r\npong\r\n0\r\n\r\n";
    (void)!::write(fd, reply.data(), reply.size());
    ::close(fd);
  });
  HttpClient client(std::make_shared<SocketTransportFactory>());
  HttpRequest req;
  req.url = Url::parse("http://127.0.0.1:" + std::to_string(port) + "/ping");
  HttpResponse res = client.send(req, ConnectOptions{});
  server.join();
  ::close(listener);
  CHECK_EQ(res.status, 200);
  CHECK_EQ(res.body, std::string("pong"));
  CHECK(received.find("GET /ping HTTP/1.1") == 0);
}

TEST(socket_connect_failure_is_reported) {
  HttpClient client(std::make_shared<SocketTransportFactory>());
  HttpRequest req;
  req.url = Url::parse("http://127.0.0.1:1/");
  ConnectOptions opts;
  opts.connectTimeoutMs = 2000;
  bool failed = false;
  try {
    client.send(req, opts);
  } catch (const NetError& e) {
    failed = std::string(e.what()).find("cannot connect") != std::string::npos;
  }
  CHECK(failed);
}

TEST(sse_parser_events_across_fragments) {
  std::vector<SseEvent> events;
  SseParser parser([&](const SseEvent& e) { events.push_back(e); });
  const std::string wire = ": keep-alive\r\n\r\nevent: msg\ndata: one\n\ndata: two\ndata: three\r\n\r\ndata:nospace\n\nid: 5\n\ndata: tail";
  for (char c : wire) parser.feed(std::string_view(&c, 1));
  parser.finish();
  CHECK_EQ(events.size(), std::size_t(4));
  CHECK_EQ(events[0].event, std::string("msg"));
  CHECK_EQ(events[0].data, std::string("one"));
  CHECK_EQ(events[1].data, std::string("two\nthree"));
  CHECK_EQ(events[2].data, std::string("nospace"));
  CHECK_EQ(events[3].data, std::string("tail"));
}
