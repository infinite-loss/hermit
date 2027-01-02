#include "agent/agent.hpp"

#include <cstdio>

#include "agent/compact.hpp"
#include "tools/jobs.hpp"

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

// The answer to the tool calls of a response that are not started any more
// because the user sent a message to be read now.
const char* kNotRunAfterYield =
    "[hermit] Not run: the user sent a message and wants you to read it before anything else happens. Read it first, "
    "then make this call again if it is still needed.";

// How often in a row a response that looks like a tool call the endpoint failed
// to deliver is answered with the list of tools before it is taken as it is.
constexpr int kMaxLostCallRecoveries = 2;

// A compaction that did not get the history below the threshold must not be
// followed by another one right away.
constexpr int kStepsBetweenCompactions = 4;

std::string tokenCount(std::int64_t tokens) {
  char buf[32];
  if (tokens >= 10000) std::snprintf(buf, sizeof buf, "%lldk", static_cast<long long>((tokens + 500) / 1000));
  else std::snprintf(buf, sizeof buf, "%lld", static_cast<long long>(tokens));
  return buf;
}

// A response without tool calls that is not a message either. Endpoints parse
// the model's tool calls and some drop a call they cannot place (SGLang: a tool
// name that was not offered; malformed JSON), leaving nothing or the tail of
// its JSON as text.
bool looksLikeLostToolCall(const Message& m) {
  const std::string text = str::trim(m.content);
  if (text.empty()) return true;
  if (text.find("<tool_call>") != std::string::npos || text.find("</tool_call>") != std::string::npos) return true;
  if (text.size() < 2 || text.compare(text.size() - 2, 2, "}}") != 0 || text.find("```") != std::string::npos) return false;
  return text[0] == '"' || text[0] == '{' || text.rfind("arguments\"", 0) == 0 || text.rfind("name\"", 0) == 0;
}

const char* kSubagentRole =
    "You are a SUB-AGENT. Another agent delegated the task in the next message to you; it sees only your final "
    "message, not your tool calls or anything else you write, and you cannot ask it or the user questions.\n"
    "- Do exactly the task you were given, nothing more.\n"
    "- When you are done, reply with a self-contained report: the answer or what you changed, with the file paths, "
    "names and line numbers the other agent needs. Be specific and brief; do not paste whole files.\n"
    "- If you could not complete the task, say exactly what is missing and what you found out.";

// Shows a sub-agent's tool calls to the user, but not its text: that goes to
// the parent agent as the tool result.
class SubagentListener : public AgentListener {
 public:
  explicit SubagentListener(AgentListener& parent) : parent_(parent) {}
  void onTextDelta(std::string_view) override {}
  void onReasoningDelta(std::string_view) override {}
  void onToolCallStarted(const std::string& name) override { parent_.onToolCallStarted(name); }
  void onToolStart(const ToolCall& call, const std::string& summary) override {
    ++toolCalls;
    parent_.onToolStart(call, summary);
  }
  void onToolEnd(const ToolCall& call, const ToolResult& result) override { parent_.onToolEnd(call, result); }
  void onNotice(const std::string& text) override { parent_.onNotice(text); }
  int toolCalls = 0;

 private:
  AgentListener& parent_;
};

}  // namespace

// Runs sub-agents for the tools of one parent run: same model, permissions
// and tools (minus the task tool, so sub-agents cannot nest), fresh history.
class Agent::Subagents : public SubagentRunner {
 public:
  Subagents(Agent& agent, const AgentRunOptions& options, AgentListener& listener, const CancelToken& cancel)
      : agent_(agent), options_(options), listener_(listener), cancel_(cancel) {}

  SubagentResult run(const std::string& prompt) override {
    ToolRegistry tools;
    for (Tool* t : agent_.tools_.all())
      if (t->name() != kTaskToolName) tools.add(std::make_unique<ForwardingTool>(*t));
    TodoList todos;  // its own, so it does not overwrite the list the user sees
    AgentRunOptions o = options_;
    o.systemPrompt += std::string(o.systemPrompt.empty() ? "" : "\n\n") + "<role>\n" + kSubagentRole + "\n</role>";
    o.shouldStop = nullptr;
    o.pendingInput = nullptr;  // what the user sends goes to the agent they talk to
    o.inputWaiting = nullptr;  // letting go of a sub-agent's command would not get the message read any sooner
    o.reportEndedJobs = false;  // and so does news about what runs in the background
    o.checkpoint = nullptr;  // sub-agent conversations are not persisted
    Session session = Session::create(options_.root.string());
    session.messages.push_back(Message{Role::User, prompt, {}, {}, {}, {}});

    SubagentListener listener(listener_);
    Agent sub(agent_.client_, tools, agent_.permissions_, todos);
    const AgentOutcome outcome = sub.run(session, o, listener, cancel_);
    if (outcome.status == AgentOutcome::Status::Cancelled) throw CancelledError();

    SubagentResult result;
    result.toolCalls = listener.toolCalls;
    result.ok = outcome.status == AgentOutcome::Status::Completed;
    result.error = outcome.error;
    for (auto it = session.messages.rbegin(); it != session.messages.rend(); ++it) {
      if (it->role != Role::Assistant || str::trim(it->content).empty()) continue;
      result.text = str::trim(it->content);
      break;
    }
    return result;
  }

 private:
  Agent& agent_;
  const AgentRunOptions& options_;
  AgentListener& listener_;
  const CancelToken& cancel_;
};

Json toolMeta(const ToolCall& call, const ToolResult& result) {
  Json meta = Json::object();
  meta.set("tool", call.name).set("title", result.title);
  if (result.isError) meta.set("error", true);
  if (!result.diff.empty()) meta.set("diff", utf8::truncate(result.diff, 200000));
  for (const auto& [key, value] : result.meta.members()) meta.set(key, value);
  return meta;
}

ToolResult Agent::executeCall(const ToolCall& call, const AgentRunOptions& options, AgentListener& listener,
                              const CancelToken& cancel, int repeatCount, const char* notRun) {
  ToolResult result;
  ToolContext ctx;
  ctx.root = options.root;
  ctx.permissions = &permissions_;
  ctx.todos = &todos_;
  ctx.runner = options.runner;
  ctx.vision = options.vision;
  ctx.jobs = options.jobs;
  ctx.userWaiting = options.inputWaiting;
  ctx.cancel = cancel;
  Subagents subagents(*this, options, listener, cancel);
  ctx.subagents = &subagents;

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
  if (notRun) {
    result.output = notRun;
  } else if (!tool) {
    std::string names;
    for (const auto& spec : tools_.specs(permissions_.effective())) names += (names.empty() ? "" : ", ") + spec.name;
    result.output = "Unknown tool '" + call.name + "'. Available tools: " + names + ".";
  } else if (permissions_.effective().disabled(tool->permission())) {
    result.output = "The tool '" + call.name + "' is disabled by the current permission settings.";
  } else if (argsValid) {
    try {
      if (repeatCount >= 3 && !tool->repeatable()) {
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
  int lostCallRecoveries = 0;
  int sinceCompaction = kStepsBetweenCompactions;
  bool canCompact = options.autoCompact;
  bool overflowHandled = false;
  // Summarises the older part of the history. False when that did not work
  // out; the run then goes on with what it has. Throws CancelledError.
  auto compact = [&](const std::string& why) {
    listener.onNotice(why);
    const std::size_t before = session.messages.size();
    std::size_t replaced = 0;
    CompactOptions c;
    c.model = options.model;
    c.contextWindow = options.contextWindow;
    c.keepRecent = true;
    try {
      replaced = compactSession(client_, session, c, cancel);
      if (replaced == 0) {
        listener.onNotice("Nothing to compact: the recent messages alone fill the context");
        return false;
      }
    } catch (const CancelledError&) {
      throw;
    } catch (const std::exception& e) {
      if (cancel.cancelled()) throw CancelledError();
      listener.onNotice(std::string("Compaction failed: ") + e.what());
      return false;
    }
    sinceCompaction = 0;
    listener.onNotice("Compacted: a summary replaces the first " + std::to_string(replaced) +
                      " of " + std::to_string(before) + " messages");
    checkpoint();
    return true;
  };

  for (int step = 0; step < options.maxSteps; ++step) {
    if (cancel.cancelled()) {
      outcome.status = AgentOutcome::Status::Cancelled;
      return outcome;
    }
    if (options.jobs && options.reportEndedJobs) {
      // A background command that ended while nobody was reading it: the model
      // would otherwise go on believing that its server is up.
      const auto ended = options.jobs->takeEnded();
      for (const auto& job : ended) {
        const std::string how = job.info.stopped ? "was stopped by the user" : "ended with exit code " + std::to_string(job.info.exitCode);
        Message note;
        note.role = Role::User;
        note.content = "[hermit] The background command " + job.info.id + " (`" + utf8::sanitize(job.info.command.substr(0, 300)) + "`) " + how + ".";
        if (!str::trim(job.output).empty()) {
          const std::string tail = job.output.size() > 4000 ? job.output.substr(job.output.size() - 4000) : job.output;
          note.content += " Its last output:\n" + utf8::sanitize(tail);
        }
        const std::string notice = "Background command " + job.info.id + " " + how;
        note.meta = Json::object().set("notice", notice);
        session.messages.push_back(std::move(note));
        listener.onNotice(notice);
      }
      if (!ended.empty()) checkpoint();
    }
    if (options.pendingInput) {
      std::vector<Message> input = options.pendingInput();
      for (auto& message : input) {
        session.messages.push_back(std::move(message));
        listener.onUserMessage(session.messages.back());
      }
      if (!input.empty()) {
        lastSignature.clear();  // the user may well ask for the same call again
        checkpoint();
      }
    }
    if (canCompact && options.contextWindow > 0 && sinceCompaction >= kStepsBetweenCompactions &&
        static_cast<double>(session.lastUsage.totalTokens) >= options.compactAt * static_cast<double>(options.contextWindow)) {
      try {
        canCompact = compact("Context " + std::to_string(session.lastUsage.totalTokens * 100 / options.contextWindow) + "% full (" +
                             tokenCount(session.lastUsage.totalTokens) + " of " + tokenCount(options.contextWindow) +
                             " tokens); compacting the conversation");
      } catch (const CancelledError&) {
        outcome.status = AgentOutcome::Status::Cancelled;
        return outcome;
      }
    }
    ++sinceCompaction;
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
        return outcome;
      }
      // Too long for the endpoint, and nothing said so in advance (no context
      // size configured, or usage not reported): compact once and ask again.
      if (canCompact && !overflowHandled && looksLikeContextOverflow(e.what())) {
        overflowHandled = true;
        try {
          if (compact("The request did not fit the model's context window; compacting the conversation")) continue;
        } catch (const CancelledError&) {
          outcome.status = AgentOutcome::Status::Cancelled;
          return outcome;
        }
      }
      outcome.status = AgentOutcome::Status::Failed;
      outcome.error = e.what();
      return outcome;
    }
    overflowHandled = false;
    if (result.hasUsage) {
      session.lastUsage = result.usage;
      listener.onUsage(result.usage);
    }
    // A tool call that got lost on the way: tell the model what it can call
    // instead of ending the run on an empty or garbled message.
    if (result.message.toolCalls.empty() && !request.tools.empty() && result.finishReason != "length" &&
        lostCallRecoveries < kMaxLostCallRecoveries && !cancel.cancelled() && looksLikeLostToolCall(result.message)) {
      ++lostCallRecoveries;
      if (!result.message.content.empty() || !result.message.reasoning.empty()) {
        session.messages.push_back(result.message);
        listener.onAssistantMessage(result.message);
      }
      std::string names;
      for (const auto& spec : request.tools) names += (names.empty() ? "" : ", ") + spec.name;
      Message nudge;
      nudge.role = Role::User;
      nudge.content = "[hermit] Your previous response reached me without a tool call and without a message. If you "
                      "called a tool, the call was dropped: either the tool does not exist here or its arguments were "
                      "not one valid JSON object. The tools you can call are: " + names + ". Call one of them, or "
                      "reply with your message as plain text.";
      const std::string notice = "The response had no usable tool call or message; told the model which tools it has (" +
                                 std::to_string(lostCallRecoveries) + "/" + std::to_string(kMaxLostCallRecoveries) + ")";
      nudge.meta = Json::object().set("notice", notice);
      session.messages.push_back(std::move(nudge));
      listener.onNotice(notice);
      checkpoint();
      continue;
    }
    if (!result.message.toolCalls.empty()) lostCallRecoveries = 0;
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

    bool yielded = false;
    for (const auto& call : result.message.toolCalls) {
      Message toolMessage;
      toolMessage.role = Role::Tool;
      toolMessage.toolCallId = call.id;
      if (cancel.cancelled()) {
        // Every tool call needs an answer for the history to stay valid.
        toolMessage.content = "The tool call was cancelled by the user.";
        toolMessage.meta = Json::object().set("tool", call.name).set("error", true);
      } else if (yielded || (options.inputWaiting && options.inputWaiting())) {
        // Nothing new is started either: it would only be let go of at once.
        yielded = true;
        const ToolResult tr = executeCall(call, options, listener, cancel, 0, kNotRunAfterYield);
        toolMessage.content = tr.output;
        toolMessage.meta = toolMeta(call, tr);
      } else {
        const std::string signature = call.name + "\n" + call.arguments;
        repeats = signature == lastSignature ? repeats + 1 : 1;
        lastSignature = signature;
        ToolResult tr = executeCall(call, options, listener, cancel, repeats);
        toolMessage.content = tr.output;
        toolMessage.meta = toolMeta(call, tr);
        if (options.vision) toolMessage.images = std::move(tr.images);
        yielded = tr.yielded;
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
