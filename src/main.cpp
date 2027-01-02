// hermit: a private, terminal-based coding agent for OpenAI-compatible
// endpoints.
#include <signal.h>
#include <unistd.h>

#include <optional>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iostream>

#include "app/engine.hpp"
#include "remote/remote.hpp"
#include "tui/app.hpp"

using namespace hermit;

namespace {

const char* kUsage = R"(hermit )" HERMIT_VERSION R"( - a private coding agent for OpenAI-compatible endpoints

Usage:
  hermit [options]                 start the terminal UI
  hermit run [options] <prompt>    run one prompt without the UI, print the answer
  hermit remote [options]          serve the web UI instead (remote control from a browser)
  hermit models                    list models of the configured endpoints
  hermit mcp                       connect the configured MCP servers and list their tools
  hermit sandbox build             build the default sandbox image (hermit-sandbox:latest)
  hermit sandbox shell             open an interactive shell in a sandbox like the agent's

Options:
  -m, --model <provider/model>     model to use
      --agent <name>               agent to use (default: build)
  -c, --continue                   continue the most recent session of this directory
  -s, --session <id>               continue a specific session
  -C, --cwd <dir>                  project directory (default: current directory)
      --incognito                  do not save the session or its prompts (in the UIs: /incognito)
      --yes                        (run) approve permission requests that would ask
      --sandbox / --no-sandbox     run commands in a container (overrides config "sandbox")
      --network / --no-network     give the sandbox network access (default: none)
      --bind <address>             (remote) address to listen on (default: 0.0.0.0)
      --port <port>                (remote) port to listen on (default: 9500)
      --no-auth                    (remote) do not ask for the access token
  -v, --version                    print the version
  -h, --help                       show this help

Configuration: ~/.config/hermit/hermit.json and ./hermit.json  (see README.md)
hermit only ever connects to the endpoints you configure. No telemetry.
)";

CancelToken* g_cancel = nullptr;
void onInterrupt(int) {
  if (g_cancel) g_cancel->cancel();
}

// Prints a run to stdout/stderr for `hermit run`.
class HeadlessListener : public AgentListener {
 public:
  void onTextDelta(std::string_view text) override {
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fflush(stdout);
    midLine_ = !text.empty() && text.back() != '\n';
  }
  void onReasoningDelta(std::string_view) override {}
  void onToolStart(const ToolCall& call, const std::string& summary) override {
    breakLine();
    std::fprintf(stderr, "%s %s %s\n", tui::toolIcon(call.name).c_str(), call.name.c_str(),
                 str::replaceAll(str::sanitizeForDisplay(summary), "\n", " ").c_str());
  }
  void onToolEnd(const ToolCall& call, const ToolResult& result) override {
    if (result.isError)
      std::fprintf(stderr, "  ! %s: %s\n", call.name.c_str(),
                   utf8::truncate(str::replaceAll(str::sanitizeForDisplay(result.output), "\n", " "), 200).c_str());
  }
  void onNotice(const std::string& text) override {
    breakLine();
    std::fprintf(stderr, "hermit: %s\n", str::sanitizeForDisplay(text).c_str());
  }
  void breakLine() {
    if (midLine_) std::fputc('\n', stdout);
    std::fflush(stdout);
    midLine_ = false;
  }

 private:
  bool midLine_ = false;
};

class FixedPrompter : public PermissionPrompter {
 public:
  explicit FixedPrompter(bool approve) : approve_(approve) {}
  Reply ask(const PermissionRequest& request) override {
    std::fprintf(stderr, "  ? %s: %s -> %s\n", request.permission.c_str(), str::sanitizeForDisplay(request.title).c_str(),
                 approve_ ? "approved (--yes)" : "rejected (use --yes to approve)");
    return approve_ ? Reply::Once : Reply::Reject;
  }

 private:
  bool approve_;
};

ModelRef resolveModel(const Engine& engine, const std::string& requested, const CancelToken& cancel) {
  const Config& cfg = engine.config();
  for (const std::string& candidate : {requested, cfg.model, engine.loadState()["model"].asString()}) {
    ModelRef ref = ModelRef::parse(candidate);
    if (ref.valid() && cfg.findProvider(ref.provider)) return ref;
  }
  for (const auto& p : cfg.providers)
    if (!p.models.empty()) return ModelRef{p.id, p.models.front().id};
  for (const auto& p : cfg.providers) {
    try {
      auto models = engine.fetchModels(p, cancel);
      if (!models.empty()) return ModelRef{p.id, models.front()};
    } catch (const std::exception&) {
    }
  }
  return ModelRef{};
}

int runRemote(Engine& engine, remote::RemoteOptions options) {
  CancelToken stop;
  g_cancel = &stop;
  ::signal(SIGINT, onInterrupt);
  ::signal(SIGTERM, onInterrupt);
  ::signal(SIGPIPE, SIG_IGN);
  remote::RemoteApp app(engine, std::move(options));
  const int rc = app.serve(stop);
  g_cancel = nullptr;
  return rc;
}

int runHeadless(Engine& engine, const tui::AppOptions& options, bool approve) {
  CancelToken cancel;
  g_cancel = &cancel;
  ::signal(SIGINT, onInterrupt);
  ::signal(SIGTERM, onInterrupt);
  ::signal(SIGPIPE, SIG_IGN);

  const ModelRef model = resolveModel(engine, options.model, cancel);
  if (!model.valid()) {
    std::fprintf(stderr, "hermit: no model available. Configure a provider in %s or run the UI and use /connect.\n",
                 engine.paths().globalConfig().c_str());
    return 2;
  }
  std::string agent = options.agent.empty() ? engine.config().agents.front().name : options.agent;
  if (!engine.config().findAgent(agent)) {
    std::fprintf(stderr, "hermit: unknown agent '%s'\n", agent.c_str());
    return 2;
  }
  Session session = Session::create(engine.root().string());
  session.incognito = options.incognito;
  if (!options.resumeSessionId.empty()) {
    auto loaded = engine.sessions().load(options.resumeSessionId);
    if (!loaded) {
      std::fprintf(stderr, "hermit: session not found: %s\n", options.resumeSessionId.c_str());
      return 2;
    }
    session = std::move(*loaded);
  } else if (options.continueLast) {
    auto list = engine.sessions().list(engine.root().string());
    if (!list.empty())
      if (auto loaded = engine.sessions().load(list.front().id)) session = std::move(*loaded);
  }
  if (!engine.config().mcp.empty()) {
    engine.startMcp();
    engine.mcp().wait();
    for (const auto& status : engine.mcp().statuses())
      if (status.state == McpServerStatus::State::Failed)
        std::fprintf(stderr, "hermit: warning: MCP server %s failed: %s\n", status.id.c_str(), str::sanitizeForDisplay(status.detail).c_str());
  }
  FixedPrompter prompter(approve);
  engine.permissions().setPrompter(&prompter);
  HeadlessListener listener;
  AgentOutcome outcome = engine.run(session, options.initialPrompt, agent, model, listener, cancel);
  listener.breakLine();
  engine.permissions().setPrompter(nullptr);
  g_cancel = nullptr;
  switch (outcome.status) {
    case AgentOutcome::Status::Completed: return 0;
    case AgentOutcome::Status::Cancelled:
      std::fprintf(stderr, "hermit: interrupted\n");
      return 130;
    default:
      std::fprintf(stderr, "hermit: %s\n", outcome.error.c_str());
      return 1;
  }
}

const char* stateName(McpServerStatus::State state) {
  switch (state) {
    case McpServerStatus::State::Disabled: return "disabled";
    case McpServerStatus::State::Connecting: return "connecting";
    case McpServerStatus::State::Connected: return "connected";
    case McpServerStatus::State::Failed: return "FAILED";
  }
  return "";
}

int listMcp(Engine& engine) {
  if (engine.config().mcp.empty()) {
    std::fprintf(stderr, "hermit: no MCP servers configured (add \"mcp\" to %s)\n", engine.paths().globalConfig().c_str());
    return 2;
  }
  engine.startMcp();
  engine.mcp().wait();
  int rc = 0;
  for (const auto& status : engine.mcp().statuses()) {
    std::printf("%s (%s): %s%s%s\n", status.id.c_str(), status.remote ? "remote" : "local", stateName(status.state),
                status.detail.empty() ? "" : " - ", str::sanitizeForDisplay(status.detail).c_str());
    for (const auto& tool : status.tools) std::printf("  %s\n", tool.c_str());
    if (status.state == McpServerStatus::State::Failed) rc = 1;
  }
  return rc;
}

void printSandboxLine(const Engine& engine) {
  if (!engine.config().sandbox.enabled) return;
  const SandboxConfig& sb = engine.config().sandbox;
  std::fprintf(stderr, "hermit: sandbox: %s (%s), network %s\n", sb.image.c_str(), sb.runtime.c_str(), sb.network ? "on" : "off");
}

int sandboxCommand(Engine& engine, const std::vector<std::string>& args) {
  const std::string sub = args.empty() ? "" : args.front();
  SandboxConfig sb = engine.config().sandbox;
  if (sub == "build") {
    std::fprintf(stderr, "hermit: building %s with %s (this takes a while the first time)\n", sb.image.c_str(), sb.runtime.c_str());
    try {
      const int rc = buildSandboxImage(sb);
      if (rc != 0) std::fprintf(stderr, "hermit: %s build failed (exit %d)\n", sb.runtime.c_str(), rc);
      return rc == 0 ? 0 : 1;
    } catch (const std::exception& e) {
      std::fprintf(stderr, "hermit: %s\n", e.what());
      return 1;
    }
  }
  if (sub == "shell") {
    ContainerSandbox box(sb, engine.root());
    std::vector<std::string> argv = box.startArgv(::getuid(), ::getgid());
    // Same container settings, but interactive and removed on exit.
    std::replace(argv.begin(), argv.end(), std::string("--detach"), std::string("--interactive"));
    argv.insert(argv.begin() + 2, "--tty");
    argv.resize(argv.size() - 2);  // drop "sleep infinity"
    argv.push_back("/bin/bash");
    printSandboxLine(engine);
    std::vector<char*> cargv;
    for (auto& a : argv) cargv.push_back(a.data());
    cargv.push_back(nullptr);
    ::execvp(cargv[0], cargv.data());
    std::perror(("hermit: " + sb.runtime).c_str());
    return 127;
  }
  if (sub == "dockerfile") {
    std::fputs(defaultSandboxDockerfile(), stdout);
    return 0;
  }
  std::fprintf(stderr, "hermit: usage: hermit sandbox build | shell | dockerfile\n");
  return 2;
}

int listModels(Engine& engine) {
  if (engine.config().providers.empty()) {
    std::fprintf(stderr, "hermit: no providers configured (%s)\n", engine.paths().globalConfig().c_str());
    return 2;
  }
  int rc = 0;
  for (const auto& p : engine.config().providers) {
    std::vector<std::string> ids;
    for (const auto& m : p.models) ids.push_back(m.id);
    try {
      for (const auto& id : engine.fetchModels(p, CancelToken()))
        if (std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
    } catch (const std::exception& e) {
      std::fprintf(stderr, "hermit: %s: %s\n", p.id.c_str(), e.what());
      rc = 1;
    }
    for (const auto& id : ids) std::printf("%s/%s\n", p.id.c_str(), id.c_str());
  }
  return rc;
}

}  // namespace

int main(int argc, char** argv) {
  tui::AppOptions options;
  std::string mode = "tui", cwd;
  bool approve = false;
  remote::RemoteOptions remoteOptions;
  std::optional<bool> sandbox, network;
  std::vector<std::string> positional;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    auto value = [&](const char* name) -> std::string {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "hermit: %s needs a value\n", name);
        std::exit(2);
      }
      return argv[++i];
    };
    if (arg == "-h" || arg == "--help") {
      std::fputs(kUsage, stdout);
      return 0;
    } else if (arg == "-v" || arg == "--version") {
      std::puts("hermit " HERMIT_VERSION);
      return 0;
    } else if (arg == "-m" || arg == "--model") {
      options.model = value("--model");
    } else if (arg == "--agent") {
      options.agent = value("--agent");
    } else if (arg == "-c" || arg == "--continue") {
      options.continueLast = true;
    } else if (arg == "-s" || arg == "--session") {
      options.resumeSessionId = value("--session");
    } else if (arg == "-C" || arg == "--cwd") {
      cwd = value("--cwd");
    } else if (arg == "--incognito") {
      options.incognito = true;
    } else if (arg == "--yes") {
      approve = true;
    } else if (arg == "--sandbox" || arg == "--no-sandbox") {
      sandbox = arg == "--sandbox";
    } else if (arg == "--network" || arg == "--no-network") {
      network = arg == "--network";
    } else if (arg == "--bind") {
      remoteOptions.bind = value("--bind");
    } else if (arg == "--port") {
      const std::string text = value("--port");
      char* end = nullptr;
      const long port = std::strtol(text.c_str(), &end, 10);
      if (text.empty() || *end != '\0' || port < 1 || port > 65535) {
        std::fprintf(stderr, "hermit: --port needs a number between 1 and 65535\n");
        return 2;
      }
      remoteOptions.port = static_cast<int>(port);
    } else if (arg == "--no-auth") {
      remoteOptions.noAuth = true;
    } else if (arg == "--") {
      for (++i; i < argc; ++i) positional.emplace_back(argv[i]);
    } else if (arg.size() > 1 && arg[0] == '-') {
      std::fprintf(stderr, "hermit: unknown option %s (see --help)\n", arg.c_str());
      return 2;
    } else if (positional.empty() && mode == "tui" && (arg == "run" || arg == "models" || arg == "mcp" || arg == "sandbox" || arg == "remote" || arg == "remote-control")) {
      mode = arg == "remote-control" ? "remote" : arg;
    } else {
      positional.push_back(arg);
    }
  }

  if (options.incognito && (options.continueLast || !options.resumeSessionId.empty())) {
    std::fprintf(stderr, "hermit: --incognito starts a session that is not saved; it cannot continue a saved one "
                         "(open it and use /incognito to take it off the disk)\n");
    return 2;
  }
  try {
    std::error_code ec;
    fs::path root = cwd.empty() ? fs::current_path(ec) : fsutil::expandHome(cwd);
    if (ec || !fs::is_directory(root, ec)) {
      std::fprintf(stderr, "hermit: not a directory: %s\n", root.c_str());
      return 2;
    }
    root = fsutil::normalize(root);
    const Paths paths = Paths::detect();
    Engine engine(ConfigLoader::load(paths, root), paths, root);
    if (sandbox || network) engine.setSandboxOverrides(sandbox, network);

    if (mode == "sandbox") return sandboxCommand(engine, positional);
    if (mode == "models") return listModels(engine);
    if (mode == "mcp") return listMcp(engine);
    for (const auto& p : positional) options.initialPrompt += (options.initialPrompt.empty() ? "" : " ") + p;
    if (mode == "run") {
      if (options.initialPrompt.empty() && !::isatty(STDIN_FILENO)) {
        std::string line;
        while (std::getline(std::cin, line)) options.initialPrompt += line + "\n";
      }
      if (str::trim(options.initialPrompt).empty()) {
        std::fprintf(stderr, "hermit: run needs a prompt\n");
        return 2;
      }
      for (const auto& w : engine.config().warnings) std::fprintf(stderr, "hermit: warning: %s\n", w.c_str());
      printSandboxLine(engine);
      return runHeadless(engine, options, approve);
    }
    if (mode == "remote") {
      remoteOptions.resumeSessionId = options.resumeSessionId;
      remoteOptions.continueLast = options.continueLast;
      remoteOptions.initialPrompt = options.initialPrompt;
      remoteOptions.model = options.model;
      remoteOptions.agent = options.agent;
      remoteOptions.incognito = options.incognito;
      return runRemote(engine, std::move(remoteOptions));
    }
    if (!tui::Terminal::interactive()) {
      std::fprintf(stderr, "hermit: the UI needs a terminal. Use `hermit run \"prompt\"` for non-interactive use.\n");
      return 2;
    }
    tui::App app(engine, options);
    return app.run();
  } catch (const std::exception& e) {
    std::fprintf(stderr, "hermit: %s\n", e.what());
    return 1;
  }
}
