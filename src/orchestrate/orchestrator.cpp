#include "orchestrate/orchestrator.hpp"

#include <algorithm>

#include "orchestrate/git_snapshot.hpp"
#include "tools/schema.hpp"

namespace hermit {

namespace {

// ------------------------------------------------------------------ prompts

const char* kPlannerRole = R"(You are the PLANNER of a small engineering team working in this repository. You never write code yourself. Investigate the repository with the read-only tools (read, glob, grep, list), then call submit_plan exactly once.

Planning rules:
- Split the request into sequential steps. Each step is one coherent, checkable change that a single engineer finishes in one sitting, for example "add the parser function and its unit tests", never "edit line 3".
- Use as few steps as the request allows. A small change is ONE step. Do not add steps the user did not ask for (no refactors, docs or extra features unless requested).
- The engineer doing a step sees only the user's request, the list of step titles and that step. Make each goal self-contained: name the concrete files, functions, types and behaviour.
- Acceptance criteria must be objectively checkable from the diff and the verification output, and must only require what the user's request requires.
- verify: one non-interactive shell command, run from the project root, that builds the project and runs its tests (check the build files, README, CI configuration). Use null when there is nothing sensible to run.
- If the request needs no change to the repository (a question, an explanation, a review), put your complete answer in "answer" and submit no steps.)";

const char* kImplementerRole = R"(You are an ENGINEER on a team. A planner split the user's request into steps; you implement exactly ONE of them, described below.
- Do only your step. Later steps are done by other engineers; do not start them, but do not break what earlier steps built.
- Inspect the code before you change it. Keep changes minimal and consistent with the surrounding code.
- If a verification command is given, run it before you finish and fix what fails because of your change.
- Do not commit, and do not revert other people's work.
- When you are done, reply with 2-4 sentences: what you changed (files, functions) and anything the reviewer should know. Do not paste the code.)";

const char* kReviewerRole = R"(You are a REVIEWER. You judge ONE step of work done by another engineer: does the change meet the step's acceptance criteria? You may use the read-only tools to look at the code around the change. Finish by calling submit_review exactly once.

Rules:
- Reject ONLY for a blocking defect: the change does not do what the goal / acceptance criteria require, it is incorrect for an input the criteria cover, it breaks existing behaviour, or it will not compile or run.
- For every blocking defect give concrete evidence: the exact location and a specific input or scenario that produces the wrong result. If you cannot name one, it is not blocking.
- Style, naming, comments, extra tests you would like, hypothetical future needs and defensive checks the criteria do not ask for are NOT blocking. Put them in "nits"; they never cause a rejection.
- Work that belongs to other steps of the plan is not missing from this one.
- Trust the verification result shown to you: do not claim build or test failures it does not show.
- Most competent changes should be approved. Approving correct work matters as much as catching broken work.
- verdict must be "reject" if and only if "blocking" is non-empty.)";

std::string tail(const std::string& text, std::size_t maxChars) {
  if (text.size() <= maxChars) return text;
  return "[... " + std::to_string(text.size() - maxChars) + " earlier bytes omitted ...]\n" +
         utf8::sanitize(text.substr(text.size() - maxChars));
}

std::string clip(const std::string& text, std::size_t maxChars) {
  return text.size() <= maxChars ? text : utf8::truncate(text, static_cast<int>(maxChars)) + " …";
}

// ------------------------------------------------------------------- tools

class SubmitPlanTool : public Tool {
 public:
  SubmitPlanTool(int maxSteps, Plan& out, bool& done) : maxSteps_(maxSteps), out_(out), done_(done) {}
  std::string name() const override { return "submit_plan"; }
  std::string description() const override {
    return "Submit the plan for the user's request. Call exactly once, when you understand the repository well enough.";
  }
  Json parameters() const override {
    Json step = schema::object({{"title", schema::prop("string", "Short imperative title")},
                                {"goal", schema::prop("string", "Self-contained description: files, functions, behaviour")},
                                {"files", Json::object().set("type", "array").set("items", Json::object().set("type", "string")).set(
                                              "description", "Files the step will most likely touch")},
                                {"acceptance", schema::prop("string", "Objectively checkable acceptance criteria")}},
                               {"title", "goal", "acceptance"});
    return schema::object(
        {{"summary", schema::prop("string", "Your understanding of the request in 1-3 sentences")},
         {"steps", Json::object().set("type", "array").set("items", step).set("description", "Ordered steps; empty when answering")},
         {"verify", Json::object().set("type", Json::array().push("string").push("null")).set(
                        "description", "Shell command that builds and tests the project, or null")},
         {"answer", schema::prop("string", "Only when no change is needed: the complete answer for the user")}},
        {"summary", "steps"});
  }
  std::string summarize(const Json& args, const ToolContext&) const override {
    return std::to_string(args["steps"].items().size()) + " steps";
  }
  ToolResult execute(const Json& args, ToolContext&) override {
    Plan plan;
    const std::string err = parsePlan(args, maxSteps_, plan);
    if (!err.empty()) throw ToolError(err + " Fix it and call submit_plan again.");
    out_ = std::move(plan);
    done_ = true;
    ToolResult r;
    r.output = "Plan recorded. You are done.";
    r.title = std::to_string(out_.steps.size()) + (out_.steps.size() == 1 ? " step" : " steps");
    return r;
  }

 private:
  int maxSteps_;
  Plan& out_;
  bool& done_;
};

class SubmitReviewTool : public Tool {
 public:
  SubmitReviewTool(Review& out, bool& done) : out_(out), done_(done) {}
  std::string name() const override { return "submit_review"; }
  std::string description() const override { return "Submit your review verdict. Call exactly once."; }
  Json parameters() const override {
    Json issue = schema::object({{"where", schema::prop("string", "File and line or function")},
                                 {"evidence", schema::prop("string", "Specific input or scenario that goes wrong, and how")}},
                                {"where", "evidence"});
    return schema::object(
        {{"blocking", Json::object().set("type", "array").set("items", issue).set("description", "Blocking defects; empty if none")},
         {"nits", Json::object().set("type", "array").set("items", Json::object().set("type", "string")).set(
                      "description", "Non-blocking remarks")},
         {"verdict", Json::object().set("type", "string").set("enum", Json::array().push("approve").push("reject"))}},
        {"blocking", "verdict"});
  }
  std::string summarize(const Json& args, const ToolContext&) const override { return args["verdict"].asString(); }
  ToolResult execute(const Json& args, ToolContext&) override {
    Review review;
    const std::string err = parseReview(args, review);
    if (!err.empty()) throw ToolError(err + " Fix it and call submit_review again.");
    out_ = std::move(review);
    done_ = true;
    ToolResult r;
    r.output = "Review recorded. You are done.";
    r.title = out_.approved ? "approve" : "reject: " + std::to_string(out_.blocking.size()) + " blocking";
    return r;
  }

 private:
  Review& out_;
  bool& done_;
};

ToolRegistry roleTools(const ToolRegistry& all, bool readOnly) {
  static const std::vector<std::string> kReadOnly = {"read", "glob", "grep", "list"};
  ToolRegistry r;
  for (Tool* t : all.all()) {
    if (readOnly && std::find(kReadOnly.begin(), kReadOnly.end(), t->name()) == kReadOnly.end()) continue;
    if (t->name() == kTaskToolName) continue;  // the pipeline delegates, its roles do not
    r.add(std::make_unique<ForwardingTool>(*t));
  }
  return r;
}

struct VerifyResult {
  bool ran = false;
  bool passed = false;
  std::string output;
};

}  // namespace

// ------------------------------------------------------------------ parsing

std::string parsePlan(const Json& args, int maxSteps, Plan& out) {
  out = Plan{};
  out.summary = str::trim(args["summary"].asString());
  out.answer = str::trim(args["answer"].asString());
  out.verify = str::trim(args["verify"].asString());
  if (out.verify == "null" || out.verify == "none") out.verify.clear();
  const Json& steps = args["steps"];
  if (!steps.isArray() && !steps.isNull()) return "\"steps\" must be an array.";
  for (const auto& s : steps.items()) {
    if (!s.isObject()) return "Every step must be an object with title, goal and acceptance.";
    PlanStep step;
    step.title = str::trim(s["title"].asString());
    step.goal = str::trim(s["goal"].asString());
    step.acceptance = str::trim(s["acceptance"].asString());
    if (s["acceptance"].isArray())
      for (const auto& a : s["acceptance"].items()) step.acceptance += (step.acceptance.empty() ? "" : "; ") + a.asString();
    for (const auto& f : s["files"].items())
      if (f.isString() && !f.asString().empty()) step.files.push_back(f.asString());
    if (step.title.empty() || step.goal.empty() || step.acceptance.empty())
      return "Step " + std::to_string(out.steps.size() + 1) + " needs a non-empty title, goal and acceptance.";
    out.steps.push_back(std::move(step));
  }
  if (out.steps.empty() && out.answer.empty()) return "Submit at least one step, or an \"answer\" if no change is needed.";
  if (static_cast<int>(out.steps.size()) > maxSteps)
    return "Too many steps (" + std::to_string(out.steps.size()) + "); merge them into at most " + std::to_string(maxSteps) + ".";
  return {};
}

std::string parseReview(const Json& args, Review& out) {
  out = Review{};
  const std::string verdict = str::trim(args["verdict"].asString());
  if (verdict != "approve" && verdict != "reject") return "\"verdict\" must be \"approve\" or \"reject\".";
  for (const auto& b : args["blocking"].items()) {
    ReviewIssue issue;
    if (b.isString()) {
      issue.evidence = b.asString();
    } else {
      issue.where = str::trim(b["where"].asString());
      issue.evidence = str::trim(b["evidence"].asString());
    }
    if (issue.evidence.empty()) return "Every blocking issue needs concrete \"evidence\"; without evidence it is a nit.";
    out.blocking.push_back(std::move(issue));
  }
  for (const auto& n : args["nits"].items())
    if (n.isString() && !str::trim(n.asString()).empty()) out.nits.push_back(str::trim(n.asString()));
  if (verdict == "approve" && !out.blocking.empty())
    return "Inconsistent review: the verdict is approve but \"blocking\" is not empty. Either reject, or move the items to \"nits\".";
  if (verdict == "reject" && out.blocking.empty())
    return "Inconsistent review: the verdict is reject but no blocking issue with evidence is given. Approve, or name the "
           "blocking defect with evidence.";
  out.approved = verdict == "approve";
  return {};
}

// ---------------------------------------------------------------- the run

AgentOutcome Orchestrator::run(Session& session, const OrchestratorOptions& options, AgentListener& listener,
                               const CancelToken& cancel) {
  AgentOutcome outcome;
  const OrchestrateConfig& cfg = options.config;
  if (session.messages.empty() || session.messages.back().role != Role::User) {
    outcome.status = AgentOutcome::Status::Failed;
    outcome.error = "orchestrate: no request";
    return outcome;
  }
  const std::string request = session.messages.back().content;
  // Earlier conversation, so follow-up requests have context.
  std::string history;
  for (std::size_t i = 0; i + 1 < session.messages.size(); ++i) {
    const Message& m = session.messages[i];
    if (m.role == Role::Tool || m.content.empty()) continue;
    history += "[" + std::string(roleName(m.role)) + "]\n" + clip(m.content, 4000) + "\n\n";
  }
  history = tail(history, 24000);

  if (!GitSnapshots::available(options.root)) {
    outcome.status = AgentOutcome::Status::Failed;
    outcome.error = "the orchestrate agent needs a git repository (it checkpoints and diffs every step); run `git init` or use the build agent";
    return outcome;
  }
  GitSnapshots git(options.root);

  // The report: a single assistant message that grows as work progresses.
  session.messages.push_back(Message{Role::Assistant, "", {}, {}, {}, {}});
  const std::size_t reportIndex = session.messages.size() - 1;
  Json stats = Json::object();
  Json stepStats = Json::array();
  auto save = [&] {
    session.messages[reportIndex].meta = Json::object().set("orchestrate", stats);
    session.updatedMs = nowMs();
    if (options.checkpoint) options.checkpoint(session);
  };
  auto say = [&](const std::string& text) {
    session.messages[reportIndex].content += text;
    listener.onTextDelta(text);
    save();
  };

  // Runs one sub-agent in its own, fresh conversation.
  auto runRole = [&](const char* role, Session& sub, const ToolRegistry& tools, int maxSteps, const std::function<bool()>& stop) {
    AgentRunOptions o;
    o.model = options.model;
    o.systemPrompt = options.systemPrompt + "\n\n<role>\n" + role + "\n</role>";
    o.root = options.root;
    o.maxSteps = maxSteps;
    o.runner = options.runner;
    o.vision = options.vision;
    o.shouldStop = stop;
    Agent agent(client_, tools, permissions_, todos_);
    AgentOutcome r = agent.run(sub, o, listener, cancel);
    if (!sub.messages.empty() && sub.messages.back().role == Role::Assistant && !sub.messages.back().content.empty())
      listener.onTextDelta("\n\n");
    return r;
  };
  auto lastText = [](const Session& s) {
    for (auto it = s.messages.rbegin(); it != s.messages.rend(); ++it)
      if (it->role == Role::Assistant && !str::trim(it->content).empty()) return str::trim(it->content);
    return std::string();
  };
  auto fail = [&](const AgentOutcome& o) {
    outcome = o;
    if (o.status == AgentOutcome::Status::Cancelled) say("\n\n_Interrupted._\n");
    save();
    return outcome;
  };

  std::string startTree;
  try {
    startTree = git.snapshot();
  } catch (const std::exception& e) {
    outcome.status = AgentOutcome::Status::Failed;
    outcome.error = std::string("cannot snapshot the working tree: ") + e.what();
    session.messages.pop_back();
    return outcome;
  }
  stats.set("startTree", startTree);

  // ------------------------------------------------------------ plan
  say("### Planning\n\n");
  Plan plan;
  {
    bool submitted = false;
    ToolRegistry tools = roleTools(tools_, true);
    tools.add(std::make_unique<SubmitPlanTool>(cfg.maxPlanSteps, plan, submitted));
    Session sub = Session::create(session.directory);
    std::string msg;
    if (!history.empty()) msg += "<conversation_so_far>\n" + history + "</conversation_so_far>\n\n";
    msg += "<request>\n" + request + "\n</request>\n\n";
    if (!cfg.verify.empty())
      msg += "The user configured this verification command; use it as \"verify\": " + cfg.verify + "\n\n";
    msg += "Investigate as needed, then call submit_plan.";
    sub.messages.push_back(Message{Role::User, msg, {}, {}, {}, {}});
    for (int nudge = 0; !submitted && nudge < 3; ++nudge) {
      if (nudge > 0)
        sub.messages.push_back(Message{Role::User, "You have not submitted a plan. Call the submit_plan tool now.", {}, {}, {}, {}});
      AgentOutcome r = runRole(kPlannerRole, sub, tools, 40, [&] { return submitted; });
      if (r.status == AgentOutcome::Status::Cancelled || r.status == AgentOutcome::Status::Failed) return fail(r);
    }
    if (!submitted) {
      outcome.status = AgentOutcome::Status::Failed;
      outcome.error = "the planner did not submit a plan";
      return fail(outcome);
    }
  }
  if (!cfg.verify.empty()) plan.verify = cfg.verify;
  stats.set("steps", static_cast<std::int64_t>(plan.steps.size()));

  if (plan.steps.empty()) {
    say(plan.answer + "\n");
    return outcome;
  }
  {
    std::string text = plan.summary.empty() ? "" : plan.summary + "\n\n";
    for (std::size_t i = 0; i < plan.steps.size(); ++i) text += std::to_string(i + 1) + ". " + plan.steps[i].title + "\n";
    text += plan.verify.empty() ? "\nNo verification command.\n" : "\nVerification: `" + plan.verify + "`\n";
    say(text);
    std::vector<TodoItem> todos;
    for (const auto& s : plan.steps) todos.push_back({s.title, "pending"});
    todos_.set(todos);
  }

  // ---------------------------------------------------------- verify
  auto runVerify = [&]() -> VerifyResult {
    VerifyResult v;
    if (plan.verify.empty()) return v;
    PermissionRequest req;
    req.permission = "bash";
    req.patterns = splitShellCommands(plan.verify);
    req.title = "Run the verification command";
    req.detail = plan.verify;
    for (const auto& part : req.patterns) req.alwaysPatterns.push_back(part);
    try {
      permissions_.authorize(req);
    } catch (const PermissionDenied& e) {
      v.output = std::string("verification not run: ") + e.what();
      plan.verify.clear();  // do not ask again
      return v;
    }
    const ToolCall display{"verify_" + randomHex(4), "bash", ""};
    listener.onToolStart(display, plan.verify);
    ProcessResult pr;
    const int timeoutMs = cfg.verifyTimeoutSeconds * 1000;
    try {
      pr = options.runner ? options.runner->run(plan.verify, options.root, timeoutMs, cancel, 4u << 20)
                          : runShell(plan.verify, options.root, timeoutMs, cancel, 4u << 20);
    } catch (const std::exception& e) {
      pr.exitCode = -1;
      pr.output = e.what();
    }
    v.ran = !pr.cancelled;
    v.passed = pr.exitCode == 0 && !pr.timedOut && !pr.cancelled;
    v.output = tail(utf8::sanitize(pr.output), 6000);
    if (pr.timedOut) v.output += "\n[timed out after " + std::to_string(cfg.verifyTimeoutSeconds) + "s]";
    else if (pr.exitCode != 0) v.output += "\n[exit code " + std::to_string(pr.exitCode) + "]";
    ToolResult shown;
    shown.title = "verify · " + plan.verify + (v.passed ? " · passed" : " · failed");
    shown.output = v.output;
    shown.isError = !v.passed;
    listener.onToolEnd(display, shown);
    return v;
  };
  auto describeVerify = [&](const VerifyResult& v) {
    if (!v.ran) return std::string("No verification was run.");
    return "Verification `" + plan.verify + "` " + (v.passed ? "PASSED" : "FAILED") + ". Output (tail):\n```\n" +
           tail(v.output, 4000) + "\n```";
  };

  // A baseline tells whether a failing verification is the step's fault.
  bool gate = false;
  if (!plan.verify.empty()) {
    VerifyResult base = runVerify();
    if (cancel.cancelled()) return fail(AgentOutcome{AgentOutcome::Status::Cancelled, {}});
    gate = base.ran && base.passed;
    stats.set("baselinePassed", gate);
    if (base.ran)
      say(gate ? "Baseline verification passes; every step must keep it passing.\n"
               : "Baseline verification fails before any change, so it is used as information only, not as a gate.\n");
  }

  // ----------------------------------------------------------- steps
  std::vector<std::string> doneSummaries;
  std::vector<std::string> allNits;
  VerifyResult lastVerify;
  for (std::size_t k = 0; k < plan.steps.size(); ++k) {
    const PlanStep& step = plan.steps[k];
    {
      auto todos = todos_.get();
      if (k < todos.size()) todos[k].status = "in_progress";
      todos_.set(todos);
    }
    say("\n### Step " + std::to_string(k + 1) + "/" + std::to_string(plan.steps.size()) + ": " + step.title + "\n\n");
    std::string stepStart = git.snapshot();
    Json st = Json::object().set("title", step.title);
    Json events = Json::array();

    std::string outline;
    for (std::size_t i = 0; i < plan.steps.size(); ++i) {
      outline += std::to_string(i + 1) + ". " + plan.steps[i].title;
      if (i < k) outline += "  [done: " + clip(doneSummaries[i], 300) + "]";
      else if (i == k) outline += "  [YOUR STEP]";
      else outline += "  [later]";
      outline += "\n";
    }
    std::string brief = "<request>\n" + request + "\n</request>\n\n<plan>\n" + outline + "</plan>\n\n<your_step>\nTitle: " +
                        step.title + "\nGoal: " + step.goal + "\n";
    if (!step.files.empty()) {
      brief += "Files likely involved:";
      for (std::size_t i = 0; i < step.files.size(); ++i) brief += (i ? ", " : " ") + step.files[i];
      brief += "\n";
    }
    brief += "Acceptance criteria: " + step.acceptance + "\n</your_step>\n";
    if (!plan.verify.empty())
      brief += "\nVerification command (hermit runs it after you finish; run it yourself first): " + plan.verify + "\n";

    bool stepDone = false;
    std::string lastProblems;
    std::string stepSummary;
    for (int attempt = 1; attempt <= cfg.maxAttempts && !stepDone; ++attempt) {
      if (attempt > 1) {
        say("Rolling back and starting attempt " + std::to_string(attempt) + " with a fresh engineer.\n\n");
        try {
          git.restore(stepStart);
        } catch (const std::exception& e) {
          outcome.status = AgentOutcome::Status::Failed;
          outcome.error = std::string("rollback failed: ") + e.what();
          return fail(outcome);
        }
      }
      Session impl = Session::create(session.directory);
      std::string first = brief;
      if (!lastProblems.empty())
        first += "\nA previous attempt at this step was rolled back. Its problems were:\n" + lastProblems +
                 "\nAvoid repeating them.\n";
      impl.messages.push_back(Message{Role::User, first, {}, {}, {}, {}});
      ToolRegistry implTools = roleTools(tools_, false);

      for (int round = 0; round <= cfg.maxRevisions; ++round) {
        AgentOutcome r = runRole(kImplementerRole, impl, implTools, options.maxSteps, nullptr);
        if (r.status == AgentOutcome::Status::Cancelled || r.status == AgentOutcome::Status::Failed) return fail(r);
        stepSummary = lastText(impl);

        const std::string now = git.snapshot();
        const std::string diff = now == stepStart ? std::string() : git.diff(stepStart, now);
        VerifyResult v = runVerify();
        if (cancel.cancelled()) return fail(AgentOutcome{AgentOutcome::Status::Cancelled, {}});
        lastVerify = v;

        std::string feedback;
        Json ev = Json::object().set("attempt", static_cast<std::int64_t>(attempt)).set("round", static_cast<std::int64_t>(round));
        if (diff.empty()) {
          feedback = "You did not change any file. Implement the step.";
          ev.set("result", "no_change");
          say("No files were changed.\n");
        } else if (gate && v.ran && !v.passed) {
          feedback = describeVerify(v) + "\nThe verification passed before your change. Fix the failure.";
          ev.set("result", "verify_failed");
          say("Verification failed.\n");
        } else if (!cfg.review) {
          ev.set("result", "accepted_no_review");
          stepDone = true;
        } else {
          // Fresh reviewer.
          Review review;
          bool submitted = false;
          ToolRegistry revTools = roleTools(tools_, true);
          revTools.add(std::make_unique<SubmitReviewTool>(review, submitted));
          Session rs = Session::create(session.directory);
          std::string msg = "<request>\n" + request + "\n</request>\n\n<plan>\n" + outline + "</plan>\n\n<step_under_review>\nTitle: " +
                            step.title + "\nGoal: " + step.goal + "\nAcceptance criteria: " + step.acceptance +
                            "\n</step_under_review>\n\n<engineer_summary>\n" + clip(stepSummary, 2000) + "\n</engineer_summary>\n\n" +
                            describeVerify(v) + "\n\nDiff of this step:\n```diff\n" + clip(diff, 120000) +
                            "\n```\n\nReview it, then call submit_review.";
          rs.messages.push_back(Message{Role::User, msg, {}, {}, {}, {}});
          say("Reviewing…\n\n");
          for (int nudge = 0; !submitted && nudge < 3; ++nudge) {
            if (nudge > 0)
              rs.messages.push_back(Message{Role::User, "Call the submit_review tool now with your verdict.", {}, {}, {}, {}});
            AgentOutcome rr = runRole(kReviewerRole, rs, revTools, 25, [&] { return submitted; });
            if (rr.status == AgentOutcome::Status::Cancelled || rr.status == AgentOutcome::Status::Failed) return fail(rr);
          }
          for (const auto& n : review.nits) allNits.push_back(step.title + ": " + n);
          ev.set("nits", static_cast<std::int64_t>(review.nits.size()));
          if (!submitted) {
            // A reviewer that cannot decide must not block the work.
            ev.set("result", "review_missing");
            say("The reviewer gave no verdict; accepting the step.\n");
            stepDone = true;
          } else if (review.approved) {
            ev.set("result", "approved");
            say("Approved.\n");
            stepDone = true;
          } else {
            ev.set("result", "rejected").set("blocking", static_cast<std::int64_t>(review.blocking.size()));
            feedback = "A reviewer found blocking problems with your change:\n";
            std::string shown;
            for (const auto& b : review.blocking) {
              feedback += "- " + (b.where.empty() ? std::string() : b.where + ": ") + b.evidence + "\n";
              shown += "- " + clip((b.where.empty() ? std::string() : b.where + ": ") + b.evidence, 300) + "\n";
            }
            if (v.ran) feedback += "\n" + describeVerify(v) + "\n";
            say("Changes requested:\n" + shown + "\n");
          }
        }
        events.push(ev);
        if (stepDone) break;
        lastProblems = feedback;
        if (round < cfg.maxRevisions) {
          impl.messages.push_back(Message{Role::User, feedback + "\nRevise your change, then reply with a short summary.", {}, {}, {}, {}});
        }
      }
    }
    st.set("events", events).set("done", stepDone);
    stepStats.push(st);
    stats.set("stepResults", stepStats);

    if (!stepDone) {
      // Keep the failed attempt for inspection, return to the last good state.
      std::string patchNote;
      try {
        const std::string now = git.snapshot();
        if (now != stepStart) {
          const fs::path patch = git.stateDir() / ("failed-step-" + session.id + "-" + std::to_string(k + 1) + ".patch");
          fsutil::writeFileAtomic(patch, git.diff(stepStart, now), 0600);
          patchNote = " The last attempt is saved as " + patch.string() + " (apply with `git apply`).";
        }
        git.restore(stepStart);
      } catch (const std::exception& e) {
        patchNote += std::string(" (restoring the step's starting state failed: ") + e.what() + ")";
      }
      say("\n**Step " + std::to_string(k + 1) + " could not be completed** after " + std::to_string(cfg.maxAttempts) +
          (cfg.maxAttempts == 1 ? " attempt" : " attempts") + "; its changes were rolled back." + patchNote +
          "\n\nRemaining problems:\n" + clip(lastProblems, 3000) + "\n");
      outcome.status = AgentOutcome::Status::Failed;
      outcome.error = "step " + std::to_string(k + 1) + " (" + step.title + ") failed; earlier steps were kept";
      return fail(outcome);
    }
    doneSummaries.push_back(stepSummary.empty() ? step.title : stepSummary);
    {
      auto todos = todos_.get();
      if (k < todos.size()) todos[k].status = "completed";
      todos_.set(todos);
    }
  }

  // ---------------------------------------------------------- report
  std::string report = "\n### Done\n\n";
  for (std::size_t i = 0; i < plan.steps.size(); ++i)
    report += "- **" + plan.steps[i].title + "**: " + clip(doneSummaries[i], 600) + "\n";
  try {
    const std::string stat = str::trim(git.diff(startTree, git.snapshot(), true));
    if (!stat.empty()) report += "\n```\n" + stat + "\n```\n";
  } catch (const std::exception&) {
  }
  if (lastVerify.ran) report += std::string("\nVerification: ") + (lastVerify.passed ? "passes" : "**fails**") + "\n";
  if (!allNits.empty()) {
    report += "\nReviewer notes (non-blocking):\n";
    for (std::size_t i = 0; i < allNits.size() && i < 12; ++i) report += "- " + clip(allNits[i], 300) + "\n";
  }
  report += "\nNothing was committed.\n";
  say(report);
  return outcome;
}

}  // namespace hermit
