#include <atomic>
#include <thread>

#include "fakes.hpp"
#include "test.hpp"
#include "tools/jobs.hpp"
#include "tools/tool.hpp"

using namespace hermit;

namespace {
struct Fixture {
  test::TempDir tmp;
  ToolRegistry registry = ToolRegistry::withBuiltins();
  test::FixedReply prompter{Reply::Reject};
  PermissionService perms{&prompter};
  TodoList todos;
  ToolContext ctx;

  Fixture() {
    ctx.root = tmp.path();
    ctx.permissions = &perms;
    ctx.todos = &todos;
  }
  void write(const std::string& rel, const std::string& data) { fsutil::writeFileAtomic(tmp.path() / rel, data); }
  std::string read(const std::string& rel) { return fsutil::readFile(tmp.path() / rel); }
  ToolResult run(const std::string& tool, const std::string& args) { return registry.find(tool)->execute(Json::parse(args), ctx); }
  std::string error(const std::string& tool, const std::string& args) {
    try {
      run(tool, args);
    } catch (const ToolError& e) {
      return e.what();
    } catch (const PermissionDenied& e) {
      return std::string("DENIED: ") + e.what();
    }
    return "";
  }
};
}  // namespace

TEST(registry_exposes_builtin_tools_with_schemas) {
  ToolRegistry r = ToolRegistry::withBuiltins();
  for (const char* name : {"read", "write", "edit", "bash", "bash_output", "bash_stop", "glob", "grep", "list", "todowrite", "todoread", "task"}) {
    Tool* t = r.find(name);
    CHECK(t != nullptr);
    if (!t) continue;
    CHECK(!t->description().empty());
    CHECK_EQ(t->parameters()["type"].asString(), std::string("object"));
    CHECK(t->parameters()["properties"].isObject());
  }
  CHECK(r.find("webfetch") == nullptr);  // no network tools by design
  CHECK_EQ(r.specs(Ruleset::defaults()).size(), std::size_t(12));
  Ruleset plan = Ruleset::defaults();
  plan.append(Ruleset::fromJson(Json::parse(R"({"edit": "deny"})")));
  auto specs = plan.rules().empty() ? std::vector<ToolSpec>{} : r.specs(plan);
  CHECK_EQ(specs.size(), std::size_t(10));  // write + edit hidden
  Ruleset noShell = Ruleset::defaults();
  noShell.append(Ruleset::fromJson(Json::parse(R"({"bash": "deny"})")));
  CHECK_EQ(r.specs(noShell).size(), std::size_t(9));  // bash and its two companions
}

TEST(read_tool_numbers_lines_and_pages) {
  Fixture f;
  f.write("a.txt", "one\ntwo\nthree\nfour\n");
  CHECK_EQ(f.run("read", R"({"filePath":"a.txt"})").output, std::string("    1| one\n    2| two\n    3| three\n    4| four\n"));
  ToolResult page = f.run("read", R"({"filePath":"a.txt","offset":2,"limit":2})");
  CHECK(page.output.find("    2| two\n    3| three\n") == 0);
  CHECK(page.output.find("offset=4") != std::string::npos);
  CHECK(f.run("read", R"({"file_path":"a.txt","offset":99})").output.find("file has 4 lines") != std::string::npos);
}

TEST(read_tool_rejects_missing_binary_and_directories) {
  Fixture f;
  f.write("bin", std::string("a\0b", 3));
  fs::create_directories(f.tmp.path() / "dir");
  CHECK(f.error("read", R"({"filePath":"nope.txt"})").find("not found") != std::string::npos);
  CHECK(f.error("read", R"({"filePath":"bin"})").find("binary") != std::string::npos);
  CHECK(f.error("read", R"({"filePath":"dir"})").find("directory") != std::string::npos);
  CHECK(f.error("read", R"({})").find("filePath") != std::string::npos);
}

TEST(write_tool_creates_and_overwrites_with_diff) {
  Fixture f;
  ToolResult created = f.run("write", R"({"filePath":"src/new.txt","content":"hello\n"})");
  CHECK_EQ(f.read("src/new.txt"), std::string("hello\n"));
  CHECK(created.diff.find("+hello") != std::string::npos);
  ToolResult over = f.run("write", R"({"filePath":"src/new.txt","content":"bye\n"})");
  CHECK(over.output.find("Overwrote") == 0);
  CHECK(over.diff.find("-hello") != std::string::npos);
  CHECK(!f.error("write", R"({"filePath":"x"})").empty());
}

TEST(edit_tool_replaces_exact_unique_strings) {
  Fixture f;
  f.write("a.cpp", "int a = 1;\nint b = 1;\n");
  ToolResult r = f.run("edit", R"({"filePath":"a.cpp","oldString":"int a = 1;","newString":"int a = 2;"})");
  CHECK_EQ(f.read("a.cpp"), std::string("int a = 2;\nint b = 1;\n"));
  CHECK(r.diff.find("-int a = 1;\n+int a = 2;") != std::string::npos);
  CHECK(f.error("edit", R"({"filePath":"a.cpp","oldString":"missing","newString":"x"})").find("not found") != std::string::npos);
  CHECK(f.error("edit", R"({"filePath":"a.cpp","oldString":"int","newString":"long"})").find("2 times") != std::string::npos);
  CHECK_EQ(f.read("a.cpp"), std::string("int a = 2;\nint b = 1;\n"));  // failed edits change nothing
  f.run("edit", R"({"filePath":"a.cpp","oldString":"int","newString":"long","replaceAll":true})");
  CHECK_EQ(f.read("a.cpp"), std::string("long a = 2;\nlong b = 1;\n"));
  CHECK(!f.error("edit", R"({"filePath":"a.cpp","oldString":"x","newString":"x"})").empty());
  f.run("edit", R"({"filePath":"fresh.txt","oldString":"","newString":"content"})");
  CHECK_EQ(f.read("fresh.txt"), std::string("content"));
  CHECK(f.error("edit", R"({"filePath":"a.cpp","oldString":"","newString":"clobber"})").find("already has content") != std::string::npos);
}

TEST(edit_permission_ask_shows_diff_and_respects_rejection) {
  Fixture f;
  f.write("a.txt", "old\n");
  f.perms.setRules(Ruleset::fromJson(Json::parse(R"({"edit": "ask"})")));
  CHECK(f.error("edit", R"({"filePath":"a.txt","oldString":"old","newString":"new"})").find("DENIED") == 0);
  CHECK_EQ(f.read("a.txt"), std::string("old\n"));
  CHECK_EQ(f.prompter.asked.size(), std::size_t(1));
  CHECK(f.prompter.asked[0].detail.find("+new") != std::string::npos);
  f.perms.setRules(Ruleset::fromJson(Json::parse(R"({"edit": {"*": "allow", "*.lock": "deny"}})")));
  f.write("pkg.lock", "x");
  CHECK(f.error("write", R"({"filePath":"pkg.lock","content":"y"})").find("DENIED") == 0);
  CHECK_EQ(f.read("pkg.lock"), std::string("x"));
}

TEST(paths_outside_the_project_need_external_directory_permission) {
  Fixture f;
  test::TempDir outside;
  fsutil::writeFileAtomic(outside.path() / "secret.txt", "s3cret");
  const std::string args = "{\"filePath\":\"" + (outside.path() / "secret.txt").string() + "\"}";
  CHECK(f.error("read", args).find("DENIED") == 0);  // default: ask -> rejected by the fixture
  CHECK_EQ(f.prompter.asked.at(0).permission, std::string("external_directory"));
  CHECK(f.error("read", R"({"filePath":"../../etc/passwd"})").find("DENIED") == 0);
  fs::create_symlink(outside.path(), f.tmp.path() / "sneaky");
  CHECK(f.error("read", R"({"filePath":"sneaky/secret.txt"})").find("DENIED") == 0);  // symlinks are resolved
  f.perms.setRules(Ruleset::fromJson(Json::parse(R"({"external_directory": "allow"})")));
  CHECK(f.run("read", args).output.find("s3cret") != std::string::npos);
}

TEST(full_paths_inside_the_project_are_not_external) {
  // Whatever the fixture is asked, it rejects: a prompt shows up as a failure and in `asked`.
  auto check = [](Fixture& f, const fs::path& root) {
    const std::string r = root.string();
    f.write("src/a.txt", "alpha\n");
    CHECK(f.run("read", "{\"filePath\":\"" + r + "/src/a.txt\"}").output.find("alpha") != std::string::npos);
    CHECK(f.run("read", "{\"filePath\":\"" + r + "/src/../src/./a.txt\"}").output.find("alpha") != std::string::npos);
    CHECK_EQ(f.error("write", "{\"filePath\":\"" + r + "/new/dir/b.txt\",\"content\":\"beta\\n\"}"), std::string());
    CHECK_EQ(f.read("new/dir/b.txt"), std::string("beta\n"));
    CHECK_EQ(f.error("edit", "{\"filePath\":\"" + r + "/src/a.txt\",\"oldString\":\"alpha\",\"newString\":\"gamma\"}"), std::string());
    CHECK_EQ(f.read("src/a.txt"), std::string("gamma\n"));
    CHECK(f.run("list", "{\"path\":\"" + r + "\"}").output.find("src") != std::string::npos);
    CHECK(f.run("list", "{\"path\":\"" + r + "/src/\"}").output.find("a.txt") != std::string::npos);
    CHECK(f.run("glob", "{\"pattern\":\"*.txt\",\"path\":\"" + r + "/src\"}").output.find("a.txt") != std::string::npos);
    CHECK(f.run("grep", "{\"pattern\":\"gamma\",\"path\":\"" + r + "\"}").output.find("a.txt") != std::string::npos);
    CHECK(f.run("bash", "{\"command\":\"cat a.txt\",\"workdir\":\"" + r + "/src\"}").output.find("gamma") == 0);
    CHECK(f.run("bash", "{\"command\":\"cat src/a.txt\",\"workdir\":\"" + r + "\"}").output.find("gamma") == 0);
    for (const auto& request : f.prompter.asked) CHECK_EQ(request.permission + " " + request.title, std::string());
  };
  {
    Fixture f;
    check(f, f.tmp.path());
  }
  {
    // The project reached through a symlink, with the paths spelled either way.
    test::TempDir links;
    Fixture f;
    fs::create_directory_symlink(f.tmp.path(), links.path() / "proj");
    check(f, links.path() / "proj");
    f.ctx.root = links.path() / "proj";
    check(f, links.path() / "proj");
    check(f, f.tmp.path());
  }
}

TEST(background_jobs_run_until_they_end_or_are_stopped) {
  test::TempDir tmp;
  BackgroundJobs jobs;
  int changes = 0;
  std::mutex m;
  jobs.setOnChange([&] {
    std::lock_guard lock(m);
    ++changes;
  });
  // Output arrives while it runs; reading returns what is new each time.
  const std::string id = jobs.start("echo one; sleep 0.3; echo two; exit 3", "count", tmp.path(), nullptr);
  CHECK_EQ(id, std::string("bg1"));
  auto first = jobs.read(id, 150, CancelToken());
  CHECK(first.has_value());
  CHECK(first->info.running);
  CHECK_EQ(first->output, std::string("one\n"));
  CHECK(jobs.takeEnded().empty());
  auto second = jobs.read(id, 5000, CancelToken());  // waits for the end, not for the full time
  CHECK(!second->info.running);
  CHECK(!second->info.stopped);
  CHECK_EQ(second->info.exitCode, 3);
  CHECK_EQ(second->output, std::string("two\n"));
  CHECK(second->info.endedMs - second->info.startedMs < 3000);
  CHECK(jobs.takeEnded().empty());  // its end was just read
  CHECK(!jobs.read("bg9", 0, CancelToken()).has_value());

  // One that never ends by itself: stopping it takes its children along.
  const fs::path marker = tmp.path() / "alive";
  const std::string server = jobs.start("(while true; do touch alive; sleep 0.05; done) & echo started; wait", "", tmp.path(), nullptr);
  CHECK_EQ(jobs.read(server, 200, CancelToken())->output, std::string("started\n"));
  CHECK_EQ(jobs.runningCount(), std::size_t(1));
  auto stopped = jobs.stop(server);
  CHECK(stopped.has_value() && !stopped->info.running && stopped->info.stopped);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  fs::remove(marker);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  CHECK(!fs::exists(marker));  // nothing is left to recreate it
  CHECK(jobs.takeEnded().empty());

  // What ends unobserved, or is stopped by the user, is reported once.
  const std::string quick = jobs.start("echo bye; exit 2", "", tmp.path(), nullptr);
  const std::string long1 = jobs.start("sleep 30", "", tmp.path(), nullptr);
  for (int i = 0; i < 200 && jobs.runningCount() > 1; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  CHECK(jobs.stopByUser(long1));
  CHECK(!jobs.stopByUser(long1));
  auto ended = jobs.takeEnded();
  CHECK_EQ(ended.size(), std::size_t(2));
  CHECK_EQ(ended.at(0).info.id, quick);
  CHECK_EQ(ended.at(0).info.exitCode, 2);
  CHECK_EQ(ended.at(0).output, std::string("bye\n"));
  CHECK(ended.at(1).info.stopped);
  CHECK(jobs.takeEnded().empty());
  CHECK_EQ(jobs.list().size(), std::size_t(4));

  // No more than a handful at a time; stopAll ends and forgets them.
  for (std::size_t i = 0; i < BackgroundJobs::kMaxRunning; ++i) jobs.start("sleep 30", "", tmp.path(), nullptr);
  bool refused = false;
  try {
    jobs.start("sleep 30", "", tmp.path(), nullptr);
  } catch (const std::runtime_error&) {
    refused = true;
  }
  CHECK(refused);
  jobs.stopAll();
  CHECK(jobs.list().empty());
  std::lock_guard lock(m);
  CHECK(changes >= 8);
}

TEST(bash_tool_starts_reads_and_stops_background_commands) {
  Fixture f;
  CHECK(f.error("bash", R"({"command":"sleep 5","background":true})").find("not available") != std::string::npos);
  BackgroundJobs jobs;
  f.ctx.jobs = &jobs;

  ToolResult started = f.run("bash", R"({"command":"echo up; sleep 30","background":true,"description":"dev server"})");
  CHECK(!started.isError);
  CHECK(started.output.find("Started in the background as bg1") == 0);
  CHECK(started.output.find("Output so far:\nup\n") != std::string::npos);
  CHECK_EQ(started.meta["job"].asString(), std::string("bg1"));
  CHECK_EQ(jobs.list().at(0).description, std::string("dev server"));

  ToolResult idle = f.run("bash_output", R"({"id":"bg1"})");
  CHECK(idle.output.find("bg1 is still running") == 0);
  CHECK(idle.output.find("(no new output)") != std::string::npos);
  CHECK_EQ(idle.title, std::string("bg1 · running"));
  CHECK(f.registry.find("bash_output")->repeatable());  // polling is not a doom loop
  CHECK(!f.registry.find("bash")->repeatable());

  ToolResult stopped = f.run("bash_stop", R"({"id":"bg1"})");
  CHECK(stopped.output.find("bg1 was stopped") == 0);
  CHECK(!stopped.isError);
  CHECK_EQ(jobs.runningCount(), std::size_t(0));
  CHECK(f.error("bash_stop", R"({"id":"bg7"})").find("Known: bg1 (ended)") != std::string::npos);

  // What fails at once is reported at once, as an ordinary failed command.
  ToolResult typo = f.run("bash", R"({"command":"hermit-no-such-program --serve","background":true})");
  CHECK(typo.isError);
  CHECK(typo.output.find("not found") != std::string::npos);
  CHECK(typo.output.find("[exit code 127]") != std::string::npos);
  CHECK(typo.output.find("nothing is running in the background") != std::string::npos);

  // A build: wait for it instead of polling.
  f.run("bash", R"({"command":"sleep 1.3; echo built; exit 1","background":true})");
  ToolResult built = f.run("bash_output", R"({"id":"bg3","wait":20})");
  CHECK(built.isError);
  CHECK(built.output.find("bg3 ended with exit code 1") == 0);
  CHECK(built.output.find("built\n") != std::string::npos);

  // The same permission rules as any other command.
  f.perms.setRules(Ruleset::fromJson(Json::parse(R"({"bash": {"*": "allow", "rm *": "deny"}})")));
  CHECK(f.error("bash", R"({"command":"rm -rf x","background":true})").find("DENIED") == 0);
  CHECK_EQ(jobs.list().size(), std::size_t(3));
}

TEST(a_waited_command_can_move_to_the_background) {
  test::TempDir tmp;
  BackgroundJobs jobs;
  using End = BackgroundJobs::Waited::End;
  int changes = 0;
  std::mutex m;
  jobs.setOnChange([&] {
    std::lock_guard lock(m);
    ++changes;
  });
  auto changed = [&] {
    std::lock_guard lock(m);
    return changes;
  };

  // Waited for to the end, it leaves nothing behind and never was a background command.
  auto done = jobs.runWaited("echo hi; exit 4", "", tmp.path(), nullptr, 5000, CancelToken(), [] { return false; });
  CHECK(done.end == End::Exited);
  CHECK_EQ(done.info.exitCode, 4);
  CHECK_EQ(done.output, std::string("hi\n"));
  CHECK(done.info.id.empty());
  auto slow = jobs.runWaited("echo a; sleep 30", "", tmp.path(), nullptr, 300, CancelToken(), nullptr);
  CHECK(slow.end == End::TimedOut);
  CHECK_EQ(slow.output, std::string("a\n"));
  CancelToken cancelled;
  cancelled.cancel();
  CHECK(jobs.runWaited("sleep 30", "", tmp.path(), nullptr, 60000, cancelled, nullptr).end == End::Cancelled);
  CHECK(jobs.list().empty());
  CHECK(jobs.takeEnded().empty());
  CHECK_EQ(changed(), 0);

  // Let go of: it gets an id, keeps running and is read like any other background command.
  std::atomic<bool> wanted{false};
  std::thread typing([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    wanted = true;
  });
  const std::int64_t before = nowMs();
  auto moved = jobs.runWaited("echo one; sleep 1.2; echo two; exit 3", "build", tmp.path(), nullptr, 60000, CancelToken(),
                              [&] { return wanted.load(); });
  typing.join();
  CHECK(moved.end == End::Detached);
  CHECK(nowMs() - before < 1000);
  CHECK_EQ(moved.info.id, std::string("bg1"));
  CHECK(moved.info.running);
  CHECK_EQ(moved.output, std::string("one\n"));
  CHECK_EQ(jobs.runningCount(), std::size_t(1));
  CHECK_EQ(jobs.list().at(0).description, std::string("build"));
  CHECK_EQ(changed(), 1);
  auto rest = jobs.read("bg1", 5000, CancelToken());
  CHECK(!rest->info.running);
  CHECK_EQ(rest->info.exitCode, 3);
  CHECK_EQ(rest->output, std::string("two\n"));  // only what came after it was let go

  // A wait for a background command ends the same way.
  const std::string server = jobs.start("sleep 30", "", tmp.path(), nullptr);
  bool gaveUp = false;
  auto reading = jobs.read(server, 20000, CancelToken(), [] { return true; }, &gaveUp);
  CHECK(gaveUp && reading->info.running);

  // Where no more may run in the background, the command is waited for after all.
  for (std::size_t i = 1; i < BackgroundJobs::kMaxRunning; ++i) jobs.start("sleep 30", "", tmp.path(), nullptr);
  auto kept = jobs.runWaited("sleep 0.3; echo end", "", tmp.path(), nullptr, 5000, CancelToken(), [] { return true; });
  CHECK(kept.end == End::Exited);
  CHECK_EQ(kept.output, std::string("end\n"));
  jobs.stopAll();
}

TEST(bash_tools_stop_waiting_when_the_user_wants_to_be_read_now) {
  Fixture f;
  BackgroundJobs jobs;
  f.ctx.jobs = &jobs;
  bool now = false;
  f.ctx.userWaiting = [&] { return now; };
  CHECK_EQ(f.run("bash", R"({"command":"echo quick"})").output, std::string("quick\n"));  // nobody asked

  now = true;
  ToolResult moved = f.run("bash", R"({"command":"echo compiling; sleep 30","description":"build"})");
  CHECK(moved.yielded);
  CHECK(!moved.isError);
  CHECK(moved.output.find("moved to the background as bg1") != std::string::npos);
  CHECK(moved.output.find("It has NOT finished") != std::string::npos);
  CHECK(moved.output.find("bash_output (id \"bg1\"") != std::string::npos);
  CHECK_EQ(moved.meta["job"].asString(), std::string("bg1"));
  CHECK_EQ(moved.title, std::string("echo compiling; sleep 30 · moved to the background as bg1"));
  CHECK_EQ(jobs.runningCount(), std::size_t(1));

  ToolResult waiting = f.run("bash_output", R"({"id":"bg1","wait":300})");
  CHECK(waiting.yielded);
  CHECK(waiting.output.find("bg1 is still running") == 0);
  CHECK(waiting.output.find("Stopped waiting early because the user sent a message") != std::string::npos);
  now = false;
  CHECK(!f.run("bash_output", R"({"id":"bg1"})").yielded);
  jobs.stopAll();

  // Without background commands (the orchestrate agent) there is nowhere to move it to.
  f.ctx.jobs = nullptr;
  now = true;
  ToolResult plain = f.run("bash", R"({"command":"sleep 0.2; echo waited"})");
  CHECK(!plain.yielded);
  CHECK_EQ(plain.output, std::string("waited\n"));
}

TEST(bash_tool_runs_and_reports_failures) {
  Fixture f;
  ToolResult ok = f.run("bash", R"({"command":"echo hi && pwd"})");
  CHECK(!ok.isError);
  CHECK(ok.output.find("hi\n") == 0);
  CHECK(ok.output.find(f.tmp.path().string()) != std::string::npos);
  ToolResult bad = f.run("bash", R"({"command":"echo oops >&2; exit 2"})");
  CHECK(bad.isError);
  CHECK(bad.output.find("oops") != std::string::npos);
  CHECK(bad.output.find("[exit code 2]") != std::string::npos);
  CHECK_EQ(f.run("bash", R"({"command":"true"})").output, std::string("(no output)"));
  ToolResult slow = f.run("bash", R"({"command":"sleep 20","timeout":1000})");
  CHECK(slow.output.find("timed out") != std::string::npos);
  CHECK(!f.error("bash", R"({"command":"  "})").empty());
}

TEST(bash_permissions_check_every_command_in_a_pipeline) {
  Fixture f;
  f.perms.setRules(Ruleset::fromJson(Json::parse(R"({"bash": {"*": "allow", "rm *": "deny", "curl *": "ask"}})")));
  CHECK(!f.run("bash", R"({"command":"echo safe"})").isError);
  CHECK(f.error("bash", R"({"command":"echo a && rm -rf nothing"})").find("DENIED") == 0);
  CHECK(f.error("bash", R"({"command":"echo a | curl -d @- http://x"})").find("DENIED") == 0);
  CHECK_EQ(f.prompter.asked.size(), std::size_t(1));
  CHECK_EQ(f.prompter.asked[0].detail, std::string("echo a | curl -d @- http://x"));
  CHECK(std::find(f.prompter.asked[0].alwaysPatterns.begin(), f.prompter.asked[0].alwaysPatterns.end(), "curl *") != f.prompter.asked[0].alwaysPatterns.end());
}

TEST(bash_tool_is_cancellable) {
  Fixture f;
  f.ctx.cancel.cancel();
  bool cancelled = false;
  try {
    f.run("bash", R"({"command":"sleep 30"})");
  } catch (const CancelledError&) {
    cancelled = true;
  }
  CHECK(cancelled);
}

TEST(glob_and_grep_search_the_tree_but_skip_vcs_dirs) {
  Fixture f;
  f.write("src/main.cpp", "int main() { return answer(); }\n");
  f.write("src/util/answer.cpp", "int answer() { return 42; }\n");
  f.write("README.md", "The answer is documented here.\n");
  f.write(".git/objects/x.cpp", "int answer();\n");
  f.write("node_modules/dep/index.cpp", "answer\n");
  f.write("data.bin", std::string("answer\0\0", 8));

  ToolResult g = f.run("glob", R"({"pattern":"*.cpp"})");
  CHECK(g.output.find("main.cpp") != std::string::npos);
  CHECK(g.output.find("answer.cpp") != std::string::npos);
  CHECK(g.output.find(".git") == std::string::npos);
  CHECK(g.output.find("node_modules") == std::string::npos);
  CHECK(f.run("glob", R"({"pattern":"src/*.cpp"})").output.find("answer.cpp") == std::string::npos);
  CHECK_EQ(f.run("glob", R"({"pattern":"*.rs"})").output, std::string("No files found."));

  ToolResult r = f.run("grep", R"J({"pattern":"answer\\(\\)"})J");
  CHECK(r.output.find("src/main.cpp:1:") != std::string::npos);
  CHECK(r.output.find("src/util/answer.cpp:1:") != std::string::npos);
  CHECK(r.output.find("README") == std::string::npos);
  CHECK(r.output.find(".git") == std::string::npos);
  CHECK(r.output.find("data.bin") == std::string::npos);
  ToolResult inc = f.run("grep", R"({"pattern":"answer","include":"*.md"})");
  CHECK(inc.output.find("README.md:1:") != std::string::npos);
  CHECK(inc.output.find("main.cpp") == std::string::npos);
  CHECK_EQ(f.run("grep", R"({"pattern":"zzz_nothing"})").output, std::string("No matches found."));
  CHECK(f.error("grep", R"({"pattern":"(unclosed"})").find("invalid regular expression") != std::string::npos);
}

TEST(list_tool_shows_a_tree) {
  Fixture f;
  f.write("b.txt", "");
  f.write("a/inner.txt", "");
  f.write(".git/config", "");
  ToolResult r = f.run("list", "{}");
  CHECK(r.output.find("  a/\n    inner.txt\n") != std::string::npos);
  CHECK(r.output.find("  b.txt\n") != std::string::npos);
  CHECK(r.output.find("  .git/\n") != std::string::npos);
  CHECK(r.output.find("config") == std::string::npos);  // not descended into
  CHECK(!f.error("list", R"({"path":"b.txt"})").empty());
}

TEST(todo_tools_share_the_session_list) {
  Fixture f;
  ToolResult w = f.run("todowrite", R"({"todos":[{"content":"first","status":"completed"},{"content":"second","status":"in_progress"},{"content":"third","status":"weird"}]})");
  CHECK_EQ(w.title, std::string("2 open"));
  CHECK_EQ(w.output, std::string("[x] first\n[~] second\n[ ] third\n"));
  CHECK_EQ(f.todos.get().size(), std::size_t(3));
  Json listed = Json::parse(f.run("todoread", "{}").output);
  CHECK_EQ(listed.at(1)["status"].asString(), std::string("in_progress"));
  CHECK(!f.error("todowrite", R"({"todos":"nope"})").empty());
}
