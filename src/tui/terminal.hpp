// RAII ownership of the terminal: raw mode, alternate screen, mouse and
// bracketed paste, plus a self-pipe so signals and worker threads can wake
// the UI loop.
#pragma once

#include <string_view>
#include <utility>

namespace hermit::tui {

class Terminal {
 public:
  explicit Terminal(bool mouse);
  ~Terminal();
  Terminal(const Terminal&) = delete;
  Terminal& operator=(const Terminal&) = delete;

  static bool interactive();  // stdin and stdout are terminals

  std::pair<int, int> size() const;  // columns, rows
  bool truecolor() const { return truecolor_; }
  void write(std::string_view data) const;

  int inputFd() const;
  int wakeFd() const;
  void wake() const;       // thread- and signal-safe
  void drainWake() const;
  bool takeResize();       // true once after SIGWINCH
  bool terminateRequested() const;

 private:
  bool truecolor_ = false;
};

}  // namespace hermit::tui
