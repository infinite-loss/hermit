#include "tui/app.hpp"

#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>

#include "tools/tool.hpp"

namespace hermit::tui {

// Forwards agent callbacks from the worker thread to the UI thread.
class App::Listener : public AgentListener {
 public:
  explicit Listener(App& app) : app_(app) {}
  void onTextDelta(std::string_view text) override {
    markFirstToken();
    app_.post([a = &app_, s = std::string(text)] { a->appendStream(Block::Kind::Assistant, s); });
  }
  void onReasoningDelta(std::string_view text) override {
    markFirstToken();
    app_.post([a = &app_, s = std::string(text)] { a->appendStream(Block::Kind::Reasoning, s); });
  }
  void onToolCallStarted(const std::string& name) override {
    markFirstToken();
    app_.post([a = &app_, name] { a->status_ = "Preparing " + name; });
  }
  void onToolStart(const ToolCall& call, const std::string& summary) override {
    app_.post([a = &app_, call, summary] { a->toolStarted(call, summary); });
  }
  void onToolEnd(const ToolCall& call, const ToolResult& result) override {
    app_.post([a = &app_, call, result] { a->toolEnded(call, result); });
  }
  void onNotice(const std::string& text) override {
    app_.post([a = &app_, text] {
      Block b;
      b.kind = Block::Kind::Info;
      b.text = text;
      a->transcript_.add(std::move(b));
    });
  }
  void onUsage(const Usage& usage) override {
    // Generation speed: output tokens over the time from the first streamed
    // token to the end of the response (prompt processing and tools excluded).
    const std::int64_t ms = firstTokenMs_ ? nowMs() - firstTokenMs_ : 0;
    firstTokenMs_ = 0;
    app_.post([a = &app_, usage, ms] {
      a->usage_ = usage;
      if (ms > 0 && usage.completionTokens > 0) {
        a->genTokens_ += usage.completionTokens;
        a->genMs_ += ms;
      }
    });
  }

 private:
  void markFirstToken() {
    if (!firstTokenMs_) firstTokenMs_ = nowMs();
  }
  App& app_;
  std::int64_t firstTokenMs_ = 0;  // worker thread only
};

App::App(Engine& engine, AppOptions options)
    : engine_(engine), options_(std::move(options)), term_(engine.config().mouse), theme_(&ThemeRegistry::find(engine.config().theme)) {
  listener_ = std::make_unique<Listener>(*this);
  engine_.permissions().setPrompter(this);
  registerCommands();

  const Json state = engine_.loadState();
  if (state["theme"].isString()) theme_ = &ThemeRegistry::find(state["theme"].asString());
  std::vector<std::string> history;
  for (const auto& h : state["history"].items())
    if (h.isString()) history.push_back(h.asString());
  savedHistory_ = history;
  editor_.setHistory(std::move(history));
  showThinking_ = state["thinking"].asBool(true);
  detailLevel_ = static_cast<int>(std::clamp<std::int64_t>(state["details"].asInt(0), 0, 2));

  const auto& agents = engine_.config().agents;
  const std::string wantedAgent = !options_.agent.empty() ? options_.agent : state["agent"].asString();
  for (std::size_t i = 0; i < agents.size(); ++i)
    if (agents[i].name == wantedAgent) agentIndex_ = i;

  session_ = Session::create(engine_.root().string());
  incognito_ = session_.incognito = options_.incognito;
  pickInitialModel();
  engine_.mcp().setOnChange([this] { post([this] { onMcpChanged(); }); });
  engine_.jobs().setOnChange([this] { post([] {}); });  // redraw: the footer counts them
  engine_.startMcp();
}

App::~App() {
  engine_.mcp().setOnChange(nullptr);
  engine_.jobs().setOnChange(nullptr);
  engine_.permissions().setPrompter(nullptr);
  cancel_.cancel();
  shutdown_.cancel();
  if (worker_.joinable()) worker_.join();
  for (auto& t : background_)
    if (t.joinable()) t.join();
}

// ------------------------------------------------------------------ threading

void App::post(std::function<void()> fn) {
  {
    std::lock_guard lock(queueMutex_);
    queue_.push_back(std::move(fn));
  }
  term_.wake();
}

void App::processEvents() {
  std::deque<std::function<void()>> batch;
  {
    std::lock_guard lock(queueMutex_);
    batch.swap(queue_);
  }
  for (auto& fn : batch) fn();
}

Reply App::ask(const PermissionRequest& request) {
  auto pending = std::make_shared<PendingPermission>();
  pending->request = request;
  std::future<Reply> future = pending->promise.get_future();
  const CancelToken cancel = cancel_;  // stable while a run is in flight
  post([this, pending] {
    permissions_.push_back(pending);
    transcript_.scrollToBottom();
  });
  for (;;) {
    if (future.wait_for(std::chrono::milliseconds(100)) == std::future_status::ready) return future.get();
    if (cancel.cancelled() || shutdown_.cancelled()) {
      post([this, pending] {
        permissions_.erase(std::remove(permissions_.begin(), permissions_.end(), pending), permissions_.end());
      });
      return Reply::Reject;
    }
  }
}

// --------------------------------------------------------------- agent events

void App::appendStream(Block::Kind kind, const std::string& text) {
  // The trailing reasoning / text blocks belong to the message being streamed.
  // Some servers interleave the two; keep one block of each so the answer is
  // not cut in pieces (reasoning shows first, as when a session is loaded).
  Block* target = nullptr;
  auto& blocks = transcript_.blocks();
  for (auto it = blocks.rbegin(); it != blocks.rend(); ++it) {
    if (it->kind != Block::Kind::Assistant && it->kind != Block::Kind::Reasoning) break;
    if (it->kind == kind) {
      target = &*it;
      break;
    }
  }
  if (!target) {
    Block b;
    b.kind = kind;
    target = &transcript_.add(std::move(b));
  }
  target->text += text;
  ++target->version;
  status_ = kind == Block::Kind::Reasoning ? "Thinking" : "Responding";
}

void App::toolStarted(const ToolCall& call, const std::string& summary) {
  Block b;
  b.kind = Block::Kind::Tool;
  b.callId = call.id;
  b.toolName = call.name;
  b.title = summary;
  b.status = Block::ToolStatus::Running;
  transcript_.add(std::move(b));
  status_ = "Running " + call.name;
}

void App::toolEnded(const ToolCall& call, const ToolResult& result) {
  Block* b = transcript_.findTool(call.id);
  if (!b) return;
  b->status = result.isError ? Block::ToolStatus::Failed : Block::ToolStatus::Done;
  if (!result.title.empty()) b->title = result.title;
  b->output = result.output;
  b->diff = result.diff;
  ++b->version;
  status_ = "Working";
}

// --------------------------------------------------------------------- helpers

const std::string& App::agentName() const {
  const auto& agents = engine_.config().agents;
  return agents[std::min(agentIndex_, agents.size() - 1)].name;
}

ModelRef App::effectiveModel() const {
  const auto& agents = engine_.config().agents;
  const AgentConfig& agent = agents[std::min(agentIndex_, agents.size() - 1)];
  if (!agent.model.empty()) {
    ModelRef ref = ModelRef::parse(agent.model);
    if (ref.valid() && engine_.config().findProvider(ref.provider)) return ref;
  }
  return model_;
}

void App::toast(const std::string& message, Color color) {
  toast_ = message;
  toastColor_ = color.set ? color : theme_->info;
  toastUntil_ = nowMs() + 4000 + static_cast<std::int64_t>(message.size()) * 30;
}

void App::saveState() {
  Json state = engine_.loadState();
  state.set("theme", theme_->name).set("agent", agentName()).set("thinking", showThinking_).set("details", detailLevel_);
  if (model_.valid()) state.set("model", model_.str());
  Json history = Json::array();
  const auto& h = savedHistory_;  // not the editor's: that one also recalls what was typed incognito
  for (std::size_t i = h.size() > 100 ? h.size() - 100 : 0; i < h.size(); ++i) history.push(h[i]);
  state.set("history", std::move(history));
  engine_.saveState(state);
}

void App::pickInitialModel() {
  const Config& cfg = engine_.config();
  const Json state = engine_.loadState();
  for (const std::string& candidate : {options_.model, cfg.model, state["model"].asString()}) {
    ModelRef ref = ModelRef::parse(candidate);
    if (ref.valid() && cfg.findProvider(ref.provider)) {
      model_ = ref;
      return;
    }
  }
  for (const auto& p : cfg.providers) {
    if (!p.models.empty()) {
      model_ = ModelRef{p.id, p.models.front().id};
      return;
    }
  }
  model_ = ModelRef{};
  if (!cfg.providers.empty()) fetchModels();  // adopt the first model the endpoint reports
}

void App::setModel(const ModelRef& ref) {
  model_ = ref;
  saveState();
}

void App::cycleAgent(int delta) {
  const auto n = static_cast<int>(engine_.config().agents.size());
  if (n <= 1) return;
  agentIndex_ = static_cast<std::size_t>(((static_cast<int>(agentIndex_) + delta) % n + n) % n);
}

// ---------------------------------------------------------------------- input

int App::run() {
  auto [w, h] = term_.size();
  screen_.resize(w, h);
  for (const auto& warning : engine_.config().warnings) toast(warning, theme_->warning);

  if (!options_.resumeSessionId.empty()) {
    openSession(options_.resumeSessionId);
  } else if (options_.continueLast) {
    auto list = engine_.sessions().list(engine_.root().string());
    if (!list.empty()) openSession(list.front().id);
  }
  if (!options_.initialPrompt.empty()) startRun(options_.initialPrompt);

  char buf[4096];
  while (!quit_) {
    draw();
    int timeout = -1;
    if (busy_ || fetchingModels_) timeout = 80;
    else if (toastUntil_ != 0) timeout = 250;
    if (decoder_.pending()) timeout = 40;

    struct pollfd fds[2] = {{term_.inputFd(), POLLIN, 0}, {term_.wakeFd(), POLLIN, 0}};
    int r = ::poll(fds, 2, timeout);
    if (r > 0 && (fds[0].revents & POLLIN)) {
      ssize_t n = ::read(term_.inputFd(), buf, sizeof buf);
      if (n > 0) {
        for (const auto& ev : decoder_.feed(std::string_view(buf, static_cast<std::size_t>(n)))) handleKey(ev);
      } else if (n == 0) {
        quit_ = true;
      }
    } else if (r == 0 && decoder_.pending()) {
      for (const auto& ev : decoder_.flush()) handleKey(ev);
    }
    if (r > 0 && (fds[0].revents & (POLLHUP | POLLERR | POLLNVAL)) && !(fds[0].revents & POLLIN)) quit_ = true;
    if (r > 0 && (fds[1].revents & POLLIN)) term_.drainWake();
    processEvents();
    if (term_.takeResize()) {
      auto [nw, nh] = term_.size();
      screen_.resize(nw, nh);
    }
    if (term_.terminateRequested()) quit_ = true;
    if (toastUntil_ != 0 && nowMs() > toastUntil_) toastUntil_ = 0;
    if (escArmedAt_ != 0 && nowMs() - escArmedAt_ > 3000) escArmedAt_ = 0;
  }

  // Orderly shutdown: stop the agent, release anyone waiting on a prompt.
  cancel_.cancel();
  shutdown_.cancel();
  for (auto& p : permissions_) p->promise.set_value(Reply::Reject);
  permissions_.clear();
  if (worker_.joinable()) worker_.join();
  processEvents();
  saveState();
  return 0;
}

bool App::handlePermissionKey(const KeyEvent& key) {
  if (permissions_.empty()) return false;
  auto pending = permissions_.front();
  auto reply = [&](Reply r) {
    pending->promise.set_value(r);
    permissions_.pop_front();
  };
  switch (key.key) {
    case Key::Left: case Key::BackTab: pending->selected = (pending->selected + 2) % 3; return true;
    case Key::Right: case Key::Tab: pending->selected = (pending->selected + 1) % 3; return true;
    case Key::Enter: reply(pending->selected == 0 ? Reply::Once : pending->selected == 1 ? Reply::Always : Reply::Reject); return true;
    case Key::Escape: reply(Reply::Reject); return true;
    case Key::Char:
      if (key.ctrl || key.alt) return false;
      if (key.ch == U'y' || key.ch == U'o') reply(Reply::Once);
      else if (key.ch == U'a') reply(Reply::Always);
      else if (key.ch == U'n' || key.ch == U'r') reply(Reply::Reject);
      else if (key.ch == U'h') pending->selected = (pending->selected + 2) % 3;
      else if (key.ch == U'l') pending->selected = (pending->selected + 1) % 3;
      return true;
    default: return true;  // the prompt is hidden while a request is pending
  }
}

void App::handleKey(const KeyEvent& key) {
  // Dialogs are modal.
  if (!dialogs_.empty()) {
    dialogs_.back()->onKey(key);
    for (auto it = dialogs_.begin(); it != dialogs_.end();) {
      if ((*it)->closed()) {
        if (it->get() == modelDialog_) modelDialog_ = nullptr;
        it = dialogs_.erase(it);
      } else {
        ++it;
      }
    }
    return;
  }
  const int page = std::max(3, screen_.height() / 2);
  switch (key.key) {
    case Key::WheelUp: transcript_.scrollBy(3); return;
    case Key::WheelDown: transcript_.scrollBy(-3); return;
    case Key::PageUp: transcript_.scrollBy(page); return;
    case Key::PageDown: transcript_.scrollBy(-page); return;
    default: break;
  }
  if ((key.key == Key::Home || key.key == Key::End) && key.ctrl) {
    transcript_.scrollBy(key.key == Key::Home ? 1 << 28 : -(1 << 28));
    return;
  }
  if (handlePermissionKey(key)) return;

  if (leader_) {
    leader_ = false;
    if (key.key == Key::Char) {
      for (const auto& cmd : commands_) {
        if (cmd.leaderKey != 0 && cmd.leaderKey == key.ch) {
          runCommand(cmd);
          return;
        }
      }
    }
    return;
  }

  if (key.isCtrl(U'x')) {
    leader_ = true;
    return;
  }
  if (key.isCtrl(U'p')) {
    openPalette();
    return;
  }
  if (key.isCtrl(U'l')) {
    screen_.invalidate();
    return;
  }
  if (key.isCtrl(U'c')) {
    if (!editor_.empty()) {
      editor_.clear();
      updateCompletion();
    } else if (busy_) {
      interrupt();
    } else {
      quit_ = true;
    }
    return;
  }
  if (key.isCtrl(U'd') && editor_.empty()) {
    quit_ = true;
    return;
  }

  const bool completing = completion_.kind != Completion::Kind::None && !completion_.items.empty();
  switch (key.key) {
    case Key::Escape:
      if (completing) {
        completion_ = Completion{};
      } else if (busy_) {
        if (escArmedAt_ != 0) interrupt();
        else escArmedAt_ = nowMs();
      }
      return;
    case Key::Tab:
      if (completing) acceptCompletion();
      else cycleAgent(1);
      return;
    case Key::BackTab:
      if (!completing) cycleAgent(-1);
      return;
    case Key::Up:
    case Key::Down:
      if (completing) {
        const auto n = completion_.items.size();
        completion_.selected = key.key == Key::Up ? (completion_.selected + n - 1) % n : (completion_.selected + 1) % n;
        return;
      }
      break;
    case Key::Enter:
      if (!key.shift && !key.alt && !key.ctrl) {
        // A mention that is already complete should not swallow the Enter.
        bool exact = false;
        if (completing && completion_.kind == Completion::Kind::File) {
          const std::u32string_view buf = editor_.buffer();
          const std::string token = utf8::fromU32(buf.substr(completion_.tokenStart, editor_.cursor() - completion_.tokenStart));
          for (const auto& item : completion_.items) exact = exact || token == "@" + item.value;
        }
        if (completing && !exact) acceptCompletion();
        else submit();
        return;
      }
      break;
    default: break;
  }
  if (editor_.handleKey(key, promptWidth() - 4)) {
    updateCompletion();
    transcript_.scrollToBottom();
  }
}

void App::updateCompletion() {
  completion_ = Completion{};
  const std::u32string& buf = editor_.buffer();
  if (buf.empty()) return;
  const std::string text = editor_.text();

  if (buf[0] == U'/' && text.find_first_of(" \n") == std::string::npos) {
    const std::string needle = text.substr(1);
    std::vector<std::pair<int, const Command*>> scored;
    for (const auto& cmd : commands_) {
      auto scoreOf = [&](const std::string& n) { return n.rfind(needle, 0) == 0 ? 2000 : fuzzyScore(needle, n); };
      int score = needle.empty() ? 1 : scoreOf(cmd.name);
      if (!needle.empty())
        for (const auto& alias : cmd.aliases) score = std::max(score, scoreOf(alias));
      if (score > 0) scored.emplace_back(score, &cmd);
    }
    std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    completion_.kind = Completion::Kind::Command;
    for (const auto& [score, cmd] : scored) completion_.items.push_back({"/" + cmd->name, cmd->description, {}, cmd->name});
    return;
  }

  // "@path" file mention under the cursor.
  std::size_t start = editor_.cursor();
  while (start > 0 && buf[start - 1] != U' ' && buf[start - 1] != U'\n') --start;
  if (start >= buf.size() || buf[start] != U'@') return;
  const std::string needle = utf8::fromU32(std::u32string_view(buf).substr(start + 1, editor_.cursor() - start - 1));
  if (!fileIndexBuilt_) {
    fileIndexBuilt_ = true;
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
  }
  std::vector<std::pair<int, const std::string*>> scored;
  for (const auto& f : fileIndex_) {
    const int score = needle.empty() ? 1 : fuzzyScore(needle, f);
    if (score > 0) scored.emplace_back(score, &f);
  }
  std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  completion_.kind = Completion::Kind::File;
  completion_.tokenStart = start;
  for (std::size_t i = 0; i < scored.size() && i < 8; ++i) completion_.items.push_back({*scored[i].second, {}, {}, *scored[i].second});
  if (completion_.items.empty()) completion_ = Completion{};
}

void App::acceptCompletion() {
  if (completion_.items.empty()) return;
  const SelectItem item = completion_.items[std::min(completion_.selected, completion_.items.size() - 1)];
  const Completion::Kind kind = completion_.kind;
  const std::size_t tokenStart = completion_.tokenStart;
  completion_ = Completion{};
  if (kind == Completion::Kind::Command) {
    editor_.clear();
    runSlashCommand("/" + item.value);
  } else if (kind == Completion::Kind::File) {
    editor_.replaceRange(tokenStart, editor_.cursor(), "@" + item.value + " ");
  }
}

void App::submit() {
  const std::string text = str::trim(editor_.text());
  if (text.empty()) {
    sendQueuedNow();
    return;
  }
  if (text[0] == '/' && text.find('\n') == std::string::npos) {
    const std::string name = text.substr(1, text.find(' ') == std::string::npos ? std::string::npos : text.find(' ') - 1);
    const bool known = std::any_of(commands_.begin(), commands_.end(), [&](const Command& c) { return c.matches(name); });
    // An unknown "/word" is a mistyped command; anything else with a slash in it
    // (e.g. a file path) falls through as a normal prompt.
    if (!known && !name.empty() && name.find('/') == std::string::npos && text.find(' ') == std::string::npos) {
      toast("Unknown command: " + text + " (type / to list commands)", theme_->warning);
      return;  // keep the text so it can be corrected
    }
    if (known) {
      editor_.clear();
      completion_ = Completion{};
      runSlashCommand(text);
      return;
    }
  }
  editor_.addHistory(text);
  if (!session_.incognito && (savedHistory_.empty() || savedHistory_.back() != text)) savedHistory_.push_back(text);
  editor_.clear();
  completion_ = Completion{};
  if (busy_) {
    std::lock_guard lock(queuedMutex_);
    queued_.push_back(text);
    toast("Queued: the model gets it after its current step. Press enter again to send it now");
    return;
  }
  startRun(text);
}

void App::runSlashCommand(const std::string& line) {
  const std::string name = line.substr(1, line.find(' ') == std::string::npos ? std::string::npos : line.find(' ') - 1);
  for (const auto& cmd : commands_) {
    if (cmd.matches(name)) {
      runCommand(cmd);
      return;
    }
  }
  toast("Unknown command: /" + name + " (type / to list commands)", theme_->warning);
}

void App::runCommand(const Command& command) {
  if (command.needsIdle && busy_) {
    toast("Busy; press esc twice to interrupt first", theme_->warning);
    return;
  }
  command.action();
}

// -------------------------------------------------------------------- actions

void App::registerCommands() {
  commands_ = {
      {"new", "Start a new session", U'n', true, [this] { newSession(); }, {"clear"}},
      {"sessions", "Switch to another session", U'l', true, [this] { openSessionDialog(); }},
      {"models", "Choose the model", U'm', false, [this] { openModelDialog(); }},
      {"agents", "Choose the agent", U'a', false, [this] { openAgentDialog(); }},
      {"connect", "Add an OpenAI-compatible endpoint", 0, true, [this] { startConnect(); }},
      {"permissions", "Show the effective permission rules", 0, false, [this] { openPermissionsDialog(); }},
      {"mcp", "Show MCP servers and their tools", 0, false, [this] { openMcpDialog(); }},
      {"jobs", "Show and stop commands running in the background", U'j', false, [this] { openJobsDialog(); }},
      {"themes", "Change the color theme", U't', false, [this] { openThemeDialog(); }},
      {"compact", "Summarise the session to free up context", U'c', true, [this] { compact(); }},
      {"details", "Cycle activity view: summary / tool calls / full output", U'd', false,
       [this] {
         detailLevel_ = (detailLevel_ + 1) % 3;
         const char* names[] = {"Thinking and tool calls folded into summaries", "Showing thinking and tool calls",
                                "Showing full tool output"};
         toast(names[detailLevel_]);
       }},
      {"thinking", "Show or hide reasoning when tool calls are shown", 0, false,
       [this] {
         showThinking_ = !showThinking_;
         toast(showThinking_ ? "Reasoning shown" : "Reasoning hidden");
       }},
      {"incognito", "Keep this session off the disk (again to save it after all)", U'i', true, [this] { toggleIncognito(); }},
      {"export", "Write the transcript to a markdown file", U'e', false, [this] { exportTranscript(); }},
      {"init", "Create or update AGENTS.md for this project", 0, true,
       [this] {
         startRun("Analyse this project and create or update AGENTS.md in the project root. Describe the build, test and "
                  "lint commands, the layout of the code, and the conventions an agent must follow. Keep it concise.");
       }},
      {"reload", "Reload configuration files", 0, true, [this] { reloadConfig(); }},
      {"help", "Show all commands and key bindings", U'h', false, [this] { openPalette(); }},
      {"exit", "Quit hermit", U'q', false, [this] { quit_ = true; }, {"quit", "q"}},
  };
}

void App::addUserBlock(const std::string& text) {
  Block user;
  user.kind = Block::Kind::User;
  user.text = text;
  user.agentIndex = agentIndex_;
  transcript_.add(std::move(user));
  transcript_.scrollToBottom();
}

// On the worker thread, between two steps of a run: hands it what was typed in
// the meantime, so the model reads it with its next request.
std::vector<UserInput> App::takeQueued() {
  std::vector<UserInput> out;
  {
    std::lock_guard lock(queuedMutex_);
    for (auto& text : queued_) out.push_back({std::move(text), {}});
    queued_.clear();
    sendNow_ = false;
  }
  for (const auto& input : out) post([this, text = input.text] { addUserBlock(text); });
  return out;
}

// On the worker thread, while a tool waits for a command.
bool App::sendNowWanted() {
  std::lock_guard lock(queuedMutex_);
  return sendNow_ && !queued_.empty();
}

// Enter on the empty prompt during a run.
void App::sendQueuedNow() {
  if (!busy_) return;
  {
    std::lock_guard lock(queuedMutex_);
    if (queued_.empty() || sendNow_) return;
    sendNow_ = true;
  }
  toast("Sending now: a command the model is waiting for moves to the background");
}

void App::startRun(const std::string& text) {
  if (busy_) return;
  if (worker_.joinable()) worker_.join();
  const ModelRef model = effectiveModel();
  addUserBlock(text);
  if (title_.empty()) title_ = utf8::truncate(str::trim(text.substr(0, text.find('\n'))), 60);

  busy_ = true;
  compacting_ = false;
  escArmedAt_ = 0;
  status_ = "Waiting for " + (model.valid() ? model.model : std::string("model"));
  runStartMs_ = nowMs();
  genTokens_ = 0;
  genMs_ = 0;
  cancel_ = CancelToken();
  const CancelToken cancel = cancel_;
  const std::string agent = agentName();
  worker_ = std::thread([this, text, agent, model, cancel] {
    AgentOutcome outcome = engine_.run(session_, text, agent, model, *listener_, cancel, {}, [this] { return takeQueued(); },
                                       [this] { return sendNowWanted(); });
    post([this, outcome] { finishRun(outcome); });
  });
}

void App::finishRun(const AgentOutcome& outcome) {
  if (worker_.joinable()) worker_.join();
  busy_ = false;
  escArmedAt_ = 0;
  // Anything still marked running was interrupted.
  for (auto& b : transcript_.blocks()) {
    if (b.kind == Block::Kind::Tool && b.status == Block::ToolStatus::Running) {
      b.status = Block::ToolStatus::Failed;
      b.output = "Interrupted";
      ++b.version;
    }
  }
  for (auto& p : permissions_) p->promise.set_value(Reply::Reject);
  permissions_.clear();

  const double seconds = static_cast<double>(nowMs() - runStartMs_) / 1000.0;
  char elapsed[32];
  std::snprintf(elapsed, sizeof elapsed, "%.1fs", seconds);
  if (compacting_) {
    compacting_ = false;
    if (outcome.status == AgentOutcome::Status::Completed) {
      transcript_.load(session_, agentIndex_);
      usage_ = session_.lastUsage;
      toast("Session compacted", theme_->success);
    } else if (outcome.status == AgentOutcome::Status::Failed) {
      toast("Compaction failed: " + outcome.error, theme_->error);
    }
    startNextQueued(outcome);
    return;
  }
  Block b;
  switch (outcome.status) {
    case AgentOutcome::Status::Completed: break;
    case AgentOutcome::Status::Cancelled:
      b.kind = Block::Kind::Info;
      b.text = "Interrupted";
      transcript_.add(b);
      break;
    case AgentOutcome::Status::Failed:
    case AgentOutcome::Status::StepLimit:
      b.kind = Block::Kind::Error;
      b.text = outcome.error;
      transcript_.add(b);
      break;
  }
  Block footer;
  footer.kind = Block::Kind::Footer;
  footer.agentIndex = agentIndex_;
  std::string name = session_.agent.empty() ? agentName() : session_.agent;
  if (!name.empty()) name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
  footer.text = name + " · " + ModelRef::parse(session_.model).model + " · " + elapsed;
  if (genTokens_ > 0 && genMs_ > 0) {
    char rate[32];
    std::snprintf(rate, sizeof rate, "%.1f tok/s", static_cast<double>(genTokens_) * 1000.0 / static_cast<double>(genMs_));
    footer.text += std::string(" · ") + rate;
  }
  transcript_.add(std::move(footer));
  usage_ = session_.lastUsage;
  startNextQueued(outcome);
}

// What the run did not take any more starts the next one; behind a failed or
// interrupted run it is dropped.
void App::startNextQueued(const AgentOutcome& outcome) {
  std::string next;
  {
    std::lock_guard lock(queuedMutex_);
    sendNow_ = false;
    if (outcome.status == AgentOutcome::Status::Completed && !queued_.empty()) {
      next = std::move(queued_.front());
      queued_.pop_front();
    } else {
      queued_.clear();
    }
  }
  if (!next.empty()) startRun(next);
}

void App::interrupt() {
  if (!busy_) return;
  cancel_.cancel();
  status_ = "Interrupting";
  escArmedAt_ = 0;
}

void App::newSession() {
  session_ = Session::create(engine_.root().string());
  session_.incognito = incognito_;
  transcript_.clear();
  title_.clear();
  usage_ = Usage{};
  {
    std::lock_guard lock(queuedMutex_);
    queued_.clear();
  }
  engine_.jobs().stopAll();
  engine_.permissions().clearApprovals();
  engine_.todos().set({});
}

void App::openSession(const std::string& id) {
  auto loaded = engine_.sessions().load(id);
  if (!loaded) {
    toast("Could not open session " + id, theme_->error);
    return;
  }
  session_ = std::move(*loaded);
  if (incognito_) {
    incognito_ = false;
    toast("Incognito is off: this is a saved session, and it stays one", theme_->warning);
  }
  title_ = session_.title;
  usage_ = session_.lastUsage;
  engine_.jobs().stopAll();
  engine_.permissions().clearApprovals();
  engine_.todos().set({});
  const auto& agents = engine_.config().agents;
  for (std::size_t i = 0; i < agents.size(); ++i)
    if (agents[i].name == session_.agent) agentIndex_ = i;
  if (ModelRef ref = ModelRef::parse(session_.model); ref.valid() && engine_.config().findProvider(ref.provider)) model_ = ref;
  transcript_.load(session_, agentIndex_);
}

std::vector<SelectItem> App::modelItems() const {
  std::vector<SelectItem> items;
  for (const auto& p : engine_.config().providers) {
    std::vector<std::string> seen;
    auto addModel = [&](const std::string& id, const std::string& label) {
      if (std::find(seen.begin(), seen.end(), id) != seen.end()) return;
      seen.push_back(id);
      const ModelRef ref{p.id, id};
      items.push_back({label, ref.str() == model_.str() ? "current" : "", p.name, ref.str()});
    };
    for (const auto& m : p.models) addModel(m.id, m.name);
    if (auto it = discovered_.find(p.id); it != discovered_.end())
      for (const auto& id : it->second) addModel(id, id);
    if (auto it = discoveryErrors_.find(p.id); it != discoveryErrors_.end())
      items.push_back({utf8::truncate(it->second, 56), "", p.name, "", true});
    else if (seen.empty())
      items.push_back({fetchingModels_ ? "Asking the endpoint for its models…" : "No models reported", "", p.name, "", true});
  }
  return items;
}

void App::fetchModels() {
  if (fetchingModels_) return;
  for (auto& t : background_)
    if (t.joinable()) t.join();
  background_.clear();
  const auto providers = engine_.config().providers;  // copy for the threads
  if (providers.empty()) return;
  fetchingModels_ = true;
  auto remaining = std::make_shared<std::atomic<int>>(static_cast<int>(providers.size()));
  for (const auto& provider : providers) {
    background_.emplace_back([this, provider, remaining] {
      std::vector<std::string> models;
      std::string error;
      try {
        models = engine_.fetchModels(provider, shutdown_);
        std::sort(models.begin(), models.end());
      } catch (const std::exception& e) {
        error = e.what();
      }
      post([this, id = provider.id, models, error, remaining] {
        if (error.empty()) {
          discovered_[id] = models;
          discoveryErrors_.erase(id);
        } else {
          discoveryErrors_[id] = error;
        }
        if (--*remaining == 0) fetchingModels_ = false;
        if (!model_.valid() && !models.empty()) setModel(ModelRef{id, models.front()});
        if (modelDialog_) {
          modelDialog_->setItems(modelItems());
          modelDialog_->setFooter(fetchingModels_ ? "Fetching models…" : "");
        }
      });
    });
  }
}

void App::openModelDialog() {
  if (engine_.config().providers.empty()) {
    toast("No endpoint configured yet; use /connect", theme_->warning);
    startConnect();
    return;
  }
  fetchModels();
  auto dialog = std::make_unique<SelectDialog>("Select model", modelItems(), [this](const SelectItem& item) {
    setModel(ModelRef::parse(item.value));
  });
  dialog->selectValue(model_.str());
  dialog->setFooter(fetchingModels_ ? "Fetching models…" : "");
  modelDialog_ = dialog.get();
  dialogs_.push_back(std::move(dialog));
}

void App::openSessionDialog() {
  std::vector<SelectItem> items;
  for (const auto& info : engine_.sessions().list(engine_.root().string()))
    items.push_back({info.title.empty() ? "Untitled" : info.title, isoTime(static_cast<std::time_t>(info.updatedMs / 1000)), {}, info.id});
  if (items.empty()) {
    toast("No saved sessions for this directory");
    return;
  }
  auto dialog = std::make_unique<SelectDialog>("Sessions", items, [this](const SelectItem& item) { openSession(item.value); });
  dialog->setFooter("enter open · ctrl+d delete");
  SelectDialog* raw = dialog.get();
  dialog->onDelete = [this, raw](const SelectItem& item) {
    if (item.value == session_.id) {
      toast("Cannot delete the session that is open", theme_->warning);
      return;
    }
    engine_.sessions().remove(item.value);
    std::vector<SelectItem> rest;
    for (const auto& info : engine_.sessions().list(engine_.root().string()))
      rest.push_back({info.title.empty() ? "Untitled" : info.title, isoTime(static_cast<std::time_t>(info.updatedMs / 1000)), {}, info.id});
    raw->setItems(std::move(rest));
  };
  dialogs_.push_back(std::move(dialog));
}

void App::openThemeDialog() {
  std::vector<SelectItem> items;
  for (const auto& t : ThemeRegistry::all()) items.push_back({t.name, {}, {}, t.name});
  themeBeforePreview_ = theme_->name;
  auto dialog = std::make_unique<SelectDialog>("Themes", items, [this](const SelectItem& item) {
    theme_ = &ThemeRegistry::find(item.value);
    saveState();
  });
  dialog->selectValue(theme_->name);
  dialog->onHighlight = [this](const SelectItem& item) { theme_ = &ThemeRegistry::find(item.value); };
  dialog->onCancel = [this] { theme_ = &ThemeRegistry::find(themeBeforePreview_); };
  dialogs_.push_back(std::move(dialog));
}

void App::openAgentDialog() {
  std::vector<SelectItem> items;
  for (const auto& a : engine_.config().agents) items.push_back({a.name, a.description, {}, a.name});
  auto dialog = std::make_unique<SelectDialog>("Select agent", items, [this](const SelectItem& item) {
    const auto& agents = engine_.config().agents;
    for (std::size_t i = 0; i < agents.size(); ++i)
      if (agents[i].name == item.value) agentIndex_ = i;
  });
  dialog->selectValue(agentName());
  dialogs_.push_back(std::move(dialog));
}

void App::openPalette() {
  std::vector<SelectItem> items;
  for (const auto& cmd : commands_) {
    std::string hint = cmd.leaderKey ? "ctrl+x " + utf8::fromU32(std::u32string(1, cmd.leaderKey)) : std::string();
    items.push_back({cmd.description, hint, "Commands", cmd.name});
  }
  const std::pair<const char*, const char*> keys[] = {
      {"Send message", "enter"},          {"Insert newline", "ctrl+j · alt+enter"}, {"Switch agent", "tab"},
      {"Interrupt the agent", "esc esc"}, {"Scroll conversation", "pgup · pgdn"},   {"Mention a file", "@"},
      {"Previous prompts", "↑ · ↓"},      {"Clear input / quit", "ctrl+c"},
  };
  for (const auto& [label, hint] : keys) items.push_back({label, hint, "Keys", "", true});
  dialogs_.push_back(std::make_unique<SelectDialog>("Commands", items, [this](const SelectItem& item) {
    for (const auto& cmd : commands_) {
      if (cmd.name == item.value) {
        runCommand(cmd);
        return;
      }
    }
  }));
}

void App::openPermissionsDialog() {
  Ruleset rules = engine_.rulesFor(agentName(), effectiveModel());
  std::vector<SelectItem> items;
  for (const auto& rule : rules.rules())
    items.push_back({rule.permission + "  " + rule.pattern, std::string(actionName(rule.action)), "Configured (later rules win)", "", true});
  const Ruleset approved = engine_.permissions().approvals();
  for (const auto& rule : approved.rules())
    items.push_back({rule.permission + "  " + rule.pattern, std::string(actionName(rule.action)), "Approved for this session", "", true});
  auto dialog = std::make_unique<SelectDialog>("Permissions · " + agentName(), items, nullptr);
  dialog->setFooter("Edit \"permission\" in hermit.json, then /reload");
  dialogs_.push_back(std::move(dialog));
}

void App::onMcpChanged() {
  std::string failed;
  std::size_t count = 0;
  bool fresh = false;
  for (const auto& status : engine_.mcp().statuses()) {
    if (status.state != McpServerStatus::State::Failed) continue;
    ++count;
    failed += (failed.empty() ? "" : ", ") + status.id;
    if (std::find(mcpReported_.begin(), mcpReported_.end(), status.id) == mcpReported_.end()) {
      mcpReported_.push_back(status.id);
      fresh = true;
    }
  }
  if (fresh) toast(std::string(count == 1 ? "MCP server" : "MCP servers") + " failed to connect: " + failed + ". See /mcp", theme_->warning);
}

void App::openJobsDialog() {
  const auto jobs = engine_.jobs().list();
  if (jobs.empty()) {
    toast("Nothing runs in the background. The model starts such commands (servers, long builds) by itself.");
    return;
  }
  std::vector<SelectItem> items;
  for (auto it = jobs.rbegin(); it != jobs.rend(); ++it) {
    const std::string command = str::replaceAll(str::sanitizeForDisplay(it->command), "\n", " ");
    char took[32];
    std::snprintf(took, sizeof took, "%llds", static_cast<long long>(((it->running ? nowMs() : it->endedMs) - it->startedMs) / 1000));
    const std::string state = it->running ? std::string("running ") + took : it->stopped ? "stopped" : "exit " + std::to_string(it->exitCode);
    items.push_back({it->id + "  " + command, state, it->running ? "running" : "ended", it->id, !it->running});
  }
  auto dialog = std::make_unique<SelectDialog>("Background commands", items, [this](const SelectItem& item) {
    // Off the UI thread: ending a process group can take a moment.
    background_.emplace_back([this, id = item.value] {
      const bool stopped = engine_.jobs().stopByUser(id);
      post([this, id, stopped] { toast(stopped ? "Stopped " + id + "; the model is told with its next step" : id + " had already ended"); });
    });
  });
  dialog->setFooter("↑/↓ select · enter stops the command · esc close");
  dialogs_.push_back(std::move(dialog));
}

void App::openMcpDialog() {
  const auto statuses = engine_.mcp().statuses();
  if (statuses.empty()) {
    toast("No MCP servers configured. Add an \"mcp\" section to " + engine_.paths().globalConfig().string());
    return;
  }
  std::vector<SelectItem> items;
  for (const auto& status : statuses) {
    std::string state;
    switch (status.state) {
      case McpServerStatus::State::Disabled: state = "disabled"; break;
      case McpServerStatus::State::Connecting: state = "connecting…"; break;
      case McpServerStatus::State::Connected: state = "connected"; break;
      case McpServerStatus::State::Failed: state = "failed"; break;
    }
    const std::string group = status.id + (status.remote ? " · remote · " : " · local · ") + state;
    if (!status.detail.empty()) {
      // Long errors are wrapped over several rows so nothing is cut off.
      std::string rest = str::replaceAll(str::sanitizeForDisplay(status.detail), "\n", " ");
      for (int row = 0; row < 4 && !rest.empty(); ++row) {
        std::u32string u = utf8::toU32(rest);
        const std::size_t take = std::min<std::size_t>(u.size(), 58);
        items.push_back({utf8::fromU32(u.substr(0, take)), "", group, "", true});
        rest = utf8::fromU32(u.substr(take));
      }
    }
    for (const auto& tool : status.tools) items.push_back({tool, "tool", group, "", true});
    if (status.detail.empty() && status.tools.empty()) items.push_back({state, "", group, "", true});
  }
  auto dialog = std::make_unique<SelectDialog>("MCP servers", items, nullptr);
  dialog->setFooter("↑/↓ scroll · /reload reconnects");
  dialogs_.push_back(std::move(dialog));
}

void App::startConnect() {
  auto urlDialog = std::make_unique<InputDialog>(
      "Connect an endpoint", "Base URL of an OpenAI-compatible API, including the version path (http:// or https://).",
      "http://localhost:11434/v1", false, [this](const std::string& urlText) {
        const std::string baseUrl = urlText.empty() ? "http://localhost:11434/v1" : urlText;
        Url parsed;
        try {
          parsed = Url::parse(baseUrl);
        } catch (const std::exception& e) {
          toast(e.what(), theme_->error);
          return;
        }
        auto keyDialog = std::make_unique<InputDialog>(
            "API key", "Optional. Leave empty for local servers. Stored only on this machine with owner-only permissions.",
            "no key", true, [this, baseUrl, parsed](const std::string& apiKey) {
              std::string suggested = parsed.host;
              for (char& c : suggested)
                if (!std::isalnum(static_cast<unsigned char>(c))) c = '-';
              auto nameDialog = std::make_unique<InputDialog>("Name this endpoint", "A short id used in model names, e.g. local/llama3.",
                                                              suggested, false, [this, baseUrl, apiKey, suggested](const std::string& name) {
                                                                const std::string id = name.empty() ? suggested : name;
                                                                try {
                                                                  engine_.saveProvider(id, baseUrl, apiKey);
                                                                } catch (const std::exception& e) {
                                                                  toast(e.what(), theme_->error);
                                                                  return;
                                                                }
                                                                toast("Connected " + id, theme_->success);
                                                                discoveryErrors_.erase(id);
                                                                openModelDialog();
                                                              });
              dialogs_.push_back(std::move(nameDialog));
            });
        dialogs_.push_back(std::move(keyDialog));
      });
  dialogs_.push_back(std::move(urlDialog));
}

void App::compact() {
  if (session_.messages.empty()) {
    toast("Nothing to compact yet");
    return;
  }
  if (worker_.joinable()) worker_.join();
  busy_ = true;
  compacting_ = true;
  status_ = "Compacting";
  runStartMs_ = nowMs();
  genTokens_ = 0;
  genMs_ = 0;
  cancel_ = CancelToken();
  const CancelToken cancel = cancel_;
  const ModelRef model = effectiveModel();
  worker_ = std::thread([this, model, cancel] {
    AgentOutcome outcome = engine_.compact(session_, model, cancel);
    post([this, outcome] { finishRun(outcome); });
  });
}

// Incognito is a property of the session, and the disk always matches it:
// switching it on takes away what was saved, switching it off saves everything.
void App::toggleIncognito() {
  const bool on = !session_.incognito;
  try {
    engine_.setIncognito(session_, on);
  } catch (const std::exception& e) {
    toast(e.what(), theme_->error);
    return;
  }
  incognito_ = on;
  if (!on) {
    toast(session_.messages.empty() ? "Incognito off: sessions are saved again" : "Incognito off: this session is saved again");
    return;
  }
  // The prompts of this session leave the saved prompt history as well.
  const std::vector<std::string> prompts = Engine::promptsOf(session_);
  std::erase_if(savedHistory_, [&](const std::string& h) { return std::find(prompts.begin(), prompts.end(), h) != prompts.end(); });
  saveState();
  toast(session_.messages.empty() ? "Incognito on: sessions and prompts are not saved until you turn it off with /incognito"
                                  : "Incognito on: this session was removed from the disk and is not saved until you turn it off with /incognito",
        theme_->warning);
}

void App::exportTranscript() {
  if (transcript_.empty()) {
    toast("Nothing to export yet");
    return;
  }
  const fs::path path = engine_.root() / ("hermit-" + session_.id + ".md");
  try {
    fsutil::writeFileAtomic(path, "# " + (title_.empty() ? std::string("Session") : title_) + "\n\n" + transcript_.toMarkdown(), 0600);
    toast("Exported to " + path.filename().string(), theme_->success);
  } catch (const std::exception& e) {
    toast(e.what(), theme_->error);
  }
}

void App::reloadConfig() {
  try {
    mcpReported_.clear();
    engine_.reloadConfig();
    agentIndex_ = std::min(agentIndex_, engine_.config().agents.size() - 1);
    if (!engine_.config().findProvider(model_.provider)) pickInitialModel();
    fileIndexBuilt_ = false;
    fileIndex_.clear();
    toast("Configuration reloaded", theme_->success);
  } catch (const std::exception& e) {
    toast(std::string("Config error: ") + e.what(), theme_->error);
  }
}

}  // namespace hermit::tui
