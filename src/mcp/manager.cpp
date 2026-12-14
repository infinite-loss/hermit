#include "mcp/manager.hpp"

#include <algorithm>

namespace hermit {

namespace {

constexpr std::size_t kMaxResultBytes = 96 * 1024;

class McpTool : public Tool {
 public:
  McpTool(std::shared_ptr<McpClient> client, std::string server, std::string exposed, McpToolInfo info)
      : client_(std::move(client)), server_(std::move(server)), exposed_(std::move(exposed)), info_(std::move(info)) {}

  std::string name() const override { return exposed_; }
  std::string description() const override {
    std::string d = info_.description.empty() ? "Tool '" + info_.name + "'" : info_.description;
    if (d.size() > 4000) d = utf8::sanitize(d.substr(0, 4000));
    return d + " (MCP server: " + server_ + ")";
  }
  Json parameters() const override { return info_.inputSchema; }
  std::string summarize(const Json& args, const ToolContext&) const override {
    // Show the first string argument; it is usually the interesting one.
    for (const auto& [key, value] : args.members())
      if (value.isString() && !value.asString().empty()) return utf8::truncate(str::replaceAll(value.asString(), "\n", " "), 80);
    return {};
  }

  ToolResult execute(const Json& args, ToolContext& ctx) override {
    if (ctx.permissions) {
      PermissionRequest req;
      req.permission = exposed_;
      req.patterns = {"*"};
      req.title = "Call " + info_.name + " on MCP server " + server_;
      req.detail = args.dump(2);
      req.alwaysPatterns = {"*"};
      ctx.permissions->authorize(req);
    }
    McpCallResult result;
    try {
      result = client_->callTool(info_.name, args, ctx.cancel);
    } catch (const McpError& e) {
      throw ToolError(std::string("MCP server '") + server_ + "': " + e.what());
    }
    ToolResult out;
    out.title = summarize(args, ctx);
    out.isError = result.isError;
    out.output = utf8::sanitize(result.text);
    if (ctx.vision) out.images = std::move(result.images);
    if (out.output.size() > kMaxResultBytes) {
      const std::size_t omitted = out.output.size() - kMaxResultBytes;
      out.output = utf8::sanitize(out.output.substr(0, kMaxResultBytes)) + "\n… [" + std::to_string(omitted) + " bytes omitted]";
    }
    return out;
  }

 private:
  std::shared_ptr<McpClient> client_;
  std::string server_, exposed_;
  McpToolInfo info_;
};

}  // namespace

McpManager::McpManager(ToolRegistry& registry, fs::path root) : registry_(registry), root_(std::move(root)) {
  auto sockets = std::make_shared<SocketTransportFactory>();
  maker_ = [sockets, root = root_](const McpServerConfig& config) -> std::unique_ptr<McpTransport> {
    if (config.remote) {
      McpHttpOptions options;
      options.url = config.url;
      options.headers = config.headers;
      options.tlsVerify = config.tlsVerify;
      options.caFile = config.caFile;
      return makeHttpMcpTransport(options, sockets);
    }
    McpStdioOptions options;
    options.command = config.command;
    options.environment = config.environment;
    options.cwd = root;
    return makeStdioMcpTransport(options);
  };
}

McpManager::~McpManager() { stop(); }

void McpManager::setOnChange(std::function<void()> onChange) {
  std::lock_guard lock(callbackMutex_);
  onChange_ = std::move(onChange);
}

void McpManager::changed() {
  std::lock_guard lock(callbackMutex_);
  if (onChange_) onChange_();
}

std::string McpManager::exposedName(const std::string& server, const std::string& tool) {
  std::string name = server + "_" + tool;
  for (char& c : name) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    if (!ok) c = '_';
  }
  if (name.size() > 64) name.resize(64);
  return name;
}

void McpManager::start(const std::vector<McpServerConfig>& servers) {
  stop();
  shutdown_ = CancelToken();
  {
    std::lock_guard lock(mutex_);
    statuses_.clear();
    clients_.assign(servers.size(), nullptr);
    for (const auto& s : servers) {
      McpServerStatus status;
      status.id = s.id;
      status.remote = s.remote;
      status.state = s.enabled ? McpServerStatus::State::Connecting : McpServerStatus::State::Disabled;
      statuses_.push_back(std::move(status));
    }
  }
  for (std::size_t i = 0; i < servers.size(); ++i)
    if (servers[i].enabled) threads_.emplace_back([this, config = servers[i], i] { connectOne(config, i); });
}

void McpManager::connectOne(const McpServerConfig& config, std::size_t index) {
  auto client = std::make_shared<McpClient>([this, config] { return maker_(config); }, config.timeoutSeconds * 1000);
  McpServerStatus result;
  std::vector<std::string> registered;
  try {
    client->connect(shutdown_);
    const auto tools = client->listTools(shutdown_);
    for (const auto& info : tools) {
      const std::string exposed = exposedName(config.id, info.name);
      if (registry_.find(exposed)) continue;  // name clash after sanitising: first wins
      registry_.add(std::make_unique<McpTool>(client, config.id, exposed, info));
      registered.push_back(exposed);
    }
    result.state = McpServerStatus::State::Connected;
    result.detail = std::string(client->modern() ? "MCP " : "MCP (legacy) ") + client->protocolVersion();
    if (!client->rejectedTools().empty())
      result.detail += " · " + std::to_string(client->rejectedTools().size()) + " tool(s) rejected: invalid x-mcp-header";
  } catch (const CancelledError&) {
    result.state = McpServerStatus::State::Failed;
    result.detail = "cancelled";
  } catch (const std::exception& e) {
    result.state = McpServerStatus::State::Failed;
    result.detail = e.what();
  }
  {
    std::lock_guard lock(mutex_);
    if (index < statuses_.size()) {
      statuses_[index].state = result.state;
      statuses_[index].detail = result.detail;
      statuses_[index].tools = registered;
      if (result.state == McpServerStatus::State::Connected) clients_[index] = client;
    }
  }
  changed();
}

void McpManager::wait() {
  for (auto& t : threads_)
    if (t.joinable()) t.join();
  threads_.clear();
}

void McpManager::stop() {
  shutdown_.cancel();
  wait();
  std::vector<std::shared_ptr<McpClient>> clients;
  {
    std::lock_guard lock(mutex_);
    for (const auto& status : statuses_)
      for (const auto& tool : status.tools) registry_.remove(tool);
    statuses_.clear();
    clients.swap(clients_);
  }
  clients.clear();  // ends subprocesses and sessions
}

std::vector<McpServerStatus> McpManager::statuses() const {
  std::lock_guard lock(mutex_);
  return statuses_;
}

}  // namespace hermit
