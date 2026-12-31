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
    if (job->info.id == id) return job;
  return nullptr;
}

std::string BackgroundJobs::start(const std::string& command, const std::string& description, const fs::path& cwd, CommandRunner* runner) {
  auto job = std::make_shared<Job>();
  std::vector<std::shared_ptr<Job>> dropped;
  {
    std::lock_guard lock(mutex_);
    std::size_t running = 0, ended = 0;
    for (const auto& j : jobs_) (j->info.running ? running : ended) += 1;
    if (running >= kMaxRunning)
      throw std::runtime_error("too many background commands are running (" + std::to_string(running) + "); stop one first");
    // Forget the oldest ended commands.
    for (auto it = jobs_.begin(); it != jobs_.end() && ended >= kKeptEnded;) {
      if ((*it)->info.running) {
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
    // Started under the lock: stopAll() must never see a job without its thread.
    CommandRunner* where = runner ? runner : &host_;
    job->thread = std::thread([this, job, command, cwd, where] {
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
      {
        std::lock_guard inner(mutex_);
        job->info.running = false;
        job->info.stopped = job->cancel.cancelled();
        job->info.exitCode = failure.empty() ? result.exitCode : -1;
        job->info.endedMs = nowMs();
      }
      cv_.notify_all();
      changed();
    });
  }
  for (auto& old : dropped)
    if (old->thread.joinable()) old->thread.join();
  changed();
  return job->info.id;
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

std::optional<BackgroundJobs::Reading> BackgroundJobs::read(const std::string& id, int waitMs, const CancelToken& cancel) {
  std::unique_lock lock(mutex_);
  auto job = findLocked(id);
  if (!job) return std::nullopt;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, waitMs));
  while (job->info.running && !cancel.cancelled() && std::chrono::steady_clock::now() < deadline)
    cv_.wait_for(lock, std::chrono::milliseconds(50));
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
  for (const auto& job : jobs_) out.push_back(job->info);
  return out;
}

std::size_t BackgroundJobs::runningCount() const {
  std::lock_guard lock(mutex_);
  return static_cast<std::size_t>(std::count_if(jobs_.begin(), jobs_.end(), [](const auto& job) { return job->info.running; }));
}

std::vector<BackgroundJobs::Reading> BackgroundJobs::takeEnded() {
  std::lock_guard lock(mutex_);
  std::vector<Reading> out;
  for (const auto& job : jobs_) {
    if (job->info.running || job->endSeen) continue;
    out.push_back(readLocked(*job));
  }
  return out;
}

}  // namespace hermit
