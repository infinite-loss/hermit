// Facade that wires configuration, the LLM client, tools, permissions and
// session storage together. Both the TUI and the headless runner use it.
#pragma once

#include <functional>
#include <memory>
#include <optional>

#include "agent/agent.hpp"
#include "config/config.hpp"
#include "mcp/manager.hpp"
#include "net/transport.hpp"
#include "permission/permission.hpp"
#include "session/session.hpp"
#include "tools/jobs.hpp"
#include "tools/tool.hpp"

namespace hermit {

// A message from the user: the text as typed plus attached images.
struct UserInput {
  std::string text;
  std::vector<ImagePart> attachments;
};

class Engine {
 public:
  // Hands over what the user sent since it was last asked (see Engine::run).
  using InputSource = std::function<std::vector<UserInput>()>;
  // True while such a message waits that the user wants read at once (see Engine::run).
  using InputSignal = std::function<bool()>;
  // Factory for LLM clients; replaceable in tests.
  using ClientFactory = std::function<std::unique_ptr<LlmClient>(const ProviderConfig&)>;

  Engine(Config config, Paths paths, fs::path root);

  void setClientFactory(ClientFactory factory) { clientFactory_ = std::move(factory); }
  // Command line overrides of sandbox.enabled / sandbox.network.
  void setSandboxOverrides(std::optional<bool> enabled, std::optional<bool> network);
  // The container commands run in, or nullptr when they run on the host.
  ContainerSandbox* sandbox() { return sandbox_.get(); }
  // Starts the sandbox container now instead of at the first command (throws SandboxError).
  void warmSandbox();
  void reloadConfig();  // re-reads config files; throws on invalid config

  const Config& config() const { return config_; }
  const Paths& paths() const { return paths_; }
  const fs::path& root() const { return root_; }
  ToolRegistry& tools() { return tools_; }
  PermissionService& permissions() { return permissions_; }
  TodoList& todos() { return todos_; }
  // Commands the model started in the background. They belong to the open
  // session: stop them (stopAll) when another one is opened.
  BackgroundJobs& jobs() { return jobs_; }
  McpManager& mcp() { return mcp_; }
  // Starts connecting the configured MCP servers in the background.
  void startMcp();
  const SessionStore& sessions() const { return sessions_; }
  // Incognito: nothing of the session is kept on disk. Switching it on removes
  // what was saved of the session so far, switching it off saves it again.
  // Throws when the saved session cannot be removed (it then stays as it was).
  void setIncognito(Session& session, bool on);
  // The prompts of a session as the user typed them, for taking them out of
  // the saved prompt history when the session becomes incognito.
  static std::vector<std::string> promptsOf(const Session& session);

  // defaults < config < agent < model
  Ruleset rulesFor(const std::string& agentName, const ModelRef& model) const;
  std::string systemPrompt(const std::string& agentName) const;
  // Text about the user interface in use, added to the system prompt ("" = the terminal).
  void setInterfaceNote(std::string note) { interfaceNote_ = std::move(note); }
  // Appends the contents of @mentioned files to a prompt. Mentioned images
  // go to `images` when it is given (vision models), and are skipped otherwise.
  std::string expandMentions(const std::string& text, std::vector<ImagePart>* images = nullptr) const;
  // Whether the model is configured with "vision": true.
  bool supportsImages(const ModelRef& model) const;

  // Appends the user message and runs the agent loop to completion. `attachments`
  // are images that come with the message (dropped for models without vision).
  // `followUps` is asked between the steps of the run for messages the user sent
  // in the meantime; the model gets them with its next request instead of after
  // the run. While `sendNow` is true, a command the model waits for is moved
  // to the background so that the step ends and the messages are taken. The
  // orchestrate agent does not ask: its sub-agents have fixed jobs.
  AgentOutcome run(Session& session, const std::string& userText, const std::string& agentName, const ModelRef& model,
                   AgentListener& listener, const CancelToken& cancel, std::vector<ImagePart> attachments = {},
                   const InputSource& followUps = nullptr, const InputSignal& sendNow = nullptr);
  // Replaces the history with a model-written summary. Runs do this by
  // themselves when the context fills up (config "compaction").
  AgentOutcome compact(Session& session, const ModelRef& model, const CancelToken& cancel);
  // The configured context size of the model in tokens, 0 if unknown.
  std::int64_t contextWindow(const ModelRef& model) const;
  // Takes the provider by value semantics so it can run on a background thread.
  std::vector<std::string> fetchModels(const ProviderConfig& provider, const CancelToken& cancel) const;

  // Persists a provider added interactively (data dir, mode 0600).
  void saveProvider(const std::string& id, const std::string& baseUrl, const std::string& apiKey);
  Json loadState() const;
  void saveState(const Json& state) const;

 private:
  std::unique_ptr<LlmClient> clientFor(const ModelRef& model) const;
  Message userMessage(const std::string& text, std::vector<ImagePart> attachments, bool vision) const;
  void applySandboxConfig();

  Config config_;
  Paths paths_;
  fs::path root_;
  ToolRegistry tools_;
  PermissionService permissions_;
  TodoList todos_;
  SessionStore sessions_;
  ClientFactory clientFactory_;
  std::string interfaceNote_;
  bool mcpStarted_ = false;
  std::optional<bool> sandboxEnabled_, sandboxNetwork_;
  std::unique_ptr<ContainerSandbox> sandbox_;
  BackgroundJobs jobs_;  // after the sandbox its commands may run in: stops first
  McpManager mcp_;  // last: stops before the registry it feeds goes away
};

}  // namespace hermit
