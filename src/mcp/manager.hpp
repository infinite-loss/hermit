// Connects the configured MCP servers in the background and exposes their
// tools through the ToolRegistry (Adapter: McpTool wraps a remote tool).
#pragma once

#include <thread>

#include "config/config.hpp"
#include "mcp/mcp.hpp"
#include "tools/tool.hpp"

namespace hermit {

struct McpServerStatus {
  enum class State { Disabled, Connecting, Connected, Failed };
  std::string id;
  bool remote = false;
  State state = State::Connecting;
  std::string detail;              // error message, or protocol information
  std::vector<std::string> tools;  // names as exposed to the model
};

class McpManager {
 public:
  using TransportMaker = std::function<std::unique_ptr<McpTransport>(const McpServerConfig&)>;

  McpManager(ToolRegistry& registry, fs::path root);
  ~McpManager();
  McpManager(const McpManager&) = delete;
  McpManager& operator=(const McpManager&) = delete;

  // Replaces how transports are created (tests).
  void setTransportMaker(TransportMaker maker) { maker_ = std::move(maker); }
  // Called (from a worker thread) whenever a status changes.
  void setOnChange(std::function<void()> onChange);

  void start(const std::vector<McpServerConfig>& servers);  // returns immediately
  void wait();                                               // until every server connected or failed
  void stop();                                               // unregisters tools, ends processes/sessions
  std::vector<McpServerStatus> statuses() const;

  // "server_tool", restricted to characters every OpenAI-compatible API accepts.
  static std::string exposedName(const std::string& server, const std::string& tool);

 private:
  void connectOne(const McpServerConfig& config, std::size_t index);
  void changed();

  ToolRegistry& registry_;
  fs::path root_;
  TransportMaker maker_;
  mutable std::mutex mutex_;
  std::mutex callbackMutex_;
  std::function<void()> onChange_;
  std::vector<McpServerStatus> statuses_;
  std::vector<std::shared_ptr<McpClient>> clients_;
  std::vector<std::thread> threads_;
  CancelToken shutdown_;
};

}  // namespace hermit
