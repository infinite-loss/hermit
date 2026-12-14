// Double-buffered cell grid. Components draw into the back buffer; flush()
// emits only the cells that changed since the previous frame.
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "tui/style.hpp"

namespace hermit::tui {

struct Cell {
  char32_t ch = U' ';
  Style style;
  std::uint8_t width = 1;  // 0 marks the right half of a wide character
  bool operator==(const Cell&) const = default;
};

class Screen {
 public:
  void resize(int width, int height);
  int width() const { return w_; }
  int height() const { return h_; }

  void clear(Style style);
  // Fills a rectangle with blanks. Unset colors keep what is underneath.
  void fill(int x, int y, int w, int h, Style style);
  // Draws text clipped to maxWidth columns (-1: to the screen edge). Unset
  // colors in `style` inherit from the cell underneath. Returns the next x.
  int put(int x, int y, std::string_view text, Style style, int maxWidth = -1);
  // Draws a styled line into a row of width w, filling line.bg if set.
  void putLine(int x, int y, int w, const Line& line);

  // Darkens everything drawn so far (backdrop for modal dialogs).
  void dim();

  void setCursor(int x, int y);
  void hideCursor() { cursorVisible_ = false; }
  const Cell& at(int x, int y) const { return back_[static_cast<std::size_t>(y * w_ + x)]; }
  // Plain-text dump of a row (for tests).
  std::string rowText(int y) const;

  void invalidate() { fullRedraw_ = true; }
  // Returns the escape sequences that bring the terminal up to date.
  std::string flush(bool truecolor);

 private:
  Cell* cell(int x, int y);
  int w_ = 0, h_ = 0;
  std::vector<Cell> back_, front_;
  bool fullRedraw_ = true;
  bool cursorVisible_ = false;
  int cursorX_ = 0, cursorY_ = 0;
};

}  // namespace hermit::tui
