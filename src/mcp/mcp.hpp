// Model Context Protocol client.
//
// Speaks both protocol eras:
//   * modern (2026-07-28+): stateless, every request carries its protocol
//     version and client info in `_meta` (and, over HTTP, in headers);
//   * legacy (2025-11-25 and earlier): `initialize` handshake and, over
//     HTTP, an optional `Mcp-Session-Id`.
// The era is detected once per connection by probing with `server/discover`.
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/json.hpp"
#include "core/util.hpp"
#include "llm/types.hpp"
#include "net/http.hpp"

namespace hermit {

class McpError : public std::runtime_error {
 public:
  explicit McpError(const std::string& what, int rpcCode = 0, Json rpcData = Json(), int httpStatus = 0, bool connectionLost = false)
      : std::runtime_error(what), code(rpcCode), data(std::move(rpcData)), status(httpStatus), lost(connectionLost) {}
  int code;     // JSON-RPC error code, 0 if not a JSON-RPC error
  Json data;    // JSON-RPC error data
  int status;   // HTTP status for transport-level failures, else 0
  bool lost;    // the connection / process / session is gone; reconnecting may help
};

namespace mcp {
inline constexpr const char* kModernVersion = "2026-07-28";
inline constexpr const char* kLegacyVersion = "2025-11-25";
inline constexpr int kUnsupportedVersion = -32022;
inline constexpr int kHeaderMismatch = -32020;

// Header-safe value per the Streamable HTTP "Value Encoding" rules:
// plain visible ASCII is sent as is, anything else as =?base64?...?=
std::string encodeHeaderValue(std::string_view value);
std::string base64(std::string_view data);

struct HeaderParam {
  std::vector<std::string> path;  // chain of property names in the arguments
  std::string header;             // full header name, "Mcp-Param-<name>"
};
// Collects `x-mcp-header` annotations of a tool input schema. Throws
// McpError when an annotation violates the specification's constraints.
std::vector<HeaderParam> collectHeaderParams(const Json& inputSchema);
}  // namespace mcp

// One JSON-RPC message exchange channel (Strategy).
class McpTransport {
 public:
  virtual ~McpTransport() = default;
  // Sends a request and returns the complete JSON-RPC response message with
  // the same id. `headers` are extra HTTP headers; stdio ignores them.
  virtual Json request(const Json& message, const HeaderList& headers, const CancelToken& cancel, int timeoutMs) = 0;
  virtual void notify(const Json& message, const HeaderList& headers, const CancelToken& cancel) = 0;
  virtual bool http() const = 0;
};

struct McpStdioOptions {
  std::vector<std::string> command;
  std::vector<std::pair<std::string, std::string>> environment;  // added to ours
  fs::path cwd;
};
struct McpHttpOptions {
  std::string url;
  HeaderList headers;
  bool tlsVerify = true;
  std::string caFile;
};
std::unique_ptr<McpTransport> makeStdioMcpTransport(const McpStdioOptions& options);
std::unique_ptr<McpTransport> makeHttpMcpTransport(const McpHttpOptions& options, std::shared_ptr<TransportFactory> sockets);

struct McpToolInfo {
  std::string name;
  std::string description;
  Json inputSchema;
};

struct McpCallResult {
  std::string text;
  bool isError = false;
  std::vector<ImagePart> images;  // image content items
};

class McpClient {
 public:
  using TransportMaker = std::function<std::unique_ptr<McpTransport>()>;

  McpClient(TransportMaker maker, int timeoutMs) : maker_(std::move(maker)), timeoutMs_(timeoutMs) {}

  // Opens the transport and detects the protocol era. Safe to call again.
  void connect(const CancelToken& cancel);
  std::vector<McpToolInfo> listTools(const CancelToken& cancel);
  // Reconnects once if the connection was lost.
  McpCallResult callTool(const std::string& name, const Json& arguments, const CancelToken& cancel);

  bool modern() const { return modern_; }
  const std::string& protocolVersion() const { return version_; }
  const std::string& serverName() const { return serverName_; }
  // Tools dropped because their definitions were invalid.
  const std::vector<std::string>& rejectedTools() const { return rejected_; }

  static std::string renderContent(const Json& result);

 private:
  void connectLocked(const CancelToken& cancel);
  Json rpc(const std::string& method, Json params, const CancelToken& cancel, int timeoutMs, const HeaderList& extra = {});
  Json callLocked(const std::string& name, const Json& arguments, const CancelToken& cancel);

  std::mutex mutex_;  // one request at a time
  TransportMaker maker_;
  int timeoutMs_;
  std::unique_ptr<McpTransport> transport_;
  bool modern_ = true;
  std::string version_ = mcp::kModernVersion;
  std::string serverName_;
  std::int64_t nextId_ = 1;
  std::map<std::string, std::vector<mcp::HeaderParam>> headerParams_;
  std::vector<std::string> rejected_;
};

}  // namespace hermit
