#include "tui/input.hpp"

#include <cstdlib>

#include "core/util.hpp"

namespace hermit::tui {

namespace {

constexpr std::string_view kPasteEnd = "\x1b[201~";
constexpr std::size_t kMaxPaste = 4u << 20;

void applyModifier(KeyEvent& ev, int mod) {
  if (mod <= 1) return;
  int bits = mod - 1;
  ev.shift = bits & 1;
  ev.alt = bits & 2;
  ev.ctrl = bits & 4;
}

KeyEvent keyOf(Key k) {
  KeyEvent ev;
  ev.key = k;
  return ev;
}

// Maps a code point with modifiers (kitty / modifyOtherKeys protocols).
KeyEvent fromCodepoint(int cp, int mod) {
  KeyEvent ev;
  switch (cp) {
    case 13: ev.key = Key::Enter; break;
    case 9: ev.key = Key::Tab; break;
    case 27: ev.key = Key::Escape; break;
    case 127: case 8: ev.key = Key::Backspace; break;
    default:
      ev.key = Key::Char;
      ev.ch = static_cast<char32_t>(cp);
  }
  applyModifier(ev, mod);
  if (ev.key == Key::Tab && ev.shift) ev.key = Key::BackTab;
  return ev;
}

}  // namespace

std::vector<KeyEvent> InputDecoder::feed(std::string_view bytes) {
  std::vector<KeyEvent> out;
  buf_.append(bytes);
  for (;;) {
    if (inPaste_) {
      auto end = buf_.find(kPasteEnd);
      if (end == std::string::npos) {
        // Keep a possible partial terminator in the buffer.
        std::size_t keep = std::min(buf_.size(), kPasteEnd.size() - 1);
        if (paste_.size() < kMaxPaste) paste_.append(buf_, 0, buf_.size() - keep);
        buf_.erase(0, buf_.size() - keep);
        break;
      }
      if (paste_.size() < kMaxPaste) paste_.append(buf_, 0, end);
      buf_.erase(0, end + kPasteEnd.size());
      inPaste_ = false;
      KeyEvent ev = keyOf(Key::Paste);
      ev.text = std::move(paste_);
      paste_.clear();
      out.push_back(std::move(ev));
      continue;
    }
    if (buf_.empty()) break;
    std::size_t used = parseOne(out, false);
    if (used == 0) break;
    buf_.erase(0, used);
  }
  return out;
}

std::vector<KeyEvent> InputDecoder::flush() {
  std::vector<KeyEvent> out;
  while (!buf_.empty() && !inPaste_) {
    std::size_t used = parseOne(out, true);
    if (used == 0) used = 1;  // drop undecodable byte
    buf_.erase(0, std::min(used, buf_.size()));
  }
  return out;
}

std::size_t InputDecoder::parseCsi(std::vector<KeyEvent>& out, bool final) {
  // buf_ starts with ESC [
  std::size_t i = 2;
  while (i < buf_.size() && (static_cast<unsigned char>(buf_[i]) < 0x40 || static_cast<unsigned char>(buf_[i]) > 0x7e)) {
    if (i > 64) return i;  // garbage; swallow it
    ++i;
  }
  if (i >= buf_.size()) return final ? buf_.size() : 0;
  const char fin = buf_[i];
  std::string params = buf_.substr(2, i - 2);
  const std::size_t used = i + 1;

  if (!params.empty() && params[0] == '<') {  // SGR mouse: <button;x;y M|m
    int button = std::atoi(params.c_str() + 1);
    if (fin == 'M' && (button & 64)) out.push_back(keyOf((button & 1) ? Key::WheelDown : Key::WheelUp));
    return used;
  }
  int p[3] = {0, 0, 0};
  int count = 0;
  for (const auto& part : str::split(params, ';')) {
    if (count < 3) p[count] = std::atoi(part.c_str());
    ++count;
  }
  KeyEvent ev;
  bool ok = true;
  switch (fin) {
    case 'A': ev.key = Key::Up; break;
    case 'B': ev.key = Key::Down; break;
    case 'C': ev.key = Key::Right; break;
    case 'D': ev.key = Key::Left; break;
    case 'H': ev.key = Key::Home; break;
    case 'F': ev.key = Key::End; break;
    case 'Z': ev.key = Key::BackTab; break;
    case 'u': ev = fromCodepoint(p[0], p[1]); break;
    case '~':
      switch (p[0]) {
        case 1: case 7: ev.key = Key::Home; break;
        case 4: case 8: ev.key = Key::End; break;
        case 3: ev.key = Key::Delete; break;
        case 5: ev.key = Key::PageUp; break;
        case 6: ev.key = Key::PageDown; break;
        case 200:
          inPaste_ = true;
          paste_.clear();
          return used;
        case 27:  // xterm modifyOtherKeys: CSI 27 ; mod ; code ~
          ev = fromCodepoint(p[2], p[1]);
          out.push_back(ev);
          return used;
        default: ok = false;
      }
      break;
    default: ok = false;
  }
  if (ok) {
    if (fin != 'u') applyModifier(ev, p[1]);
    out.push_back(ev);
  }
  return used;
}

std::size_t InputDecoder::parseOne(std::vector<KeyEvent>& out, bool final) {
  const auto c = static_cast<unsigned char>(buf_[0]);
  if (c == 0x1b) {
    if (buf_.size() == 1) {
      if (!final) return 0;
      out.push_back(keyOf(Key::Escape));
      return 1;
    }
    const char next = buf_[1];
    if (next == '[') return parseCsi(out, final);
    if (next == 'O') {  // SS3
      if (buf_.size() < 3) return final ? buf_.size() : 0;
      KeyEvent ev;
      bool ok = true;
      switch (buf_[2]) {
        case 'A': ev.key = Key::Up; break;
        case 'B': ev.key = Key::Down; break;
        case 'C': ev.key = Key::Right; break;
        case 'D': ev.key = Key::Left; break;
        case 'H': ev.key = Key::Home; break;
        case 'F': ev.key = Key::End; break;
        default: ok = false;
      }
      if (ok) out.push_back(ev);
      return 3;
    }
    // ESC followed by another ESC or a control key (e.g. esc then ctrl+c in
    // quick succession) is two separate key presses, not an Alt chord.
    const auto nc = static_cast<unsigned char>(next);
    if (nc == 0x1b || (nc < 0x20 && nc != '\r' && nc != '\n' && nc != '\t')) {
      out.push_back(keyOf(Key::Escape));
      return 1;
    }
    // Alt + key: decode the rest as a normal key and tag it.
    std::string saved = buf_;
    buf_.erase(0, 1);
    std::vector<KeyEvent> inner;
    std::size_t used = parseOne(inner, final);
    buf_ = std::move(saved);
    if (used == 0) return 0;
    for (auto& ev : inner) {
      ev.alt = true;
      out.push_back(ev);
    }
    return used + 1;
  }
  KeyEvent ev;
  if (c == '\r') {
    ev.key = Key::Enter;
  } else if (c == '\n') {  // ctrl+j: used as "insert newline"
    ev.key = Key::Char;
    ev.ch = U'j';
    ev.ctrl = true;
  } else if (c == '\t') {
    ev.key = Key::Tab;
  } else if (c == 0x7f || c == 0x08) {
    ev.key = Key::Backspace;
  } else if (c == 0) {
    ev.key = Key::Char;
    ev.ch = U' ';
    ev.ctrl = true;
  } else if (c < 0x20) {
    ev.key = Key::Char;
    ev.ch = static_cast<char32_t>(c + 'a' - 1);
    ev.ctrl = true;
  } else if (c < 0x80) {
    ev.key = Key::Char;
    ev.ch = c;
  } else {
    // UTF-8 sequence: wait until it is complete.
    std::size_t need = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;
    if (buf_.size() < need) {
      if (!final) return 0;
      return buf_.size();
    }
    std::size_t i = 0;
    char32_t cp = utf8::decode(buf_, i);
    if (cp == 0xFFFD && i == 1) return 1;  // invalid byte: skip
    ev.key = Key::Char;
    ev.ch = cp;
    out.push_back(ev);
    return i;
  }
  out.push_back(ev);
  return 1;
}

}  // namespace hermit::tui
