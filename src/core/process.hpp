// Runs a shell command in its own session with a timeout, cancellation and
// bounded output capture.
#pragma once

#include <string>

#include "core/util.hpp"

namespace hermit {

struct ProcessResult {
  int exitCode = -1;
  bool timedOut = false;
  bool cancelled = false;
  bool truncated = false;
  std::string output;  // stdout and stderr interleaved
};

ProcessResult runShell(const std::string& command, const fs::path& cwd, int timeoutMs, const CancelToken& cancel,
                       std::size_t maxOutputBytes);

}  // namespace hermit
