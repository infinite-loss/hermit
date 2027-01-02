#include "remote/remote.hpp"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>

#include "remote/assets.hpp"  // generated: the page, its script and style sheet

namespace hermit::remote {

namespace {

constexpr std::size_t kMaxShownOutput = 64 * 1024;
constexpr std::size_t kMaxSubscriberBytes = 64u << 20;
constexpr std::size_t kMaxPromptImages = 8;

const char* kInterfaceNote =
    "The user works with you through hermit's web interface in a browser (remote control), possibly from another "
    "machine. They see this conversation, not this machine's screen or its files.\n"
    "- Your replies are rendered as GitHub-flavoured markdown, tables included.\n"
    "- To show the user an image, a page, a document or a file, use the artifact tool. For a quick inline picture you "
    "can also write a markdown image with the path of an image file in the project, like ![plot](out/plot.png). "
    "Images from the web are not loaded.\n"
    "- Never tell the user to open a local file or a localhost address to look at a result: show it with the artifact "
    "tool instead.";

// Policy of the application page: only its own script and style sheet, no
// inline code, and nothing from other hosts. `frame-src 'self'` also keeps an
// artifact frame from navigating itself to another site.
const char* kPageCsp =
    "default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self' data: blob:; connect-src 'self'; "
    "frame-src 'self'; base-uri 'none'; form-action 'self'; frame-ancestors 'none'";
// Artifact pages run their own scripts, but in an origin of their own (so
// they can never call hermit's API) and without any way to load or send data.
const char* kArtifactPageCsp =
    "sandbox allow-scripts; default-src 'none'; script-src 'unsafe-inline' 'unsafe-eval' blob:; style-src 'unsafe-inline'; "
    "img-src data: blob:; media-src data: blob:; font-src data:; worker-src blob:; connect-src 'none'; form-action 'none'; "
    "base-uri 'none'";
const char* kInertCsp = "sandbox; default-src 'none'; style-src 'unsafe-inline'; img-src data:";

std::string randomToken() {
  unsigned char raw[16];
  std::size_t got = 0;
  while (got < sizeof raw) {
    const ssize_t n = ::getrandom(raw + got, sizeof raw - got, 0);
    if (n < 0) {
      if (errno == EINTR) continue;
      throw std::runtime_error("cannot generate an access token: no random bytes available");
    }
    got += static_cast<std::size_t>(n);
  }
  static const char* digits = "0123456789abcdef";
  std::string out;
  for (const unsigned char b : raw) {
    out.push_back(digits[b >> 4]);
    out.push_back(digits[b & 15]);
  }
  return out;
}

bool constantTimeEquals(std::string_view a, std::string_view b) {
  if (a.empty() || b.empty()) return false;
  unsigned diff = a.size() == b.size() ? 0u : 1u;
  for (std::size_t i = 0; i < a.size(); ++i) diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i % b.size()]);
  return diff == 0;
}

// The token survives restarts so a bookmarked address keeps working; delete the file for a new one.
std::string loadOrCreateToken(const Paths& paths) {
  const fs::path file = paths.remoteToken();
  std::error_code ec;
  if (fs::exists(file, ec)) {
    try {
      const std::string saved = str::trim(fsutil::readFile(file, 4096));
      if (saved.size() >= 16) return saved;
    } catch (const std::exception&) {
    }
  }
  const std::string token = randomToken();
  fs::create_directories(paths.dataDir, ec);
  ::chmod(paths.dataDir.c_str(), 0700);
  fsutil::writeFileAtomic(file, token + "\n", 0600);
  ::chmod(file.c_str(), 0600);
  return token;
}

std::string clip(std::string text) {
  text = utf8::sanitize(text);
  if (text.size() <= kMaxShownOutput) return text;
  const std::size_t head = kMaxShownOutput / 4, tail = kMaxShownOutput - head;
  const std::size_t omitted = text.size() - head - tail;
  return utf8::sanitize(text.substr(0, head)) + "\n… [" + std::to_string(omitted) + " bytes not shown] …\n" +
         utf8::sanitize(text.substr(text.size() - tail));
}

std::string shortPath(const fs::path& path) {
  const std::string home = fsutil::homeDir().string();
  std::string p = path.string();
  if (home.size() > 1 && p.rfind(home, 0) == 0) p = "~" + p.substr(home.size());
  return p;
}

const char* stateName(McpServerStatus::State state) {
  switch (state) {
    case McpServerStatus::State::Disabled: return "disabled";
    case McpServerStatus::State::Connecting: return "connecting";
    case McpServerStatus::State::Connected: return "connected";
    case McpServerStatus::State::Failed: return "failed";
  }
  return "";
}

// The commands that run (or ran) in the background, newest first.
Json jobsJson(const std::vector<JobInfo>& jobs) {
  Json list = Json::array();
  for (auto it = jobs.rbegin(); it != jobs.rend(); ++it)
    list.push(Json::object()
                  .set("id", it->id)
                  .set("command", utf8::sanitize(utf8::truncate(it->command, 2000)))
                  .set("description", utf8::sanitize(it->description))
                  .set("running", it->running)
                  .set("stopped", it->stopped)
                  .set("exitCode", it->exitCode)
                  .set("startedMs", it->startedMs)
                  .set("endedMs", it->endedMs));
  return list;
}

Json mcpJson(const std::vector<McpServerStatus>& statuses) {
  Json list = Json::array();
  for (const auto& s : statuses) {
    Json tools = Json::array();
    for (const auto& t : s.tools) tools.push(t);
    list.push(Json::object()
                  .set("id", s.id)
                  .set("remote", s.remote)
                  .set("state", stateName(s.state))
                  .set("detail", utf8::sanitize(s.detail))
                  .set("tools", std::move(tools)));
  }
  return list;
}

HeaderList apiHeaders() { return {{"Cache-Control", "no-store"}, {"X-Content-Type-Options", "nosniff"}, {"Referrer-Policy", "no-referrer"}}; }

void sendJson(ServerResponse& res, int status, const Json& body) { res.send(status, "application/json; charset=utf-8", body.dump(), apiHeaders()); }

void sendError(ServerResponse& res, int status, const std::string& message) {
  sendJson(res, status, Json::object().set("error", utf8::sanitize(message)));
}

void sendOk(ServerResponse& res) { sendJson(res, 200, Json::object().set("ok", true)); }

Json parseBody(const ServerRequest& req) {
  if (str::trim(req.body).empty()) return Json::object();
  try {
    Json j = Json::parse(req.body);
    if (!j.isObject()) throw JsonError("the body must be a JSON object");
    return j;
  } catch (const JsonError& e) {
    throw HttpRequestError(400, std::string("invalid JSON: ") + e.what());
  }
}

std::string safeFileName(std::string name, const std::string& extension) {
  for (char& c : name)
    if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.')) c = '-';
  if (name.empty() || name[0] == '.') name = "artifact" + name;
  if (name.size() > 80) name.resize(80);
  if (!extension.empty() && fs::path(name).extension() != extension) name += extension;
  return name;
}

std::string extensionFor(const ArtifactVersion& v) {
  if (v.type == "html") return ".html";
  if (v.type == "markdown") return ".md";
  if (v.type == "svg") return ".svg";
  if (v.type == "image") {
    if (v.mime == "image/png") return ".png";
    if (v.mime == "image/jpeg") return ".jpg";
    if (v.mime == "image/gif") return ".gif";
    if (v.mime == "image/webp") return ".webp";
    return "";
  }
  if (v.type == "code" && !v.language.empty() && v.language.size() <= 8 &&
      std::all_of(v.language.begin(), v.language.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; }))
    return "." + v.language;
  return ".txt";
}

}  // namespace

std::vector<std::string> reachableAddresses(const std::string& bind) {
  const bool any = bind.empty() || bind == "0.0.0.0" || bind == "::" || bind == "*";
  if (!any) return {bind.find(':') != std::string::npos ? "[" + bind + "]" : bind};
  std::vector<std::string> out;
  struct ifaddrs* list = nullptr;
  if (::getifaddrs(&list) == 0) {
    for (auto* ifa = list; ifa; ifa = ifa->ifa_next) {
      if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
      if (!(ifa->ifa_flags & IFF_UP) || (ifa->ifa_flags & IFF_LOOPBACK)) continue;
      // Container bridges are addresses of this machine, but not ones another machine can reach.
      const std::string name = ifa->ifa_name ? ifa->ifa_name : "";
      if (name.rfind("docker", 0) == 0 || name.rfind("br-", 0) == 0 || name.rfind("veth", 0) == 0 || name.rfind("virbr", 0) == 0 ||
          name.rfind("podman", 0) == 0 || name.rfind("cni", 0) == 0)
        continue;
      char buf[INET_ADDRSTRLEN] = "";
      ::inet_ntop(AF_INET, &reinterpret_cast<struct sockaddr_in*>(ifa->ifa_addr)->sin_addr, buf, sizeof buf);
      if (*buf && std::find(out.begin(), out.end(), buf) == out.end()) out.emplace_back(buf);
    }
    ::freeifaddrs(list);
  }
  out.emplace_back("127.0.0.1");
  return out;
}

Json RemoteApp::Item::toJson() const {
  Json j = Json::object();
  j.set("id", id).set("kind", kind);
  if (!text.empty()) j.set("text", text);
  if (!agent.empty()) j.set("agent", agent);
  if (kind == "tool") {
    j.set("callId", callId).set("tool", tool).set("title", title).set("status", status).set("output", output);
    if (!diff.empty()) j.set("diff", diff);
    if (artifact.isObject()) j.set("artifact", artifact);
  }
  if (!images.empty()) {
    Json list = Json::array();
    for (const auto& [blob, label] : images) list.push(Json::object().set("url", "/api/blob/" + blob).set("label", label));
    j.set("images", std::move(list));
  }
  return j;
}

// Turns what the agent reports on the worker thread into conversation items.
class RemoteApp::Listener : public AgentListener {
 public:
  explicit Listener(RemoteApp& app) : app_(app) {}

  void onTextDelta(std::string_view text) override {
    markFirstToken();
    std::lock_guard lock(app_.mutex_);
    app_.appendStream("assistant", text);
  }
  void onReasoningDelta(std::string_view text) override {
    markFirstToken();
    std::lock_guard lock(app_.mutex_);
    app_.appendStream("reasoning", text);
  }
  void onToolCallStarted(const std::string& name) override {
    markFirstToken();
    std::lock_guard lock(app_.mutex_);
    app_.setStatus("Preparing " + name);
  }
  void onToolStart(const ToolCall& call, const std::string& summary) override {
    std::lock_guard lock(app_.mutex_);
    Item item;
    item.kind = "tool";
    item.callId = call.id;
    item.tool = call.name;
    item.title = utf8::sanitize(summary);
    item.status = "running";
    app_.addItem(std::move(item));
    app_.setStatus("Running " + call.name);
  }
  void onToolEnd(const ToolCall& call, const ToolResult& result) override {
    std::lock_guard lock(app_.mutex_);
    for (auto it = app_.items_.rbegin(); it != app_.items_.rend(); ++it) {
      if (it->kind != "tool" || it->callId != call.id || it->status != "running") continue;
      it->status = result.isError ? "failed" : "done";
      if (!result.title.empty()) it->title = utf8::sanitize(result.title);
      it->output = clip(result.output);
      it->diff = utf8::sanitize(utf8::truncate(result.diff, 200000));
      it->images = app_.storeImages(result.images);
      if (result.meta["artifact"].isObject()) it->artifact = result.meta["artifact"];
      app_.itemChanged(*it);
      break;
    }
    app_.setStatus("Working");
    if (call.name.rfind("todo", 0) == 0) app_.emitState();
  }
  void onNotice(const std::string& text) override {
    std::lock_guard lock(app_.mutex_);
    Item item;
    item.kind = "info";
    item.text = utf8::sanitize(text);
    app_.addItem(std::move(item));
  }
  void onUsage(const Usage& usage) override {
    // Generation speed: output tokens over the time from the first streamed
    // token to the end of the response (prompt processing and tools excluded).
    const std::int64_t ms = firstTokenMs_ ? nowMs() - firstTokenMs_ : 0;
    firstTokenMs_ = 0;
    std::lock_guard lock(app_.mutex_);
    app_.usage_ = usage;
    if (ms > 0 && usage.completionTokens > 0) {
      app_.genTokens_ += usage.completionTokens;
      app_.genMs_ += ms;
    }
    app_.emitState();
  }
  void onUserMessage(const Message& message) override {
    std::lock_guard lock(app_.mutex_);
    Item item;
    item.kind = "user";
    item.agent = app_.agentName();
    item.text = utf8::sanitize(message.meta["display"].isString() ? message.meta["display"].asString() : message.content);
    item.images = app_.storeImages(message.images);
    app_.addItem(std::move(item));
    app_.title_ = app_.session_.title;  // the worker owns the session during a run, and this is the worker
    app_.emitState();
  }

 private:
  void markFirstToken() {
    if (!firstTokenMs_) firstTokenMs_ = nowMs();
  }
  RemoteApp& app_;
  std::int64_t firstTokenMs_ = 0;  // worker thread only
};

RemoteApp::RemoteApp(Engine& engine, RemoteOptions options)
    : engine_(engine), options_(std::move(options)), artifacts_(engine.paths().artifactsDir()) {
  const RemoteConfig& cfg = engine_.config().remote;
  auth_ = cfg.auth && !options_.noAuth;
  if (auth_) token_ = cfg.token.empty() ? loadOrCreateToken(engine_.paths()) : cfg.token;
  // Cookies are shared between the ports of a host: one name per port keeps
  // several hermits on one machine apart.
  cookieName_ = "hermit_" + std::to_string(options_.port.value_or(cfg.port));

  const Json state = engine_.loadState();
  for (const auto& h : state["history"].items())
    if (h.isString()) history_.push_back(h.asString());
  savedHistory_ = history_;
  incognito_ = options_.incognito;
  const auto& agents = engine_.config().agents;
  const std::string wantedAgent = !options_.agent.empty() ? options_.agent : state["agent"].asString();
  for (std::size_t i = 0; i < agents.size(); ++i)
    if (agents[i].name == wantedAgent) agentIndex_ = i;
  if (!options_.agent.empty() && agents[agentIndex_].name != options_.agent)
    throw std::runtime_error("unknown agent '" + options_.agent + "'");

  session_ = Session::create(engine_.root().string());
  if (!options_.resumeSessionId.empty()) {
    auto loaded = engine_.sessions().load(options_.resumeSessionId);
    if (!loaded) throw std::runtime_error("session not found: " + options_.resumeSessionId);
    session_ = std::move(*loaded);
  } else if (options_.continueLast) {
    const auto list = engine_.sessions().list(engine_.root().string());
    if (!list.empty())
      if (auto loaded = engine_.sessions().load(list.front().id)) session_ = std::move(*loaded);
  }

  listener_ = std::make_unique<Listener>(*this);
  engine_.setInterfaceNote(kInterfaceNote);
  engine_.tools().add(makeArtifactTool(artifacts_));
  engine_.permissions().setPrompter(this);
  artifacts_.setOnPublish([this](const Artifact& artifact) {
    std::lock_guard lock(mutex_);
    emit(Json::object().set("type", "artifact").set("artifact", artifact.toJson()));
  });
  {
    std::lock_guard lock(mutex_);
    pickInitialModel();
    openSessionLocked(std::move(session_), true);
    if (!str::trim(options_.initialPrompt).empty()) {
      Job job;
      job.id = nextId_++;
      job.text = str::trim(options_.initialPrompt);
      queue_.push_back(std::move(job));
    }
  }
  engine_.mcp().setOnChange([this] {
    // On an MCP thread: must not wait for mutex_, which a reload holds while it joins these threads.
    std::lock_guard lock(subscribersMutex_);
    const std::string event = Json::object().set("type", "mcp").set("mcp", mcpJson(engine_.mcp().statuses())).dump();
    for (const auto& s : subscribers_) {
      std::lock_guard sl(s->mutex);
      s->queue.push_back(event);
      s->bytes += event.size();
      s->cv.notify_one();
    }
  });
  engine_.jobs().setOnChange([this] {
    // On the thread of a background command, or of whoever started or stopped
    // one (possibly holding mutex_): like the MCP events, subscribers only.
    std::lock_guard lock(subscribersMutex_);
    const std::string event = Json::object().set("type", "jobs").set("jobs", jobsJson(engine_.jobs().list())).dump();
    for (const auto& s : subscribers_) {
      std::lock_guard sl(s->mutex);
      s->queue.push_back(event);
      s->bytes += event.size();
      s->cv.notify_one();
    }
  });
  engine_.startMcp();
  worker_ = std::thread([this] { workerLoop(); });
}

RemoteApp::~RemoteApp() {
  {
    std::lock_guard lock(mutex_);
    stopping_ = true;
    cancel_.cancel();
    shutdown_.cancel();
  }
  wake_.notify_all();
  permission_.notify_all();
  if (worker_.joinable()) worker_.join();
  for (auto& t : background_)
    if (t.joinable()) t.join();
  engine_.mcp().setOnChange(nullptr);
  engine_.jobs().setOnChange(nullptr);
  engine_.permissions().setPrompter(nullptr);
  artifacts_.setOnPublish(nullptr);
  engine_.tools().remove(kArtifactToolName);
  engine_.setInterfaceNote({});
  std::lock_guard lock(subscribersMutex_);
  for (const auto& s : subscribers_) {
    std::lock_guard sl(s->mutex);
    s->closed = true;
    s->cv.notify_all();
  }
}

bool RemoteApp::idle() const {
  std::lock_guard lock(mutex_);
  return idleLocked();
}

// ------------------------------------------------------------------ worker

void RemoteApp::workerLoop() {
  for (;;) {
    Job job;
    std::string agent;
    ModelRef model;
    CancelToken cancel;
    {
      std::unique_lock lock(mutex_);
      wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
      if (stopping_) return;
      job = std::move(queue_.front());
      queue_.pop_front();
      busy_ = true;
      compacting_ = job.kind == Job::Kind::Compact;
      cancel_ = CancelToken();
      cancel = cancel_;
      runStartMs_ = nowMs();
      genTokens_ = genMs_ = 0;
      agent = agentName();
      model = effectiveModel();
      status_ = compacting_ ? "Compacting" : "Waiting for " + (model.valid() ? model.model : std::string("model"));
      emitState();
    }
    AgentOutcome outcome;
    if (job.kind == Job::Kind::Compact) outcome = engine_.compact(session_, model, cancel);
    else
      outcome = engine_.run(session_, job.text, agent, model, *listener_, cancel, std::move(job.images), [this] { return takeQueued(); },
                            [this] { return sendNowWanted(); });
    finishJob(job, outcome);
  }
}

// The prompts that were sent while the agent was working: the run takes them
// between its steps, so the model reads them without having to finish first.
std::vector<UserInput> RemoteApp::takeQueued() {
  std::lock_guard lock(mutex_);
  std::vector<UserInput> out;
  while (!queue_.empty() && queue_.front().kind == Job::Kind::Prompt) {
    out.push_back({std::move(queue_.front().text), std::move(queue_.front().images)});
    queue_.pop_front();
  }
  sendNow_ = false;
  if (!out.empty()) emitState();
  return out;
}

// On the worker thread, while a tool waits for a command.
bool RemoteApp::sendNowWanted() {
  std::lock_guard lock(mutex_);
  return sendNow_ && !queue_.empty() && queue_.front().kind == Job::Kind::Prompt;
}

void RemoteApp::finishJob(const Job& job, const AgentOutcome& outcome) {
  std::lock_guard lock(mutex_);
  // Anything still marked running was interrupted.
  for (auto& item : items_) {
    if (item.kind != "tool" || item.status != "running") continue;
    item.status = "failed";
    item.output = "Interrupted";
    itemChanged(item);
  }
  for (const auto& p : permissions_)
    if (!p->reply) p->reply = Reply::Reject;
  permissions_.clear();
  permission_.notify_all();

  busy_ = false;
  sendNow_ = false;
  status_.clear();
  usage_ = session_.lastUsage;
  title_ = session_.title;
  if (job.kind == Job::Kind::Compact) {
    compacting_ = false;
    if (outcome.status == AgentOutcome::Status::Completed) {
      loadItemsFromSession();
      emitSnapshot();
      toast("Session compacted", "success");
    } else {
      if (outcome.status == AgentOutcome::Status::Failed) toast("Compaction failed: " + outcome.error, "error");
      emitState();
    }
    emit(Json::object().set("type", "sessions"));
    return;
  }
  if (outcome.status == AgentOutcome::Status::Cancelled) {
    Item item;
    item.kind = "info";
    item.text = "Interrupted";
    addItem(std::move(item));
  } else if (outcome.status != AgentOutcome::Status::Completed) {
    Item item;
    item.kind = "error";
    item.text = utf8::sanitize(outcome.error);
    addItem(std::move(item));
  }
  Item footer;
  footer.kind = "footer";
  footer.agent = session_.agent.empty() ? agentName() : session_.agent;
  char buf[48];
  std::snprintf(buf, sizeof buf, "%.1fs", static_cast<double>(nowMs() - runStartMs_) / 1000.0);
  footer.text = ModelRef::parse(session_.model).model + " · " + buf;
  if (genTokens_ > 0 && genMs_ > 0) {
    std::snprintf(buf, sizeof buf, "%.1f tok/s", static_cast<double>(genTokens_) * 1000.0 / static_cast<double>(genMs_));
    footer.text += std::string(" · ") + buf;
  }
  addItem(std::move(footer));
  // Like the terminal UI: what is still queued behind a failed or interrupted run is dropped.
  if (outcome.status != AgentOutcome::Status::Completed) queue_.clear();
  emitState();
  emit(Json::object().set("type", "sessions"));
}

Reply RemoteApp::ask(const PermissionRequest& request) {
  std::unique_lock lock(mutex_);
  auto pending = std::make_shared<PendingPermission>();
  pending->id = nextId_++;
  pending->request = request;
  permissions_.push_back(pending);
  const CancelToken cancel = cancel_;
  emitState();
  while (!pending->reply && !cancel.cancelled() && !stopping_) permission_.wait_for(lock, std::chrono::milliseconds(100));
  const auto it = std::find(permissions_.begin(), permissions_.end(), pending);
  if (it != permissions_.end()) {
    permissions_.erase(it);
    emitState();
  }
  return pending->reply.value_or(Reply::Reject);
}

// ------------------------------------------------------------ conversation

RemoteApp::Item& RemoteApp::addItem(Item item) {
  item.id = nextId_++;
  items_.push_back(std::move(item));
  emit(Json::object().set("type", "item").set("item", items_.back().toJson()));
  return items_.back();
}

void RemoteApp::itemChanged(const Item& item) { emit(Json::object().set("type", "update").set("item", item.toJson())); }

void RemoteApp::appendStream(const std::string& kind, std::string_view text) {
  // The trailing reasoning / text items belong to the message being streamed.
  // Some servers interleave the two; keep one item of each so the answer is
  // not cut in pieces (reasoning shows first, as when a session is loaded).
  Item* target = nullptr;
  for (auto it = items_.rbegin(); it != items_.rend(); ++it) {
    if (it->kind != "assistant" && it->kind != "reasoning") break;
    if (it->kind == kind) {
      target = &*it;
      break;
    }
  }
  if (!target) {
    Item item;
    item.kind = kind;
    item.text = std::string(text);
    addItem(std::move(item));
  } else {
    target->text.append(text);
    emit(Json::object().set("type", "delta").set("id", target->id).set("text", std::string(text)));
  }
  setStatus(kind == "reasoning" ? "Thinking" : "Responding");
}

void RemoteApp::setStatus(const std::string& status) {
  if (status_ == status) return;
  status_ = status;
  emit(Json::object().set("type", "status").set("status", status_));
}

std::vector<std::pair<std::string, std::string>> RemoteApp::storeImages(const std::vector<ImagePart>& images) {
  std::vector<std::pair<std::string, std::string>> out;
  for (const auto& image : images) {
    auto bytes = base64Decode(image.data);
    if (!bytes || imageMimeFromBytes(*bytes).empty()) continue;
    const std::string id = randomHex(12);
    blobs_[id] = std::make_shared<Blob>(Blob{imageMimeFromBytes(*bytes), std::move(*bytes)});
    out.emplace_back(id, utf8::sanitize(image.label));
  }
  return out;
}

void RemoteApp::loadItemsFromSession() {
  items_.clear();
  blobs_.clear();
  auto add = [this](Item item) -> Item& {
    item.id = nextId_++;
    items_.push_back(std::move(item));
    return items_.back();
  };
  auto findTool = [this](const std::string& callId) -> Item* {
    for (auto it = items_.rbegin(); it != items_.rend(); ++it)
      if (it->kind == "tool" && it->callId == callId) return &*it;
    return nullptr;
  };
  for (const auto& m : session_.messages) {
    switch (m.role) {
      case Role::User: {
        Item item;
        if (m.meta["notice"].isString()) {  // added by the agent loop, not typed by the user
          item.kind = "info";
          item.text = utf8::sanitize(m.meta["notice"].asString());
        } else {
          item.kind = "user";
          item.agent = session_.agent;
          item.text = utf8::sanitize(m.meta["display"].isString() ? m.meta["display"].asString() : m.content);
          item.images = storeImages(m.images);
        }
        add(std::move(item));
        break;
      }
      case Role::Assistant: {
        if (!str::trim(m.reasoning).empty()) {
          Item item;
          item.kind = "reasoning";
          item.text = utf8::sanitize(m.reasoning);
          add(std::move(item));
        }
        if (!str::trim(m.content).empty()) {
          Item item;
          item.kind = "assistant";
          item.text = utf8::sanitize(m.content);
          add(std::move(item));
        }
        for (const auto& call : m.toolCalls) {
          Item item;
          item.kind = "tool";
          item.callId = call.id;
          item.tool = call.name;
          item.status = "failed";  // until its result is seen
          item.output = "(no result recorded)";
          add(std::move(item));
        }
        break;
      }
      case Role::Tool:
        if (Item* item = findTool(m.toolCallId)) {
          item->status = m.meta["error"].asBool(false) ? "failed" : "done";
          item->title = utf8::sanitize(m.meta["title"].asString());
          item->diff = utf8::sanitize(m.meta["diff"].asString());
          item->output = clip(m.content);
          item->images = storeImages(m.images);
          if (m.meta["artifact"].isObject()) item->artifact = m.meta["artifact"];
        }
        break;
      case Role::System: break;
    }
  }
}

// A session that was just created takes over the incognito mode; opening a
// saved one ends the mode, since that session is on disk and stays there.
void RemoteApp::openSessionLocked(Session session, bool initial) {
  session_ = std::move(session);
  if (session_.messages.empty()) session_.incognito = incognito_;
  else incognito_ = false;
  sessionId_ = session_.id;
  title_ = session_.title;
  usage_ = session_.lastUsage;
  queue_.clear();
  engine_.jobs().stopAll();  // what the model left running belongs to the session it knows about
  engine_.permissions().clearApprovals();
  engine_.todos().set({});
  const auto& agents = engine_.config().agents;
  // --agent and --model on the command line win over what the first session used.
  if (!(initial && !options_.agent.empty()))
    for (std::size_t i = 0; i < agents.size(); ++i)
      if (agents[i].name == session_.agent) agentIndex_ = i;
  if (!(initial && !options_.model.empty()))
    if (ModelRef ref = ModelRef::parse(session_.model); ref.valid() && engine_.config().findProvider(ref.provider)) model_ = ref;
  artifacts_.open(session_.id, !session_.incognito);
  loadItemsFromSession();
}

// ------------------------------------------------------------------- state

const std::string& RemoteApp::agentName() const {
  const auto& agents = engine_.config().agents;
  return agents[std::min(agentIndex_, agents.size() - 1)].name;
}

ModelRef RemoteApp::effectiveModel() const {
  const auto& agents = engine_.config().agents;
  const AgentConfig& agent = agents[std::min(agentIndex_, agents.size() - 1)];
  if (!agent.model.empty()) {
    ModelRef ref = ModelRef::parse(agent.model);
    if (ref.valid() && engine_.config().findProvider(ref.provider)) return ref;
  }
  return model_;
}

void RemoteApp::pickInitialModel() {
  const Config& cfg = engine_.config();
  const Json state = engine_.loadState();
  for (const std::string& candidate : {options_.model, cfg.model, state["model"].asString()}) {
    ModelRef ref = ModelRef::parse(candidate);
    if (ref.valid() && cfg.findProvider(ref.provider)) {
      model_ = ref;
      fetchModels();
      return;
    }
  }
  model_ = ModelRef{};
  for (const auto& p : cfg.providers) {
    if (!p.models.empty()) {
      model_ = ModelRef{p.id, p.models.front().id};
      break;
    }
  }
  fetchModels();  // also adopts the first model an endpoint reports when none is configured
}

void RemoteApp::fetchModels() {
  if (fetching_ > 0) return;
  // The threads of an earlier round have left their last locked section.
  for (auto& t : background_)
    if (t.joinable()) t.join();
  background_.clear();
  const auto providers = engine_.config().providers;  // copies for the threads
  for (const auto& provider : providers) {
    ++fetching_;
    background_.emplace_back([this, provider] {
      std::vector<std::string> models;
      std::string error;
      try {
        models = engine_.fetchModels(provider, shutdown_);
        std::sort(models.begin(), models.end());
      } catch (const std::exception& e) {
        error = e.what();
      }
      std::lock_guard lock(mutex_);
      if (error.empty()) {
        discovered_[provider.id] = models;
        discoveryErrors_.erase(provider.id);
      } else {
        discoveryErrors_[provider.id] = utf8::sanitize(error);
      }
      if (!model_.valid() && !models.empty()) {
        model_ = ModelRef{provider.id, models.front()};
        saveState();
      }
      --fetching_;
      if (!stopping_) {
        emitConfig();
        emitState();
      }
    });
  }
}

void RemoteApp::saveState() {
  Json state = engine_.loadState();
  state.set("agent", agentName());
  if (model_.valid()) state.set("model", model_.str());
  Json history = Json::array();
  const auto& h = savedHistory_;
  for (std::size_t i = h.size() > 100 ? h.size() - 100 : 0; i < h.size(); ++i) history.push(h[i]);
  state.set("history", std::move(history));
  engine_.saveState(state);
}

Json RemoteApp::modelsJson() const {
  Json list = Json::array();
  for (const auto& p : engine_.config().providers) {
    std::vector<std::string> seen;
    auto add = [&](const std::string& id, const std::string& label, const ModelConfig* mc) {
      if (std::find(seen.begin(), seen.end(), id) != seen.end()) return;
      seen.push_back(id);
      list.push(Json::object()
                    .set("id", ModelRef{p.id, id}.str())
                    .set("name", label)
                    .set("provider", p.name)
                    .set("vision", mc && mc->vision)
                    .set("contextWindow", mc ? mc->contextWindow : 0));
    };
    for (const auto& m : p.models) add(m.id, m.name, &m);
    if (const auto it = discovered_.find(p.id); it != discovered_.end())
      for (const auto& id : it->second) add(id, id, p.findModel(id));
    if (const auto it = discoveryErrors_.find(p.id); it != discoveryErrors_.end())
      list.push(Json::object().set("provider", p.name).set("error", it->second));
    else if (seen.empty())
      list.push(Json::object().set("provider", p.name).set("error", fetching_ > 0 ? "Asking the endpoint for its models…" : "No models reported"));
  }
  return list;
}

Json RemoteApp::configJson() const {
  const Config& cfg = engine_.config();
  Json agents = Json::array();
  for (const auto& a : cfg.agents)
    agents.push(Json::object().set("name", a.name).set("description", a.description).set("mode", a.mode).set("model", a.model));
  Json warnings = Json::array();
  for (const auto& w : cfg.warnings) warnings.push(w);
  Json config = Json::object();
  config.set("version", HERMIT_VERSION)
      .set("root", engine_.root().string())
      .set("shortRoot", shortPath(engine_.root()))
      .set("project", engine_.root().filename().string())
      .set("agents", std::move(agents))
      .set("models", modelsJson())
      .set("fetchingModels", fetching_ > 0)
      .set("providers", static_cast<std::int64_t>(cfg.providers.size()))
      .set("sandbox", Json::object()
                          .set("enabled", cfg.sandbox.enabled)
                          .set("network", cfg.sandbox.network)
                          .set("image", cfg.sandbox.image)
                          .set("runtime", cfg.sandbox.runtime))
      .set("theme", cfg.theme)
      .set("auth", auth_)
      .set("warnings", std::move(warnings));
  return config;
}

Json RemoteApp::stateJson() const {
  const ModelRef model = effectiveModel();
  std::int64_t contextWindow = 0;
  std::string modelName = model.model;
  if (const ProviderConfig* p = engine_.config().findProvider(model.provider))
    if (const ModelConfig* m = p->findModel(model.model)) {
      contextWindow = m->contextWindow;
      modelName = m->name;
    }
  Json queue = Json::array();
  for (const auto& job : queue_)
    queue.push(Json::object()
                   .set("id", job.id)
                   .set("text", job.kind == Job::Kind::Compact ? std::string("/compact") : job.text)
                   .set("images", static_cast<std::int64_t>(job.images.size())));
  Json permissions = Json::array();
  for (const auto& p : permissions_) {
    Json patterns = Json::array();
    for (const auto& pattern : p->request.alwaysPatterns.empty() ? p->request.patterns : p->request.alwaysPatterns) patterns.push(utf8::sanitize(pattern));
    permissions.push(Json::object()
                         .set("id", p->id)
                         .set("permission", p->request.permission)
                         .set("title", utf8::sanitize(p->request.title))
                         .set("detail", utf8::sanitize(utf8::truncate(p->request.detail, 100000)))
                         .set("always", std::move(patterns)));
  }
  Json todos = Json::array();
  for (const auto& t : engine_.todos().get()) todos.push(Json::object().set("content", utf8::sanitize(t.content)).set("status", t.status));
  Json state = Json::object();
  state.set("session", Json::object().set("id", sessionId_).set("title", title_))
      .set("busy", busy_)
      .set("compacting", compacting_)
      .set("incognito", incognito_)
      .set("status", status_)
      .set("startedMs", runStartMs_)
      .set("nowMs", nowMs())
      .set("agent", agentName())
      .set("model", model.valid() ? model.str() : std::string())
      .set("modelName", modelName)
      .set("modelFixedByAgent", model.str() != model_.str())
      .set("vision", engine_.supportsImages(model))
      .set("usage", Json::object().set("prompt", usage_.promptTokens).set("completion", usage_.completionTokens).set("total", usage_.totalTokens))
      .set("contextWindow", contextWindow)
      .set("queue", std::move(queue))
      .set("sendNow", sendNow_)
      .set("permissions", std::move(permissions))
      .set("todos", std::move(todos));
  return state;
}

Json RemoteApp::snapshotJson() const {
  Json items = Json::array();
  for (const auto& item : items_) items.push(item.toJson());
  Json artifacts = Json::array();
  for (const auto& a : artifacts_.list()) artifacts.push(a.toJson());
  Json history = Json::array();
  for (std::size_t i = history_.size() > 100 ? history_.size() - 100 : 0; i < history_.size(); ++i) history.push(history_[i]);
  return Json::object()
      .set("type", "snapshot")
      .set("config", configJson())
      .set("state", stateJson())
      .set("items", std::move(items))
      .set("artifacts", std::move(artifacts))
      .set("history", std::move(history))
      .set("mcp", mcpJson(engine_.mcp().statuses()))
      .set("jobs", jobsJson(engine_.jobs().list()));
}

void RemoteApp::emit(const Json& event) {
  const std::string text = event.dump();
  std::lock_guard lock(subscribersMutex_);
  for (const auto& s : subscribers_) {
    std::lock_guard sl(s->mutex);
    if (s->closed) continue;
    if (s->bytes + text.size() > kMaxSubscriberBytes) {
      s->closed = true;  // a browser that stopped reading; it reconnects and starts from a snapshot
    } else {
      s->queue.push_back(text);
      s->bytes += text.size();
    }
    s->cv.notify_one();
  }
}

void RemoteApp::emitState() { emit(Json::object().set("type", "state").set("state", stateJson())); }
void RemoteApp::emitConfig() { emit(Json::object().set("type", "config").set("config", configJson())); }
void RemoteApp::emitSnapshot() { emit(snapshotJson()); }

void RemoteApp::toast(const std::string& text, const std::string& level) {
  emit(Json::object().set("type", "toast").set("text", utf8::sanitize(text)).set("level", level));
}

std::shared_ptr<RemoteApp::Subscriber> RemoteApp::subscribe() {
  auto subscriber = std::make_shared<Subscriber>();
  std::lock_guard lock(mutex_);
  std::lock_guard sl(subscribersMutex_);
  subscriber->queue.push_back(snapshotJson().dump());
  subscriber->closed = stopping_;
  subscribers_.push_back(subscriber);
  return subscriber;
}

void RemoteApp::unsubscribe(const std::shared_ptr<Subscriber>& subscriber) {
  std::lock_guard lock(subscribersMutex_);
  subscribers_.erase(std::remove(subscribers_.begin(), subscribers_.end(), subscriber), subscribers_.end());
}

// -------------------------------------------------------------------- HTTP

bool RemoteApp::authorized(const ServerRequest& req) const {
  if (!auth_) return true;
  if (constantTimeEquals(req.cookie(cookieName_), token_)) return true;
  const std::string bearer = req.header("authorization");
  return bearer.rfind("Bearer ", 0) == 0 && constantTimeEquals(std::string_view(bearer).substr(7), token_);
}

// Without a token, a web page on another site could reach this server through
// a DNS name that it points at this machine. Such a name is never an address,
// "localhost" or this machine's own name, so those are the only ones accepted.
bool RemoteApp::hostAllowed(const ServerRequest& req) const {
  std::string host = str::toLower(req.header("host"));
  if (host.empty()) return true;  // HTTP/1.0 tools; browsers always send it
  if (host[0] == '[') return true;  // IPv6 literal
  if (const auto colon = host.rfind(':'); colon != std::string::npos) host.resize(colon);
  unsigned char buf[sizeof(struct in6_addr)];
  if (::inet_pton(AF_INET, host.c_str(), buf) == 1 || host == "localhost") return true;
  char name[256] = "";
  if (::gethostname(name, sizeof name - 1) == 0 && *name) {
    const std::string self = str::toLower(name);
    if (host == self || host.rfind(self + ".", 0) == 0) return true;
  }
  const auto& extra = engine_.config().remote.allowedHosts;
  return std::find(extra.begin(), extra.end(), host) != extra.end();
}

void RemoteApp::handle(const ServerRequest& req, ServerResponse& res) {
  try {
    const std::string& path = req.path;
    const bool get = req.method == "GET";
    if (!auth_ && !hostAllowed(req)) {
      res.send(403, "text/plain; charset=utf-8",
               "hermit: this host name is not allowed while authentication is off. Use the IP address, or add the name to "
               "\"remote\": { \"allowedHosts\": [...] } in hermit.json.\n",
               apiHeaders());
      return;
    }
    const HeaderList assetHeaders = {{"Cache-Control", "no-cache"}, {"X-Content-Type-Options", "nosniff"}};
    // The login page needs these, so they are served without a token.
    if (get && path == "/style.css") return res.send(200, "text/css; charset=utf-8", kWebStyleCss, assetHeaders);
    if (get && path == "/app.js") return res.send(200, "text/javascript; charset=utf-8", kWebAppJs, assetHeaders);
    if (get && path == "/favicon.svg") return res.send(200, "image/svg+xml", kWebFaviconSvg, assetHeaders);
    if (get && path == "/favicon.ico") return res.send(204, "", "", assetHeaders);

    if (path == "/") {
      if (!get) return res.send(405, "text/plain; charset=utf-8", "method not allowed\n", apiHeaders());
      const HeaderList pageHeaders = {{"Cache-Control", "no-store"},
                                      {"X-Content-Type-Options", "nosniff"},
                                      {"Referrer-Policy", "no-referrer"},
                                      {"Content-Security-Policy", kPageCsp}};
      const std::string given = req.param("token");
      bool wrong = false;
      if (auth_ && !given.empty()) {
        if (constantTimeEquals(given, token_)) {
          // Take the token out of the address bar and keep it in a cookie scripts cannot read.
          HeaderList headers = pageHeaders;
          headers.emplace_back("Set-Cookie", cookieName_ + "=" + token_ + "; Path=/; Max-Age=31536000; HttpOnly; SameSite=Strict");
          headers.emplace_back("Location", "/");
          return res.send(303, "text/plain; charset=utf-8", "", headers);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(400));  // slows guessing down
        wrong = true;
      }
      if (!authorized(req)) {
        const std::string page = str::replaceAll(kWebLoginHtml, "<!--error-->", wrong ? "<p class=\"login-error\">That token is not valid.</p>" : "");
        return res.send(401, "text/html; charset=utf-8", page, pageHeaders);
      }
      return res.send(200, "text/html; charset=utf-8", kWebIndexHtml, pageHeaders);
    }

    if (path.rfind("/api/", 0) != 0) return sendError(res, 404, "not found");
    if (!authorized(req)) return sendError(res, 401, "unauthorized: open the address hermit printed, it carries the token");
    if (get) return serveApiGet(req, res);
    if (req.method != "POST") return sendError(res, 405, "method not allowed");
    // A page of another site must not be able to post here with the user's cookie.
    const std::string origin = req.header("origin");
    const std::string host = req.header("host");
    if (!origin.empty() && origin != "http://" + host && origin != "https://" + host) return sendError(res, 403, "cross-site request refused");
    if (!req.body.empty() && str::toLower(req.header("content-type")).rfind("application/json", 0) != 0)
      return sendError(res, 415, "send JSON (Content-Type: application/json)");
    serveApiPost(req, res);
  } catch (const HttpRequestError& e) {
    sendError(res, e.status(), e.what());
  } catch (const std::exception& e) {
    sendError(res, 500, e.what());
  }
}

void RemoteApp::serveEvents(const ServerRequest& req, ServerResponse& res) {
  const auto subscriber = subscribe();
  std::fprintf(stderr, "hermit: browser connected from %s\n", req.peer.empty() ? "?" : req.peer.c_str());
  HeaderList headers = apiHeaders();
  headers.emplace_back("X-Accel-Buffering", "no");
  res.begin(200, "text/event-stream; charset=utf-8", headers);
  bool alive = res.write("retry: 1000\n\n");
  while (alive) {
    std::deque<std::string> batch;
    {
      std::unique_lock lock(subscriber->mutex);
      subscriber->cv.wait_for(lock, std::chrono::seconds(15), [&] { return subscriber->closed || !subscriber->queue.empty(); });
      if (subscriber->closed) break;
      batch.swap(subscriber->queue);
      subscriber->bytes = 0;
    }
    if (batch.empty()) {
      alive = res.write(": keep-alive\n\n");  // also how a vanished browser is noticed
      continue;
    }
    std::string out;
    for (const auto& event : batch) out += "data: " + event + "\n\n";
    alive = res.write(out);
  }
  unsubscribe(subscriber);
}

std::vector<std::string> RemoteApp::matchFiles(const std::string& needle) {
  std::lock_guard lock(filesMutex_);
  if (fileIndexAt_ == 0 || nowMs() - fileIndexAt_ > 5000) {
    fileIndex_.clear();
    std::error_code ec;
    fs::recursive_directory_iterator it(engine_.root(), fs::directory_options::skip_permission_denied, ec), end;
    for (; !ec && it != end && fileIndex_.size() < 20000; it.increment(ec)) {
      std::error_code sec;
      const std::string name = it->path().filename().string();
      if (it->is_directory(sec)) {
        if (it->is_symlink(sec) || isIgnoredDir(name)) it.disable_recursion_pending();
        continue;
      }
      if (it->is_regular_file(sec)) fileIndex_.push_back(it->path().lexically_relative(engine_.root()).generic_string());
    }
    std::sort(fileIndex_.begin(), fileIndex_.end());
    fileIndexAt_ = nowMs();
  }
  std::vector<std::pair<int, const std::string*>> scored;
  for (const auto& f : fileIndex_) {
    const int score = needle.empty() ? 1 : fuzzyScore(needle, f);
    if (score > 0) scored.emplace_back(score, &f);
  }
  std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  std::vector<std::string> out;
  for (std::size_t i = 0; i < scored.size() && i < 10; ++i) out.push_back(utf8::sanitize(*scored[i].second));
  return out;
}

std::string RemoteApp::exportMarkdown() const {
  std::string out = "# " + (title_.empty() ? std::string("Session") : title_) + "\n\n";
  for (const auto& item : items_) {
    if (item.kind == "user") out += "## User\n\n" + item.text + "\n\n";
    else if (item.kind == "assistant") out += "## Assistant\n\n" + item.text + "\n\n";
    else if (item.kind == "error") out += "> **Error:** " + item.text + "\n\n";
    else if (item.kind == "tool") {
      out += "**Tool: " + item.tool + "** `" + str::replaceAll(item.title, "\n", " ") + "`\n\n";
      if (!item.diff.empty()) out += "```diff\n" + item.diff + "\n```\n\n";
      else if (!item.output.empty()) out += "```\n" + utf8::truncate(item.output, 4000) + "\n```\n\n";
    }
  }
  return out;
}

void RemoteApp::serveArtifact(const ServerRequest& req, ServerResponse& res, const std::string& rest) {
  // "<id>" or "<id>/<version>"
  const auto slash = rest.find('/');
  const std::string id = rest.substr(0, slash);
  int version = 0;
  if (slash != std::string::npos) {
    const std::string v = rest.substr(slash + 1);
    if (v.empty() || v.size() > 6 || !std::all_of(v.begin(), v.end(), [](char c) { return c >= '0' && c <= '9'; }))
      return sendError(res, 404, "no such artifact");
    version = std::stoi(v);
  }
  if (!ArtifactStore::validId(id)) return sendError(res, 404, "no such artifact");
  const auto found = artifacts_.read(id, version);
  if (!found) return sendError(res, 404, "no such artifact");
  const ArtifactVersion& info = found->info;
  HeaderList headers = apiHeaders();
  std::string mime = info.mime;
  if (!req.param("download").empty()) {
    headers.emplace_back("Content-Disposition", "attachment; filename=\"" + safeFileName(info.title, extensionFor(info)) + "\"");
    headers.emplace_back("Content-Security-Policy", kInertCsp);
    if (info.type != "image") mime = "application/octet-stream";
  } else if (info.type == "html") {
    headers.emplace_back("Content-Security-Policy", kArtifactPageCsp);
  } else {
    headers.emplace_back("Content-Security-Policy", kInertCsp);
    if (info.type != "image" && info.type != "svg") mime = "text/plain; charset=utf-8";
  }
  res.send(200, mime, found->bytes, headers);
}

void RemoteApp::serveProjectImage(const ServerRequest& req, ServerResponse& res) {
  const std::string given = req.param("path");
  if (given.empty() || given.find('\0') != std::string::npos) return sendError(res, 400, "missing path");
  fs::path path = fsutil::expandHome(given);
  if (path.is_relative()) path = engine_.root() / path;
  path = fsutil::normalize(path);
  std::error_code ec;
  if (!fsutil::isWithin(engine_.root(), path) || !fs::is_regular_file(path, ec)) return sendError(res, 404, "no such image in the project");
  std::string ext = path.extension().string();
  for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  const bool svg = ext == ".svg";
  if (imageMimeType(path).empty() && !svg) return sendError(res, 404, "not an image");
  if (fs::file_size(path, ec) > kMaxImageBytes || ec) return sendError(res, 413, "the image is too large");
  {
    // The user's own read rules still apply ("read": {"secret/*": "deny"}).
    std::lock_guard lock(mutex_);
    const Ruleset rules = engine_.rulesFor(agentName(), effectiveModel());
    if (rules.evaluate("read", fsutil::displayPath(engine_.root(), path)) == Action::Deny || rules.evaluate("read", path.string()) == Action::Deny)
      return sendError(res, 403, "reading this file is denied by the permission rules");
  }
  const std::string bytes = fsutil::readFile(path, kMaxImageBytes);
  const std::string mime = svg ? std::string("image/svg+xml") : imageMimeFromBytes(bytes);
  if (mime.empty()) return sendError(res, 404, "not an image");
  HeaderList headers = apiHeaders();
  headers.emplace_back("Content-Security-Policy", kInertCsp);
  res.send(200, mime, bytes, headers);
}

void RemoteApp::serveApiGet(const ServerRequest& req, ServerResponse& res) {
  const std::string& path = req.path;
  if (path == "/api/events") return serveEvents(req, res);
  if (path == "/api/state") {
    std::lock_guard lock(mutex_);
    return sendJson(res, 200, snapshotJson());
  }
  if (path == "/api/sessions") {
    std::string current;
    {
      std::lock_guard lock(mutex_);
      current = sessionId_;
    }
    Json list = Json::array();
    for (const auto& info : engine_.sessions().list(engine_.root().string()))
      list.push(Json::object()
                    .set("id", info.id)
                    .set("title", utf8::sanitize(info.title.empty() ? "Untitled" : info.title))
                    .set("updated", info.updatedMs)
                    .set("messages", static_cast<std::int64_t>(info.messageCount))
                    .set("current", info.id == current));
    return sendJson(res, 200, Json::object().set("sessions", std::move(list)));
  }
  if (path == "/api/files") {
    Json list = Json::array();
    for (const auto& f : matchFiles(req.param("q"))) list.push(f);
    return sendJson(res, 200, Json::object().set("files", std::move(list)));
  }
  if (path == "/api/file") return serveProjectImage(req, res);
  if (path.rfind("/api/blob/", 0) == 0) {
    std::shared_ptr<Blob> blob;
    {
      std::lock_guard lock(mutex_);
      if (const auto it = blobs_.find(path.substr(10)); it != blobs_.end()) blob = it->second;
    }
    if (!blob) return sendError(res, 404, "no such image");
    // Blob ids are random and never reused, so the browser may keep them.
    return res.send(200, blob->mime, blob->bytes,
                    {{"Cache-Control", "private, max-age=31536000, immutable"}, {"X-Content-Type-Options", "nosniff"}, {"Content-Security-Policy", kInertCsp}});
  }
  if (path.rfind("/api/artifacts/", 0) == 0) return serveArtifact(req, res, path.substr(15));
  if (path == "/api/permissions") {
    std::lock_guard lock(mutex_);
    auto dump = [](const Ruleset& rules) {
      Json list = Json::array();
      for (const auto& rule : rules.rules())
        list.push(Json::object().set("permission", rule.permission).set("pattern", rule.pattern).set("action", std::string(actionName(rule.action))));
      return list;
    };
    return sendJson(res, 200,
                    Json::object()
                        .set("agent", agentName())
                        .set("configured", dump(engine_.rulesFor(agentName(), effectiveModel())))
                        .set("approved", dump(engine_.permissions().approvals())));
  }
  if (path == "/api/export") {
    std::lock_guard lock(mutex_);
    HeaderList headers = apiHeaders();
    headers.emplace_back("Content-Disposition", "attachment; filename=\"hermit-" + sessionId_ + ".md\"");
    return res.send(200, "text/markdown; charset=utf-8", exportMarkdown(), headers);
  }
  sendError(res, 404, "not found");
}

void RemoteApp::serveApiPost(const ServerRequest& req, ServerResponse& res) {
  const std::string& path = req.path;
  const Json body = parseBody(req);
  const char* kBusy = "Busy: interrupt the agent first (esc esc), or wait until it is done";

  if (path == "/api/prompt") {
    std::string text = str::trim(utf8::sanitize(body["text"].asString()));
    std::vector<ImagePart> images;
    for (const auto& image : body["images"].items()) {
      if (images.size() >= kMaxPromptImages) return sendError(res, 400, "at most " + std::to_string(kMaxPromptImages) + " images per message");
      const auto bytes = base64Decode(image["data"].asString());
      if (!bytes || bytes->size() > kMaxImageBytes) return sendError(res, 400, "an attached image is not valid base64 or too large");
      const std::string mime = imageMimeFromBytes(*bytes);
      if (mime.empty()) return sendError(res, 400, "only PNG, JPEG, GIF and WebP images can be attached");
      images.push_back({mime, base64Encode(*bytes), utf8::truncate(utf8::sanitize(image["name"].stringOr("pasted image")), 120)});
    }
    if (text.empty() && images.empty()) return sendError(res, 400, "nothing to send");
    if (text.empty()) text = images.size() == 1 ? "(see the attached image)" : "(see the attached images)";
    std::lock_guard lock(mutex_);
    const ModelRef model = effectiveModel();
    if (!model.valid())
      return sendError(res, 409, engine_.config().providers.empty() ? "No endpoint configured yet: use /connect" : "No model selected: pick one with /models");
    if (!images.empty() && !engine_.supportsImages(model))
      return sendError(res, 409, model.model + " is not configured for images (set \"vision\": true for it in hermit.json)");
    Job job;
    job.id = nextId_++;
    job.text = text;
    job.images = std::move(images);
    queue_.push_back(std::move(job));
    if (busy_ && body["now"].asBool(false)) sendNow_ = true;
    if (history_.empty() || history_.back() != text) history_.push_back(text);
    if (!incognito_ && (savedHistory_.empty() || savedHistory_.back() != text)) savedHistory_.push_back(text);
    saveState();
    emitState();
    wake_.notify_one();
    return sendOk(res);
  }
  if (path == "/api/interrupt") {
    std::lock_guard lock(mutex_);
    if (busy_) {
      cancel_.cancel();
      setStatus("Interrupting");
    }
    return sendOk(res);
  }
  if (path == "/api/permission") {
    const std::string reply = body["reply"].asString();
    if (reply != "once" && reply != "always" && reply != "reject") return sendError(res, 400, "reply must be once, always or reject");
    std::lock_guard lock(mutex_);
    for (const auto& p : permissions_) {
      if (p->id != body["id"].asInt(-1) || p->reply) continue;
      p->reply = reply == "once" ? Reply::Once : reply == "always" ? Reply::Always : Reply::Reject;
      permission_.notify_all();
      return sendOk(res);
    }
    return sendError(res, 404, "that request was already answered");
  }
  if (path == "/api/job/stop") {
    // Without mutex_: ending a process group takes a moment, and the page must stay responsive.
    if (!engine_.jobs().stopByUser(body["id"].asString())) return sendError(res, 404, "that command is not running any more");
    return sendOk(res);
  }
  if (path == "/api/queue/send-now") {
    std::lock_guard lock(mutex_);
    if (!busy_ || queue_.empty() || queue_.front().kind != Job::Kind::Prompt) return sendError(res, 409, "Nothing is waiting for the model");
    sendNow_ = true;
    emitState();
    return sendOk(res);
  }
  if (path == "/api/queue/clear") {
    std::lock_guard lock(mutex_);
    sendNow_ = false;
    queue_.clear();
    emitState();
    return sendOk(res);
  }
  if (path == "/api/model") {
    const ModelRef ref = ModelRef::parse(body["model"].asString());
    std::lock_guard lock(mutex_);
    if (!ref.valid() || !engine_.config().findProvider(ref.provider)) return sendError(res, 400, "unknown model");
    model_ = ref;
    saveState();
    emitState();
    return sendOk(res);
  }
  if (path == "/api/agent") {
    std::lock_guard lock(mutex_);
    const auto& agents = engine_.config().agents;
    for (std::size_t i = 0; i < agents.size(); ++i) {
      if (agents[i].name != body["agent"].asString()) continue;
      agentIndex_ = i;
      saveState();
      emitState();
      return sendOk(res);
    }
    return sendError(res, 400, "unknown agent");
  }
  if (path == "/api/models/refresh") {
    std::lock_guard lock(mutex_);
    fetchModels();
    emitConfig();
    return sendOk(res);
  }
  if (path == "/api/session/new") {
    std::lock_guard lock(mutex_);
    if (!idleLocked()) return sendError(res, 409, kBusy);
    openSessionLocked(Session::create(engine_.root().string()));
    emitSnapshot();
    return sendOk(res);
  }
  if (path == "/api/session/open") {
    const std::string id = body["id"].asString();
    std::lock_guard lock(mutex_);
    if (!idleLocked()) return sendError(res, 409, kBusy);
    auto loaded = Session::validId(id) ? engine_.sessions().load(id) : std::nullopt;
    if (!loaded) return sendError(res, 404, "Could not open session " + id);
    const bool wasIncognito = incognito_;
    openSessionLocked(std::move(*loaded));
    emitSnapshot();
    if (wasIncognito && !incognito_) toast("Incognito is off: this is a saved session, and it stays one", "warning");
    return sendOk(res);
  }
  if (path == "/api/session/delete") {
    const std::string id = body["id"].asString();
    std::lock_guard lock(mutex_);
    if (!Session::validId(id)) return sendError(res, 400, "invalid session id");
    if (id == sessionId_) return sendError(res, 409, "Cannot delete the session that is open");
    engine_.sessions().remove(id);
    artifacts_.removeSession(id);
    emit(Json::object().set("type", "sessions"));
    return sendOk(res);
  }
  if (path == "/api/incognito") {
    std::lock_guard lock(mutex_);
    if (!idleLocked()) return sendError(res, 409, kBusy);
    const bool on = body["on"].isBool() ? body["on"].asBool() : !incognito_;
    if (on == incognito_) return sendJson(res, 200, Json::object().set("ok", true).set("incognito", on).set("changed", false));
    const bool hadMessages = !session_.messages.empty();
    try {
      // The artifacts first: they can be put back if the session cannot follow.
      artifacts_.setPersistent(!on);
      try {
        engine_.setIncognito(session_, on);
      } catch (...) {
        artifacts_.setPersistent(on);
        throw;
      }
    } catch (const std::exception& e) {
      return sendError(res, 500, e.what());
    }
    incognito_ = on;
    if (on) {
      // The prompts of this session leave the saved prompt history as well.
      const std::vector<std::string> prompts = Engine::promptsOf(session_);
      std::erase_if(savedHistory_, [&](const std::string& h) { return std::find(prompts.begin(), prompts.end(), h) != prompts.end(); });
      saveState();
    }
    emitState();
    emit(Json::object().set("type", "sessions"));
    return sendJson(res, 200, Json::object().set("ok", true).set("incognito", on).set("changed", true).set("hadMessages", hadMessages));
  }
  if (path == "/api/compact") {
    std::lock_guard lock(mutex_);
    if (!idleLocked()) return sendError(res, 409, kBusy);
    if (session_.messages.empty()) return sendError(res, 409, "Nothing to compact yet");
    if (!effectiveModel().valid()) return sendError(res, 409, "No model selected: pick one with /models");
    Job job;
    job.kind = Job::Kind::Compact;
    job.id = nextId_++;
    queue_.push_back(std::move(job));
    wake_.notify_one();
    return sendOk(res);
  }
  if (path == "/api/reload") {
    std::lock_guard lock(mutex_);
    if (!idleLocked()) return sendError(res, 409, kBusy);
    try {
      engine_.reloadConfig();
    } catch (const std::exception& e) {
      return sendError(res, 400, std::string("Config error: ") + e.what());
    }
    agentIndex_ = std::min(agentIndex_, engine_.config().agents.size() - 1);
    if (!engine_.config().findProvider(model_.provider)) pickInitialModel();
    else fetchModels();
    emitConfig();
    emitState();
    return sendOk(res);
  }
  if (path == "/api/connect") {
    const std::string baseUrl = str::trim(body["baseUrl"].asString());
    std::string id = str::trim(body["name"].asString());
    std::lock_guard lock(mutex_);
    if (!idleLocked()) return sendError(res, 409, kBusy);
    try {
      const Url parsed = Url::parse(baseUrl);
      if (id.empty()) {
        id = parsed.host;
        for (char& c : id)
          if (!std::isalnum(static_cast<unsigned char>(c))) c = '-';
      }
      engine_.saveProvider(id, baseUrl, body["apiKey"].asString());
    } catch (const std::exception& e) {
      return sendError(res, 400, e.what());
    }
    discoveryErrors_.erase(id);
    if (!model_.valid() || !engine_.config().findProvider(model_.provider)) pickInitialModel();
    else fetchModels();
    emitConfig();
    emitState();
    return sendJson(res, 200, Json::object().set("ok", true).set("id", id));
  }
  if (path == "/api/logout") {
    HeaderList headers = apiHeaders();
    headers.emplace_back("Set-Cookie", cookieName_ + "=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
    return res.send(200, "application/json; charset=utf-8", "{\"ok\":true}", headers);
  }
  sendError(res, 404, "not found");
}

int RemoteApp::serve(const CancelToken& stop) {
  const RemoteConfig& cfg = engine_.config().remote;
  const std::string bind = options_.bind.value_or(cfg.bind);
  const int port = options_.port.value_or(cfg.port);
  HttpServer server([this](const ServerRequest& req, ServerResponse& res) { handle(req, res); });
  server.listen(bind, static_cast<std::uint16_t>(port));

  std::fprintf(stderr, "hermit %s · remote control for %s\n", HERMIT_VERSION, shortPath(engine_.root()).c_str());
  for (const auto& address : reachableAddresses(bind)) {
    std::printf("  http://%s:%d/%s\n", address.c_str(), static_cast<int>(server.port()), auth_ ? ("?token=" + token_).c_str() : "");
  }
  std::fflush(stdout);
  if (!auth_)
    std::fprintf(stderr, "hermit: WARNING: authentication is off. Anyone who can reach port %d can run commands as you.\n", static_cast<int>(server.port()));
  for (const auto& w : engine_.config().warnings) std::fprintf(stderr, "hermit: warning: %s\n", w.c_str());
  if (const SandboxConfig& sb = engine_.config().sandbox; sb.enabled)
    std::fprintf(stderr, "hermit: sandbox: %s (%s), network %s\n", sb.image.c_str(), sb.runtime.c_str(), sb.network ? "on" : "off");
  std::fprintf(stderr, "hermit: press ctrl+c to stop\n");

  while (!stop.cancelled()) std::this_thread::sleep_for(std::chrono::milliseconds(100));

  std::fprintf(stderr, "\nhermit: stopping\n");
  {
    std::lock_guard lock(mutex_);
    stopping_ = true;  // from here on new event streams end at once
    cancel_.cancel();  // ends a run in flight; the destructor waits for it
    std::lock_guard sl(subscribersMutex_);
    for (const auto& s : subscribers_) {
      std::lock_guard l(s->mutex);
      s->closed = true;
      s->cv.notify_all();
    }
  }
  wake_.notify_all();
  permission_.notify_all();
  server.stop();
  return 0;
}

}  // namespace hermit::remote
