// Runs a shell command in its own session with a timeout, cancellation and
// bounded output capture.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "core/util.hpp"

namespace hermit {

struct ProcessResult {
  int exitCode = -1;
  bool timedOut = false;
  bool cancelled = false;
  bool truncated = false;
  std::string output;  // stdout and stderr interleaved
};

struct ProcessOptions {
  fs::path cwd;
  int timeoutMs = 0;  // 0: no timeout
  CancelToken cancel;
  std::size_t maxOutputBytes = 1u << 20;
  // Called once when the process is about to be terminated (timeout or
  // cancel), before its process group gets SIGTERM. Used to stop work the
  // process started elsewhere, e.g. inside a container.
  std::function<void()> onKill;
  // Gets the output as it arrives, in addition to ProcessResult::output
  // (which stops growing at maxOutputBytes; this does not).
  std::function<void(std::string_view)> onOutput;
};

// Runs argv[0] (searched in PATH) with stdin from /dev/null in its own session.
ProcessResult runProcess(const std::vector<std::string>& argv, const ProcessOptions& options);

ProcessResult runShell(const std::string& command, const fs::path& cwd, int timeoutMs, const CancelToken& cancel,
                       std::size_t maxOutputBytes);

}  // namespace hermit
