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

  struct Reading {
    JobInfo info;
    std::string output;       // what arrived since the previous reading
    std::size_t skipped = 0;  // bytes before it that were dropped unread
  };
  // Waits up to `waitMs` for the command to end, then returns what is new.
  // nullopt: no such command.
  std::optional<Reading> read(const std::string& id, int waitMs, const CancelToken& cancel);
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
    CancelToken cancel;
    std::thread thread;
  };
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
