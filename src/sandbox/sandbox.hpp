// Where model-requested commands run: directly on the host, or inside a
// long-lived container that has the project mounted at the same path.
//
// hermit itself (and so the connection to the model endpoint) always stays on
// the host. Only command execution is moved, which keeps the sandbox
// transparent to the model and lets the container run without a network.
#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/process.hpp"
#include "core/util.hpp"

namespace hermit {

struct SandboxConfig {
  bool enabled = false;
  std::string runtime = "docker";              // docker or podman (anything CLI compatible)
  std::string image = "hermit-sandbox:latest";  // built by `hermit sandbox build`
  bool network = false;                         // false: --network none
  std::vector<std::pair<std::string, std::string>> env;
  std::vector<std::string> extraArgs;  // appended to `run`, e.g. ["--memory", "8g"]
};

// Strategy for running one command line of the bash tool.
class CommandRunner {
 public:
  virtual ~CommandRunner() = default;
  virtual ProcessResult run(const std::string& command, const fs::path& cwd, int timeoutMs, const CancelToken& cancel,
                            std::size_t maxOutputBytes) = 0;
  // The same without a time limit, for commands that run in the background:
  // the output is passed on as it arrives instead of being collected. Returns
  // when the command ends or `cancel` fires.
  using OutputSink = std::function<void(std::string_view)>;
  virtual ProcessResult stream(const std::string& command, const fs::path& cwd, const CancelToken& cancel, const OutputSink& onOutput) = 0;
  // True when `cwd` can be used as a working directory.
  virtual bool canRunIn(const fs::path& cwd) const = 0;
};

class HostRunner : public CommandRunner {
 public:
  ProcessResult run(const std::string& command, const fs::path& cwd, int timeoutMs, const CancelToken& cancel,
                    std::size_t maxOutputBytes) override {
    return runShell(command, cwd, timeoutMs, cancel, maxOutputBytes);
  }
  ProcessResult stream(const std::string& command, const fs::path& cwd, const CancelToken& cancel, const OutputSink& onOutput) override {
    ProcessOptions options;
    options.cwd = cwd;
    options.cancel = cancel;
    options.maxOutputBytes = 0;
    options.onOutput = onOutput;
    return runProcess({"/bin/sh", "-c", command}, options);
  }
  bool canRunIn(const fs::path&) const override { return true; }
};

class SandboxError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// One container per instance, started on first use and removed by stop() or
// the destructor. Thread-safe.
class ContainerSandbox : public CommandRunner {
 public:
  ContainerSandbox(SandboxConfig config, fs::path root);
  ~ContainerSandbox() override;
  ContainerSandbox(const ContainerSandbox&) = delete;
  ContainerSandbox& operator=(const ContainerSandbox&) = delete;

  ProcessResult run(const std::string& command, const fs::path& cwd, int timeoutMs, const CancelToken& cancel,
                    std::size_t maxOutputBytes) override;
  ProcessResult stream(const std::string& command, const fs::path& cwd, const CancelToken& cancel, const OutputSink& onOutput) override;
  bool canRunIn(const fs::path& cwd) const override;

  // Starts the container if it is not running yet. Throws SandboxError.
  void ensureStarted();
  void stop();
  bool running() const;
  const SandboxConfig& config() const { return config_; }
  const std::string& containerName() const { return name_; }

  // Command lines, exposed for tests. uid/gid are the host user's.
  std::vector<std::string> startArgv(unsigned uid, unsigned gid) const;
  std::vector<std::string> execArgv(const std::string& command, const fs::path& cwd, const std::string& jobToken) const;
  std::vector<std::string> killArgv(const std::string& jobToken) const;

 private:
  ProcessResult exec(const std::string& command, const fs::path& cwd, ProcessOptions options);

  SandboxConfig config_;
  fs::path root_;
  std::string name_;
  mutable std::mutex mutex_;
  bool started_ = false;
};

// The Dockerfile of the default image (sandbox/Dockerfile, embedded at build time).
const char* defaultSandboxDockerfile();
// `<runtime> build -t <image> -` fed with the embedded Dockerfile; output goes
// to the terminal. Returns the exit code.
int buildSandboxImage(const SandboxConfig& config);

}  // namespace hermit
