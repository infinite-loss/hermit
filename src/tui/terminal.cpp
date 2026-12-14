#include "tui/terminal.hpp"

#include <fcntl.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

namespace hermit::tui {

namespace {

// Process-wide state so that signal handlers can restore the terminal.
struct termios g_saved {};
bool g_active = false;
int g_wake[2] = {-1, -1};
volatile sig_atomic_t g_resized = 0;
volatile sig_atomic_t g_terminate = 0;

const char kEnter[] = "\x1b[?1049h\x1b[?2004h\x1b[?25l";
const char kMouseOn[] = "\x1b[?1000h\x1b[?1006h";
const char kLeave[] = "\x1b[?1006l\x1b[?1000l\x1b[?2004l\x1b[0m\x1b[?25h\x1b[?1049l";

void restoreTerminal() {
  if (!g_active) return;
  g_active = false;
  (void)!::write(STDOUT_FILENO, kLeave, sizeof kLeave - 1);
  ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_saved);
}

void onWake(int sig) {
  int saved = errno;
  if (sig == SIGWINCH) g_resized = 1;
  else g_terminate = 1;
  if (g_wake[1] >= 0) (void)!::write(g_wake[1], "s", 1);
  errno = saved;
}

void onCrash(int sig) {
  restoreTerminal();
  ::signal(sig, SIG_DFL);
  ::raise(sig);
}

void install(int sig, void (*handler)(int)) {
  struct sigaction sa {};
  sa.sa_handler = handler;
  sigemptyset(&sa.sa_mask);
  ::sigaction(sig, &sa, nullptr);
}

}  // namespace

bool Terminal::interactive() { return ::isatty(STDIN_FILENO) && ::isatty(STDOUT_FILENO); }

Terminal::Terminal(bool mouse) {
  if (!interactive()) throw std::runtime_error("hermit needs an interactive terminal (try `hermit run \"prompt\"`)");
  if (::tcgetattr(STDIN_FILENO, &g_saved) != 0) throw std::runtime_error("cannot read terminal settings");
  if (::pipe2(g_wake, O_CLOEXEC | O_NONBLOCK) != 0) throw std::runtime_error("cannot create wake pipe");

  struct termios raw = g_saved;
  raw.c_iflag &= ~static_cast<tcflag_t>(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
  raw.c_oflag &= ~static_cast<tcflag_t>(OPOST);
  raw.c_cflag |= CS8;
  raw.c_lflag &= ~static_cast<tcflag_t>(ECHO | ICANON | IEXTEN | ISIG);
  raw.c_cc[VMIN] = 0;
  raw.c_cc[VTIME] = 0;
  if (::tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) throw std::runtime_error("cannot switch terminal to raw mode");
  g_active = true;
  std::atexit(restoreTerminal);

  install(SIGWINCH, onWake);
  install(SIGTERM, onWake);
  install(SIGHUP, onWake);
  install(SIGINT, onWake);
  install(SIGSEGV, onCrash);
  install(SIGABRT, onCrash);
  install(SIGBUS, onCrash);
  install(SIGFPE, onCrash);
  ::signal(SIGPIPE, SIG_IGN);

  const char* colorterm = std::getenv("COLORTERM");
  const char* term = std::getenv("TERM");
  truecolor_ = (colorterm && (std::strstr(colorterm, "truecolor") || std::strstr(colorterm, "24bit"))) ||
               (term && (std::strstr(term, "direct") || std::strstr(term, "kitty") || std::strstr(term, "alacritty") ||
                         std::strstr(term, "ghostty") || std::strstr(term, "foot") || std::strstr(term, "wezterm")));
  if (const char* force = std::getenv("HERMIT_COLOR")) truecolor_ = std::string(force) != "256";

  write(kEnter);
  if (mouse) write(kMouseOn);
}

Terminal::~Terminal() {
  restoreTerminal();
  for (int& fd : g_wake) {
    if (fd >= 0) ::close(fd);
    fd = -1;
  }
}

std::pair<int, int> Terminal::size() const {
  struct winsize ws {};
  if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) return {ws.ws_col, ws.ws_row};
  return {80, 24};
}

void Terminal::write(std::string_view data) const {
  std::size_t off = 0;
  while (off < data.size()) {
    ssize_t n = ::write(STDOUT_FILENO, data.data() + off, data.size() - off);
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN) continue;
      return;
    }
    off += static_cast<std::size_t>(n);
  }
}

int Terminal::inputFd() const { return STDIN_FILENO; }
int Terminal::wakeFd() const { return g_wake[0]; }

void Terminal::wake() const {
  if (g_wake[1] >= 0) (void)!::write(g_wake[1], "w", 1);
}

void Terminal::drainWake() const {
  char buf[256];
  while (::read(g_wake[0], buf, sizeof buf) > 0) {
  }
}

bool Terminal::takeResize() {
  if (!g_resized) return false;
  g_resized = 0;
  return true;
}

bool Terminal::terminateRequested() const { return g_terminate != 0; }

}  // namespace hermit::tui
