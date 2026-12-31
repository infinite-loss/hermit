#include "sandbox/sandbox.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstring>

#include "sandbox/dockerfile.hpp"  // generated: kSandboxDockerfile

namespace hermit {

namespace {

constexpr const char* kJobVar = "HERMIT_JOB";

std::string lastLines(const std::string& text, std::size_t maxChars = 600) {
  std::string t = str::trim(text);
  return t.size() > maxChars ? "…" + t.substr(t.size() - maxChars) : t;
}

}  // namespace

ContainerSandbox::ContainerSandbox(SandboxConfig config, fs::path root)
    : config_(std::move(config)), root_(std::move(root)), name_("hermit-" + std::to_string(::getpid()) + "-" + randomHex(4)) {}

ContainerSandbox::~ContainerSandbox() { stop(); }

std::vector<std::string> ContainerSandbox::startArgv(unsigned uid, unsigned gid) const {
  const std::string root = root_.string();
  std::vector<std::string> argv = {config_.runtime, "run", "--detach", "--rm", "--init",
                                   "--name", name_,
                                   "--label", "org.hermit.sandbox=1",
                                   "--label", "org.hermit.pid=" + std::to_string(::getpid()),
                                   "--user", std::to_string(uid) + ":" + std::to_string(gid),
                                   "--cap-drop", "ALL",
                                   "--security-opt", "no-new-privileges",
                                   "--pids-limit", "4096",
                                   "--volume", root + ":" + root,
                                   "--workdir", root};
  if (!config_.network) {
    argv.push_back("--network");
    argv.push_back("none");
  }
  for (const auto& [k, v] : config_.env) {
    argv.push_back("--env");
    argv.push_back(k + "=" + v);
  }
  argv.insert(argv.end(), config_.extraArgs.begin(), config_.extraArgs.end());
  argv.push_back(config_.image);
  argv.insert(argv.end(), {"sleep", "infinity"});
  return argv;
}

std::vector<std::string> ContainerSandbox::execArgv(const std::string& command, const fs::path& cwd,
                                                    const std::string& jobToken) const {
  return {config_.runtime, "exec", "--workdir", cwd.string(), "--env", std::string(kJobVar) + "=" + jobToken, name_,
          "/bin/sh", "-c", command};
}

std::vector<std::string> ContainerSandbox::killArgv(const std::string& jobToken) const {
  // `docker exec` does not forward signals to what it started, so find the
  // job's processes by the marker variable they all inherit.
  const std::string script =
      "for p in /proc/[0-9]*; do "
      "if tr '\\0' '\\n' < \"$p/environ\" 2>/dev/null | grep -qx '" + std::string(kJobVar) + "=" + jobToken + "'; then "
      "kill -9 \"${p#/proc/}\" 2>/dev/null; fi; done; true";
  return {config_.runtime, "exec", name_, "/bin/sh", "-c", script};
}

bool ContainerSandbox::canRunIn(const fs::path& cwd) const { return fsutil::isWithin(root_, cwd); }

bool ContainerSandbox::running() const {
  std::lock_guard lock(mutex_);
  return started_;
}

void ContainerSandbox::ensureStarted() {
  std::lock_guard lock(mutex_);
  if (started_) return;
  ProcessOptions opts;
  opts.timeoutMs = 120000;  // may include pulling a missing image
  opts.maxOutputBytes = 64 * 1024;
  ProcessResult pr;
  try {
    pr = runProcess(startArgv(::getuid(), ::getgid()), opts);
  } catch (const std::exception& e) {
    throw SandboxError(std::string("cannot start the sandbox: ") + e.what());
  }
  if (pr.exitCode != 0) {
    std::string msg = "cannot start the sandbox container (" + config_.runtime + " run ... " + config_.image + "): " +
                      (pr.timedOut ? std::string("timed out") : lastLines(pr.output));
    if (pr.exitCode == 127) msg += "\nIs " + config_.runtime + " installed and on PATH?";
    else if (config_.image == SandboxConfig{}.image) msg += "\nBuild the default image with: hermit sandbox build";
    throw SandboxError(msg);
  }
  started_ = true;
}

void ContainerSandbox::stop() {
  std::lock_guard lock(mutex_);
  if (!started_) return;
  started_ = false;
  ProcessOptions opts;
  opts.timeoutMs = 20000;
  try {
    runProcess({config_.runtime, "rm", "--force", name_}, opts);
  } catch (const std::exception&) {
  }
}

ProcessResult ContainerSandbox::run(const std::string& command, const fs::path& cwd, int timeoutMs, const CancelToken& cancel,
                                    std::size_t maxOutputBytes) {
  ProcessOptions options;
  options.timeoutMs = timeoutMs;
  options.cancel = cancel;
  options.maxOutputBytes = maxOutputBytes;
  return exec(command, cwd, std::move(options));
}

ProcessResult ContainerSandbox::stream(const std::string& command, const fs::path& cwd, const CancelToken& cancel, const OutputSink& onOutput) {
  ProcessOptions options;
  options.cancel = cancel;
  options.maxOutputBytes = 4096;  // enough to recognise an error of the runtime
  options.onOutput = onOutput;
  return exec(command, cwd, std::move(options));
}

ProcessResult ContainerSandbox::exec(const std::string& command, const fs::path& cwd, ProcessOptions opts) {
  if (!canRunIn(cwd)) throw SandboxError("only the project directory is mounted in the sandbox: " + cwd.string());
  for (int attempt = 0;; ++attempt) {
    ensureStarted();
    const std::string token = randomHex(8);
    opts.onKill = [this, token] {
      ProcessOptions killOpts;
      killOpts.timeoutMs = 10000;
      runProcess(killArgv(token), killOpts);
    };
    ProcessResult pr = runProcess(execArgv(command, cwd, token), opts);
    // The runtime reports a vanished or stopped container (removed by hand,
    // OOM-killed, daemon restart) as an ordinary failure: confirm with
    // inspect, then restart and run the command, which never started, once more.
    if (pr.exitCode != 0 && !pr.cancelled && !pr.timedOut && pr.output.find("Error response from daemon") != std::string::npos) {
      ProcessOptions inspectOpts;
      inspectOpts.timeoutMs = 15000;
      ProcessResult state = runProcess({config_.runtime, "inspect", "--format", "{{.State.Running}}", name_}, inspectOpts);
      if (str::trim(state.output) != "true") {
        {
          std::lock_guard lock(mutex_);
          started_ = false;
        }
        ProcessOptions rmOpts;
        rmOpts.timeoutMs = 20000;
        runProcess({config_.runtime, "rm", "--force", name_}, rmOpts);
        if (attempt == 0) continue;
        pr.output += "\n[hermit: the sandbox container stopped unexpectedly]";
      }
    }
    return pr;
  }
}

const char* defaultSandboxDockerfile() { return kSandboxDockerfile; }

int buildSandboxImage(const SandboxConfig& config) {
  int fds[2];
  if (::pipe(fds) != 0) throw SandboxError(std::string("pipe failed: ") + std::strerror(errno));
  const std::vector<std::string> args = {config.runtime, "build", "--tag", config.image, "-"};
  std::vector<char*> argv;
  for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
  argv.push_back(nullptr);
  const pid_t pid = ::fork();
  if (pid < 0) throw SandboxError(std::string("fork failed: ") + std::strerror(errno));
  if (pid == 0) {
    ::dup2(fds[0], STDIN_FILENO);
    ::close(fds[0]);
    ::close(fds[1]);
    ::execvp(argv[0], argv.data());
    ::_exit(127);
  }
  ::close(fds[0]);
  auto old = ::signal(SIGPIPE, SIG_IGN);
  const std::string_view text = kSandboxDockerfile;
  std::size_t off = 0;
  while (off < text.size()) {
    const ssize_t n = ::write(fds[1], text.data() + off, text.size() - off);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    off += static_cast<std::size_t>(n);
  }
  ::close(fds[1]);
  ::signal(SIGPIPE, old);
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

}  // namespace hermit
