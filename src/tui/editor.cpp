#include "tui/editor.hpp"

#include <algorithm>

#include "core/util.hpp"

namespace hermit::tui {

namespace {
bool isWordChar(char32_t c) { return c > 0x7f || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
constexpr std::size_t kMaxHistory = 200;
}  // namespace

std::string PromptEditor::text() const { return utf8::fromU32(buf_); }

void PromptEditor::setText(std::string_view text) {
  buf_ = utf8::toU32(text);
  cursor_ = buf_.size();
}

void PromptEditor::insert(std::string_view text) {
  std::u32string clean;
  for (char32_t c : utf8::toU32(text)) {
    if (c == U'\r') continue;
    if (c == U'\t') {
      clean += U"  ";
    } else if (c == U'\n' || utf8::charWidth(c) > 0) {
      clean.push_back(c);
    }
  }
  buf_.insert(cursor_, clean);
  cursor_ += clean.size();
}

void PromptEditor::replaceRange(std::size_t begin, std::size_t end, std::string_view text) {
  begin = std::min(begin, buf_.size());
  end = std::clamp(end, begin, buf_.size());
  buf_.erase(begin, end - begin);
  cursor_ = begin;
  insert(text);
}

PromptEditor::Layout PromptEditor::layout(int wrapWidth) const {
  wrapWidth = std::max(wrapWidth, 2);
  Layout out;
  std::size_t lineStart = 0;
  for (;;) {
    std::size_t lineEnd = buf_.find(U'\n', lineStart);
    if (lineEnd == std::u32string::npos) lineEnd = buf_.size();
    std::size_t pos = lineStart;
    do {
      int w = 0;
      std::size_t i = pos, lastSpace = std::u32string::npos;
      while (i < lineEnd && w + utf8::charWidth(buf_[i]) <= wrapWidth - 1) {
        w += utf8::charWidth(buf_[i]);
        if (buf_[i] == U' ') lastSpace = i;
        ++i;
      }
      std::size_t end = i;
      if (i < lineEnd && lastSpace != std::u32string::npos && lastSpace > pos) end = lastSpace + 1;
      if (end == pos && end < lineEnd) ++end;
      out.rows.push_back({pos, end, end == lineEnd});
      pos = end;
    } while (pos < lineEnd);
    if (lineEnd == buf_.size()) break;
    lineStart = lineEnd + 1;
  }
  for (std::size_t r = 0; r < out.rows.size(); ++r) {
    const Row& row = out.rows[r];
    if (cursor_ < row.begin) continue;
    if (cursor_ < row.end || (cursor_ == row.end && row.hardBreak)) {
      out.cursorRow = r;
      int col = 0;
      for (std::size_t i = row.begin; i < cursor_; ++i) col += utf8::charWidth(buf_[i]);
      out.cursorCol = col;
      break;
    }
  }
  return out;
}

std::string PromptEditor::rowText(const Row& row) const {
  return utf8::fromU32(std::u32string_view(buf_).substr(row.begin, row.end - row.begin));
}

void PromptEditor::moveVertical(int delta, int wrapWidth) {
  const Layout lay = layout(wrapWidth);
  const std::size_t target = lay.cursorRow + static_cast<std::size_t>(delta);  // caller guarantees range
  const Row& row = lay.rows[target];
  int col = 0;
  std::size_t i = row.begin;
  while (i < row.end && col + utf8::charWidth(buf_[i]) <= lay.cursorCol) col += utf8::charWidth(buf_[i++]);
  if (i == row.end && !row.hardBreak && i > row.begin) --i;  // stay on a soft-wrapped row
  cursor_ = i;
}

bool PromptEditor::historyStep(int delta) {
  if (delta < 0) {
    if (historyPos_ == 0) return false;
    if (historyPos_ == history_.size()) draft_ = text();
    setText(history_[--historyPos_]);
    return true;
  }
  if (historyPos_ >= history_.size()) return false;
  ++historyPos_;
  setText(historyPos_ == history_.size() ? draft_ : history_[historyPos_]);
  return true;
}

void PromptEditor::addHistory(const std::string& entry) {
  if (!entry.empty() && (history_.empty() || history_.back() != entry)) history_.push_back(entry);
  if (history_.size() > kMaxHistory) history_.erase(history_.begin(), history_.end() - kMaxHistory);
  historyPos_ = history_.size();
  draft_.clear();
}

void PromptEditor::setHistory(std::vector<std::string> history) {
  history_ = std::move(history);
  historyPos_ = history_.size();
}

std::size_t PromptEditor::wordLeft() const {
  std::size_t i = cursor_;
  while (i > 0 && !isWordChar(buf_[i - 1])) --i;
  while (i > 0 && isWordChar(buf_[i - 1])) --i;
  return i;
}

std::size_t PromptEditor::wordRight() const {
  std::size_t i = cursor_;
  while (i < buf_.size() && !isWordChar(buf_[i])) ++i;
  while (i < buf_.size() && isWordChar(buf_[i])) ++i;
  return i;
}

bool PromptEditor::handleKey(const KeyEvent& key, int wrapWidth) {
  auto lineStart = [&] {
    std::size_t i = cursor_;
    while (i > 0 && buf_[i - 1] != U'\n') --i;
    return i;
  };
  auto lineEnd = [&] {
    std::size_t i = cursor_;
    while (i < buf_.size() && buf_[i] != U'\n') ++i;
    return i;
  };
  switch (key.key) {
    case Key::Paste: insert(key.text); return true;
    case Key::Enter:
      if (key.shift || key.alt || key.ctrl) {
        insert("\n");
        return true;
      }
      return false;
    case Key::Backspace:
      if (cursor_ == 0) return true;
      if (key.alt || key.ctrl) {
        std::size_t to = wordLeft();
        buf_.erase(to, cursor_ - to);
        cursor_ = to;
      } else {
        buf_.erase(--cursor_, 1);
      }
      return true;
    case Key::Delete:
      if (cursor_ < buf_.size()) buf_.erase(cursor_, 1);
      return true;
    case Key::Left:
      cursor_ = (key.ctrl || key.alt) ? wordLeft() : (cursor_ > 0 ? cursor_ - 1 : 0);
      return true;
    case Key::Right:
      cursor_ = (key.ctrl || key.alt) ? wordRight() : std::min(cursor_ + 1, buf_.size());
      return true;
    case Key::Home: cursor_ = lineStart(); return true;
    case Key::End: cursor_ = lineEnd(); return true;
    case Key::Up: {
      const Layout lay = layout(wrapWidth);
      if (lay.cursorRow > 0) moveVertical(-1, wrapWidth);
      else if (!historyStep(-1)) cursor_ = 0;
      return true;
    }
    case Key::Down: {
      const Layout lay = layout(wrapWidth);
      if (lay.cursorRow + 1 < lay.rows.size()) moveVertical(1, wrapWidth);
      else if (!historyStep(1)) cursor_ = buf_.size();
      return true;
    }
    case Key::Char: break;
    default: return false;
  }
  // Key::Char
  if (key.ctrl) {
    switch (key.ch) {
      case U'a': cursor_ = lineStart(); return true;
      case U'e': cursor_ = lineEnd(); return true;
      case U'b': cursor_ = cursor_ > 0 ? cursor_ - 1 : 0; return true;
      case U'f': cursor_ = std::min(cursor_ + 1, buf_.size()); return true;
      case U'j': insert("\n"); return true;
      case U'k': buf_.erase(cursor_, lineEnd() - cursor_); return true;
      case U'u': {
        std::size_t s = lineStart();
        buf_.erase(s, cursor_ - s);
        cursor_ = s;
        return true;
      }
      case U'w': {
        std::size_t to = wordLeft();
        buf_.erase(to, cursor_ - to);
        cursor_ = to;
        return true;
      }
      case U'd':
        if (cursor_ < buf_.size()) buf_.erase(cursor_, 1);
        return !buf_.empty();
      default: return false;
    }
  }
  if (key.alt) {
    switch (key.ch) {
      case U'b': cursor_ = wordLeft(); return true;
      case U'f': cursor_ = wordRight(); return true;
      case U'd': {
        std::size_t to = wordRight();
        buf_.erase(cursor_, to - cursor_);
        return true;
      }
      default: return false;
    }
  }
  if (utf8::charWidth(key.ch) == 0) return false;
  buf_.insert(cursor_, 1, key.ch);
  ++cursor_;
  return true;
}

}  // namespace hermit::tui
