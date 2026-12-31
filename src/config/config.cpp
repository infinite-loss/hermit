#include "config/config.hpp"

#include <algorithm>
#include <cstdlib>

#include "net/url.hpp"
#include "permission/permission.hpp"

namespace hermit {

const ModelConfig* ProviderConfig::findModel(std::string_view modelId) const {
  for (const auto& m : models)
    if (m.id == modelId) return &m;
  return nullptr;
}

const ProviderConfig* Config::findProvider(std::string_view id) const {
  for (const auto& p : providers)
    if (p.id == id) return &p;
  return nullptr;
}

const AgentConfig* Config::findAgent(std::string_view name) const {
  for (const auto& a : agents)
    if (a.name == name) return &a;
  return nullptr;
}

ModelRef ModelRef::parse(std::string_view text) {
  ModelRef ref;
  auto slash = text.find('/');
  if (slash == std::string_view::npos) return ref;
  ref.provider = std::string(text.substr(0, slash));
  ref.model = std::string(text.substr(slash + 1));
  return ref;
}

Paths Paths::detect() {
  Paths p;
  auto envDir = [](const char* name, const fs::path& fallback) {
    const char* v = std::getenv(name);
    return (v && *v) ? fs::path(v) : fallback;
  };
  const fs::path home = fsutil::homeDir();
  p.configDir = envDir("XDG_CONFIG_HOME", home / ".config") / "hermit";
  p.dataDir = envDir("XDG_DATA_HOME", home / ".local" / "share") / "hermit";
  return p;
}

Json ConfigLoader::merge(const Json& base, const Json& overlay) {
  if (!base.isObject() || !overlay.isObject()) return overlay.isNull() ? base : overlay;
  Json out = base;
  for (const auto& [key, value] : overlay.members()) out.set(key, merge(base[key], value));
  return out;
}

Json ConfigLoader::defaults() {
  // Read-only planning agent, mirroring opencode's "plan" mode.
  static const char* text = R"JSON({
    "theme": "hermit",
    "agent": {
      "build": { "description": "Full access agent for development work" },
      "plan": {
        "description": "Read-only agent for analysis and planning",
        "permission": { "edit": "deny", "bash": "ask" },
        "prompt": "You are in PLAN mode. You must not modify files or change system state. Inspect, analyse and answer with a concrete plan; the user will switch to the build agent to apply it."
      },
      "orchestrate": {
        "description": "Plans the work, gives each step to a fresh implementer, verifies and reviews it (git repositories)",
        "mode": "orchestrate"
      }
    }
  })JSON";
  return Json::parse(text);
}

Json ConfigLoader::readFile(const fs::path& path) {
  std::error_code ec;
  if (!fs::exists(path, ec)) return Json();
  try {
    Json j = Json::parse(fsutil::readFile(path, 8u << 20), Json::ParseOptions{true, true, 100});
    if (!j.isObject()) throw JsonError("top level must be an object");
    return j;
  } catch (const std::exception& e) {
    throw std::runtime_error(path.string() + ": " + e.what());
  }
}

std::string ConfigLoader::resolveSecret(std::string_view value) {
  std::string v = str::trim(value);
  if (v.size() > 6 && v.rfind("{env:", 0) == 0 && v.back() == '}') {
    const char* env = std::getenv(v.substr(5, v.size() - 6).c_str());
    return env ? std::string(env) : std::string();
  }
  if (v.size() > 7 && v.rfind("{file:", 0) == 0 && v.back() == '}') {
    try {
      return str::trim(fsutil::readFile(fsutil::expandHome(v.substr(6, v.size() - 7)), 1 << 20));
    } catch (const std::exception&) {
      return {};
    }
  }
  return v;
}

Config ConfigLoader::fromJson(const Json& json) {
  Config cfg;
  cfg.model = json["model"].asString();
  cfg.theme = json["theme"].stringOr("hermit");
  cfg.mouse = json["mouse"].asBool(true);
  cfg.maxSteps = static_cast<int>(std::clamp<std::int64_t>(json["maxSteps"].asInt(500), 1, 10000));
  cfg.permission = json["permission"];
  Ruleset::fromJson(cfg.permission);  // validate early
  cfg.compaction.automatic = json["compaction"]["auto"].asBool(true);
  cfg.compaction.threshold = std::clamp(json["compaction"]["threshold"].asDouble(0.8), 0.2, 0.95);
  for (const auto& item : json["instructions"].items())
    if (item.isString()) cfg.instructions.push_back(item.asString());

  for (const auto& [id, p] : json["provider"].members()) {
    if (!p.isObject()) throw std::runtime_error("provider '" + id + "' must be an object");
    if (id.empty() || id.find('/') != std::string::npos) throw std::runtime_error("invalid provider id '" + id + "'");
    ProviderConfig pc;
    pc.id = id;
    pc.name = p["name"].stringOr(id);
    pc.baseUrl = p["baseUrl"].isString() ? p["baseUrl"].asString() : p["baseURL"].asString();
    if (pc.baseUrl.empty()) throw std::runtime_error("provider '" + id + "' needs a baseUrl");
    try {
      Url::parse(pc.baseUrl);
    } catch (const UrlError& e) {
      throw std::runtime_error("provider '" + id + "': " + e.what());
    }
    pc.apiKey = resolveSecret(p["apiKey"].asString());
    for (const auto& [name, value] : p["headers"].members())
      if (value.isString()) pc.headers.emplace_back(name, resolveSecret(value.asString()));
    pc.tlsVerify = p["tls"]["verify"].asBool(true);
    pc.caFile = fsutil::expandHome(p["tls"]["caFile"].asString()).string();
    pc.timeoutSeconds = static_cast<int>(std::clamp<std::int64_t>(p["timeoutSeconds"].asInt(600), 1, 86400));
    pc.includeUsage = p["includeUsage"].asBool(true);
    if (p.contains("reasoningField")) pc.reasoningField = p["reasoningField"].asString();
    pc.maxImages = static_cast<int>(std::clamp<std::int64_t>(p["maxImages"].asInt(8), 0, 10000));
    pc.options = p["options"];
    for (const auto& [modelId, m] : p["models"].members()) {
      ModelConfig mc;
      mc.id = modelId;
      mc.name = m["name"].stringOr(modelId);
      mc.contextWindow = m["contextWindow"].asInt(0);
      mc.vision = m["vision"].asBool(false);
      mc.permission = m["permission"];
      Ruleset::fromJson(mc.permission);
      pc.models.push_back(std::move(mc));
    }
    cfg.providers.push_back(std::move(pc));
  }

  for (const auto& [id, m] : json["mcp"].members()) {
    if (!m.isObject()) throw std::runtime_error("mcp server '" + id + "' must be an object");
    McpServerConfig mc;
    mc.id = id;
    const std::string type = m["type"].asString();
    if (!type.empty() && type != "local" && type != "remote")
      throw std::runtime_error("mcp server '" + id + "': type must be \"local\" or \"remote\"");
    mc.remote = type == "remote" || (type.empty() && m["url"].isString());
    mc.enabled = m["enabled"].asBool(true);
    mc.timeoutSeconds = static_cast<int>(std::clamp<std::int64_t>(m["timeoutSeconds"].asInt(60), 1, 3600));
    if (mc.remote) {
      mc.url = m["url"].asString();
      try {
        Url::parse(mc.url);
      } catch (const UrlError& e) {
        throw std::runtime_error("mcp server '" + id + "': " + e.what());
      }
      for (const auto& [name, value] : m["headers"].members())
        if (value.isString()) mc.headers.emplace_back(name, resolveSecret(value.asString()));
      mc.tlsVerify = m["tls"]["verify"].asBool(true);
      mc.caFile = fsutil::expandHome(m["tls"]["caFile"].asString()).string();
    } else {
      if (m["command"].isString()) {
        mc.command = {"/bin/sh", "-c", m["command"].asString()};
      } else {
        for (const auto& part : m["command"].items())
          if (part.isString()) mc.command.push_back(part.asString());
      }
      if (mc.command.empty() || mc.command.front().empty())
        throw std::runtime_error("mcp server '" + id + "' needs a \"command\" (array of strings) or a \"url\"");
      for (const auto& [name, value] : m["environment"].members())
        if (value.isString()) mc.environment.emplace_back(name, resolveSecret(value.asString()));
    }
    cfg.mcp.push_back(std::move(mc));
  }

  if (const Json& sb = json["sandbox"]; !sb.isNull()) {
    if (sb.isBool()) {
      cfg.sandbox.enabled = sb.asBool();
    } else if (sb.isObject()) {
      cfg.sandbox.enabled = sb["enabled"].asBool(true);
      cfg.sandbox.runtime = sb["runtime"].stringOr("docker");
      cfg.sandbox.image = sb["image"].stringOr(cfg.sandbox.image);
      cfg.sandbox.network = sb["network"].asBool(false);
      for (const auto& [name, value] : sb["env"].members())
        if (value.isString()) cfg.sandbox.env.emplace_back(name, resolveSecret(value.asString()));
      for (const auto& arg : sb["extraArgs"].items())
        if (arg.isString()) cfg.sandbox.extraArgs.push_back(arg.asString());
      if (cfg.sandbox.runtime.empty() || cfg.sandbox.image.empty())
        throw std::runtime_error("sandbox: runtime and image must not be empty");
    } else {
      throw std::runtime_error("sandbox must be true, false or an object");
    }
  }

  for (const auto& [name, a] : json["agent"].members()) {
    if (!a.isObject()) throw std::runtime_error("agent '" + name + "' must be an object");
    if (a["disable"].asBool(false)) continue;
    AgentConfig ac;
    ac.name = name;
    ac.description = a["description"].asString();
    ac.prompt = a["prompt"].asString();
    ac.model = a["model"].asString();
    ac.mode = a["mode"].asString();
    if (!ac.mode.empty() && ac.mode != "orchestrate")
      throw std::runtime_error("agent '" + name + "': mode must be \"orchestrate\" or absent");
    ac.permission = a["permission"];
    Ruleset::fromJson(ac.permission);
    cfg.agents.push_back(std::move(ac));
  }
  if (cfg.agents.empty()) cfg.agents.push_back(AgentConfig{"build", "Default agent", "", "", "", Json()});

  if (const Json& o = json["orchestrate"]; o.isObject()) {
    auto clampInt = [&](const char* key, int fallback, int lo, int hi) {
      return static_cast<int>(std::clamp<std::int64_t>(o[key].asInt(fallback), lo, hi));
    };
    cfg.orchestrate.verify = o["verify"].asString();
    cfg.orchestrate.review = o["review"].asBool(true);
    cfg.orchestrate.maxAttempts = clampInt("maxAttempts", 2, 1, 10);
    cfg.orchestrate.maxRevisions = clampInt("maxRevisions", 2, 0, 10);
    cfg.orchestrate.verifyTimeoutSeconds = clampInt("verifyTimeoutSeconds", 900, 10, 86400);
    cfg.orchestrate.maxPlanSteps = clampInt("maxPlanSteps", 6, 1, 20);
  } else if (!o.isNull()) {
    throw std::runtime_error("orchestrate must be an object");
  }

  if (const Json& r = json["remote"]; r.isObject()) {
    cfg.remote.bind = r["bind"].stringOr(cfg.remote.bind);
    const std::int64_t port = r["port"].asInt(cfg.remote.port);
    if (port < 1 || port > 65535) throw std::runtime_error("remote: port must be between 1 and 65535");
    cfg.remote.port = static_cast<int>(port);
    cfg.remote.auth = r["auth"].asBool(true);
    cfg.remote.token = resolveSecret(r["token"].asString());
    if (r["token"].isString() && cfg.remote.token.size() < 8)
      throw std::runtime_error("remote: token must be at least 8 characters (check the {env:...} or {file:...} it refers to)");
    for (const auto& host : r["allowedHosts"].items())
      if (host.isString()) cfg.remote.allowedHosts.push_back(str::toLower(host.asString()));
  } else if (!r.isNull()) {
    throw std::runtime_error("remote must be an object");
  }
  return cfg;
}

Config ConfigLoader::load(const Paths& paths, const fs::path& projectDir) {
  Json merged = defaults();
  merged = merge(merged, readFile(paths.savedProviders()));
  if (const char* custom = std::getenv("HERMIT_CONFIG"); custom && *custom) {
    merged = merge(merged, readFile(fsutil::expandHome(custom)));
  } else {
    merged = merge(merged, readFile(paths.globalConfig()));
  }
  // A project file travels with a repository, so it is not allowed to decide
  // where your prompts and API keys are sent or which programs get started:
  // endpoints and MCP servers are only honoured from user-level configuration.
  Json project = readFile(projectDir / "hermit.json");
  const bool strippedProviders = project.erase("provider");
  const bool strippedMcp = project.erase("mcp");
  // Who may control the agent over the network is not for a repository to decide either.
  const bool strippedRemote = project.erase("remote");
  // A project may ask for the sandbox and pick its image, but must not be able
  // to switch it off, give it the network or add runtime arguments (mounts).
  bool strippedSandbox = false;
  if (project.isObject() && !project["sandbox"].isNull()) {
    const Json sb = project["sandbox"];
    const bool enable = sb.isBool() ? sb.asBool() : (sb.isObject() && sb["enabled"].asBool(true));
    Json kept = Json::object();
    if (enable) kept.set("enabled", true);
    if (sb.isObject() && sb["image"].isString()) kept.set("image", sb["image"].asString());
    for (const auto& [key, value] : sb.members()) {  // empty unless an object
      (void)value;
      if (key != "enabled" && key != "image") strippedSandbox = true;
    }
    if (!enable) strippedSandbox = true;
    project.erase("sandbox");
    if (!kept.members().empty()) project.set("sandbox", kept);
  }
  merged = merge(merged, project);
  Config cfg = fromJson(merged);
  if (strippedProviders)
    cfg.warnings.push_back("Ignored \"provider\" in project hermit.json; define endpoints in " + paths.globalConfig().string());
  if (strippedSandbox)
    cfg.warnings.push_back("Project hermit.json may only enable the sandbox and choose its image; other sandbox settings belong in " +
                           paths.globalConfig().string());
  if (strippedRemote)
    cfg.warnings.push_back("Ignored \"remote\" in project hermit.json; configure the web interface in " + paths.globalConfig().string());
  if (strippedMcp)
    cfg.warnings.push_back("Ignored \"mcp\" in project hermit.json; define MCP servers in " + paths.globalConfig().string());
  return cfg;
}

}  // namespace hermit
