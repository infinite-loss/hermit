#include "core/process.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <stdexcept>

namespace hermit {

namespace {

class Fd {
 public:
  explicit Fd(int fd = -1) : fd_(fd) {}
  ~Fd() { reset(); }
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
  int get() const { return fd_; }
  void reset() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
  }

 private:
  int fd_;
};

}  // namespace

ProcessResult runShell(const std::string& command, const fs::path& cwd, int timeoutMs, const CancelToken& cancel,
                       std::size_t maxOutputBytes) {
  ProcessOptions options;
  options.cwd = cwd;
  options.timeoutMs = timeoutMs;
  options.cancel = cancel;
  options.maxOutputBytes = maxOutputBytes;
  return runProcess({"/bin/sh", "-c", command}, options);
}

ProcessResult runProcess(const std::vector<std::string>& argv, const ProcessOptions& options) {
  if (argv.empty()) throw std::runtime_error("runProcess: empty argv");
  const int timeoutMs = options.timeoutMs;
  const CancelToken& cancel = options.cancel;
  const std::size_t maxOutputBytes = options.maxOutputBytes;
  // Build argv before fork: the child may only make async-signal-safe calls.
  std::vector<char*> cargv;
  for (const auto& a : argv) cargv.push_back(const_cast<char*>(a.c_str()));
  cargv.push_back(nullptr);
  int pipeFds[2];
  if (::pipe2(pipeFds, O_CLOEXEC) != 0) throw std::runtime_error(std::string("pipe failed: ") + std::strerror(errno));
  Fd readEnd(pipeFds[0]), writeEnd(pipeFds[1]);
  const std::string cwdStr = options.cwd.empty() ? std::string(".") : options.cwd.string();

  pid_t pid = ::fork();
  if (pid < 0) throw std::runtime_error(std::string("fork failed: ") + std::strerror(errno));
  if (pid == 0) {
    // Child: only async-signal-safe calls from here on.
    ::setsid();
    ::signal(SIGPIPE, SIG_DFL);  // we ignore it; the command should not
    int devnull = ::open("/dev/null", O_RDONLY);
    if (devnull >= 0) ::dup2(devnull, STDIN_FILENO);
    ::dup2(writeEnd.get(), STDOUT_FILENO);
    ::dup2(writeEnd.get(), STDERR_FILENO);
    if (::chdir(cwdStr.c_str()) != 0) {
      const char msg[] = "hermit: cannot enter working directory\n";
      (void)!::write(STDERR_FILENO, msg, sizeof msg - 1);
      ::_exit(126);
    }
    ::execvp(cargv[0], cargv.data());
    const char msg[] = "hermit: cannot execute program\n";
    (void)!::write(STDERR_FILENO, msg, sizeof msg - 1);
    ::_exit(127);
  }
  writeEnd.reset();
  ::fcntl(readEnd.get(), F_SETFL, ::fcntl(readEnd.get(), F_GETFL) | O_NONBLOCK);

  ProcessResult result;
  const auto start = std::chrono::steady_clock::now();
  auto elapsedMs = [&] {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
  };
  bool killed = false;
  std::int64_t killedAt = 0;
  bool eof = false;
  char buf[8192];

  while (!eof) {
    if (!killed && (cancel.cancelled() || (timeoutMs > 0 && elapsedMs() > timeoutMs))) {
      result.cancelled = cancel.cancelled();
      result.timedOut = !result.cancelled;
      if (options.onKill) {
        try {
          options.onKill();
        } catch (...) {
        }
      }
      ::kill(-pid, SIGTERM);
      killed = true;
      killedAt = elapsedMs();
    }
    if (killed && elapsedMs() - killedAt > 1500) {
      ::kill(-pid, SIGKILL);
      break;  // do not wait for grandchildren that keep the pipe open
    }
    struct pollfd pfd {readEnd.get(), POLLIN, 0};
    int r = ::poll(&pfd, 1, 100);
    if (r < 0 && errno != EINTR) break;
    if (r <= 0) {
      // A backgrounded grandchild can hold the pipe open after the shell exits.
      int status = 0;
      if (::waitpid(pid, &status, WNOHANG) == pid) {
        result.exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        pid = -1;
        // Drain whatever is immediately available, then stop.
        for (;;) {
          ssize_t n = ::read(readEnd.get(), buf, sizeof buf);
          if (n <= 0) break;
          if (options.onOutput) options.onOutput(std::string_view(buf, static_cast<std::size_t>(n)));
          if (result.output.size() < maxOutputBytes) result.output.append(buf, static_cast<std::size_t>(n));
          else result.truncated = true;
        }
        break;
      }
      continue;
    }
    ssize_t n = ::read(readEnd.get(), buf, sizeof buf);
    if (n == 0) {
      eof = true;
    } else if (n > 0) {
      if (options.onOutput) options.onOutput(std::string_view(buf, static_cast<std::size_t>(n)));
      std::size_t room = result.output.size() < maxOutputBytes ? maxOutputBytes - result.output.size() : 0;
      std::size_t take = std::min(room, static_cast<std::size_t>(n));
      result.output.append(buf, take);
      if (take < static_cast<std::size_t>(n)) result.truncated = true;
    } else if (errno != EAGAIN && errno != EINTR) {
      eof = true;
    }
  }

  if (pid > 0) {
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    result.exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
  }
  return result;
}

}  // namespace hermit
