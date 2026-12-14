#include "core/process.hpp"
#include "fakes.hpp"
#include "orchestrate/git_snapshot.hpp"
#include "orchestrate/orchestrator.hpp"
#include "test.hpp"

using namespace hermit;

namespace {

std::string sh(const fs::path& dir, const std::string& cmd) {
  ProcessResult r = runShell(cmd, dir, 30000, CancelToken(), 1 << 20);
  if (r.exitCode != 0) throw std::runtime_error(cmd + ": " + r.output);
  return r.output;
}

void initRepo(const fs::path& dir) {
  sh(dir, "git init -q . && git config user.email t@t && git config user.name t && git config commit.gpgsign false && "
          "printf 'one\\n' > a.txt && printf 'keep\\n' > b.txt && printf 'build/\\n' > .gitignore && "
          "git add -A && git commit -qm init");
}

struct Quiet : AgentListener {
  std::string text;
  std::vector<std::string> tools;
  void onTextDelta(std::string_view t) override { text += t; }
  void onReasoningDelta(std::string_view) override {}
  void onToolStart(const ToolCall& call, const std::string&) override { tools.push_back(call.name); }
  void onToolEnd(const ToolCall&, const ToolResult&) override {}
};

std::string planArgs(const std::string& verify = "") {
  Json step = Json::object().set("title", "Create out.txt").set("goal", "Create out.txt containing hello").set("acceptance", "out.txt contains hello");
  Json args = Json::object().set("summary", "make a file").set("steps", Json::array().push(step));
  if (!verify.empty()) args.set("verify", verify);
  return args.dump();
}

std::string writeArgs(const std::string& path, const std::string& content) {
  return Json::object().set("filePath", path).set("content", content).dump();
}

const char* kApprove = R"({"blocking": [], "nits": ["could add a newline"], "verdict": "approve"})";
const char* kReject = R"({"blocking": [{"where": "out.txt", "evidence": "contains bye, not hello"}], "verdict": "reject"})";

struct Fixture {
  test::TempDir tmp;
  test::FakeLlm llm;
  ToolRegistry tools = ToolRegistry::withBuiltins();
  test::FixedReply prompter{Reply::Once};
  PermissionService perms{&prompter};
  TodoList todos;
  Session session = Session::create("/proj");
  Quiet listener;
  OrchestratorOptions options;

  Fixture() {
    initRepo(tmp.path());
    options.model = "m";
    options.systemPrompt = "SYSTEM";
    options.root = tmp.path();
    options.maxSteps = 10;
    session.messages.push_back(Message{Role::User, "create out.txt with hello", {}, {}, {}, {}});
  }
  AgentOutcome run() {
    Orchestrator o(llm, tools, perms, todos);
    return o.run(session, options, listener, CancelToken());
  }
  bool exists(const std::string& rel) const { return fs::exists(tmp.path() / rel); }
  std::string read(const std::string& rel) const { return fsutil::readFile(tmp.path() / rel, 1 << 20); }
};

}  // namespace

TEST(git_snapshot_restore_round_trip_leaves_index_alone) {
  test::TempDir tmp;
  initRepo(tmp.path());
  sh(tmp.path(), "printf 'staged\\n' > staged.txt && git add staged.txt && mkdir -p build && echo x > build/o");
  const std::string statusBefore = sh(tmp.path(), "git status --porcelain");
  GitSnapshots git(tmp.path());
  const std::string start = git.snapshot();
  CHECK_EQ(git.snapshot(), start);  // deterministic

  sh(tmp.path(), "printf 'two\\n' > a.txt && rm b.txt && mkdir -p new/dir && echo n > new/dir/f.txt && echo y > build/o2 && "
                 "mkdir -p pkg/__pycache__ && echo c > pkg/__pycache__/m.pyc");
  const std::string changed = git.snapshot();
  CHECK(changed != start);
  const std::string diff = git.diff(start, changed);
  CHECK(diff.find("+two") != std::string::npos);
  CHECK(diff.find("new/dir/f.txt") != std::string::npos);
  CHECK(diff.find("build/o2") == std::string::npos);  // ignored files are not part of snapshots
  CHECK(diff.find("__pycache__") == std::string::npos);

  git.restore(start);
  CHECK_EQ(fsutil::readFile(tmp.path() / "a.txt", 100), std::string("one\n"));
  CHECK(fs::exists(tmp.path() / "b.txt"));
  CHECK(!fs::exists(tmp.path() / "new"));
  CHECK(fs::exists(tmp.path() / "build/o2"));  // ignored files are left alone
  CHECK(fs::exists(tmp.path() / "pkg/__pycache__/m.pyc"));  // and so are interpreter caches
  fs::remove_all(tmp.path() / "pkg");
  CHECK_EQ(sh(tmp.path(), "git status --porcelain"), statusBefore);
  CHECK_EQ(git.snapshot(), start);
}

TEST(orchestrate_parse_plan_and_review_validation) {
  Plan plan;
  CHECK(parsePlan(Json::parse(planArgs("make test")), 6, plan).empty());
  CHECK_EQ(plan.steps.size(), std::size_t(1));
  CHECK_EQ(plan.verify, std::string("make test"));
  CHECK(!parsePlan(Json::parse(R"({"summary": "x", "steps": []})"), 6, plan).empty());
  CHECK(parsePlan(Json::parse(R"({"summary": "x", "steps": [], "answer": "42"})"), 6, plan).empty());
  CHECK(!parsePlan(Json::parse(R"({"steps": [{"title": "t", "goal": ""}]})"), 6, plan).empty());
  CHECK(!parsePlan(Json::parse(planArgs()), 0, plan).empty());

  Review review;
  CHECK(parseReview(Json::parse(kApprove), review).empty());
  CHECK(review.approved);
  CHECK_EQ(review.nits.size(), std::size_t(1));
  CHECK(parseReview(Json::parse(kReject), review).empty());
  CHECK(!review.approved);
  // Inconsistent verdicts are sent back to the reviewer.
  CHECK(!parseReview(Json::parse(R"({"blocking": [], "verdict": "reject"})"), review).empty());
  CHECK(!parseReview(Json::parse(R"({"blocking": [{"where": "x", "evidence": "y"}], "verdict": "approve"})"), review).empty());
  CHECK(!parseReview(Json::parse(R"({"blocking": [{"where": "x"}], "verdict": "reject"})"), review).empty());
}

TEST(orchestrate_happy_path_plan_implement_verify_review) {
  Fixture f;
  f.options.config.verify = "grep -q hello out.txt";
  f.llm.script = {test::FakeLlm::call("submit_plan", planArgs()),
                  test::FakeLlm::call("write", writeArgs("out.txt", "hello\n")), test::FakeLlm::text("Created out.txt."),
                  test::FakeLlm::call("submit_review", kApprove)};
  AgentOutcome out = f.run();
  CHECK(out.status == AgentOutcome::Status::Completed);
  CHECK_EQ(f.read("out.txt"), std::string("hello\n"));
  CHECK(f.llm.script.empty());
  // Planner and reviewer got read-only tools plus their submit tool; the implementer everything else.
  auto names = [](const ChatRequest& r) {
    std::vector<std::string> n;
    for (const auto& t : r.tools) n.push_back(t.name);
    return n;
  };
  const auto planner = names(f.llm.requests[0]);
  CHECK(std::find(planner.begin(), planner.end(), "submit_plan") != planner.end());
  CHECK(std::find(planner.begin(), planner.end(), "write") == planner.end());
  const auto impl = names(f.llm.requests[1]);
  CHECK(std::find(impl.begin(), impl.end(), "write") != impl.end());
  CHECK(std::find(impl.begin(), impl.end(), "submit_plan") == impl.end());
  // Fresh contexts: the implementer and reviewer each start with a single user message.
  CHECK_EQ(f.llm.requests[1].messages.size(), std::size_t(2));
  CHECK_EQ(f.llm.requests[3].messages.size(), std::size_t(2));
  CHECK(f.llm.requests[3].messages[1].content.find("+hello") != std::string::npos);  // reviewer sees the diff
  CHECK(f.llm.requests[3].messages[1].content.find("PASSED") != std::string::npos);
  // One report message, persisted with stats.
  CHECK_EQ(f.session.messages.size(), std::size_t(2));
  const Message& report = f.session.messages.back();
  CHECK(report.role == Role::Assistant);
  CHECK(report.content.find("### Done") != std::string::npos);
  CHECK(report.content.find("could add a newline") != std::string::npos);
  CHECK(report.meta["orchestrate"]["stepResults"].at(0)["done"].asBool());
}

TEST(orchestrate_rejection_goes_back_to_the_same_implementer) {
  Fixture f;
  f.llm.script = {test::FakeLlm::call("submit_plan", planArgs()),
                  test::FakeLlm::call("write", writeArgs("out.txt", "bye\n")), test::FakeLlm::text("Done."),
                  test::FakeLlm::call("submit_review", kReject),
                  test::FakeLlm::call("write", writeArgs("out.txt", "hello\n"), "call_2"), test::FakeLlm::text("Fixed."),
                  test::FakeLlm::call("submit_review", kApprove)};
  AgentOutcome out = f.run();
  CHECK(out.status == AgentOutcome::Status::Completed);
  CHECK_EQ(f.read("out.txt"), std::string("hello\n"));
  // The revision continues the implementer's conversation with the reviewer's evidence.
  const ChatRequest& revision = f.llm.requests[4];
  CHECK(revision.messages.back().content.find("contains bye, not hello") != std::string::npos);
  CHECK(revision.messages.size() > 3);
}

TEST(orchestrate_rolls_back_before_a_fresh_attempt) {
  Fixture f;
  f.options.config.maxRevisions = 0;
  f.options.config.maxAttempts = 2;
  f.llm.script = {test::FakeLlm::call("submit_plan", planArgs()),
                  test::FakeLlm::call("write", writeArgs("wrong.txt", "bye\n")), test::FakeLlm::text("Done."),
                  test::FakeLlm::call("submit_review", kReject),
                  test::FakeLlm::call("write", writeArgs("out.txt", "hello\n"), "call_2"), test::FakeLlm::text("Done again."),
                  test::FakeLlm::call("submit_review", kApprove)};
  AgentOutcome out = f.run();
  CHECK(out.status == AgentOutcome::Status::Completed);
  CHECK(!f.exists("wrong.txt"));
  CHECK(f.exists("out.txt"));
  // The fresh engineer hears what went wrong before.
  CHECK_EQ(f.llm.requests[4].messages.size(), std::size_t(2));
  CHECK(f.llm.requests[4].messages[1].content.find("rolled back") != std::string::npos);
}

TEST(orchestrate_failed_step_is_rolled_back_and_saved) {
  Fixture f;
  f.options.config.maxRevisions = 0;
  f.options.config.maxAttempts = 1;
  f.llm.script = {test::FakeLlm::call("submit_plan", planArgs()),
                  test::FakeLlm::call("write", writeArgs("out.txt", "bye\n")), test::FakeLlm::text("Done."),
                  test::FakeLlm::call("submit_review", kReject)};
  AgentOutcome out = f.run();
  CHECK(out.status == AgentOutcome::Status::Failed);
  CHECK(!f.exists("out.txt"));
  bool patch = false;
  for (const auto& e : fs::directory_iterator(f.tmp.path() / ".git" / "hermit"))
    if (e.path().extension() == ".patch") patch = fsutil::readFile(e.path(), 1 << 20).find("+bye") != std::string::npos;
  CHECK(patch);
}

TEST(orchestrate_verification_gate_and_answer_only_plans) {
  {
    // Baseline passes, so a step that breaks it is sent back without review.
    Fixture f;
    f.options.config.verify = "test -f b.txt";
    f.options.config.maxRevisions = 1;
    f.options.config.maxAttempts = 1;
    f.llm.script = {test::FakeLlm::call("submit_plan", planArgs()),
                    test::FakeLlm::call("bash", R"({"command": "rm b.txt && echo hello > out.txt"})"), test::FakeLlm::text("Done."),
                    test::FakeLlm::call("write", writeArgs("b.txt", "keep\n"), "call_2"), test::FakeLlm::text("Restored b."),
                    test::FakeLlm::call("submit_review", kApprove)};
    AgentOutcome out = f.run();
    CHECK(out.status == AgentOutcome::Status::Completed);
    CHECK(f.llm.requests[3].messages.back().content.find("FAILED") != std::string::npos);
    CHECK(f.exists("b.txt"));
  }
  {
    Fixture f;
    f.llm.script = {test::FakeLlm::call("submit_plan", R"({"summary": "q", "steps": [], "answer": "It is 42."})")};
    AgentOutcome out = f.run();
    CHECK(out.status == AgentOutcome::Status::Completed);
    CHECK(f.session.messages.back().content.find("It is 42.") != std::string::npos);
  }
  {
    // A planner that never submits is nudged, then the run fails cleanly.
    Fixture f;
    f.llm.script = {test::FakeLlm::text("thinking"), test::FakeLlm::text("still thinking"), test::FakeLlm::text("hmm")};
    AgentOutcome out = f.run();
    CHECK(out.status == AgentOutcome::Status::Failed);
    CHECK(f.llm.requests[1].messages.back().content.find("submit_plan") != std::string::npos);
  }
}
