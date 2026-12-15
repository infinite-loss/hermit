#include "agent/agent.hpp"

namespace hermit {

namespace {

// How often a response that hit the output token limit before calling a tool
// is cut short and retried before the run fails. Small local models sometimes
// draft whole files in their reasoning instead of writing them with a tool.
constexpr int kMaxLengthRecoveries = 2;
constexpr std::size_t kKeptReasoning = 2000;

const char* kLengthNudge =
    "[hermit] Your previous response was cut off: it reached the output token limit before you called a tool, "
    "so none of it took effect. Do not draft whole files or long deliberations in your reasoning. Decide on the "
    "next concrete step and take it now with a tool call (write or edit a file in parts, run a command), then "
    "continue step by step.";

}  // namespace

Json toolMeta(const ToolCall& call, const ToolResult& result) {
  Json meta = Json::object();
  meta.set("tool", call.name).set("title", result.title);
  if (result.isError) meta.set("error", true);
  if (!result.diff.empty()) meta.set("diff", utf8::truncate(result.diff, 200000));
  return meta;
}

ToolResult Agent::executeCall(const ToolCall& call, const AgentRunOptions& options, AgentListener& listener,
                              const CancelToken& cancel, int repeatCount) {
  ToolResult result;
  ToolContext ctx;
  ctx.root = options.root;
  ctx.permissions = &permissions_;
  ctx.todos = &todos_;
  ctx.runner = options.runner;
  ctx.vision = options.vision;
  ctx.cancel = cancel;

  Tool* tool = tools_.find(call.name);
  Json args;
  std::string summary;
  bool argsValid = true;
  try {
    args = Json::parse(call.arguments);
    if (!args.isObject()) throw JsonError("arguments must be a JSON object");
  } catch (const JsonError& e) {
    argsValid = false;
    result.output = std::string("Invalid tool arguments: ") + e.what() + ". Send a single valid JSON object.";
  }
  if (tool && argsValid) summary = tool->summarize(args, ctx);
  listener.onToolStart(call, summary);

  result.title = summary;
  result.isError = true;
  if (!tool) {
    std::string names;
    for (const auto& spec : tools_.specs(permissions_.effective())) names += (names.empty() ? "" : ", ") + spec.name;
    result.output = "Unknown tool '" + call.name + "'. Available tools: " + names + ".";
  } else if (permissions_.effective().disabled(tool->permission())) {
    result.output = "The tool '" + call.name + "' is disabled by the current permission settings.";
  } else if (argsValid) {
    try {
      if (repeatCount >= 3) {
        PermissionRequest loop;
        loop.permission = "doom_loop";
        loop.patterns = {call.name};
        loop.title = "The model repeated the same " + call.name + " call " + std::to_string(repeatCount) + " times";
        loop.detail = call.arguments;
        permissions_.authorize(loop);
      }
      result = tool->execute(args, ctx);
      if (result.title.empty()) result.title = summary;
    } catch (const CancelledError&) {
      result.output = "The tool call was cancelled by the user.";
    } catch (const PermissionDenied& e) {
      result.output = e.what();
    } catch (const ToolError& e) {
      result.output = std::string("Error: ") + e.what();
    } catch (const std::exception& e) {
      result.output = std::string("Error: ") + e.what();
    }
  }
  listener.onToolEnd(call, result);
  return result;
}

AgentOutcome Agent::run(Session& session, const AgentRunOptions& options, AgentListener& listener, const CancelToken& cancel) {
  AgentOutcome outcome;
  auto checkpoint = [&] {
    session.updatedMs = nowMs();
    if (options.checkpoint) options.checkpoint(session);
  };
  std::string lastSignature;
  int repeats = 0;
  int lengthRecoveries = 0;

  for (int step = 0; step < options.maxSteps; ++step) {
    if (cancel.cancelled()) {
      outcome.status = AgentOutcome::Status::Cancelled;
      return outcome;
    }
    ChatRequest request;
    request.model = options.model;
    if (!options.systemPrompt.empty()) request.messages.push_back(Message{Role::System, options.systemPrompt, {}, {}, {}, {}});
    request.messages.insert(request.messages.end(), session.messages.begin(), session.messages.end());
    request.tools = tools_.specs(permissions_.effective());

    ChatResult result;
    try {
      result = client_.chat(request, listener, cancel);
    } catch (const CancelledError&) {
      outcome.status = AgentOutcome::Status::Cancelled;
      return outcome;
    } catch (const std::exception& e) {
      if (cancel.cancelled()) {
        outcome.status = AgentOutcome::Status::Cancelled;
      } else {
        outcome.status = AgentOutcome::Status::Failed;
        outcome.error = e.what();
      }
      return outcome;
    }
    if (result.hasUsage) {
      session.lastUsage = result.usage;
      listener.onUsage(result.usage);
    }
    if (result.message.content.empty() && result.message.toolCalls.empty() && result.message.reasoning.empty()) {
      outcome.status = AgentOutcome::Status::Failed;
      outcome.error = "the model returned an empty response" +
                      (result.finishReason.empty() ? std::string() : " (finish reason: " + result.finishReason + ")");
      return outcome;
    }
    session.messages.push_back(result.message);
    listener.onAssistantMessage(result.message);
    checkpoint();

    if (result.message.toolCalls.empty()) {
      if (result.finishReason == "length" && lengthRecoveries < kMaxLengthRecoveries && !cancel.cancelled()) {
        ++lengthRecoveries;
        // Keep the start of the runaway reasoning (the plan), not all of it:
        // sending tens of thousands of tokens back invites more of the same.
        Message& cut = session.messages.back();
        if (cut.reasoning.size() > kKeptReasoning)
          cut.reasoning = utf8::truncate(cut.reasoning, kKeptReasoning) + "\n[... cut by hermit: output limit reached]";
        Message nudge;
        nudge.role = Role::User;
        nudge.content = kLengthNudge;
        const std::string notice = "The response hit the output token limit before any tool call; asked the model to "
                                   "continue in smaller steps (" + std::to_string(lengthRecoveries) + "/" +
                                   std::to_string(kMaxLengthRecoveries) + ")";
        nudge.meta = Json::object().set("notice", notice);
        session.messages.push_back(std::move(nudge));
        listener.onNotice(notice);
        checkpoint();
        continue;
      }
      if (result.finishReason == "length") {
        outcome.status = AgentOutcome::Status::Failed;
        outcome.error = "the response was cut off because it reached the output token limit";
      }
      return outcome;
    }

    for (const auto& call : result.message.toolCalls) {
      Message toolMessage;
      toolMessage.role = Role::Tool;
      toolMessage.toolCallId = call.id;
      if (cancel.cancelled()) {
        // Every tool call needs an answer for the history to stay valid.
        toolMessage.content = "The tool call was cancelled by the user.";
        toolMessage.meta = Json::object().set("tool", call.name).set("error", true);
      } else {
        const std::string signature = call.name + "\n" + call.arguments;
        repeats = signature == lastSignature ? repeats + 1 : 1;
        lastSignature = signature;
        ToolResult tr = executeCall(call, options, listener, cancel, repeats);
        toolMessage.content = tr.output;
        toolMessage.meta = toolMeta(call, tr);
        if (options.vision) toolMessage.images = std::move(tr.images);
      }
      session.messages.push_back(std::move(toolMessage));
    }
    checkpoint();
    if (options.shouldStop && options.shouldStop()) return outcome;
  }
  if (cancel.cancelled()) {
    outcome.status = AgentOutcome::Status::Cancelled;
  } else {
    outcome.status = AgentOutcome::Status::StepLimit;
    outcome.error = "stopped after " + std::to_string(options.maxSteps) + " steps (maxSteps)";
  }
  return outcome;
}

}  // namespace hermit
