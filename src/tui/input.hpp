// Decodes raw terminal input bytes into key, paste and mouse-wheel events.
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace hermit::tui {

enum class Key {
  Char,  // printable character in KeyEvent::ch (also ctrl/alt + letter)
  Enter, Tab, BackTab, Backspace, Delete, Escape,
  Up, Down, Left, Right, Home, End, PageUp, PageDown,
  Paste,  // bracketed paste, content in KeyEvent::text
  WheelUp, WheelDown,
};

struct KeyEvent {
  Key key = Key::Char;
  char32_t ch = 0;
  bool ctrl = false, alt = false, shift = false;
  std::string text;

  bool isChar(char32_t c) const { return key == Key::Char && ch == c && !ctrl && !alt; }
  bool isCtrl(char32_t c) const { return key == Key::Char && ch == c && ctrl && !alt; }
  bool isAlt(char32_t c) const { return key == Key::Char && ch == c && alt && !ctrl; }
};

class InputDecoder {
 public:
  // Returns the events completed by these bytes. Incomplete escape sequences
  // stay buffered until more input arrives or flush() is called.
  std::vector<KeyEvent> feed(std::string_view bytes);
  // Call after a short timeout with no input: a lone ESC becomes Escape.
  std::vector<KeyEvent> flush();
  bool pending() const { return !buf_.empty() && !inPaste_; }

 private:
  // Parses one event at the start of buf_. Returns bytes consumed, 0 if more
  // input is needed.
  std::size_t parseOne(std::vector<KeyEvent>& out, bool final);
  std::size_t parseCsi(std::vector<KeyEvent>& out, bool final);

  std::string buf_;
  bool inPaste_ = false;
  std::string paste_;
};

}  // namespace hermit::tui
