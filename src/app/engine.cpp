#include "app/engine.hpp"

#include <sys/stat.h>
#include <sys/utsname.h>

#include <algorithm>
#include <cctype>
#include <ctime>

#include "llm/openai_client.hpp"
#include "orchestrate/orchestrator.hpp"

namespace hermit {

namespace {

const char* kBasePrompt =
    R"(You are hermit, a coding agent working in the user's terminal. You help with software engineering tasks: reading and explaining code, fixing bugs, writing features, running commands.

Guidelines:
- Be concise and direct. Answer in GitHub-flavoured markdown; the terminal renders it.
- Use the tools to inspect the project instead of guessing. Read a file before you edit it.
- Prefer the edit tool for changes to existing files and keep changes minimal and consistent with the surrounding code.
- Paths may be relative to the project root.
- Never run destructive commands (deleting data, force pushes, history rewrites) unless the user explicitly asked for exactly that.
- Never commit, push or publish anything unless asked.
- If a tool call is rejected or denied, do not retry it; adapt or ask the user.
- For multi-step work, keep a short todo list with the todowrite tool.
- When you are done, briefly say what you did and mention anything the user should verify.)";

std::string readIfExists(const fs::path& path, std::size_t maxBytes) {
  std::error_code ec;
  if (!fs::is_regular_file(path, ec)) return {};
  try {
    return fsutil::readFile(path, maxBytes);
  } catch (const std::exception&) {
    return {};
  }
}

class NullStream : public StreamListener {
 public:
  void onTextDelta(std::string_view) override {}
  void onReasoningDelta(std::string_view) override {}
};

}  // namespace

Engine::Engine(Config config, Paths paths, fs::path root)
    : config_(std::move(config)),
      paths_(std::move(paths)),
      root_(fsutil::normalize(root)),
      tools_(ToolRegistry::withBuiltins()),
      sessions_(paths_.sessionsDir()),
      mcp_(tools_, root_) {
  auto transports = std::make_shared<SocketTransportFactory>();
  clientFactory_ = [transports](const ProviderConfig& provider) {
    return std::make_unique<OpenAiClient>(provider, transports);
  };
  applySandboxConfig();
}

void Engine::reloadConfig() {
  config_ = ConfigLoader::load(paths_, root_);
  applySandboxConfig();
  if (mcpStarted_) mcp_.start(config_.mcp);
}

void Engine::setSandboxOverrides(std::optional<bool> enabled, std::optional<bool> network) {
  sandboxEnabled_ = enabled;
  sandboxNetwork_ = network;
  applySandboxConfig();
}

void Engine::applySandboxConfig() {
  if (sandboxEnabled_) config_.sandbox.enabled = *sandboxEnabled_;
  if (sandboxNetwork_) config_.sandbox.network = *sandboxNetwork_;
  const SandboxConfig& want = config_.sandbox;
  if (!want.enabled) {
    sandbox_.reset();  // removes the container
    return;
  }
  if (sandbox_) {
    const SandboxConfig& have = sandbox_->config();
    if (have.runtime == want.runtime && have.image == want.image && have.network == want.network && have.env == want.env &&
        have.extraArgs == want.extraArgs)
      return;
  }
  sandbox_ = std::make_unique<ContainerSandbox>(want, root_);
}

void Engine::warmSandbox() {
  if (sandbox_) sandbox_->ensureStarted();
}

void Engine::startMcp() {
  mcpStarted_ = true;
  mcp_.start(config_.mcp);
}

Ruleset Engine::rulesFor(const std::string& agentName, const ModelRef& model) const {
  Ruleset rules = Ruleset::defaults();
  // Only the project is mounted in the sandbox; keep the file tools (which run
  // on the host) inside it too unless the configuration says otherwise.
  if (sandbox_) rules.add(Rule{"external_directory", "*", Action::Deny});
  rules.append(Ruleset::fromJson(config_.permission));
  if (const AgentConfig* agent = config_.findAgent(agentName)) rules.append(Ruleset::fromJson(agent->permission));
  if (const ProviderConfig* provider = config_.findProvider(model.provider))
    if (const ModelConfig* mc = provider->findModel(model.model)) rules.append(Ruleset::fromJson(mc->permission));
  return rules;
}

std::string Engine::systemPrompt(const std::string& agentName) const {
  std::string prompt = kBasePrompt;
  struct utsname un {};
  ::uname(&un);
  std::time_t now = std::time(nullptr);
  struct tm tmv {};
  ::localtime_r(&now, &tmv);
  char date[32];
  std::strftime(date, sizeof date, "%Y-%m-%d", &tmv);
  std::error_code ec;
  prompt += "\n\n<environment>\nWorking directory (project root): " + root_.string() + "\nIs a git repository: " +
            (fs::exists(root_ / ".git", ec) ? "yes" : "no") + "\nPlatform: " + un.sysname + " " + un.machine +
            "\nToday's date: " + date + "\n</environment>";
  if (sandbox_) {
    prompt += std::string("\n\n<sandbox>\nShell commands run inside a Linux container (image ") + sandbox_->config().image +
              ") that has only the project directory mounted, at the same path. " +
              (sandbox_->config().network
                   ? "The container has network access."
                   : "The container has NO network access: package installs and downloads will fail, so use what is "
                     "already installed and do not retry network operations.") +
              "\nFiles outside the project directory are not available.\n</sandbox>";
  }

  if (!interfaceNote_.empty()) prompt += "\n\n<interface>\n" + interfaceNote_ + "\n</interface>";

  constexpr std::size_t kMaxRules = 64 * 1024;
  std::vector<fs::path> ruleFiles = {paths_.configDir / "AGENTS.md", root_ / "AGENTS.md"};
  for (const auto& extra : config_.instructions) {
    fs::path p = fsutil::expandHome(extra);
    ruleFiles.push_back(p.is_relative() ? root_ / p : p);
  }
  for (const auto& file : ruleFiles) {
    const std::string text = str::trim(readIfExists(file, kMaxRules));
    if (!text.empty()) prompt += "\n\n<instructions source=\"" + file.string() + "\">\n" + text + "\n</instructions>";
  }
  if (const AgentConfig* agent = config_.findAgent(agentName); agent && !agent->prompt.empty())
    prompt += "\n\n<agent name=\"" + agent->name + "\">\n" + agent->prompt + "\n</agent>";
  return prompt;
}

bool Engine::supportsImages(const ModelRef& model) const {
  const ProviderConfig* provider = config_.findProvider(model.provider);
  const ModelConfig* mc = provider ? provider->findModel(model.model) : nullptr;
  return mc && mc->vision;
}

std::string Engine::expandMentions(const std::string& text, std::vector<ImagePart>* images) const {
  constexpr std::size_t kMaxFile = 64 * 1024;
  std::string attachments;
  std::vector<std::string> seen;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] != '@' || (i > 0 && !std::isspace(static_cast<unsigned char>(text[i - 1])))) continue;
    std::size_t end = i + 1;
    while (end < text.size() && !std::isspace(static_cast<unsigned char>(text[end]))) ++end;
    std::string ref = text.substr(i + 1, end - i - 1);
    while (!ref.empty() && (ref.back() == ',' || ref.back() == '.' || ref.back() == ')' || ref.back() == ':' || ref.back() == '?')) {
      std::error_code ec;
      if (fs::is_regular_file(root_ / ref, ec)) break;
      ref.pop_back();
    }
    if (ref.empty() || std::find(seen.begin(), seen.end(), ref) != seen.end()) continue;
    fs::path path = fsutil::expandHome(ref);
    if (path.is_relative()) path = root_ / path;
    // Mentions are a convenience for project files only.
    if (!fsutil::isWithin(root_, path)) continue;
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) continue;
    if (const std::string mime = imageMimeType(path); !mime.empty()) {
      if (!images) continue;
      std::error_code sec;
      if (fs::file_size(path, sec) > kMaxImageBytes || sec) continue;
      const std::string bytes = readIfExists(path, kMaxImageBytes);
      if (imageMimeFromBytes(bytes) != mime) continue;
      seen.push_back(ref);
      images->push_back({mime, base64Encode(bytes), ref});
      i = end;
      continue;
    }
    std::string data = readIfExists(path, kMaxFile + 1);
    if (fsutil::looksBinary(data)) continue;
    seen.push_back(ref);
    const bool cut = data.size() > kMaxFile;
    if (cut) data.resize(kMaxFile);
    attachments += "\n\n<file path=\"" + ref + "\">\n" + data + (cut ? "\n[truncated; read the file for the rest]" : "") + "\n</file>";
    i = end;
  }
  return text + attachments;
}

std::unique_ptr<LlmClient> Engine::clientFor(const ModelRef& model) const {
  if (!model.valid()) throw LlmError("no model selected; pick one with /models or connect an endpoint with /connect");
  const ProviderConfig* provider = config_.findProvider(model.provider);
  if (!provider) throw LlmError("unknown provider '" + model.provider + "'; check your hermit.json or use /connect");
  return clientFactory_(*provider);
}

Message Engine::userMessage(const std::string& text, std::vector<ImagePart> attachments, bool vision) const {
  Message user;
  user.role = Role::User;
  user.content = expandMentions(text, vision ? &user.images : nullptr);
  if (vision)
    for (auto& image : attachments) user.images.push_back(std::move(image));
  if (user.content != text || !user.images.empty()) user.meta = Json::object().set("display", text);
  return user;
}

AgentOutcome Engine::run(Session& session, const std::string& userText, const std::string& agentName, const ModelRef& model,
                         AgentListener& listener, const CancelToken& cancel, std::vector<ImagePart> attachments,
                         const InputSource& followUps) {
  const bool vision = supportsImages(model);
  session.messages.push_back(userMessage(userText, std::move(attachments), vision));
  if (session.title.empty()) {
    std::string firstLine = str::trim(userText.substr(0, userText.find('\n')));
    session.title = utf8::truncate(firstLine.empty() ? "Untitled" : firstLine, 60);
  }
  session.model = model.str();
  session.agent = agentName;
  listener.onUserMessage(session.messages.back());

  AgentRunOptions options;
  options.model = model.model;
  options.root = root_;
  options.maxSteps = config_.maxSteps;
  options.runner = sandbox_.get();
  options.vision = vision;
  options.checkpoint = [this](const Session& s) {
    try {
      sessions_.save(s);
    } catch (const std::exception&) {
      // Persistence problems must never abort a run.
    }
  };
  options.checkpoint(session);
  if (followUps)
    options.pendingInput = [&] {
      std::vector<Message> messages;
      for (auto& input : followUps()) messages.push_back(userMessage(input.text, std::move(input.attachments), vision));
      return messages;
    };

  AgentOutcome outcome;
  try {
    options.systemPrompt = systemPrompt(agentName);
    permissions_.setRules(rulesFor(agentName, model));
    auto client = clientFor(model);
    const AgentConfig* agentConfig = config_.findAgent(agentName);
    if (agentConfig && agentConfig->mode == "orchestrate") {
      OrchestratorOptions o;
      o.model = options.model;
      o.systemPrompt = options.systemPrompt;
      o.root = root_;
      o.maxSteps = options.maxSteps;
      o.runner = options.runner;
      o.vision = options.vision;
      o.config = config_.orchestrate;
      o.checkpoint = options.checkpoint;
      Orchestrator orchestrator(*client, tools_, permissions_, todos_);
      outcome = orchestrator.run(session, o, listener, cancel);
    } else {
      Agent agent(*client, tools_, permissions_, todos_);
      outcome = agent.run(session, options, listener, cancel);
    }
  } catch (const std::exception& e) {
    outcome.status = AgentOutcome::Status::Failed;
    outcome.error = e.what();
  }
  session.updatedMs = nowMs();
  options.checkpoint(session);
  return outcome;
}

AgentOutcome Engine::compact(Session& session, const ModelRef& model, StreamListener& listener, const CancelToken& cancel) {
  AgentOutcome outcome;
  try {
    auto client = clientFor(model);
    ChatRequest request;
    request.model = model.model;
    request.messages.push_back(Message{Role::System, "You summarise coding sessions so that work can continue in a fresh context.", {}, {}, {}, {}});
    // Flatten the history to plain text so no tool schema is required.
    std::string transcript;
    for (const auto& m : session.messages) {
      transcript += "[" + std::string(roleName(m.role)) + "]\n";
      if (!m.content.empty()) transcript += utf8::sanitize(m.content.substr(0, 6000)) + "\n";
      for (const auto& c : m.toolCalls) transcript += "(called tool " + c.name + " with " + utf8::sanitize(c.arguments.substr(0, 500)) + ")\n";
      transcript += "\n";
    }
    request.messages.push_back(Message{Role::User,
                                       "Here is the conversation so far:\n\n" + transcript +
                                           "\nWrite a detailed summary for continuing this work: the goal, what was done, "
                                           "which files were touched and how, decisions made, and what remains to do.",
                                       {}, {}, {}, {}});
    ChatResult result = client->chat(request, listener, cancel);
    if (str::trim(result.message.content).empty()) throw LlmError("the model returned an empty summary");
    Message question;
    question.role = Role::User;
    question.content = "Summarise our session so far so we can continue with a fresh context.";
    question.meta = Json::object().set("display", "Conversation compacted");
    Message summary;
    summary.role = Role::Assistant;
    summary.content = result.message.content;
    session.messages = {question, summary};
    if (result.hasUsage) session.lastUsage = result.usage;
    session.lastUsage.promptTokens = 0;
    session.lastUsage.totalTokens = session.lastUsage.completionTokens;
    session.updatedMs = nowMs();
    sessions_.save(session);
  } catch (const CancelledError&) {
    outcome.status = AgentOutcome::Status::Cancelled;
  } catch (const std::exception& e) {
    outcome.status = cancel.cancelled() ? AgentOutcome::Status::Cancelled : AgentOutcome::Status::Failed;
    outcome.error = e.what();
  }
  return outcome;
}

std::vector<std::string> Engine::fetchModels(const ProviderConfig& provider, const CancelToken& cancel) const {
  return clientFactory_(provider)->listModels(cancel);
}

void Engine::saveProvider(const std::string& id, const std::string& baseUrl, const std::string& apiKey) {
  if (id.empty() || id.find('/') != std::string::npos || id.find(' ') != std::string::npos)
    throw std::runtime_error("provider id must be a single word without '/'");
  Url::parse(baseUrl);  // validate
  Json saved = ConfigLoader::readFile(paths_.savedProviders());
  if (!saved.isObject()) saved = Json::object();
  Json providers = saved["provider"].isObject() ? saved["provider"] : Json::object();
  Json entry = providers[id].isObject() ? providers[id] : Json::object();
  entry.set("baseUrl", baseUrl);
  if (apiKey.empty()) entry.erase("apiKey");
  else entry.set("apiKey", apiKey);
  providers.set(id, entry);
  saved.set("provider", providers);
  std::error_code ec;
  fs::create_directories(paths_.dataDir, ec);
  ::chmod(paths_.dataDir.c_str(), 0700);
  fsutil::writeFileAtomic(paths_.savedProviders(), saved.dump(2), 0600);
  ::chmod(paths_.savedProviders().c_str(), 0600);
  reloadConfig();
}

Json Engine::loadState() const {
  try {
    Json j = ConfigLoader::readFile(paths_.stateFile());
    return j.isObject() ? j : Json::object();
  } catch (const std::exception&) {
    return Json::object();
  }
}

void Engine::saveState(const Json& state) const {
  try {
    fsutil::writeFileAtomic(paths_.stateFile(), state.dump(2), 0600);
  } catch (const std::exception&) {
  }
}

}  // namespace hermit
