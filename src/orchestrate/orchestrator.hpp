// Harness-driven multi-agent workflow for models that do better with narrow
// jobs and fresh contexts:
//
//   plan      a planner explores read-only and submits 1..N steps (+ verify command)
//   for each step:
//     implement  a fresh implementer gets only the request, the plan outline and its step
//     verify     hermit runs the build/test command itself
//     review     a fresh reviewer judges the step's diff against its acceptance criteria;
//                only blocking defects with concrete evidence count, nits never block
//     revise     failures go back to the implementer (maxRevisions); after that the
//                step is rolled back to its snapshot and retried fresh (maxAttempts)
//
// The model never decides whether to delegate or review: the code does.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "agent/agent.hpp"
#include "config/config.hpp"

namespace hermit {

struct PlanStep {
  std::string title;
  std::string goal;
  std::vector<std::string> files;
  std::string acceptance;
};

struct Plan {
  std::string summary;
  std::vector<PlanStep> steps;
  std::string verify;
  std::string answer;  // set instead of steps when no change is needed
};

struct ReviewIssue {
  std::string where;
  std::string evidence;
};

struct Review {
  bool approved = false;
  std::vector<ReviewIssue> blocking;
  std::vector<std::string> nits;
};

// Validation used by the submit tools; returns an error message or "".
std::string parsePlan(const Json& args, int maxSteps, Plan& out);
std::string parseReview(const Json& args, Review& out);

struct OrchestratorOptions {
  std::string model;
  std::string systemPrompt;  // the build agent's prompt (environment, AGENTS.md, ...)
  fs::path root;
  int maxSteps = 100;  // tool round-trips per sub-agent run
  CommandRunner* runner = nullptr;
  bool vision = false;
  OrchestrateConfig config;
  std::function<void(const Session&)> checkpoint;
};

class Orchestrator {
 public:
  Orchestrator(LlmClient& client, const ToolRegistry& tools, PermissionService& permissions, TodoList& todos)
      : client_(client), tools_(tools), permissions_(permissions), todos_(todos) {}

  // The session's last message is the user's request. Appends one assistant
  // message (the report), updated as the work progresses.
  AgentOutcome run(Session& session, const OrchestratorOptions& options, AgentListener& listener, const CancelToken& cancel);

 private:
  LlmClient& client_;
  const ToolRegistry& tools_;
  PermissionService& permissions_;
  TodoList& todos_;
};

}  // namespace hermit
