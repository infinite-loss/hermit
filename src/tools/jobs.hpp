// Commands the model started in the background (bash with "background":
// true): dev servers, watchers, long builds. They keep running while the agent
// goes on, across runs, until they end, are stopped, the session changes or
// hermit exits.
#pragma once

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "sandbox/sandbox.hpp"

namespace hermit {

struct JobInfo {
  std::string id;  // "bg1", "bg2", ...
  std::string command;
  std::string description;
  bool running = true;
  bool stopped = false;  // ended because it was stopped (by the model or the user), not by itself
  int exitCode = 0;
  std::int64_t startedMs = 0, endedMs = 0;
};

// Thread-safe.
class BackgroundJobs {
 public:
  static constexpr std::size_t kMaxRunning = 8;
  static constexpr std::size_t kMaxBuffered = 1u << 20;  // output kept per command; older output is dropped

  BackgroundJobs() = default;
  ~BackgroundJobs();
  BackgroundJobs(const BackgroundJobs&) = delete;
  BackgroundJobs& operator=(const BackgroundJobs&) = delete;

  // Starts the command and returns its id. `runner` is where it runs (nullptr:
  // on the host) and must outlive it: stop the jobs before a runner goes away.
  // Throws std::runtime_error when too many are running already.
  std::string start(const std::string& command, const std::string& description, const fs::path& cwd, CommandRunner* runner);

  // How a command that was waited for (runWaited) came back.
  struct Waited {
    enum class End { Exited, TimedOut, Cancelled, Detached } end = End::Exited;
    JobInfo info;             // Detached: with the id the command has from now on
    std::string output;       // what it printed so far, as far as it is still buffered
    std::size_t skipped = 0;  // bytes before that which were dropped
    std::string failure;      // why it could not be run at all (e.g. the sandbox did not start)
  };
  // Runs a command in the foreground: returns when it ended, `timeoutMs`
  // passed or `cancel` fired (both terminate it). Unlike a plain foreground
  // command it can be let go: once `detach` (asked about ten times a second,
  // may be empty) returns true it becomes a background command like one that
  // start() began, and the call returns while it keeps running. Until then it
  // has no id and is not part of list(), runningCount() or takeEnded().
  Waited runWaited(const std::string& command, const std::string& description, const fs::path& cwd, CommandRunner* runner,
                   int timeoutMs, const CancelToken& cancel, const std::function<bool()>& detach);

  struct Reading {
    JobInfo info;
    std::string output;       // what arrived since the previous reading
    std::size_t skipped = 0;  // bytes before it that were dropped unread
  };
  // Waits up to `waitMs` for the command to end, then returns what is new.
  // The wait also ends when `giveUp` (may be empty) returns true; `gaveUp`
  // then tells. nullopt: no such command.
  std::optional<Reading> read(const std::string& id, int waitMs, const CancelToken& cancel,
                              const std::function<bool()>& giveUp = nullptr, bool* gaveUp = nullptr);
  // Terminates the command (its whole process group) and returns its last output.
  std::optional<Reading> stop(const std::string& id);
  // The same from the user interface: the model has not seen this end, so
  // takeEnded() will report it. False when it is not running.
  bool stopByUser(const std::string& id);
  // Stops everything and forgets it.
  void stopAll();

  std::vector<JobInfo> list() const;  // oldest first
  std::size_t runningCount() const;
  // Commands whose end the model has not seen yet: they ended by themselves or
  // the user stopped them. Each is returned once.
  std::vector<Reading> takeEnded();

  // Called when a command starts or ends, on the thread where that happens
  // (often the command's own). It must not wait for a lock that a caller of
  // stop() or stopAll() holds. No call is in flight once setOnChange returns.
  void setOnChange(std::function<void()> onChange);

 private:
  struct Job {
    JobInfo info;
    std::string buffer;
    std::size_t base = 0;     // position of buffer[0] in the whole output
    std::size_t readPos = 0;  // position up to which the output was read
    bool endSeen = false;
    bool foreground = false;  // somebody waits for it in runWaited(): not a background command (yet)
    std::string failure;
    CancelToken cancel;
    std::thread thread;
  };
  void launchLocked(const std::shared_ptr<Job>& job, const fs::path& cwd, CommandRunner* runner);
  std::size_t runningLocked() const;
  Reading readLocked(Job& job);
  std::shared_ptr<Job> findLocked(const std::string& id) const;
  void changed();

  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::vector<std::shared_ptr<Job>> jobs_;
  int nextId_ = 1;
  HostRunner host_;

  std::mutex callbackMutex_;
  std::function<void()> onChange_;
};

}  // namespace hermit
