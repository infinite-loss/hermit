#include <thread>

#include "agent/agent.hpp"
#include "agent/compact.hpp"
#include "app/engine.hpp"
#include "fakes.hpp"
#include "test.hpp"
#include "tools/jobs.hpp"

using namespace hermit;

namespace {
struct Recorder : AgentListener {
  std::string text;
  std::vector<std::string> started, ended;
  std::vector<ToolResult> results;
  std::vector<std::string> users, notices;
  void onNotice(const std::string& notice) override { notices.push_back(notice); }
  bool noticed(const std::string& part) const {
    return std::any_of(notices.begin(), notices.end(), [&](const std::string& n) { return n.find(part) != std::string::npos; });
  }
  std::function<void(const ToolCall&)> onStart;
  void onUserMessage(const Message& message) override { users.push_back(message.content); }
  void onTextDelta(std::string_view t) override { text += t; }
  void onReasoningDelta(std::string_view) override {}
  void onToolStart(const ToolCall& call, const std::string& summary) override {
    started.push_back(call.name + ":" + summary);
    if (onStart) onStart(call);
  }
  void onToolEnd(const ToolCall& call, const ToolResult& result) override {
    ended.push_back(call.name);
    results.push_back(result);
  }
};

struct AgentFixture {
  test::TempDir tmp;
  test::FakeLlm llm;
  ToolRegistry tools = ToolRegistry::withBuiltins();
  test::FixedReply prompter{Reply::Reject};
  PermissionService perms{&prompter};
  TodoList todos;
  Agent agent{llm, tools, perms, todos};
  Session session = Session::create("/proj");
  Recorder rec;
  AgentRunOptions options;

  AgentFixture() {
    options.model = "m";
    options.systemPrompt = "SYSTEM";
    options.root = tmp.path();
    options.maxSteps = 10;
    session.messages.push_back(Message{Role::User, "do it", {}, {}, {}, {}});
  }
  AgentOutcome run(const CancelToken& cancel = CancelToken()) { return agent.run(session, options, rec, cancel); }
};
}  // namespace

TEST(session_store_round_trip_listing_and_privacy) {
  test::TempDir tmp;
  SessionStore store(tmp.path() / "sessions");
  Session a = Session::create("/proj/a");
  a.title = "First";
  a.messages.push_back(Message{Role::User, "hi", {}, {}, {}, {}});
  a.lastUsage.totalTokens = 12;
  a.updatedMs = 1000;
  Session b = Session::create("/proj/a");
  b.title = "Second";
  b.updatedMs = 2000;
  Session other = Session::create("/proj/b");
  store.save(a);
  store.save(b);
  store.save(other);

  auto loaded = store.load(a.id);
  CHECK(loaded.has_value());
  CHECK_EQ(loaded->title, std::string("First"));
  CHECK_EQ(loaded->messages.at(0).content, std::string("hi"));
  CHECK_EQ(loaded->lastUsage.totalTokens, std::int64_t(12));
  auto list = store.list("/proj/a");
  CHECK_EQ(list.size(), std::size_t(2));
  CHECK_EQ(list.at(0).title, std::string("Second"));  // newest first
  const auto file = tmp.path() / "sessions" / (a.id + ".json");
  CHECK_EQ(static_cast<int>(fs::status(file).permissions() & fs::perms::mask), 0600);
  CHECK_EQ(static_cast<int>(fs::status(tmp.path() / "sessions").permissions() & fs::perms::mask), 0700);

  CHECK(store.remove(a.id));
  CHECK(!store.load(a.id).has_value());
  fsutil::writeFileAtomic(tmp.path() / "sessions" / "broken.json", "{ nope");
  CHECK_EQ(store.list("/proj/a").size(), std::size_t(1));  // corrupt files are skipped
}

TEST(session_ids_cannot_escape_the_store) {
  test::TempDir tmp;
  SessionStore store(tmp.path());
  CHECK(!Session::validId("../../etc/passwd"));
  CHECK(!Session::validId(""));
  CHECK(Session::validId(Session::create("x").id));
  CHECK(!store.load("../outside").has_value());
  CHECK_THROWS(store.remove("a/b"));
}

TEST(agent_answers_without_tools) {
  AgentFixture f;
  f.llm.script.push_back(test::FakeLlm::text("All done."));
  AgentOutcome out = f.run();
  CHECK(out.status == AgentOutcome::Status::Completed);
  CHECK_EQ(f.rec.text, std::string("All done."));
  CHECK_EQ(f.session.messages.size(), std::size_t(2));
  const ChatRequest& req = f.llm.requests.at(0);
  CHECK(req.messages.at(0).role == Role::System);
  CHECK_EQ(req.messages.at(0).content, std::string("SYSTEM"));
  CHECK_EQ(req.tools.size(), std::size_t(12));
}

TEST(agent_recovers_when_a_response_hits_the_output_limit) {
  AgentFixture f;
  ChatResult cut = test::FakeLlm::text("");
  cut.message.reasoning = std::string(10000, 'r');
  cut.finishReason = "length";
  f.llm.script.push_back(cut);
  f.llm.script.push_back(test::FakeLlm::text("Done in steps."));
  AgentOutcome out = f.run();
  CHECK(out.status == AgentOutcome::Status::Completed);
  // user, cut assistant, nudge, assistant
  CHECK_EQ(f.session.messages.size(), std::size_t(4));
  CHECK(f.session.messages[1].reasoning.size() < 2100);  // the runaway reasoning is not sent back whole
  CHECK(f.session.messages[2].role == Role::User);
  CHECK(f.session.messages[2].content.find("output token limit") != std::string::npos);
  CHECK(f.session.messages[2].meta["notice"].isString());
  CHECK_EQ(f.llm.requests.size(), std::size_t(2));

  // It gives up after two retries.
  AgentFixture g;
  for (int i = 0; i < 3; ++i) g.llm.script.push_back(cut);
  out = g.run();
  CHECK(out.status == AgentOutcome::Status::Failed);
  CHECK(out.error.find("output token limit") != std::string::npos);
  CHECK_EQ(g.llm.requests.size(), std::size_t(3));
}

TEST(agent_recovers_when_the_endpoint_drops_a_tool_call) {
  // What SGLang streams when the model calls a tool that was not offered.
  AgentFixture f;
  f.llm.script.push_back(test::FakeLlm::text("arguments\": {\"command\": \"git status\", \"workdir\": \"/x\"}}\n"));
  f.llm.script.push_back(test::FakeLlm::text(""));
  f.llm.script.push_back(test::FakeLlm::text("There are no changes."));
  AgentOutcome out = f.run();
  CHECK(out.status == AgentOutcome::Status::Completed);
  // user, fragment, nudge, nudge (the empty response is not kept), answer
  CHECK_EQ(f.session.messages.size(), std::size_t(5));
  CHECK(f.session.messages[2].role == Role::User);
  CHECK(f.session.messages[2].content.find("read, ") != std::string::npos);
  CHECK(f.session.messages[2].meta["notice"].isString());
  CHECK(f.session.messages[3].role == Role::User);
  CHECK_EQ(f.session.messages[4].content, std::string("There are no changes."));

  // It gives up after two in a row and keeps the old behaviour.
  AgentFixture g;
  for (int i = 0; i < 3; ++i) g.llm.script.push_back(test::FakeLlm::text(""));
  out = g.run();
  CHECK(out.status == AgentOutcome::Status::Failed);
  CHECK(out.error.find("empty response") != std::string::npos);
  CHECK_EQ(g.llm.requests.size(), std::size_t(3));

  // Ordinary answers are left alone, also when they end in braces.
  for (const char* answer : {"Done.", "Use `f({{1, 2}})`.\n```cpp\nstd::map<int, int> m{{1, 2}};\n```", "The config is {\"a\": {\"b\": 1}} now."}) {
    AgentFixture h;
    h.llm.script.push_back(test::FakeLlm::text(answer));
    CHECK(h.run().status == AgentOutcome::Status::Completed);
    CHECK_EQ(h.llm.requests.size(), std::size_t(1));
  }
}

TEST(agent_runs_tools_and_feeds_results_back) {
  AgentFixture f;
  fsutil::writeFileAtomic(f.tmp.path() / "note.txt", "remember the milk\n");
  f.llm.script.push_back(test::FakeLlm::call("read", R"({"filePath":"note.txt"})", "c1"));
  f.llm.script.push_back(test::FakeLlm::call("edit", R"({"filePath":"note.txt","oldString":"milk","newString":"bread"})", "c2"));
  f.llm.script.push_back(test::FakeLlm::text("Updated."));
  int checkpoints = 0;
  f.options.checkpoint = [&](const Session&) { ++checkpoints; };
  AgentOutcome out = f.run();
  CHECK(out.status == AgentOutcome::Status::Completed);
  CHECK_EQ(fsutil::readFile(f.tmp.path() / "note.txt"), std::string("remember the bread\n"));
  // user, assistant(call), tool, assistant(call), tool, assistant
  CHECK_EQ(f.session.messages.size(), std::size_t(6));
  CHECK(f.session.messages[2].role == Role::Tool);
  CHECK_EQ(f.session.messages[2].toolCallId, std::string("c1"));
  CHECK(f.session.messages[2].content.find("remember the milk") != std::string::npos);
  CHECK(f.session.messages[4].meta["diff"].asString().find("+remember the bread") != std::string::npos);
  CHECK_EQ(f.rec.started.at(0), std::string("read:note.txt"));
  CHECK_EQ(f.rec.ended.size(), std::size_t(2));
  CHECK(checkpoints >= 5);
  // The third request carries the whole history.
  CHECK_EQ(f.llm.requests.at(2).messages.size(), std::size_t(6));
}

namespace {
// Two tool rounds whose results are too large to be kept side by side when
// the history is compacted (the recent part is at least 8000 characters).
void scriptTwoBigReads(AgentFixture& f, std::int64_t usedAfterFirst, std::int64_t usedAfterSecond, int lineCount = 100) {
  auto lines = [&](char fill) {
    std::string text;
    for (int i = 0; i < lineCount; ++i) text += std::string(60, fill) + "\n";
    return text;
  };
  fsutil::writeFileAtomic(f.tmp.path() / "one.txt", lines('a'));
  fsutil::writeFileAtomic(f.tmp.path() / "two.txt", lines('b'));
  f.llm.script.push_back(test::FakeLlm::used(test::FakeLlm::call("read", R"({"filePath":"one.txt"})", "c1"), usedAfterFirst));
  f.llm.script.push_back(test::FakeLlm::used(test::FakeLlm::call("read", R"({"filePath":"two.txt"})", "c2"), usedAfterSecond));
}
}  // namespace

TEST(agent_compacts_the_history_when_the_context_fills_up) {
  AgentFixture f;
  f.options.autoCompact = true;
  f.options.contextWindow = 1000;
  scriptTwoBigReads(f, 500, 900);
  f.llm.script.push_back(test::FakeLlm::text("SUMMARY: read one.txt, all a's."));
  f.llm.script.push_back(test::FakeLlm::text("Finished."));
  AgentOutcome out = f.run();
  CHECK(out.status == AgentOutcome::Status::Completed);
  CHECK(f.rec.noticed("Context 90% full (900 of 1000 tokens)"));
  CHECK(f.rec.noticed("Compacted: a summary replaces the first 3 of 5 messages"));

  // The third request asks for the summary of what is not kept: no tools, the first round only.
  CHECK_EQ(f.llm.requests.size(), std::size_t(4));
  const ChatRequest& summarise = f.llm.requests.at(2);
  CHECK(summarise.tools.empty());
  CHECK(summarise.messages.back().content.find("do it") != std::string::npos);
  CHECK(summarise.messages.back().content.find("aaaa") != std::string::npos);
  CHECK(summarise.messages.back().content.find("bbbb") == std::string::npos);

  // question, summary, note, the last round as it was (call, result), the answer.
  const auto& m = f.session.messages;
  CHECK_EQ(m.size(), std::size_t(6));
  CHECK_EQ(m[0].meta["display"].asString(), std::string("Conversation compacted"));
  CHECK_EQ(m[1].content, std::string("SUMMARY: read one.txt, all a's."));
  CHECK(m[2].role == Role::User);
  CHECK(m[2].meta["notice"].isString());
  CHECK(m[2].content.find("<user_message>\ndo it\n</user_message>") != std::string::npos);
  CHECK(m[3].role == Role::Assistant);
  CHECK_EQ(m[3].toolCalls.at(0).id, std::string("c2"));
  CHECK(m[4].role == Role::Tool);
  CHECK(m[4].content.find("bbbb") != std::string::npos);
  CHECK_EQ(m[5].content, std::string("Finished."));
  // The model goes on from exactly that.
  CHECK_EQ(f.llm.requests.at(3).messages.size(), std::size_t(6));  // system + the five before the answer
  CHECK(f.llm.requests.at(3).messages.back().role == Role::Tool);

  // Switched off, the history is left alone.
  AgentFixture g;
  g.options.contextWindow = 1000;
  scriptTwoBigReads(g, 500, 900);
  g.llm.script.push_back(test::FakeLlm::text("Finished."));
  CHECK(g.run().status == AgentOutcome::Status::Completed);
  CHECK_EQ(g.session.messages.size(), std::size_t(6));
  CHECK(g.rec.notices.empty());
}

TEST(agent_compacts_when_the_endpoint_refuses_a_request_as_too_long) {
  AgentFixture f;
  f.options.autoCompact = true;  // no context size known: nothing announces the overflow
  scriptTwoBigReads(f, 0, 0, 300);
  f.llm.script.push_back(test::FakeLlm::error("This model's maximum context length is 1000 tokens. However, you requested 1400 tokens."));
  f.llm.script.push_back(test::FakeLlm::text("SUMMARY"));
  f.llm.script.push_back(test::FakeLlm::text("Finished."));
  AgentOutcome out = f.run();
  CHECK(out.status == AgentOutcome::Status::Completed);
  CHECK(f.rec.noticed("did not fit the model's context window"));
  CHECK_EQ(f.session.messages.size(), std::size_t(6));
  CHECK_EQ(f.session.messages[1].content, std::string("SUMMARY"));
  CHECK_EQ(f.session.messages[5].content, std::string("Finished."));

  // Once per request: an endpoint that still refuses ends the run with its error.
  AgentFixture g;
  g.options.autoCompact = true;
  scriptTwoBigReads(g, 0, 0, 300);
  g.llm.script.push_back(test::FakeLlm::error("maximum context length exceeded"));
  g.llm.script.push_back(test::FakeLlm::text("SUMMARY"));
  g.llm.script.push_back(test::FakeLlm::error("maximum context length exceeded"));
  out = g.run();
  CHECK(out.status == AgentOutcome::Status::Failed);
  CHECK(out.error.find("maximum context length") != std::string::npos);

  // Other errors, and overflows with compaction off, fail as before.
  AgentFixture h;
  scriptTwoBigReads(h, 0, 0, 300);
  h.llm.script.push_back(test::FakeLlm::error("maximum context length exceeded"));
  CHECK(h.run().status == AgentOutcome::Status::Failed);
  CHECK_EQ(h.session.messages.size(), std::size_t(5));
  CHECK(looksLikeContextOverflow("the request exceeds the available context size, try increasing it"));
  CHECK(!looksLikeContextOverflow("connection refused"));
}

TEST(a_failed_compaction_does_not_end_the_run) {
  AgentFixture f;
  f.options.autoCompact = true;
  f.options.contextWindow = 1000;
  scriptTwoBigReads(f, 500, 900);
  f.llm.script.push_back(test::FakeLlm::error("out of memory"));
  f.llm.script.push_back(test::FakeLlm::text("Finished anyway."));
  AgentOutcome out = f.run();
  CHECK(out.status == AgentOutcome::Status::Completed);
  CHECK(f.rec.noticed("Compaction failed: out of memory"));
  CHECK_EQ(f.session.messages.size(), std::size_t(6));  // untouched: user, two rounds, answer
  CHECK_EQ(f.session.messages[0].content, std::string("do it"));

  // With everything recent there is nothing to summarise, and it says so once.
  AgentFixture g;
  g.options.autoCompact = true;
  g.options.contextWindow = 1000;
  g.llm.script.push_back(test::FakeLlm::used(test::FakeLlm::call("list", R"({"path":"."})", "c1"), 900));
  g.llm.script.push_back(test::FakeLlm::used(test::FakeLlm::call("list", R"({"path":"."})", "c2"), 950));
  g.llm.script.push_back(test::FakeLlm::text("Finished."));
  CHECK(g.run().status == AgentOutcome::Status::Completed);
  CHECK_EQ(std::count_if(g.rec.notices.begin(), g.rec.notices.end(), [](const std::string& n) { return n.find("Nothing to compact") == 0; }), 1);
  CHECK_EQ(g.llm.requests.size(), std::size_t(3));
}

TEST(compaction_keeps_what_the_user_asked_for) {
  test::FakeLlm llm;
  CompactOptions options;
  options.model = "m";
  options.contextWindow = 10000;  // 8000 characters may stay as they are
  options.keepRecent = true;
  auto round = [](Session& s, const std::string& id, char fill) {
    Message call{Role::Assistant, "", {}, {}, {}, {}};
    call.toolCalls.push_back({id, "read", "{}"});
    s.messages.push_back(call);
    Message result{Role::Tool, std::string(15000, fill), {}, {}, {}, {}};
    result.toolCallId = id;
    s.messages.push_back(result);
  };

  // Compacted twice: the request is carried from one note to the next.
  Session session = Session::create("/proj");
  Message first{Role::User, "expanded text of the request", {}, {}, {}, {}};
  first.meta = Json::object().set("display", "port the parser to @grammar.txt");
  session.messages.push_back(first);
  round(session, "c1", 'a');
  round(session, "c2", 'b');
  llm.script.push_back(test::FakeLlm::text("FIRST SUMMARY"));
  CHECK(compactSession(llm, session, options, CancelToken()));
  CHECK_EQ(session.messages.size(), std::size_t(5));
  CHECK(session.messages[2].content.find("port the parser to @grammar.txt") != std::string::npos);
  round(session, "c3", 'c');
  llm.script.push_back(test::FakeLlm::text("SECOND SUMMARY"));
  CHECK(compactSession(llm, session, options, CancelToken()));
  CHECK_EQ(session.messages.size(), std::size_t(5));
  CHECK_EQ(session.messages[1].content, std::string("SECOND SUMMARY"));
  CHECK(session.messages[2].content.find("port the parser to @grammar.txt") != std::string::npos);
  CHECK_EQ(session.messages[3].toolCalls.at(0).id, std::string("c3"));
  CHECK(llm.requests.at(1).messages.back().content.find("FIRST SUMMARY") != std::string::npos);
  // A result larger than everything that may stay is kept in part.
  CHECK(session.messages[4].content.size() < 13000);
  CHECK(session.messages[4].content.find("cut by hermit") != std::string::npos);

  // A message the user just sent stays as it is, and needs no note before it.
  Session fresh = Session::create("/proj");
  fresh.messages.push_back(Message{Role::User, "old question", {}, {}, {}, {}});
  fresh.messages.push_back(Message{Role::Assistant, std::string(30000, 'x'), {}, {}, {}, {}});
  fresh.messages.push_back(Message{Role::User, "new question", {}, {}, {}, {}});
  llm.script.push_back(test::FakeLlm::text("THIRD SUMMARY"));
  CHECK(compactSession(llm, fresh, options, CancelToken()));
  CHECK_EQ(fresh.messages.size(), std::size_t(3));
  CHECK_EQ(fresh.messages[2].content, std::string("new question"));

  // Nothing but recent messages: left alone, and the model is not asked.
  Session small = Session::create("/proj");
  small.messages.push_back(Message{Role::User, "hi", {}, {}, {}, {}});
  CHECK(!compactSession(llm, small, options, CancelToken()));
  CHECK_EQ(llm.requests.size(), std::size_t(3));
}

TEST(agent_takes_messages_the_user_sends_during_a_run) {
  AgentFixture f;
  fsutil::writeFileAtomic(f.tmp.path() / "note.txt", "remember the milk\n");
  f.llm.script.push_back(test::FakeLlm::call("read", R"({"filePath":"note.txt"})", "c1"));
  f.llm.script.push_back(test::FakeLlm::text("Bread it is."));
  std::vector<std::string> typed;
  f.rec.onStart = [&](const ToolCall&) { typed.push_back("make it bread"); };  // arrives while the tool runs
  f.options.pendingInput = [&] {
    std::vector<Message> out;
    for (const auto& text : typed) out.push_back(Message{Role::User, text, {}, {}, {}, {}});
    typed.clear();
    return out;
  };
  int checkpoints = 0;
  f.options.checkpoint = [&](const Session& s) {
    if (s.messages.back().role == Role::User) ++checkpoints;
  };
  AgentOutcome out = f.run();
  CHECK(out.status == AgentOutcome::Status::Completed);
  // The tool call is answered first, then the model reads the message: user, call, result, user, answer.
  CHECK_EQ(f.session.messages.size(), std::size_t(5));
  CHECK(f.session.messages[2].role == Role::Tool);
  CHECK(f.session.messages[3].role == Role::User);
  CHECK_EQ(f.session.messages[3].content, std::string("make it bread"));
  CHECK_EQ(f.llm.requests.size(), std::size_t(2));
  CHECK_EQ(f.llm.requests.at(0).messages.size(), std::size_t(2));  // nothing was waiting at the start
  CHECK_EQ(f.llm.requests.at(1).messages.back().content, std::string("make it bread"));
  CHECK_EQ(f.rec.users.size(), std::size_t(1));
  CHECK_EQ(f.rec.users.at(0), std::string("make it bread"));
  CHECK_EQ(checkpoints, 1);  // saved as soon as it is part of the conversation
}

TEST(messages_sent_during_a_sub_agent_go_to_the_main_agent) {
  AgentFixture f;
  fsutil::writeFileAtomic(f.tmp.path() / "note.txt", "remember the milk\n");
  f.llm.script.push_back(test::FakeLlm::call("task", R"({"description":"Find the note","prompt":"Read note.txt and report it."})", "t1"));
  f.llm.script.push_back(test::FakeLlm::call("read", R"({"filePath":"note.txt"})", "s1"));
  f.llm.script.push_back(test::FakeLlm::text("The note says: remember the milk"));
  f.llm.script.push_back(test::FakeLlm::text("Stopping here."));
  std::vector<std::string> typed;
  f.rec.onStart = [&](const ToolCall& call) {
    if (call.name == "read") typed.push_back("stop after this");
  };
  f.options.pendingInput = [&] {
    std::vector<Message> out;
    for (const auto& text : typed) out.push_back(Message{Role::User, text, {}, {}, {}, {}});
    typed.clear();
    return out;
  };
  AgentOutcome out = f.run();
  CHECK(out.status == AgentOutcome::Status::Completed);
  // The sub-agent's second request does not carry it; the parent's next one does.
  CHECK_EQ(f.llm.requests.size(), std::size_t(4));
  for (const auto& m : f.llm.requests.at(2).messages) CHECK(m.content != "stop after this");
  CHECK_EQ(f.llm.requests.at(3).messages.back().content, std::string("stop after this"));
  CHECK_EQ(f.session.messages.size(), std::size_t(5));
  CHECK(f.session.messages[2].role == Role::Tool);
  CHECK(f.session.messages[3].role == Role::User);
}

TEST(agent_tells_the_model_when_a_background_command_ended) {
  AgentFixture f;
  BackgroundJobs jobs;
  f.options.jobs = &jobs;
  f.llm.script.push_back(test::FakeLlm::call("bash", R"({"command":"echo listening; sleep 1.3; echo crashed; exit 9","background":true})", "c1"));
  f.llm.script.push_back(test::FakeLlm::call("bash", R"({"command":"sleep 1.5"})", "c2"));
  f.llm.script.push_back(test::FakeLlm::text("The server crashed."));
  AgentOutcome out = f.run();
  CHECK(out.status == AgentOutcome::Status::Completed);
  // user, start, result, wait, result, note about the end, answer.
  CHECK_EQ(f.session.messages.size(), std::size_t(7));
  CHECK(f.session.messages[2].content.find("Started in the background as bg1") == 0);
  const Message& note = f.session.messages[5];
  CHECK(note.role == Role::User);
  CHECK(note.content.find("[hermit] The background command bg1 (`echo listening; sleep 1.3; echo crashed; exit 9`) ended with exit code 9.") == 0);
  CHECK(note.content.find("crashed\n") != std::string::npos);
  CHECK_EQ(note.meta["notice"].asString(), std::string("Background command bg1 ended with exit code 9"));
  CHECK(f.rec.noticed("Background command bg1 ended with exit code 9"));
  CHECK_EQ(f.llm.requests.at(2).messages.back().content, note.content);

  // Reading the same output three times in a row is polling, not a loop: nobody is asked.
  AgentFixture g;
  g.options.jobs = &jobs;
  g.llm.script.push_back(test::FakeLlm::call("bash", R"({"command":"sleep 30","background":true})", "c1"));
  for (int i = 0; i < 4; ++i) g.llm.script.push_back(test::FakeLlm::call("bash_output", R"({"id":"bg2"})", "p" + std::to_string(i)));
  g.llm.script.push_back(test::FakeLlm::call("bash_stop", R"({"id":"bg2"})", "c2"));
  g.llm.script.push_back(test::FakeLlm::text("Stopped."));
  CHECK(g.run().status == AgentOutcome::Status::Completed);
  CHECK(g.prompter.asked.empty());
  CHECK_EQ(g.session.messages.size(), std::size_t(14));  // no note: the model stopped it itself
  CHECK(g.session.messages[12].content.find("bg2 was stopped") == 0);
}

TEST(a_message_to_be_read_now_moves_the_running_command_to_the_background) {
  AgentFixture f;
  BackgroundJobs jobs;
  f.options.jobs = &jobs;
  fsutil::writeFileAtomic(f.tmp.path() / "note.txt", "remember the milk\n");
  // One response: a long command, then a call that was written as if it had finished.
  ChatResult both = test::FakeLlm::call("bash", R"({"command":"echo started; sleep 30; echo finished"})", "c1");
  both.message.toolCalls.push_back({"c2", "read", R"({"filePath":"note.txt"})"});
  f.llm.script.push_back(both);
  f.llm.script.push_back(test::FakeLlm::call("bash_stop", R"({"id":"bg1"})", "c3"));
  f.llm.script.push_back(test::FakeLlm::text("Stopped it."));
  std::vector<std::string> typed;
  std::int64_t typedAt = 0;  // a moment after the command started
  f.rec.onStart = [&](const ToolCall& call) {
    if (call.id != "c1") return;
    typed.push_back("stop, that is the wrong directory");
    typedAt = nowMs() + 300;
  };
  f.options.pendingInput = [&] {
    std::vector<Message> out;
    for (const auto& text : typed) out.push_back(Message{Role::User, text, {}, {}, {}, {}});
    typed.clear();
    return out;
  };
  f.options.inputWaiting = [&] { return !typed.empty() && nowMs() >= typedAt; };
  const std::int64_t before = nowMs();
  AgentOutcome out = f.run();
  CHECK(out.status == AgentOutcome::Status::Completed);
  CHECK(nowMs() - before < 10000);  // nobody waited for the command

  // user, both calls, the command let go, the call not run, the message, stop, its result, answer.
  CHECK_EQ(f.session.messages.size(), std::size_t(8));
  const Message& moved = f.session.messages[2];
  CHECK(moved.content.find("moved to the background as bg1") != std::string::npos);
  CHECK(moved.content.find("started\n") != std::string::npos);
  CHECK_EQ(moved.meta["job"].asString(), std::string("bg1"));
  CHECK(!moved.meta["error"].asBool(false));
  const Message& skipped = f.session.messages[3];
  CHECK_EQ(skipped.toolCallId, std::string("c2"));
  CHECK(skipped.content.find("[hermit] Not run: the user sent a message") == 0);
  CHECK(skipped.meta["error"].asBool(false));
  CHECK_EQ(f.session.messages[4].content, std::string("stop, that is the wrong directory"));
  CHECK_EQ(f.llm.requests.at(1).messages.back().content, std::string("stop, that is the wrong directory"));
  CHECK(f.session.messages[6].content.find("bg1 was stopped") == 0);
  // Both calls were shown to the user, the second one as failed.
  CHECK_EQ(f.rec.started.size(), std::size_t(3));
  CHECK_EQ(f.rec.started.at(1), std::string("read:note.txt"));
  CHECK(f.rec.results.at(1).isError);
  CHECK_EQ(jobs.runningCount(), std::size_t(0));

  // A message that can wait does: the command is waited for as before.
  AgentFixture g;
  g.options.jobs = &jobs;
  g.llm.script.push_back(test::FakeLlm::call("bash", R"({"command":"sleep 0.4; echo finished"})", "c1"));
  g.llm.script.push_back(test::FakeLlm::text("Done."));
  g.rec.onStart = [&](const ToolCall&) { typed.push_back("then commit it"); };
  g.options.pendingInput = f.options.pendingInput;
  g.options.inputWaiting = [] { return false; };
  CHECK(g.run().status == AgentOutcome::Status::Completed);
  CHECK_EQ(g.session.messages[2].content, std::string("finished\n"));
  CHECK_EQ(g.session.messages[3].content, std::string("then commit it"));
  CHECK(jobs.list().size() == 1);  // only the one from before
}

TEST(a_sub_agent_keeps_its_command_when_the_user_sends_a_message) {
  AgentFixture f;
  BackgroundJobs jobs;
  f.options.jobs = &jobs;
  f.llm.script.push_back(test::FakeLlm::call("task", R"({"description":"Build","prompt":"Run the build and report."})", "t1"));
  f.llm.script.push_back(test::FakeLlm::call("bash", R"({"command":"sleep 0.4; echo built"})", "s1"));
  f.llm.script.push_back(test::FakeLlm::text("It built."));
  f.llm.script.push_back(test::FakeLlm::text("Done."));
  // Sent while the sub-agent's command runs: it cannot be read before the sub-agent is done anyway.
  bool now = false;
  f.rec.onStart = [&](const ToolCall& call) { now = now || call.id == "s1"; };
  f.options.inputWaiting = [&] { return now; };
  f.options.pendingInput = [&] {
    now = false;
    return std::vector<Message>();
  };
  CHECK(f.run().status == AgentOutcome::Status::Completed);
  CHECK(jobs.list().empty());
  CHECK_EQ(f.rec.results.at(0).output, std::string("built\n"));
}

TEST(task_tool_runs_a_sub_agent_in_a_fresh_context) {
  AgentFixture f;
  fsutil::writeFileAtomic(f.tmp.path() / "note.txt", "remember the milk\n");
  f.todos.set({{"mine", "pending"}});
  f.llm.script.push_back(test::FakeLlm::call("task", R"({"description":"Find the note","prompt":"Read note.txt and report it."})", "t1"));
  f.llm.script.push_back(test::FakeLlm::call("read", R"({"filePath":"note.txt"})", "s1"));
  f.llm.script.push_back(test::FakeLlm::call("todowrite", R"({"todos":[{"content":"sub","status":"pending"}]})", "s2"));
  f.llm.script.push_back(test::FakeLlm::text("The note says: remember the milk"));
  f.llm.script.push_back(test::FakeLlm::text("Done."));
  AgentOutcome out = f.run();
  CHECK(out.status == AgentOutcome::Status::Completed);

  // The sub-agent starts from its prompt alone, with a role and without the task tool.
  const ChatRequest& first = f.llm.requests.at(1);
  CHECK_EQ(first.messages.size(), std::size_t(2));
  CHECK(first.messages[0].content.find("SYSTEM") == 0);
  CHECK(first.messages[0].content.find("SUB-AGENT") != std::string::npos);
  CHECK_EQ(first.messages[1].content, std::string("Read note.txt and report it."));
  auto offers = [](const ChatRequest& r, const char* name) {
    return std::any_of(r.tools.begin(), r.tools.end(), [&](const ToolSpec& t) { return t.name == name; });
  };
  CHECK(offers(f.llm.requests.at(0), "task"));
  CHECK(!offers(first, "task"));
  CHECK(offers(first, "read"));

  // Only the report reaches the parent conversation: user, call, result, answer.
  CHECK_EQ(f.session.messages.size(), std::size_t(4));
  CHECK_EQ(f.session.messages[2].content, std::string("The note says: remember the milk"));
  CHECK_EQ(f.session.messages[2].meta["title"].asString(), std::string("Find the note · 2 tool calls"));
  CHECK_EQ(f.llm.requests.at(4).messages.size(), std::size_t(4));  // system + the three above
  // Its tool calls are shown, its text is not, and the user's todo list is untouched.
  CHECK_EQ(f.rec.started.size(), std::size_t(3));
  CHECK_EQ(f.rec.started.at(0), std::string("task:Find the note"));
  CHECK_EQ(f.rec.started.at(1), std::string("read:note.txt"));
  CHECK_EQ(f.rec.ended.back(), std::string("task"));
  CHECK_EQ(f.rec.text, std::string("Done."));
  CHECK_EQ(f.todos.get().at(0).content, std::string("mine"));
}

TEST(task_tool_reports_sub_agent_failures_and_respects_permissions) {
  {
    AgentFixture f;
    f.options.maxSteps = 2;
    f.llm.script.push_back(test::FakeLlm::call("task", R"({"description":"Loop","prompt":"Look around."})", "t1"));
    f.llm.script.push_back(test::FakeLlm::call("list", R"({"path":"."})", "s1"));
    f.llm.script.push_back(test::FakeLlm::call("glob", R"({"pattern":"*"})", "s2"));
    f.llm.script.push_back(test::FakeLlm::text("It did not finish."));
    CHECK(f.run().status == AgentOutcome::Status::Completed);
    CHECK(f.session.messages.at(2).meta["error"].asBool());
    CHECK(f.session.messages[2].content.find("did not finish: stopped after 2 steps") != std::string::npos);
  }
  {
    AgentFixture f;  // the prompter rejects
    Ruleset rules = Ruleset::defaults();
    rules.append(Ruleset::fromJson(Json::parse(R"({"task": "ask"})")));
    f.perms.setRules(rules);
    f.llm.script.push_back(test::FakeLlm::call("task", R"({"description":"Nope","prompt":"Do it."})", "t1"));
    f.llm.script.push_back(test::FakeLlm::text("Fine, I will do it myself."));
    CHECK(f.run().status == AgentOutcome::Status::Completed);
    CHECK_EQ(f.prompter.asked.size(), std::size_t(1));
    CHECK_EQ(f.llm.requests.size(), std::size_t(2));  // no sub-agent ran
    CHECK(f.session.messages.at(2).meta["error"].asBool());
  }
  {
    AgentFixture f;
    Ruleset rules = Ruleset::defaults();
    rules.append(Ruleset::fromJson(Json::parse(R"({"task": "deny"})")));
    f.perms.setRules(rules);
    f.llm.script.push_back(test::FakeLlm::text("ok"));
    f.run();
    for (const auto& t : f.llm.requests.at(0).tools) CHECK(t.name != "task");
  }
}

TEST(task_tool_cancellation_ends_the_run_with_valid_history) {
  AgentFixture f;
  CancelToken cancel;
  f.llm.script.push_back(test::FakeLlm::call("task", R"({"description":"Slow","prompt":"Look around."})", "t1"));
  f.llm.script.push_back(test::FakeLlm::call("list", R"({"path":"."})", "s1"));
  f.rec.onStart = [&](const ToolCall& call) {
    if (call.name == "list") cancel.cancel();
  };
  AgentOutcome out = f.run(cancel);
  CHECK(out.status == AgentOutcome::Status::Cancelled);
  CHECK_EQ(f.session.messages.size(), std::size_t(3));
  CHECK(f.session.messages.back().role == Role::Tool);
  CHECK_EQ(f.session.messages.back().toolCallId, std::string("t1"));
}

TEST(agent_reports_bad_tool_calls_to_the_model_instead_of_failing) {
  AgentFixture f;
  f.llm.script.push_back(test::FakeLlm::call("teleport", "{}", "c1"));
  f.llm.script.push_back(test::FakeLlm::call("read", "{not json", "c2"));
  f.llm.script.push_back(test::FakeLlm::call("read", "[1,2]", "c3"));
  f.llm.script.push_back(test::FakeLlm::call("read", R"({"filePath":"missing.txt"})", "c4"));
  f.llm.script.push_back(test::FakeLlm::text("ok"));
  CHECK(f.run().status == AgentOutcome::Status::Completed);
  CHECK(f.session.messages[2].content.find("Unknown tool 'teleport'") != std::string::npos);
  CHECK(f.session.messages[4].content.find("Invalid tool arguments") != std::string::npos);
  CHECK(f.session.messages[6].content.find("Invalid tool arguments") != std::string::npos);
  CHECK(f.session.messages[8].content.find("file not found") != std::string::npos);
  for (const auto& r : f.rec.results) CHECK(r.isError);
}

TEST(agent_enforces_denied_and_rejected_permissions) {
  AgentFixture f;
  f.perms.setRules(Ruleset::fromJson(Json::parse(R"({"edit": "deny", "bash": "ask"})")));
  f.llm.script.push_back(test::FakeLlm::call("write", R"({"filePath":"x.txt","content":"no"})", "c1"));
  f.llm.script.push_back(test::FakeLlm::call("bash", R"({"command":"touch y.txt"})", "c2"));
  f.llm.script.push_back(test::FakeLlm::text("understood"));
  CHECK(f.run().status == AgentOutcome::Status::Completed);
  CHECK(!fs::exists(f.tmp.path() / "x.txt"));
  CHECK(!fs::exists(f.tmp.path() / "y.txt"));
  CHECK(f.session.messages[2].content.find("disabled") != std::string::npos);
  CHECK(f.session.messages[4].content.find("rejected") != std::string::npos);
  CHECK_EQ(f.prompter.asked.size(), std::size_t(1));
  // Denied tools are not even offered to the model.
  for (const auto& spec : f.llm.requests.at(0).tools) CHECK(spec.name != "write" && spec.name != "edit");
}

TEST(agent_stops_at_step_limit_and_on_llm_errors) {
  AgentFixture f;
  f.options.maxSteps = 3;
  for (int i = 0; i < 5; ++i) f.llm.script.push_back(test::FakeLlm::call("list", "{\"path\":\".\",\"n\":" + std::to_string(i) + "}", "c" + std::to_string(i)));
  AgentOutcome out = f.run();
  CHECK(out.status == AgentOutcome::Status::StepLimit);
  CHECK_EQ(f.llm.requests.size(), std::size_t(3));
  CHECK(f.session.messages.back().role == Role::Tool);  // history stays valid

  AgentFixture g;
  g.llm.failWith = "HTTP 500: boom";
  AgentOutcome failed = g.run();
  CHECK(failed.status == AgentOutcome::Status::Failed);
  CHECK_EQ(failed.error, std::string("HTTP 500: boom"));
  CHECK_EQ(g.session.messages.size(), std::size_t(1));
}

TEST(agent_asks_before_repeating_the_same_call_forever) {
  AgentFixture f;
  for (int i = 0; i < 4; ++i) f.llm.script.push_back(test::FakeLlm::call("list", "{}", "c" + std::to_string(i)));
  f.llm.script.push_back(test::FakeLlm::text("stopping"));
  CHECK(f.run().status == AgentOutcome::Status::Completed);
  CHECK_EQ(f.prompter.asked.size(), std::size_t(2));  // third and fourth identical call
  CHECK_EQ(f.prompter.asked[0].permission, std::string("doom_loop"));
  CHECK(f.rec.results.at(2).isError);
}

TEST(agent_cancellation_keeps_history_valid) {
  AgentFixture f;
  CancelToken cancel;
  ChatResult two = test::FakeLlm::call("bash", R"({"command":"sleep 30"})", "c1");
  two.message.toolCalls.push_back({"c2", "list", "{}"});
  f.llm.script.push_back(two);
  std::thread canceller;
  f.rec.onStart = [&](const ToolCall&) {
    if (!canceller.joinable()) canceller = std::thread([&] {
      std::this_thread::sleep_for(std::chrono::milliseconds(150));
      cancel.cancel();
    });
  };
  const auto start = nowMs();
  AgentOutcome out = f.run(cancel);
  canceller.join();
  CHECK(out.status == AgentOutcome::Status::Cancelled);
  CHECK(nowMs() - start < 5000);
  // Both tool calls got an answer even though the run was interrupted.
  CHECK_EQ(f.session.messages.size(), std::size_t(4));
  CHECK_EQ(f.session.messages[2].toolCallId, std::string("c1"));
  CHECK_EQ(f.session.messages[3].toolCallId, std::string("c2"));
  CHECK(f.session.messages[3].content.find("cancelled") != std::string::npos);
}

namespace {
struct EngineFixture {
  test::TempDir tmp;
  Paths paths{tmp.path() / "config", tmp.path() / "data"};
  fs::path root = tmp.path() / "project";
  std::shared_ptr<test::FakeLlm> llm = std::make_shared<test::FakeLlm>();
  std::unique_ptr<Engine> engine;

  explicit EngineFixture(const std::string& configJson = R"({"provider": {"p": {"baseUrl": "http://localhost:9/v1", "models": {"big": {"permission": {"bash": "deny"}}}}}})") {
    ::unsetenv("HERMIT_CONFIG");
    fs::create_directories(root);
    fsutil::writeFileAtomic(paths.globalConfig(), configJson);
    engine = std::make_unique<Engine>(ConfigLoader::load(paths, root), paths, root);
    engine->setClientFactory([llm = llm](const ProviderConfig&) {
      struct Proxy : LlmClient {
        std::shared_ptr<test::FakeLlm> inner;
        ChatResult chat(const ChatRequest& r, StreamListener& l, const CancelToken& c) override { return inner->chat(r, l, c); }
        std::vector<std::string> listModels(const CancelToken& c) override { return inner->listModels(c); }
      };
      auto p = std::make_unique<Proxy>();
      p->inner = llm;
      return p;
    });
  }
};
}  // namespace

TEST(engine_layers_permissions_default_config_agent_model) {
  EngineFixture f;
  Ruleset build = f.engine->rulesFor("build", ModelRef{"p", "small"});
  CHECK(build.evaluate("edit", "a") == Action::Allow);
  CHECK(build.evaluate("bash", "ls") == Action::Allow);
  Ruleset plan = f.engine->rulesFor("plan", ModelRef{"p", "small"});
  CHECK(plan.evaluate("edit", "a") == Action::Deny);
  CHECK(plan.evaluate("bash", "ls") == Action::Ask);
  Ruleset bigModel = f.engine->rulesFor("build", ModelRef{"p", "big"});
  CHECK(bigModel.evaluate("bash", "ls") == Action::Deny);  // per-model override
  CHECK(bigModel.evaluate("edit", "a") == Action::Allow);
}

TEST(engine_system_prompt_includes_environment_rules_and_agent) {
  EngineFixture f;
  fsutil::writeFileAtomic(f.root / "AGENTS.md", "Always use tabs.");
  const std::string build = f.engine->systemPrompt("build");
  CHECK(build.find(f.engine->root().string()) != std::string::npos);
  CHECK(build.find("Always use tabs.") != std::string::npos);
  CHECK(build.find("PLAN mode") == std::string::npos);
  CHECK(f.engine->systemPrompt("plan").find("PLAN mode") != std::string::npos);
}

TEST(engine_expands_file_mentions_inside_the_project_only) {
  EngineFixture f;
  fsutil::writeFileAtomic(f.root / "src" / "a.txt", "alpha");
  fsutil::writeFileAtomic(f.tmp.path() / "outside.txt", "secret");
  const std::string out = f.engine->expandMentions("look at @src/a.txt, then @../outside.txt and @missing and mail@example.com");
  CHECK(out.find("<file path=\"src/a.txt\">\nalpha\n</file>") != std::string::npos);
  CHECK(out.find("secret") == std::string::npos);
  CHECK_EQ(f.engine->expandMentions("no mentions"), std::string("no mentions"));
}

TEST(engine_run_persists_session_and_applies_rules) {
  EngineFixture f;
  f.llm->script.push_back(test::FakeLlm::call("bash", R"({"command":"echo hi"})", "c1"));
  f.llm->script.push_back(test::FakeLlm::text("done"));
  Session session = Session::create(f.engine->root().string());
  Recorder rec;
  AgentOutcome out = f.engine->run(session, "first line\nsecond", "build", ModelRef{"p", "big"}, rec, CancelToken());
  CHECK(out.status == AgentOutcome::Status::Completed);
  CHECK_EQ(session.title, std::string("first line"));
  CHECK(rec.results.at(0).isError);  // bash is denied for model "big"
  CHECK_EQ(f.llm->requests.at(0).model, std::string("big"));
  auto stored = f.engine->sessions().load(session.id);
  CHECK(stored.has_value());
  CHECK_EQ(stored->messages.size(), std::size_t(4));
  CHECK_EQ(stored->model, std::string("p/big"));

  Session bad = Session::create(f.engine->root().string());
  AgentOutcome unknown = f.engine->run(bad, "x", "build", ModelRef{"ghost", "m"}, rec, CancelToken());
  CHECK(unknown.status == AgentOutcome::Status::Failed);
  CHECK(unknown.error.find("unknown provider") != std::string::npos);
}

TEST(an_incognito_session_is_never_on_disk) {
  EngineFixture f;
  const fs::path dir = f.paths.sessionsDir();
  auto files = [&] {
    std::size_t n = 0;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) ++n;
    return n;
  };
  f.llm->script = {test::FakeLlm::call("list", R"({"path":"."})", "c1"), test::FakeLlm::text("done"), test::FakeLlm::text("summary"),
                   test::FakeLlm::text("more"), test::FakeLlm::text("again")};
  Session session = Session::create(f.engine->root().string());
  session.incognito = true;
  Recorder rec;
  CHECK(f.engine->run(session, "the secret plan", "build", ModelRef{"p", "small"}, rec, CancelToken()).status == AgentOutcome::Status::Completed);
  CHECK_EQ(session.messages.size(), std::size_t(4));
  CHECK_EQ(files(), std::size_t(0));
  CHECK(!f.engine->sessions().load(session.id).has_value());
  CHECK(f.engine->sessions().list(f.engine->root().string()).empty());
  // Neither does compaction write it, nor anything else that saves sessions.
  CHECK(f.engine->compact(session, ModelRef{"p", "small"}, CancelToken()).status == AgentOutcome::Status::Completed);
  f.engine->sessions().save(session);
  CHECK_EQ(files(), std::size_t(0));

  // Switched off, all of it is saved; switched on again, all of it is gone.
  f.engine->setIncognito(session, false);
  auto stored = f.engine->sessions().load(session.id);
  CHECK(stored.has_value());
  CHECK_EQ(stored->messages.size(), session.messages.size());
  CHECK(!stored->incognito);
  CHECK(f.engine->run(session, "and on", "build", ModelRef{"p", "small"}, rec, CancelToken()).status == AgentOutcome::Status::Completed);
  CHECK_EQ(f.engine->sessions().load(session.id)->messages.size(), session.messages.size());
  f.engine->setIncognito(session, true);
  CHECK_EQ(files(), std::size_t(0));
  CHECK(f.engine->run(session, "off the record", "build", ModelRef{"p", "small"}, rec, CancelToken()).status == AgentOutcome::Status::Completed);
  CHECK_EQ(files(), std::size_t(0));

  // Nothing is saved of an empty session, whichever way it is switched.
  Session fresh = Session::create(f.engine->root().string());
  f.engine->setIncognito(fresh, true);
  f.engine->setIncognito(fresh, false);
  CHECK_EQ(files(), std::size_t(0));

  // The prompts as typed, without what hermit added to the conversation.
  Session typed = Session::create("/proj");
  typed.messages.push_back(Message{Role::User, "look at @a.txt\n\n<file>x</file>", {}, {}, {}, Json::object().set("display", " look at @a.txt ")});
  typed.messages.push_back(Message{Role::Assistant, "ok", {}, {}, {}, {}});
  typed.messages.push_back(Message{Role::User, "[hermit] bg1 ended", {}, {}, {}, Json::object().set("notice", "bg1 ended")});
  typed.messages.push_back(Message{Role::User, "thanks", {}, {}, {}, {}});
  const auto prompts = Engine::promptsOf(typed);
  CHECK_EQ(prompts.size(), std::size_t(2));
  CHECK_EQ(prompts.at(0), std::string("look at @a.txt"));
  CHECK_EQ(prompts.at(1), std::string("thanks"));
}

TEST(engine_run_hands_follow_ups_to_the_model_between_steps) {
  EngineFixture f;
  fsutil::writeFileAtomic(f.root / "a.txt", "alpha");
  f.llm->script.push_back(test::FakeLlm::call("list", R"({"path":"."})", "c1"));
  f.llm->script.push_back(test::FakeLlm::text("done"));
  Session session = Session::create(f.engine->root().string());
  Recorder rec;
  std::vector<UserInput> typed;
  rec.onStart = [&](const ToolCall&) { typed.push_back({"also look at @a.txt", {}}); };
  AgentOutcome out = f.engine->run(session, "go", "build", ModelRef{"p", "small"}, rec, CancelToken(), {}, [&] {
    std::vector<UserInput> taken;
    taken.swap(typed);
    return taken;
  });
  CHECK(out.status == AgentOutcome::Status::Completed);
  // user, call, result, follow-up, answer: the follow-up is a user message like the first one.
  CHECK_EQ(session.messages.size(), std::size_t(5));
  CHECK(session.messages[3].role == Role::User);
  CHECK(session.messages[3].content.find("<file path=\"a.txt\">\nalpha\n</file>") != std::string::npos);
  CHECK_EQ(session.messages[3].meta["display"].asString(), std::string("also look at @a.txt"));
  CHECK_EQ(session.title, std::string("go"));
  CHECK_EQ(f.llm->requests.at(1).messages.back().content, session.messages[3].content);
  auto stored = f.engine->sessions().load(session.id);
  CHECK(stored.has_value());
  CHECK_EQ(stored->messages.size(), std::size_t(5));
}

TEST(engine_run_compacts_by_the_configured_context_size) {
  const char* provider = R"("provider": {"p": {"baseUrl": "http://localhost:9/v1", "models": {"tiny": {"contextWindow": 1000}}}})";
  auto notices = [&](const std::string& extra) {
    EngineFixture f("{" + extra + provider + "}");
    f.llm->script.push_back(test::FakeLlm::used(test::FakeLlm::call("list", R"({"path":"."})", "c1"), 600));
    f.llm->script.push_back(test::FakeLlm::text("done"));
    Session session = Session::create(f.engine->root().string());
    Recorder rec;
    CHECK(f.engine->run(session, "go", "build", ModelRef{"p", "tiny"}, rec, CancelToken()).status == AgentOutcome::Status::Completed);
    return rec.notices;
  };
  CHECK(notices("").empty());  // 60% of the window: below the default of 80%
  const auto lowered = notices(R"("compaction": {"threshold": 0.5}, )");
  CHECK(!lowered.empty() && lowered.at(0).find("Context 60% full") == 0);
  CHECK(notices(R"("compaction": {"auto": false, "threshold": 0.5}, )").empty());
}

TEST(engine_compact_replaces_history_with_summary) {
  EngineFixture f;
  Session session = Session::create(f.engine->root().string());
  for (int i = 0; i < 6; ++i) session.messages.push_back(Message{i % 2 ? Role::Assistant : Role::User, "message " + std::to_string(i), {}, {}, {}, {}});
  f.llm->script.push_back(test::FakeLlm::text("SUMMARY"));
  Recorder rec;
  CHECK(f.engine->compact(session, ModelRef{"p", "big"}, CancelToken()).status == AgentOutcome::Status::Completed);
  CHECK_EQ(session.messages.size(), std::size_t(2));
  CHECK_EQ(session.messages[1].content, std::string("SUMMARY"));
  CHECK(f.llm->requests.at(0).tools.empty());
  CHECK(f.llm->requests.at(0).messages.back().content.find("message 5") != std::string::npos);
}

TEST(engine_saves_connected_providers_privately) {
  EngineFixture f("{}");
  CHECK(f.engine->config().providers.empty());
  f.engine->saveProvider("home", "https://llm.home.example/v1", "sk-123");
  const ProviderConfig* p = f.engine->config().findProvider("home");
  CHECK(p != nullptr);
  CHECK_EQ(p->apiKey, std::string("sk-123"));
  CHECK_EQ(static_cast<int>(fs::status(f.paths.savedProviders()).permissions() & fs::perms::mask), 0600);
  f.engine->saveProvider("home", "http://localhost:8080/v1", "");
  CHECK(f.engine->config().findProvider("home")->apiKey.empty());
  CHECK_THROWS(f.engine->saveProvider("bad id", "http://x/v1", ""));
  CHECK_THROWS(f.engine->saveProvider("ok", "not a url", ""));
  Json state = Json::object().set("theme", "nord");
  f.engine->saveState(state);
  CHECK_EQ(f.engine->loadState()["theme"].asString(), std::string("nord"));
}
