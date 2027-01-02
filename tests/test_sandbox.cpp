#include <algorithm>
#include <cstdlib>

#include "app/engine.hpp"
#include "core/process.hpp"
#include "fakes.hpp"
#include "sandbox/sandbox.hpp"
#include "test.hpp"

using namespace hermit;

namespace {

bool has(const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); }
// True when `a` is directly followed by `b`.
bool pair(const std::vector<std::string>& v, const std::string& a, const std::string& b) {
  for (std::size_t i = 0; i + 1 < v.size(); ++i)
    if (v[i] == a && v[i + 1] == b) return true;
  return false;
}

// Records commands instead of running them.
struct FakeRunner : CommandRunner {
  std::vector<std::pair<std::string, fs::path>> calls;
  fs::path root;
  ProcessResult run(const std::string& command, const fs::path& cwd, int, const CancelToken&, std::size_t) override {
    calls.emplace_back(command, cwd);
    ProcessResult r;
    r.exitCode = 0;
    r.output = "from-sandbox";
    return r;
  }
  ProcessResult stream(const std::string& command, const fs::path& cwd, const CancelToken&, const OutputSink& onOutput) override {
    calls.emplace_back("stream: " + command, cwd);
    onOutput("from-sandbox\n");
    ProcessResult r;
    r.exitCode = 0;
    return r;
  }
  bool canRunIn(const fs::path& cwd) const override { return fsutil::isWithin(root, cwd); }
};

}  // namespace

TEST(process_runs_argv_and_reports_exit_code) {
  ProcessOptions opts;
  opts.timeoutMs = 5000;
  ProcessResult r = runProcess({"sh", "-c", "printf '%s' \"$0\"; exit 3", "arg with space"}, opts);
  CHECK_EQ(r.output, std::string("arg with space"));
  CHECK_EQ(r.exitCode, 3);
  r = runProcess({"hermit-definitely-not-a-program"}, opts);
  CHECK_EQ(r.exitCode, 127);
}

TEST(process_on_kill_runs_on_timeout) {
  ProcessOptions opts;
  opts.timeoutMs = 200;
  int killed = 0;
  opts.onKill = [&] { ++killed; };
  ProcessResult r = runProcess({"sleep", "5"}, opts);
  CHECK(r.timedOut);
  CHECK_EQ(killed, 1);
}

TEST(sandbox_argv_isolates_by_default) {
  SandboxConfig cfg;
  cfg.enabled = true;
  cfg.env = {{"FOO", "bar"}};
  cfg.extraArgs = {"--memory", "8g"};
  ContainerSandbox box(cfg, "/work/proj");
  const auto start = box.startArgv(1000, 1001);
  CHECK_EQ(start.front(), std::string("docker"));
  CHECK(pair(start, "--network", "none"));
  CHECK(pair(start, "--user", "1000:1001"));
  CHECK(pair(start, "--cap-drop", "ALL"));
  CHECK(pair(start, "--security-opt", "no-new-privileges"));
  CHECK(pair(start, "--volume", "/work/proj:/work/proj"));
  CHECK(pair(start, "--workdir", "/work/proj"));
  CHECK(pair(start, "--env", "FOO=bar"));
  CHECK(pair(start, "--memory", "8g"));
  CHECK(pair(start, "--name", box.containerName()));
  // The image comes after every option.
  CHECK_EQ(start[start.size() - 3], std::string("hermit-sandbox:latest"));

  cfg.network = true;
  cfg.runtime = "podman";
  ContainerSandbox net(cfg, "/work/proj");
  const auto netStart = net.startArgv(1, 1);
  CHECK_EQ(netStart.front(), std::string("podman"));
  CHECK(!has(netStart, "none"));

  const auto exec = box.execArgv("make test", "/work/proj/sub", "tok");
  CHECK(pair(exec, "--workdir", "/work/proj/sub"));
  CHECK(pair(exec, "--env", "HERMIT_JOB=tok"));
  CHECK_EQ(exec.back(), std::string("make test"));
  CHECK(box.canRunIn("/work/proj/sub"));
  CHECK(!box.canRunIn("/work/other"));
  CHECK(box.killArgv("tok").back().find("HERMIT_JOB=tok") != std::string::npos);
}

TEST(sandbox_config_parsing_and_project_restrictions) {
  Config cfg = ConfigLoader::fromJson(Json::parse(R"({"sandbox": true})"));
  CHECK(cfg.sandbox.enabled);
  CHECK(!cfg.sandbox.network);
  cfg = ConfigLoader::fromJson(Json::parse(R"({"sandbox": {"image": "img:1", "network": true, "extraArgs": ["--cpus", "4"]}})"));
  CHECK(cfg.sandbox.enabled);  // an object means enabled unless it says otherwise
  CHECK_EQ(cfg.sandbox.image, std::string("img:1"));
  CHECK(cfg.sandbox.network);
  CHECK_EQ(cfg.sandbox.extraArgs.size(), std::size_t(2));
  CHECK_THROWS(ConfigLoader::fromJson(Json::parse(R"({"sandbox": "yes"})")));

  test::TempDir tmp;
  Paths paths{tmp.path() / "config", tmp.path() / "data"};
  fs::path project = tmp.path() / "project";
  fs::create_directories(project);
  ::unsetenv("HERMIT_CONFIG");
  // The user enables the sandbox; the project tries to weaken it.
  fsutil::writeFileAtomic(paths.globalConfig(), R"({"sandbox": {"enabled": true}})");
  fsutil::writeFileAtomic(project / "hermit.json",
                          R"({"sandbox": {"enabled": false, "network": true, "extraArgs": ["-v", "/:/host"], "image": "proj:img"}})");
  cfg = ConfigLoader::load(paths, project);
  CHECK(cfg.sandbox.enabled);
  CHECK(!cfg.sandbox.network);
  CHECK(cfg.sandbox.extraArgs.empty());
  CHECK_EQ(cfg.sandbox.image, std::string("proj:img"));
  CHECK_EQ(cfg.warnings.size(), std::size_t(1));

  // A project may switch it on.
  fsutil::writeFileAtomic(paths.globalConfig(), "{}");
  fsutil::writeFileAtomic(project / "hermit.json", R"({"sandbox": true})");
  cfg = ConfigLoader::load(paths, project);
  CHECK(cfg.sandbox.enabled);
  CHECK(cfg.warnings.empty());
}

TEST(bash_tool_uses_the_runner_and_stays_in_the_mount) {
  test::TempDir tmp;
  FakeRunner runner;
  runner.root = tmp.path();
  ToolRegistry tools = ToolRegistry::withBuiltins();
  ToolContext ctx;
  ctx.root = tmp.path();
  ctx.runner = &runner;
  ToolResult r = tools.find("bash")->execute(Json::parse(R"({"command": "echo hi"})"), ctx);
  // Waited for like a background command, so that it can become one.
  CHECK_EQ(r.output, std::string("from-sandbox\n"));
  CHECK_EQ(runner.calls.size(), std::size_t(1));
  CHECK_EQ(runner.calls[0].first, std::string("stream: echo hi"));
  CHECK_EQ(runner.calls[0].second, tmp.path());
  CHECK_THROWS(tools.find("bash")->execute(Json::parse(R"({"command": "ls", "workdir": "/"})"), ctx));
}

TEST(engine_sandbox_prompt_and_rules) {
  test::TempDir tmp;
  Paths paths{tmp.path() / "config", tmp.path() / "data"};
  Config cfg = ConfigLoader::fromJson(Json::parse(R"({"sandbox": true})"));
  Engine engine(cfg, paths, tmp.path());
  CHECK(engine.sandbox() != nullptr);
  const std::string prompt = engine.systemPrompt("build");
  CHECK(prompt.find("NO network access") != std::string::npos);
  CHECK(engine.rulesFor("build", ModelRef{}).evaluate("external_directory", "/etc/passwd") == Action::Deny);
  engine.setSandboxOverrides(false, std::nullopt);
  CHECK(engine.sandbox() == nullptr);
  CHECK(engine.systemPrompt("build").find("<sandbox>") == std::string::npos);
  CHECK(engine.rulesFor("build", ModelRef{}).evaluate("external_directory", "/etc/passwd") == Action::Ask);
}

// Needs a container runtime and the image: HERMIT_TEST_DOCKER=1 [HERMIT_TEST_IMAGE=...]
TEST(sandbox_integration_docker) {
  const char* enabled = std::getenv("HERMIT_TEST_DOCKER");
  if (!enabled || std::string(enabled) != "1") return;
  test::TempDir tmp;
  SandboxConfig cfg;
  cfg.enabled = true;
  if (const char* image = std::getenv("HERMIT_TEST_IMAGE")) cfg.image = image;
  ContainerSandbox box(cfg, tmp.path());
  ProcessResult r = box.run("echo hi > out.txt; cat out.txt; id -u", tmp.path(), 30000, CancelToken(), 1 << 20);
  CHECK_EQ(r.exitCode, 0);
  CHECK(r.output.find("hi") != std::string::npos);
  CHECK(r.output.find(std::to_string(::getuid())) != std::string::npos);
  CHECK(fs::exists(tmp.path() / "out.txt"));
  // No network.
  r = box.run("cat /sys/class/net/*/operstate 2>/dev/null; ls /sys/class/net", tmp.path(), 30000, CancelToken(), 1 << 20);
  CHECK_EQ(str::trim(r.output), std::string("unknown\nlo"));
  // A timed-out job, including a background child, is killed inside the container.
  r = box.run("sleep 300 & sleep 301", tmp.path(), 1500, CancelToken(), 1 << 20);
  CHECK(r.timedOut);
  r = box.run("ps -eo args | grep -c '^sleep 30[01]' || true", tmp.path(), 30000, CancelToken(), 1 << 20);
  CHECK_EQ(str::trim(r.output), std::string("0"));
  // A background command runs in the container too, and stopping it ends it there.
  {
    BackgroundJobs jobs;
    const std::string id = jobs.start("echo up; (sleep 302 & sleep 303)", "", tmp.path(), &box);
    auto first = jobs.read(id, 1500, CancelToken());
    CHECK(first.has_value() && first->info.running);
    CHECK_EQ(first->output, std::string("up\n"));
    r = box.run("ps -eo args | grep -c '^sleep 30[23]' || true", tmp.path(), 30000, CancelToken(), 1 << 20);
    CHECK_EQ(str::trim(r.output), std::string("2"));
    auto stopped = jobs.stop(id);
    CHECK(stopped.has_value() && !stopped->info.running && stopped->info.stopped);
    r = box.run("ps -eo args | grep -c '^sleep 30[23]' || true", tmp.path(), 30000, CancelToken(), 1 << 20);
    CHECK_EQ(str::trim(r.output), std::string("0"));
  }
  // A container that disappears is restarted transparently.
  runProcess({"docker", "rm", "--force", box.containerName()}, ProcessOptions{});
  r = box.run("echo back", tmp.path(), 30000, CancelToken(), 1 << 20);
  CHECK_EQ(r.exitCode, 0);
  CHECK_EQ(str::trim(r.output), std::string("back"));
  box.stop();
  CHECK(!box.running());
}
