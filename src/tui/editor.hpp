// Multi-line prompt editor with soft wrapping, word motions and history.
#pragma once

#include <string>
#include <vector>

#include "tui/input.hpp"

namespace hermit::tui {

class PromptEditor {
 public:
  struct Row {
    std::size_t begin = 0, end = 0;  // [begin, end) into the buffer
    bool hardBreak = false;          // row ends its logical line
  };
  struct Layout {
    std::vector<Row> rows;
    std::size_t cursorRow = 0;
    int cursorCol = 0;  // display column
  };

  // Returns true if the key was consumed (text or cursor changed).
  bool handleKey(const KeyEvent& key, int wrapWidth);

  std::string text() const;
  void setText(std::string_view text);
  void clear() { setText({}); }
  bool empty() const { return buf_.empty(); }
  void insert(std::string_view text);
  std::size_t cursor() const { return cursor_; }
  // Replaces [begin, end) (code point offsets) and puts the cursor after it.
  void replaceRange(std::size_t begin, std::size_t end, std::string_view text);
  const std::u32string& buffer() const { return buf_; }

  Layout layout(int wrapWidth) const;
  std::string rowText(const Row& row) const;

  void addHistory(const std::string& entry);
  const std::vector<std::string>& history() const { return history_; }
  void setHistory(std::vector<std::string> history);

 private:
  void moveVertical(int delta, int wrapWidth);
  bool historyStep(int delta);
  std::size_t wordLeft() const;
  std::size_t wordRight() const;

  std::u32string buf_;
  std::size_t cursor_ = 0;
  std::vector<std::string> history_;
  std::size_t historyPos_ = 0;  // == history_.size() when editing a new entry
  std::string draft_;
};

}  // namespace hermit::tui
