// Tool abstraction (Command pattern) and the registry that owns the tools.
#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "core/json.hpp"
#include "core/util.hpp"
#include "llm/types.hpp"
#include "permission/permission.hpp"
#include "sandbox/sandbox.hpp"

namespace hermit {

class BackgroundJobs;

struct TodoItem {
  std::string content;
  std::string status;  // pending | in_progress | completed | cancelled
};

// Thread-safe todo list shared between the agent and the UI.
class TodoList {
 public:
  void set(std::vector<TodoItem> items);
  std::vector<TodoItem> get() const;

 private:
  mutable std::mutex mutex_;
  std::vector<TodoItem> items_;
};

struct SubagentResult {
  bool ok = true;
  std::string text;   // the sub-agent's final answer (possibly partial when !ok)
  std::string error;  // why it stopped early
  int toolCalls = 0;
};

// Starts a nested agent run with a fresh conversation (the task tool). The
// agent loop provides one to the tools it executes.
class SubagentRunner {
 public:
  virtual ~SubagentRunner() = default;
  // Blocks until the sub-agent is done; throws CancelledError when interrupted.
  virtual SubagentResult run(const std::string& prompt) = 0;
};

struct ToolContext {
  fs::path root;  // project directory; relative paths resolve against it
  PermissionService* permissions = nullptr;
  TodoList* todos = nullptr;
  CommandRunner* runner = nullptr;  // where bash runs; nullptr: on the host
  bool vision = false;               // the model accepts images
  SubagentRunner* subagents = nullptr;  // nullptr: sub-agents are not available
  BackgroundJobs* jobs = nullptr;       // nullptr: commands cannot run in the background
  // True while a message of the user waits that the model should read now. A
  // tool that is waiting for a command then stops waiting (ToolResult::yielded).
  std::function<bool()> userWaiting;
  CancelToken cancel;
};

struct ToolResult {
  std::string output;  // what the model sees
  bool isError = false;
  std::string title;  // short summary for the UI
  std::string diff;   // unified diff for file modifications (UI only)
  std::vector<ImagePart> images;  // sent to the model after the text (vision models only)
  Json meta;                      // extra display data stored with the message (UI only)
  // The tool stopped waiting for a command because the user sent a message.
  // The calls that follow it in the same response are not run: they were
  // written in the belief that this one had finished.
  bool yielded = false;
};

class ToolError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

class Tool {
 public:
  virtual ~Tool() = default;
  virtual std::string name() const = 0;
  virtual std::string description() const = 0;
  virtual Json parameters() const = 0;  // JSON schema
  // Which permission governs this tool ("edit" covers write and edit).
  virtual std::string permission() const { return name(); }
  // True when calling it again with the same arguments is how it is meant to
  // be used (polling), so repetition is no sign of a model going in circles.
  virtual bool repeatable() const { return false; }
  // One-line description of a call for the UI, before it runs.
  virtual std::string summarize(const Json& args, const ToolContext& ctx) const;
  // Throws ToolError / PermissionDenied; both are reported back to the model.
  virtual ToolResult execute(const Json& args, ToolContext& ctx) = 0;

 protected:
  // First present string among several accepted spellings of a parameter.
  static std::string stringArg(const Json& args, std::initializer_list<const char*> keys, bool required = true);
  static fs::path resolvePath(const ToolContext& ctx, const std::string& path);
  // Checks `permission` for the path plus external_directory when it lies
  // outside the project root.
  static void authorizePath(ToolContext& ctx, const std::string& permission, const fs::path& path, const std::string& title,
                            const std::string& detail = {});
};

// Thread-safe: MCP servers register their tools from background threads
// while the agent is reading the registry.
class ToolRegistry {
 public:
  ToolRegistry() = default;
  ToolRegistry(ToolRegistry&& other) noexcept : tools_(std::move(other.tools_)) {}

  void add(std::unique_ptr<Tool> tool);
  // Only call while no tool of that name can be executing.
  bool remove(std::string_view name);
  Tool* find(std::string_view name) const;
  std::vector<Tool*> all() const;
  // Tool specs for the model, without tools the ruleset denies outright.
  std::vector<ToolSpec> specs(const Ruleset& rules) const;

  // The standard tool set.
  static ToolRegistry withBuiltins();

 private:
  mutable std::mutex mutex_;
  std::vector<std::unique_ptr<Tool>> tools_;
};

// Exposes a tool owned by another registry (for role-specific tool sets).
class ForwardingTool : public Tool {
 public:
  explicit ForwardingTool(Tool& target) : target_(target) {}
  std::string name() const override { return target_.name(); }
  std::string description() const override { return target_.description(); }
  Json parameters() const override { return target_.parameters(); }
  std::string permission() const override { return target_.permission(); }
  bool repeatable() const override { return target_.repeatable(); }
  std::string summarize(const Json& args, const ToolContext& ctx) const override { return target_.summarize(args, ctx); }
  ToolResult execute(const Json& args, ToolContext& ctx) override { return target_.execute(args, ctx); }

 private:
  Tool& target_;
};

// Factories for the built-in tools.
std::unique_ptr<Tool> makeReadTool();
std::unique_ptr<Tool> makeWriteTool();
std::unique_ptr<Tool> makeEditTool();
std::unique_ptr<Tool> makeBashTool();
std::unique_ptr<Tool> makeBashOutputTool();
std::unique_ptr<Tool> makeBashStopTool();
std::unique_ptr<Tool> makeGlobTool();
std::unique_ptr<Tool> makeGrepTool();
std::unique_ptr<Tool> makeListTool();
std::unique_ptr<Tool> makeTodoWriteTool();
std::unique_ptr<Tool> makeTodoReadTool();
std::unique_ptr<Tool> makeTaskTool();

// Name of the tool that launches sub-agents; sub-agents do not get it themselves.
inline constexpr const char* kTaskToolName = "task";

// Directories never descended into by search tools.
bool isIgnoredDir(std::string_view name);

}  // namespace hermit
