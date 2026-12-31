// Layered configuration: built-in defaults < saved providers (/connect) <
// global hermit.json < project hermit.json. Files are JSON with comments.
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "core/json.hpp"
#include "core/util.hpp"
#include "sandbox/sandbox.hpp"

namespace hermit {

struct ModelConfig {
  std::string id;
  std::string name;
  std::int64_t contextWindow = 0;
  bool vision = false;  // accepts image input
  Json permission;  // per-model permission overrides
};

struct ProviderConfig {
  std::string id;
  std::string name;
  std::string baseUrl;  // e.g. http://localhost:11434/v1
  std::string apiKey;   // optional; resolved from {env:VAR} / {file:path}
  std::vector<std::pair<std::string, std::string>> headers;
  std::vector<ModelConfig> models;
  bool tlsVerify = true;
  std::string caFile;
  int timeoutSeconds = 600;
  bool includeUsage = true;  // send stream_options.include_usage
  // Field that carries the model's earlier reasoning back to the endpoint on
  // assistant messages ("" = do not send it). Chat templates of reasoning models
  // render it, so the model keeps its train of thought across tool calls.
  std::string reasoningField = "reasoning_content";
  // Most images sent in one request; older ones are replaced by a note.
  // Endpoints reject requests with more than they allow (vLLM:
  // --limit-mm-per-prompt). 0 = no limit.
  int maxImages = 8;
  Json options;              // extra fields merged into every request body

  const ModelConfig* findModel(std::string_view id) const;
};

struct AgentConfig {
  std::string name;
  std::string description;
  std::string prompt;  // appended to the system prompt
  std::string model;   // optional "provider/model" override
  std::string mode;    // "" (normal agent loop) or "orchestrate"
  Json permission;
};

// The plan -> implement -> verify -> review pipeline of "orchestrate" agents.
struct OrchestrateConfig {
  std::string verify;           // build/test command; empty: the planner proposes one
  bool review = true;           // run the reviewer after each step
  int maxAttempts = 2;          // fresh attempts per step (rollback in between)
  int maxRevisions = 2;         // review/verify feedback rounds per attempt
  int verifyTimeoutSeconds = 900;
  int maxPlanSteps = 6;
};

// What happens when the context window of the model fills up.
struct CompactionConfig {
  bool automatic = true;   // "auto": summarise the older history during a run
  double threshold = 0.8;  // share of the model's contextWindow at which that happens
};

struct McpServerConfig {
  std::string id;
  bool remote = false;                // false: local subprocess (stdio)
  std::vector<std::string> command;   // local
  std::vector<std::pair<std::string, std::string>> environment;
  std::string url;                    // remote (Streamable HTTP)
  std::vector<std::pair<std::string, std::string>> headers;
  bool tlsVerify = true;
  std::string caFile;
  bool enabled = true;
  int timeoutSeconds = 60;
};

// The web interface of `hermit remote`.
struct RemoteConfig {
  std::string bind = "0.0.0.0";
  int port = 9500;
  bool auth = true;   // false: anyone who can reach the port controls the agent
  std::string token;  // access token; empty: generated once and kept in the data directory
  std::vector<std::string> allowedHosts;  // extra Host names accepted when auth is off
};

struct Config {
  std::string model;  // "provider/model"
  std::string theme = "hermit";
  bool mouse = true;
  int maxSteps = 500;
  Json permission;
  std::vector<std::string> instructions;  // extra rule files
  std::vector<ProviderConfig> providers;
  std::vector<AgentConfig> agents;
  std::vector<McpServerConfig> mcp;
  SandboxConfig sandbox;
  OrchestrateConfig orchestrate;
  CompactionConfig compaction;
  RemoteConfig remote;
  std::vector<std::string> warnings;

  const ProviderConfig* findProvider(std::string_view id) const;
  const AgentConfig* findAgent(std::string_view name) const;
};

// "provider/model" -> {provider, model}. Model ids may contain slashes.
struct ModelRef {
  std::string provider;
  std::string model;
  bool valid() const { return !provider.empty() && !model.empty(); }
  std::string str() const { return provider + "/" + model; }
  static ModelRef parse(std::string_view text);
};

struct Paths {
  fs::path configDir;  // ~/.config/hermit
  fs::path dataDir;    // ~/.local/share/hermit
  static Paths detect();
  fs::path globalConfig() const { return configDir / "hermit.json"; }
  fs::path savedProviders() const { return dataDir / "providers.json"; }
  fs::path stateFile() const { return dataDir / "state.json"; }
  fs::path sessionsDir() const { return dataDir / "sessions"; }
  fs::path artifactsDir() const { return dataDir / "artifacts"; }
  fs::path remoteToken() const { return dataDir / "remote-token"; }
};

class ConfigLoader {
 public:
  // Objects merge recursively; everything else is replaced by the overlay.
  static Json merge(const Json& base, const Json& overlay);
  static Json defaults();
  // Validates and converts merged JSON; throws std::runtime_error with a
  // readable message on invalid input.
  static Config fromJson(const Json& json);
  // Reads one config file (JSON with comments). Missing file -> null.
  static Json readFile(const fs::path& path);
  static Config load(const Paths& paths, const fs::path& projectDir);
  // "{env:NAME}" and "{file:path}" indirections for secrets.
  static std::string resolveSecret(std::string_view value);
};

}  // namespace hermit
