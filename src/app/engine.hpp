// Facade that wires configuration, the LLM client, tools, permissions and
// session storage together. Both the TUI and the headless runner use it.
#pragma once

#include <functional>
#include <memory>

#include "agent/agent.hpp"
#include "config/config.hpp"
#include "mcp/manager.hpp"
#include "net/transport.hpp"
#include "permission/permission.hpp"
#include "session/session.hpp"
#include "tools/tool.hpp"

namespace hermit {

class Engine {
 public:
  // Factory for LLM clients; replaceable in tests.
  using ClientFactory = std::function<std::unique_ptr<LlmClient>(const ProviderConfig&)>;

  Engine(Config config, Paths paths, fs::path root);

  void setClientFactory(ClientFactory factory) { clientFactory_ = std::move(factory); }
  void reloadConfig();  // re-reads config files; throws on invalid config

  const Config& config() const { return config_; }
  const Paths& paths() const { return paths_; }
  const fs::path& root() const { return root_; }
  ToolRegistry& tools() { return tools_; }
  PermissionService& permissions() { return permissions_; }
  TodoList& todos() { return todos_; }
  McpManager& mcp() { return mcp_; }
  // Starts connecting the configured MCP servers in the background.
  void startMcp();
  const SessionStore& sessions() const { return sessions_; }

  // defaults < config < agent < model
  Ruleset rulesFor(const std::string& agentName, const ModelRef& model) const;
  std::string systemPrompt(const std::string& agentName) const;
  // Appends the contents of @mentioned files to a prompt.
  std::string expandMentions(const std::string& text) const;

  // Appends the user message and runs the agent loop to completion.
  AgentOutcome run(Session& session, const std::string& userText, const std::string& agentName, const ModelRef& model,
                   AgentListener& listener, const CancelToken& cancel);
  // Replaces the history with a model-written summary.
  AgentOutcome compact(Session& session, const ModelRef& model, StreamListener& listener, const CancelToken& cancel);
  // Takes the provider by value semantics so it can run on a background thread.
  std::vector<std::string> fetchModels(const ProviderConfig& provider, const CancelToken& cancel) const;

  // Persists a provider added interactively (data dir, mode 0600).
  void saveProvider(const std::string& id, const std::string& baseUrl, const std::string& apiKey);
  Json loadState() const;
  void saveState(const Json& state) const;

 private:
  std::unique_ptr<LlmClient> clientFor(const ModelRef& model) const;

  Config config_;
  Paths paths_;
  fs::path root_;
  ToolRegistry tools_;
  PermissionService permissions_;
  TodoList todos_;
  SessionStore sessions_;
  ClientFactory clientFactory_;
  bool mcpStarted_ = false;
  McpManager mcp_;  // last: stops before the registry it feeds goes away
};

}  // namespace hermit
