// The agent loop: ask the model, run the tools it requests, repeat.
#pragma once

#include <functional>
#include <string>

#include "llm/types.hpp"
#include "session/session.hpp"
#include "tools/tool.hpp"

namespace hermit {

// Observer for everything that happens during a run. Called on the thread
// that executes Agent::run.
class AgentListener : public StreamListener {
 public:
  virtual void onToolStart(const ToolCall& call, const std::string& summary) = 0;
  virtual void onToolEnd(const ToolCall& call, const ToolResult& result) = 0;
  virtual void onAssistantMessage(const Message& message) { (void)message; }
  // The user's message as it was added to the session (mentions expanded, images attached).
  virtual void onUserMessage(const Message& message) { (void)message; }
  virtual void onUsage(const Usage& usage) { (void)usage; }
  // Something the agent loop did on its own that the user should know about.
  virtual void onNotice(const std::string& text) { (void)text; }
};

struct AgentOutcome {
  enum class Status { Completed, Cancelled, Failed, StepLimit };
  Status status = Status::Completed;
  std::string error;
};

struct AgentRunOptions {
  std::string model;
  std::string systemPrompt;
  fs::path root;
  int maxSteps = 100;
  CommandRunner* runner = nullptr;                 // where bash runs; nullptr: host
  // Commands running in the background, for the bash tools. The run tells the
  // model when one of them ended (`reportEndedJobs`) with its next request.
  BackgroundJobs* jobs = nullptr;
  bool reportEndedJobs = true;
  bool vision = false;                             // the model accepts images
  // Checked after each round of tool calls; true ends the run as Completed
  // (e.g. once a sub-agent has submitted its result).
  std::function<bool()> shouldStop;
  // What the user sent while the run was going, as session messages. Asked
  // before every request to the model: the earliest a conversation can take a
  // message, since the tool calls of a response are answered first.
  std::function<std::vector<Message>()> pendingInput;
  // True while such a message waits and the user wants it read now rather
  // than after the command the model is waiting for: that command moves to
  // the background and the rest of the response's tool calls are not run.
  std::function<bool()> inputWaiting;
  std::function<void(const Session&)> checkpoint;  // persist after each step
  // Automatic compaction: when the last response used `compactAt` of the
  // context window (or the endpoint refuses a request as too long), the older
  // part of the history is replaced by a summary and the run goes on.
  bool autoCompact = false;
  std::int64_t contextWindow = 0;  // tokens; 0: unknown, compaction only after a refusal
  double compactAt = 0.8;
};

class Agent {
 public:
  Agent(LlmClient& client, const ToolRegistry& tools, PermissionService& permissions, TodoList& todos)
      : client_(client), tools_(tools), permissions_(permissions), todos_(todos) {}

  // Continues the session from its current messages (the caller appends the
  // user message). The session always ends in a state that is valid to send
  // to the endpoint again.
  AgentOutcome run(Session& session, const AgentRunOptions& options, AgentListener& listener, const CancelToken& cancel);

 private:
  class Subagents;
  // `notRun`: the call is answered with this text instead of being executed.
  ToolResult executeCall(const ToolCall& call, const AgentRunOptions& options, AgentListener& listener, const CancelToken& cancel,
                         int repeatCount, const char* notRun = nullptr);

  LlmClient& client_;
  const ToolRegistry& tools_;
  PermissionService& permissions_;
  TodoList& todos_;
};

Json toolMeta(const ToolCall& call, const ToolResult& result);

}  // namespace hermit
