// The task tool: lets the model hand a self-contained job to a sub-agent that
// works in a fresh conversation and reports back only its result.
#include "tools/schema.hpp"
#include "tools/tool.hpp"

namespace hermit {

namespace {

class TaskTool : public Tool {
 public:
  std::string name() const override { return kTaskToolName; }
  std::string description() const override {
    return "Launch a sub-agent: a separate agent with a fresh, empty context that works on one self-contained task with "
           "the same tools you have (except this one) and returns a final report. Only the report comes back to you, so "
           "the files it reads and the commands it runs do not fill your context. Use it for work that needs many tool "
           "calls but whose result is short: searching or understanding a large part of the codebase, investigating a "
           "failure, or an independent, well-specified change. Do not use it for something you can do in one or two "
           "tool calls. The sub-agent sees nothing of this conversation: put everything it needs in the prompt (the "
           "goal, relevant paths and names, constraints, and exactly what to report back). It cannot ask questions. "
           "Its changes to files are real; check its report before relying on it.";
  }
  Json parameters() const override {
    return schema::object({{"description", schema::prop("string", "Short label for the task (3-6 words), shown to the user")},
                           {"prompt", schema::prop("string", "The complete, self-contained task for the sub-agent")}},
                          {"description", "prompt"});
  }
  std::string summarize(const Json& args, const ToolContext&) const override {
    const std::string label = str::trim(args["description"].asString());
    return label.empty() ? utf8::truncate(str::trim(args["prompt"].asString()), 60) : label;
  }
  ToolResult execute(const Json& args, ToolContext& ctx) override {
    const std::string prompt = str::trim(stringArg(args, {"prompt", "task"}));
    if (prompt.empty()) throw ToolError("'prompt' must not be empty");
    if (!ctx.subagents) throw ToolError("sub-agents are not available here; do the work yourself");
    if (ctx.permissions) {
      PermissionRequest req;
      req.permission = name();
      req.patterns = {"*"};
      req.title = "Launch a sub-agent: " + summarize(args, ctx);
      req.detail = prompt;
      req.alwaysPatterns = {"*"};
      ctx.permissions->authorize(req);
    }
    const SubagentResult sub = ctx.subagents->run(prompt);
    ToolResult result;
    result.title = summarize(args, ctx) + " · " + std::to_string(sub.toolCalls) + (sub.toolCalls == 1 ? " tool call" : " tool calls");
    if (sub.ok) {
      result.output = sub.text.empty() ? "The sub-agent finished without a report." : sub.text;
      return result;
    }
    result.isError = true;
    result.output = "The sub-agent did not finish: " + sub.error + ".";
    if (!sub.text.empty()) result.output += "\nIts last message was:\n" + sub.text;
    result.output += "\nFiles it changed before stopping stay changed.";
    return result;
  }
};

}  // namespace

std::unique_ptr<Tool> makeTaskTool() { return std::make_unique<TaskTool>(); }

}  // namespace hermit
