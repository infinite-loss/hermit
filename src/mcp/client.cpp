#include <algorithm>

#include "mcp/mcp.hpp"

namespace hermit {

namespace mcp {

std::string base64(std::string_view data) {
  static const char* table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve((data.size() + 2) / 3 * 4);
  for (std::size_t i = 0; i < data.size(); i += 3) {
    const unsigned b0 = static_cast<unsigned char>(data[i]);
    const unsigned b1 = i + 1 < data.size() ? static_cast<unsigned char>(data[i + 1]) : 0;
    const unsigned b2 = i + 2 < data.size() ? static_cast<unsigned char>(data[i + 2]) : 0;
    out.push_back(table[b0 >> 2]);
    out.push_back(table[((b0 & 3) << 4) | (b1 >> 4)]);
    out.push_back(i + 1 < data.size() ? table[((b1 & 15) << 2) | (b2 >> 6)] : '=');
    out.push_back(i + 2 < data.size() ? table[b2 & 63] : '=');
  }
  return out;
}

std::string encodeHeaderValue(std::string_view value) {
  bool plain = !value.empty();
  for (char ch : value) {
    const auto c = static_cast<unsigned char>(ch);
    if (c != ' ' && (c < 0x21 || c > 0x7e)) plain = false;
  }
  if (!value.empty() && (value.front() == ' ' || value.back() == ' ')) plain = false;
  const bool sentinel = value.size() >= 11 && value.substr(0, 9) == "=?base64?" && value.substr(value.size() - 2) == "?=";
  if (plain && !sentinel) return std::string(value);
  return "=?base64?" + base64(value) + "?=";
}

namespace {

bool isToken(std::string_view name) {
  if (name.empty()) return false;
  for (char ch : name) {
    const auto c = static_cast<unsigned char>(ch);
    const bool alnum = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    if (!alnum && std::string_view("!#$%&'*+-.^_`|~").find(ch) == std::string_view::npos) return false;
  }
  return true;
}

// Any annotation below a node that is not reachable through `properties`
// only makes the whole tool definition invalid.
void forbidAnnotations(const Json& node, int depth) {
  if (depth > 64) return;
  if (node.isObject()) {
    if (node.contains("x-mcp-header")) throw McpError("x-mcp-header is only allowed on statically reachable properties");
    for (const auto& member : node.members()) forbidAnnotations(member.second, depth + 1);
  } else if (node.isArray()) {
    for (const auto& item : node.items()) forbidAnnotations(item, depth + 1);
  }
}

void collect(const Json& schema, std::vector<std::string>& path, std::vector<HeaderParam>& out, int depth) {
  if (!schema.isObject() || depth > 32) return;
  if (schema.contains("x-mcp-header")) {
    const Json& name = schema["x-mcp-header"];
    if (!name.isString() || !isToken(name.asString())) throw McpError("invalid x-mcp-header name");
    const std::string type = schema["type"].asString();
    if (type != "string" && type != "integer" && type != "boolean")
      throw McpError("x-mcp-header requires a string, integer or boolean parameter");
    if (path.empty()) throw McpError("x-mcp-header on the schema root");
    for (const auto& existing : out)
      if (str::toLower(existing.header) == str::toLower("Mcp-Param-" + name.asString())) throw McpError("duplicate x-mcp-header name");
    out.push_back({path, "Mcp-Param-" + name.asString()});
  }
  for (const auto& [key, value] : schema.members()) {
    if (key == "x-mcp-header") continue;
    if (key == "properties" && value.isObject()) {
      for (const auto& [prop, sub] : value.members()) {
        path.push_back(prop);
        collect(sub, path, out, depth + 1);
        path.pop_back();
      }
    } else {
      forbidAnnotations(value, 0);
    }
  }
}

}  // namespace

std::vector<HeaderParam> collectHeaderParams(const Json& inputSchema) {
  std::vector<HeaderParam> out;
  std::vector<std::string> path;
  collect(inputSchema, path, out, 0);
  return out;
}

}  // namespace mcp

namespace {

Json clientInfo() { return Json::object().set("name", "hermit").set("version", HERMIT_VERSION); }

bool isLegacyVersion(const std::string& v) {
  return v == "2025-11-25" || v == "2025-06-18" || v == "2025-03-26" || v == "2024-11-05";
}

}  // namespace

Json McpClient::rpc(const std::string& method, Json params, const CancelToken& cancel, int timeoutMs, const HeaderList& extra) {
  if (!transport_) throw McpError("not connected", 0, Json(), 0, true);
  if (!params.isObject()) params = Json::object();
  HeaderList headers = extra;
  if (modern_) {
    Json meta = params["_meta"].isObject() ? params["_meta"] : Json::object();
    meta.set("io.modelcontextprotocol/protocolVersion", version_);
    meta.set("io.modelcontextprotocol/clientInfo", clientInfo());
    meta.set("io.modelcontextprotocol/clientCapabilities", Json::object());
    params.set("_meta", meta);
    headers.emplace_back("MCP-Protocol-Version", version_);
    headers.emplace_back("Mcp-Method", method);
    if (method == "tools/call") headers.emplace_back("Mcp-Name", mcp::encodeHeaderValue(params["name"].asString()));
  } else if (method != "initialize") {
    headers.emplace_back("MCP-Protocol-Version", version_);
  }
  const std::int64_t id = nextId_++;
  Json message = Json::object().set("jsonrpc", "2.0").set("id", id).set("method", method).set("params", params);
  Json reply = transport_->request(message, headers, cancel, timeoutMs);
  if (reply["error"].isObject()) {
    const Json& err = reply["error"];
    throw McpError(err["message"].stringOr("MCP error"), static_cast<int>(err["code"].asInt(-32603)), err["data"]);
  }
  if (!reply.contains("result")) throw McpError("malformed MCP response (no result)");
  return reply["result"];
}

void McpClient::connect(const CancelToken& cancel) {
  std::lock_guard lock(mutex_);
  connectLocked(cancel);
}

void McpClient::connectLocked(const CancelToken& cancel) {
  transport_.reset();  // closes any previous process / session first
  transport_ = maker_();
  modern_ = true;
  version_ = mcp::kModernVersion;

  // 1. Probe for a modern server. Legacy servers answer the unknown method
  //    with an implementation-defined error, an HTTP 4xx, or not at all.
  bool legacy = false;
  try {
    Json result = rpc("server/discover", Json::object(), cancel, std::min(timeoutMs_, transport_->http() ? timeoutMs_ : 15000));
    bool ours = result["supportedVersions"].items().empty();
    std::string newest;
    for (const auto& v : result["supportedVersions"].items()) {
      if (v.asString() == version_) ours = true;
      if (v.asString() >= mcp::kModernVersion) newest = std::max(newest, v.asString());
    }
    if (!ours) {
      if (newest.empty()) legacy = true;  // dual-era server without our modern revision
      else version_ = newest;             // newer revision only: best effort
    }
    serverName_ = result["serverInfo"]["name"].asString();
  } catch (const McpError& e) {
    cancel.throwIfCancelled();
    if (e.code == mcp::kUnsupportedVersion) {
      std::string newest;
      for (const auto& v : e.data["supported"].items())
        if (v.asString() >= mcp::kModernVersion) newest = std::max(newest, v.asString());
      if (newest.empty()) legacy = true;
      else version_ = newest;
    } else if (e.code == mcp::kHeaderMismatch) {
      throw;  // a modern server that dislikes our request: falling back would not help
    } else if (e.status == 401 || e.status == 403) {
      throw;
    } else {
      legacy = true;
    }
  }
  if (!legacy) return;

  // 2. Legacy handshake.
  modern_ = false;
  version_ = mcp::kLegacyVersion;
  if (transport_->http()) transport_ = maker_();  // start from a clean slate (no stale session)
  Json params = Json::object()
                    .set("protocolVersion", mcp::kLegacyVersion)
                    .set("capabilities", Json::object())
                    .set("clientInfo", clientInfo());
  Json result = rpc("initialize", params, cancel, timeoutMs_);
  const std::string negotiated = result["protocolVersion"].asString();
  if (!isLegacyVersion(negotiated)) throw McpError("server offered unsupported MCP protocol version '" + negotiated + "'");
  version_ = negotiated;
  serverName_ = result["serverInfo"]["name"].asString();
  transport_->notify(Json::object().set("jsonrpc", "2.0").set("method", "notifications/initialized"),
                     {{"MCP-Protocol-Version", version_}}, cancel);
}

std::vector<McpToolInfo> McpClient::listTools(const CancelToken& cancel) {
  std::lock_guard lock(mutex_);
  std::vector<McpToolInfo> tools;
  headerParams_.clear();
  rejected_.clear();
  std::string cursor;
  for (int page = 0; page < 50; ++page) {
    Json params = Json::object();
    if (!cursor.empty()) params.set("cursor", cursor);
    Json result = rpc("tools/list", params, cancel, timeoutMs_);
    for (const auto& t : result["tools"].items()) {
      McpToolInfo info;
      info.name = t["name"].asString();
      if (info.name.empty()) continue;
      info.description = t["description"].isString() ? t["description"].asString() : t["title"].asString();
      info.inputSchema = t["inputSchema"].isObject() ? t["inputSchema"] : Json::object().set("type", "object").set("properties", Json::object());
      try {
        auto params_ = mcp::collectHeaderParams(info.inputSchema);
        if (!params_.empty()) headerParams_[info.name] = std::move(params_);
      } catch (const McpError&) {
        // The specification requires HTTP clients to drop such tools.
        if (transport_->http()) {
          rejected_.push_back(info.name);
          continue;
        }
      }
      tools.push_back(std::move(info));
    }
    cursor = result["nextCursor"].asString();
    if (cursor.empty()) break;
  }
  return tools;
}

Json McpClient::callLocked(const std::string& name, const Json& arguments, const CancelToken& cancel) {
  HeaderList extra;
  if (modern_ && transport_ && transport_->http()) {
    if (auto it = headerParams_.find(name); it != headerParams_.end()) {
      for (const auto& hp : it->second) {
        const Json* node = &arguments;
        for (const auto& key : hp.path) node = &(*node)[key];
        if (node->isString()) extra.emplace_back(hp.header, mcp::encodeHeaderValue(node->asString()));
        else if (node->isBool()) extra.emplace_back(hp.header, node->asBool() ? "true" : "false");
        else if (node->type() == Json::Type::Int) extra.emplace_back(hp.header, std::to_string(node->asInt()));
      }
    }
  }
  Json params = Json::object().set("name", name).set("arguments", arguments.isObject() ? arguments : Json::object());
  return rpc("tools/call", params, cancel, timeoutMs_, extra);
}

McpCallResult McpClient::callTool(const std::string& name, const Json& arguments, const CancelToken& cancel) {
  std::lock_guard lock(mutex_);
  Json result;
  try {
    result = callLocked(name, arguments, cancel);
  } catch (const McpError& e) {
    if (!e.lost || cancel.cancelled()) throw;
    // Process died or session expired: reconnect once and retry.
    connectLocked(cancel);
    result = callLocked(name, arguments, cancel);
  }
  // Modern servers may ask for user input / sampling instead of answering.
  if ((result["resultType"].isString() && result["resultType"].asString() != "complete") || result.contains("inputRequests"))
    throw McpError("the MCP server asked for interactive input (elicitation or sampling), which hermit does not support");
  McpCallResult out;
  out.isError = result["isError"].asBool(false);
  out.text = renderContent(result);
  return out;
}

std::string McpClient::renderContent(const Json& result) {
  std::string out;
  auto add = [&](const std::string& piece) {
    if (piece.empty()) return;
    if (!out.empty() && out.back() != '\n') out.push_back('\n');
    out += piece;
  };
  for (const auto& item : result["content"].items()) {
    const std::string type = item["type"].asString();
    if (type == "text") {
      add(item["text"].asString());
    } else if (type == "image" || type == "audio") {
      add("[" + type + " " + item["mimeType"].stringOr("data") + ", " + std::to_string(item["data"].asString().size() * 3 / 4) + " bytes, not shown]");
    } else if (type == "resource") {
      const Json& res = item["resource"];
      if (res["text"].isString()) add("[resource " + res["uri"].asString() + "]\n" + res["text"].asString());
      else add("[binary resource " + res["uri"].asString() + ", not shown]");
    } else if (type == "resource_link") {
      add("[resource link " + item["uri"].asString() + (item["name"].isString() ? " (" + item["name"].asString() + ")" : "") + "]");
    }
  }
  if (out.empty() && !result["structuredContent"].isNull()) out = result["structuredContent"].dump(2);
  if (out.empty()) out = "(no content)";
  return out;
}

}  // namespace hermit
