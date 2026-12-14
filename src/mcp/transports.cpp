// MCP transports: a local subprocess speaking newline-delimited JSON-RPC on
// its standard streams, and Streamable HTTP.
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>

#include "mcp/mcp.hpp"
#include "net/sse.hpp"

extern char** environ;

namespace hermit {

namespace {

constexpr std::size_t kMaxMessageBytes = 32u << 20;

bool isResponseFor(const Json& message, std::int64_t id) {
  return message.isObject() && message["id"].isNumber() && message["id"].asInt() == id &&
         (message.contains("result") || message.contains("error"));
}

std::int64_t steadyMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ---------------------------------------------------------------------- stdio

class StdioTransport : public McpTransport {
 public:
  explicit StdioTransport(const McpStdioOptions& options) {
    if (options.command.empty()) throw McpError("MCP server has no command");
    ::signal(SIGPIPE, SIG_IGN);

    // Everything the child needs is prepared before fork().
    std::vector<std::string> envStrings;
    for (char** e = environ; e && *e; ++e) {
      const std::string entry = *e;
      const std::string key = entry.substr(0, entry.find('='));
      bool overridden = false;
      for (const auto& kv : options.environment) overridden = overridden || kv.first == key;
      if (!overridden) envStrings.push_back(entry);
    }
    for (const auto& [key, value] : options.environment) envStrings.push_back(key + "=" + value);
    std::vector<char*> envp, argv;
    for (auto& s : envStrings) envp.push_back(s.data());
    envp.push_back(nullptr);
    std::vector<std::string> args = options.command;
    for (auto& s : args) argv.push_back(s.data());
    argv.push_back(nullptr);
    const std::string cwd = options.cwd.string();

    int in[2], out[2], err[2];
    if (::pipe2(in, O_CLOEXEC) != 0) throw McpError("pipe failed");
    if (::pipe2(out, O_CLOEXEC) != 0) {
      ::close(in[0]), ::close(in[1]);
      throw McpError("pipe failed");
    }
    if (::pipe2(err, O_CLOEXEC) != 0) {
      ::close(in[0]), ::close(in[1]), ::close(out[0]), ::close(out[1]);
      throw McpError("pipe failed");
    }
    pid_ = ::fork();
    if (pid_ < 0) {
      for (int fd : {in[0], in[1], out[0], out[1], err[0], err[1]}) ::close(fd);
      throw McpError(std::string("fork failed: ") + std::strerror(errno));
    }
    if (pid_ == 0) {
      // Child: async-signal-safe calls only.
      ::setpgid(0, 0);
      ::signal(SIGPIPE, SIG_DFL);
      ::dup2(in[0], STDIN_FILENO);
      ::dup2(out[1], STDOUT_FILENO);
      ::dup2(err[1], STDERR_FILENO);
      if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) ::_exit(126);
      ::execvpe(argv[0], argv.data(), envp.data());
      const char msg[] = "cannot execute the MCP server command (is it installed and on PATH?)\n";
      (void)!::write(STDERR_FILENO, msg, sizeof msg - 1);
      ::_exit(127);
    }
    ::close(in[0]), ::close(out[1]), ::close(err[1]);
    inFd_ = in[1];
    outFd_ = out[0];
    errFd_ = err[0];
    for (int fd : {inFd_, outFd_, errFd_}) ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
    name_ = options.command.front();
  }

  ~StdioTransport() override {
    // Closing stdin is the graceful shutdown signal; escalate if ignored.
    if (inFd_ >= 0) ::close(inFd_);
    if (pid_ > 0) {
      int status = 0;
      bool exited = false;
      for (int i = 0; i < 20 && !exited; ++i) {
        exited = ::waitpid(pid_, &status, WNOHANG) == pid_;
        if (!exited) ::usleep(25000);
      }
      if (!exited) {
        ::kill(-pid_, SIGTERM);
        for (int i = 0; i < 40 && !exited; ++i) {
          exited = ::waitpid(pid_, &status, WNOHANG) == pid_;
          if (!exited) ::usleep(25000);
        }
      }
      if (!exited) {
        ::kill(-pid_, SIGKILL);
        ::waitpid(pid_, &status, 0);
      }
    }
    if (outFd_ >= 0) ::close(outFd_);
    if (errFd_ >= 0) ::close(errFd_);
  }

  bool http() const override { return false; }

  void notify(const Json& message, const HeaderList&, const CancelToken& cancel) override { writeLine(message.dump(), cancel, 10000); }

  Json request(const Json& message, const HeaderList&, const CancelToken& cancel, int timeoutMs) override {
    const std::int64_t id = message["id"].asInt();
    writeLine(message.dump(), cancel, timeoutMs);
    const std::int64_t deadline = steadyMs() + timeoutMs;
    for (;;) {
      std::string line;
      while (takeLine(line)) {
        Json reply;
        try {
          reply = Json::parse(line);
        } catch (const JsonError&) {
          continue;  // servers that log to stdout by mistake
        }
        if (isResponseFor(reply, id)) return reply;
        // Legacy servers may send requests (ping, roots/list, sampling ...).
        if (reply.isObject() && reply["method"].isString() && reply.contains("id")) {
          Json answer = Json::object().set("jsonrpc", "2.0").set("id", reply["id"]);
          if (reply["method"].asString() == "ping") answer.set("result", Json::object());
          else answer.set("error", Json::object().set("code", -32601).set("message", "Method not supported by this client"));
          writeLine(answer.dump(), cancel, 5000);
        }
      }
      if (cancel.cancelled()) {
        // Tell the server to stop working on it, then give up.
        try {
          writeLine(Json::object()
                        .set("jsonrpc", "2.0")
                        .set("method", "notifications/cancelled")
                        .set("params", Json::object().set("requestId", id).set("reason", "cancelled by user"))
                        .dump(),
                    CancelToken(), 1000);
        } catch (const std::exception&) {
        }
        throw CancelledError();
      }
      if (steadyMs() > deadline) throw McpError("timed out waiting for the MCP server '" + name_ + "'");
      readSome();
    }
  }

 private:
  [[noreturn]] void died(const std::string& what) {
    drainStderr();
    std::string detail = str::trim(str::sanitizeForDisplay(stderrTail_));
    if (detail.size() > 400) detail = "…" + utf8::sanitize(detail.substr(detail.size() - 400));
    throw McpError("MCP server '" + name_ + "' " + what + (detail.empty() ? "" : ": " + detail), 0, Json(), 0, true);
  }

  void drainStderr() {
    char buf[4096];
    for (;;) {
      ssize_t n = ::read(errFd_, buf, sizeof buf);
      if (n <= 0) break;
      stderrTail_.append(buf, static_cast<std::size_t>(n));
      if (stderrTail_.size() > 8192) stderrTail_.erase(0, stderrTail_.size() - 4096);
    }
  }

  bool takeLine(std::string& line) {
    auto nl = buffer_.find('\n');
    if (nl == std::string::npos) return false;
    line = buffer_.substr(0, nl);
    buffer_.erase(0, nl + 1);
    return true;
  }

  void readSome() {
    struct pollfd fds[2] = {{outFd_, POLLIN, 0}, {errFd_, POLLIN, 0}};
    int r = ::poll(fds, 2, 100);
    if (r <= 0) return;
    if (fds[1].revents & POLLIN) drainStderr();
    if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
      char buf[16384];
      ssize_t n = ::read(outFd_, buf, sizeof buf);
      if (n > 0) {
        buffer_.append(buf, static_cast<std::size_t>(n));
        if (buffer_.size() > kMaxMessageBytes) throw McpError("MCP server '" + name_ + "' sent an oversized message");
      } else if (n == 0) {
        died("exited");
      } else if (errno != EAGAIN && errno != EINTR) {
        died("closed its output");
      }
    }
  }

  void writeLine(const std::string& json, const CancelToken& cancel, int timeoutMs) {
    std::string data = json;
    data.push_back('\n');
    std::size_t off = 0;
    const std::int64_t deadline = steadyMs() + timeoutMs;
    while (off < data.size()) {
      ssize_t n = ::write(inFd_, data.data() + off, data.size() - off);
      if (n > 0) {
        off += static_cast<std::size_t>(n);
        continue;
      }
      if (errno == EINTR) continue;
      if (errno != EAGAIN) died("is not running");
      cancel.throwIfCancelled();
      if (steadyMs() > deadline) throw McpError("MCP server '" + name_ + "' is not reading its input");
      struct pollfd pfd {inFd_, POLLOUT, 0};
      ::poll(&pfd, 1, 100);
      // Keep its output from backing up while we wait.
      readSome();
    }
  }

  pid_t pid_ = -1;
  int inFd_ = -1, outFd_ = -1, errFd_ = -1;
  std::string name_;
  std::string buffer_;
  std::string stderrTail_;
};

// ----------------------------------------------------------------------- HTTP

class HttpTransport : public McpTransport {
 public:
  HttpTransport(const McpHttpOptions& options, std::shared_ptr<TransportFactory> sockets)
      : options_(options), url_(Url::parse(options.url)), http_(std::move(sockets)) {}

  ~HttpTransport() override {
    if (sessionId_.empty()) return;
    // Legacy sessions are ended explicitly; failures do not matter.
    try {
      HttpRequest req = baseRequest("DELETE", {});
      ConnectOptions opts = connectOptions(CancelToken(), 3000);
      opts.connectTimeoutMs = 3000;
      http_.send(req, opts, nullptr, 1 << 20);
    } catch (const std::exception&) {
    }
  }

  bool http() const override { return true; }

  void notify(const Json& message, const HeaderList& headers, const CancelToken& cancel) override {
    HttpRequest req = baseRequest("POST", headers);
    req.body = message.dump();
    HttpResponse res;
    try {
      res = http_.send(req, connectOptions(cancel, 30000), nullptr, 1 << 20);
    } catch (const NetError& e) {
      throw McpError(e.what(), 0, Json(), 0, true);
    }
    if (res.status / 100 != 2) throw McpError("MCP server rejected a notification with HTTP " + std::to_string(res.status), 0, Json(), res.status);
  }

  Json request(const Json& message, const HeaderList& headers, const CancelToken& cancel, int timeoutMs) override {
    const std::int64_t id = message["id"].asInt();
    HttpRequest req = baseRequest("POST", headers);
    req.body = message.dump();

    struct Done {};  // thrown to stop reading once the response arrived
    Json reply;
    bool found = false;
    std::string body;
    SseParser sse([&](const SseEvent& event) {
      Json j;
      try {
        j = Json::parse(event.data);
      } catch (const JsonError&) {
        return;
      }
      if (isResponseFor(j, id)) {
        reply = std::move(j);
        found = true;
        throw Done{};
      }
    });
    HttpResponse res;
    bool stream = false;
    try {
      res = http_.send(req, connectOptions(cancel, timeoutMs), [&](const HttpResponse& head, std::string_view chunk) {
        if (const std::string sid = head.header("mcp-session-id"); !sid.empty()) sessionId_ = sid;
        stream = head.status / 100 == 2 && str::containsNoCase(head.header("content-type"), "event-stream");
        if (stream) {
          sse.feed(chunk);
        } else {
          if (body.size() + chunk.size() > kMaxMessageBytes) throw McpError("MCP server sent an oversized response");
          body.append(chunk);
        }
      });
      if (const std::string sid = res.header("mcp-session-id"); !sid.empty()) sessionId_ = sid;
      if (stream) sse.finish();
    } catch (const Done&) {
      return reply;
    } catch (const NetError& e) {
      throw McpError(std::string(e.what()) + " (" + url_.scheme + "://" + url_.hostHeader() + ")", 0, Json(), 0, true);
    }
    if (found) return reply;
    if (stream) throw McpError("the MCP server closed the stream without answering", 0, Json(), 0, true);

    // A JSON body: the response, or a JSON-RPC error next to an HTTP error.
    Json parsed;
    bool isJson = true;
    try {
      parsed = Json::parse(body);
    } catch (const JsonError&) {
      isJson = false;
    }
    if (isJson && parsed.isArray()) {  // tolerate a batch-shaped body
      for (const auto& item : parsed.items())
        if (isResponseFor(item, id)) return item;
    }
    if (isJson && parsed.isObject() && parsed["error"].isObject()) return parsed.set("id", id);
    if (res.status / 100 == 2) {
      if (isJson && isResponseFor(parsed, id)) return parsed;
      throw McpError("the MCP server returned an unexpected response");
    }
    std::string what = "MCP server returned HTTP " + std::to_string(res.status);
    if (res.status == 401 || res.status == 403) what += " (authentication required; set \"headers\" for this server)";
    const std::string detail = str::trim(str::sanitizeForDisplay(body));
    if (!detail.empty() && !isJson) what += ": " + utf8::truncate(str::replaceAll(detail, "\n", " "), 200);
    // 404 while holding a session means the session expired.
    const bool expired = res.status == 404 && !sessionId_.empty();
    if (expired) sessionId_.clear();
    throw McpError(what, 0, Json(), res.status, expired);
  }

 private:
  HttpRequest baseRequest(const std::string& method, const HeaderList& extra) const {
    HttpRequest req;
    req.method = method;
    req.url = url_;
    req.headers.emplace_back("User-Agent", "hermit");
    req.headers.emplace_back("Accept", "application/json, text/event-stream");
    if (method == "POST") req.headers.emplace_back("Content-Type", "application/json");
    for (const auto& h : options_.headers) req.headers.push_back(h);
    if (!sessionId_.empty()) req.headers.emplace_back("Mcp-Session-Id", sessionId_);
    for (const auto& h : extra) req.headers.push_back(h);
    return req;
  }

  ConnectOptions connectOptions(const CancelToken& cancel, int timeoutMs) const {
    ConnectOptions opts;
    opts.ioTimeoutMs = timeoutMs;
    opts.tlsVerify = options_.tlsVerify;
    opts.caFile = options_.caFile;
    opts.cancel = cancel;
    return opts;
  }

  McpHttpOptions options_;
  Url url_;
  HttpClient http_;
  std::string sessionId_;
};

}  // namespace

std::unique_ptr<McpTransport> makeStdioMcpTransport(const McpStdioOptions& options) {
  return std::make_unique<StdioTransport>(options);
}

std::unique_ptr<McpTransport> makeHttpMcpTransport(const McpHttpOptions& options, std::shared_ptr<TransportFactory> sockets) {
  try {
    return std::make_unique<HttpTransport>(options, std::move(sockets));
  } catch (const UrlError& e) {
    throw McpError(e.what());
  }
}

}  // namespace hermit
