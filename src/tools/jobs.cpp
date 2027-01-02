#include "tools/jobs.hpp"

#include <algorithm>
#include <chrono>

namespace hermit {

namespace {
constexpr std::size_t kKeptEnded = 16;  // ended commands that can still be read
}

BackgroundJobs::~BackgroundJobs() {
  setOnChange(nullptr);
  stopAll();
}

void BackgroundJobs::setOnChange(std::function<void()> onChange) {
  std::lock_guard lock(callbackMutex_);
  onChange_ = std::move(onChange);
}

void BackgroundJobs::changed() {
  std::lock_guard lock(callbackMutex_);
  if (onChange_) onChange_();
}

std::shared_ptr<BackgroundJobs::Job> BackgroundJobs::findLocked(const std::string& id) const {
  for (const auto& job : jobs_)
    if (!job->foreground && job->info.id == id) return job;
  return nullptr;
}

std::size_t BackgroundJobs::runningLocked() const {
  return static_cast<std::size_t>(
      std::count_if(jobs_.begin(), jobs_.end(), [](const auto& job) { return job->info.running && !job->foreground; }));
}

// Starts the thread that runs the command. Under the lock: stopAll() must
// never see a job without its thread.
void BackgroundJobs::launchLocked(const std::shared_ptr<Job>& job, const fs::path& cwd, CommandRunner* runner) {
  CommandRunner* where = runner ? runner : &host_;
  job->thread = std::thread([this, job, command = job->info.command, cwd, where] {
    auto append = [&](std::string_view chunk) {
      std::lock_guard inner(mutex_);
      job->buffer.append(chunk);
      if (job->buffer.size() > kMaxBuffered) {
        const std::size_t drop = job->buffer.size() - kMaxBuffered / 2;
        job->buffer.erase(0, drop);
        job->base += drop;
      }
    };
    ProcessResult result;
    std::string failure;
    try {
      result = where->stream(command, cwd, job->cancel, append);
    } catch (const std::exception& e) {
      failure = e.what();
    }
    if (!failure.empty()) append("hermit: " + failure + "\n");
    bool background;
    {
      std::lock_guard inner(mutex_);
      job->info.running = false;
      job->info.stopped = job->cancel.cancelled();
      job->info.exitCode = failure.empty() ? result.exitCode : -1;
      job->info.endedMs = nowMs();
      job->failure = failure;
      background = !job->foreground;
    }
    cv_.notify_all();
    if (background) changed();  // whoever waits in the foreground hears it from the tool call
  });
}

std::string BackgroundJobs::start(const std::string& command, const std::string& description, const fs::path& cwd, CommandRunner* runner) {
  auto job = std::make_shared<Job>();
  std::vector<std::shared_ptr<Job>> dropped;
  {
    std::lock_guard lock(mutex_);
    const std::size_t running = runningLocked();
    if (running >= kMaxRunning)
      throw std::runtime_error("too many background commands are running (" + std::to_string(running) + "); stop one first");
    // Forget the oldest ended commands.
    std::size_t ended = static_cast<std::size_t>(
        std::count_if(jobs_.begin(), jobs_.end(), [](const auto& j) { return !j->info.running && !j->foreground; }));
    for (auto it = jobs_.begin(); it != jobs_.end() && ended >= kKeptEnded;) {
      if ((*it)->info.running || (*it)->foreground) {
        ++it;
        continue;
      }
      dropped.push_back(*it);
      it = jobs_.erase(it);
      --ended;
    }
    job->info.id = "bg" + std::to_string(nextId_++);
    job->info.command = command;
    job->info.description = description;
    job->info.startedMs = nowMs();
    jobs_.push_back(job);
    launchLocked(job, cwd, runner);
  }
  for (auto& old : dropped)
    if (old->thread.joinable()) old->thread.join();
  changed();
  return job->info.id;
}

BackgroundJobs::Waited BackgroundJobs::runWaited(const std::string& command, const std::string& description, const fs::path& cwd,
                                                 CommandRunner* runner, int timeoutMs, const CancelToken& cancel,
                                                 const std::function<bool()>& detach) {
  auto job = std::make_shared<Job>();
  job->foreground = true;
  job->info.command = command;
  job->info.description = description;
  job->info.startedMs = nowMs();
  Waited out;
  std::unique_lock lock(mutex_);
  jobs_.push_back(job);
  launchLocked(job, cwd, runner);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, timeoutMs));
  for (;;) {
    if (!job->info.running) break;
    if (cancel.cancelled()) {
      out.end = Waited::End::Cancelled;
      break;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      out.end = Waited::End::TimedOut;
      break;
    }
    if (detach) {
      // Without the lock: the answer comes from the user interface, which has
      // locks of its own and calls into this class while holding them.
      lock.unlock();
      const bool wanted = detach();
      lock.lock();
      if (wanted && job->info.running && job->foreground && runningLocked() < kMaxRunning) {
        job->foreground = false;
        job->info.id = "bg" + std::to_string(nextId_++);
        const Reading reading = readLocked(*job);  // what comes after this is new to bash_output
        out.end = Waited::End::Detached;
        out.info = reading.info;
        out.output = reading.output;
        out.skipped = reading.skipped;
        lock.unlock();
        changed();
        return out;
      }
      if (!job->info.running) break;
    }
    cv_.wait_for(lock, std::chrono::milliseconds(50));
  }
  if (out.end != Waited::End::Exited) {
    job->cancel.cancel();
    // The process group gets SIGTERM, and SIGKILL 1.5 seconds later.
    cv_.wait_for(lock, std::chrono::seconds(10), [&] { return !job->info.running; });
  }
  const Reading reading = readLocked(*job);
  out.info = reading.info;
  out.output = reading.output;
  out.skipped = reading.skipped;
  out.failure = job->failure;
  // It never was a background command: nothing is kept of it. Whoever takes
  // it out of the list joins its thread (stopAll() may have been faster).
  const auto it = std::find(jobs_.begin(), jobs_.end(), job);
  const bool mine = it != jobs_.end();
  if (mine) jobs_.erase(it);
  lock.unlock();
  if (mine && job->thread.joinable()) job->thread.join();
  return out;
}

BackgroundJobs::Reading BackgroundJobs::readLocked(Job& job) {
  Reading reading;
  reading.info = job.info;
  const std::size_t from = std::max(job.readPos, job.base);
  reading.skipped = from - job.readPos;
  reading.output = job.buffer.substr(from - job.base);
  job.readPos = job.base + job.buffer.size();
  if (!job.info.running) job.endSeen = true;
  return reading;
}

std::optional<BackgroundJobs::Reading> BackgroundJobs::read(const std::string& id, int waitMs, const CancelToken& cancel,
                                                            const std::function<bool()>& giveUp, bool* gaveUp) {
  std::unique_lock lock(mutex_);
  auto job = findLocked(id);
  if (!job) return std::nullopt;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, waitMs));
  while (job->info.running && !cancel.cancelled() && std::chrono::steady_clock::now() < deadline) {
    if (giveUp) {
      lock.unlock();  // see runWaited()
      const bool wanted = giveUp();
      lock.lock();
      if (wanted && job->info.running) {
        if (gaveUp) *gaveUp = true;
        break;
      }
      if (!job->info.running) break;
    }
    cv_.wait_for(lock, std::chrono::milliseconds(50));
  }
  return readLocked(*job);
}

std::optional<BackgroundJobs::Reading> BackgroundJobs::stop(const std::string& id) {
  std::unique_lock lock(mutex_);
  auto job = findLocked(id);
  if (!job) return std::nullopt;
  job->cancel.cancel();
  // The process group gets SIGTERM, and SIGKILL 1.5 seconds later.
  cv_.wait_for(lock, std::chrono::seconds(10), [&] { return !job->info.running; });
  return readLocked(*job);
}

bool BackgroundJobs::stopByUser(const std::string& id) {
  std::unique_lock lock(mutex_);
  auto job = findLocked(id);
  if (!job || !job->info.running) return false;
  job->cancel.cancel();
  cv_.wait_for(lock, std::chrono::seconds(10), [&] { return !job->info.running; });
  return true;  // not read: takeEnded() reports it to the model
}

void BackgroundJobs::stopAll() {
  std::vector<std::shared_ptr<Job>> jobs;
  {
    std::lock_guard lock(mutex_);
    jobs.swap(jobs_);
  }
  if (jobs.empty()) return;
  for (auto& job : jobs) job->cancel.cancel();
  for (auto& job : jobs)
    if (job->thread.joinable()) job->thread.join();
  changed();
}

std::vector<JobInfo> BackgroundJobs::list() const {
  std::lock_guard lock(mutex_);
  std::vector<JobInfo> out;
  for (const auto& job : jobs_)
    if (!job->foreground) out.push_back(job->info);
  return out;
}

std::size_t BackgroundJobs::runningCount() const {
  std::lock_guard lock(mutex_);
  return runningLocked();
}

std::vector<BackgroundJobs::Reading> BackgroundJobs::takeEnded() {
  std::lock_guard lock(mutex_);
  std::vector<Reading> out;
  for (const auto& job : jobs_) {
    if (job->info.running || job->endSeen || job->foreground) continue;
    out.push_back(readLocked(*job));
  }
  return out;
}

}  // namespace hermit
