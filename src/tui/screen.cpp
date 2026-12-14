#include "tui/screen.hpp"

#include <algorithm>

#include "core/util.hpp"

namespace hermit::tui {

namespace {

int to256(Color c) {
  if (c.r == c.g && c.g == c.b) {
    if (c.r < 8) return 16;
    if (c.r > 248) return 231;
    return 232 + (c.r - 8) * 24 / 247;
  }
  auto q = [](int v) { return v < 48 ? 0 : v < 115 ? 1 : (v - 35) / 40; };
  return 16 + 36 * q(c.r) + 6 * q(c.g) + q(c.b);
}

void appendColor(std::string& out, Color c, bool fg, bool truecolor) {
  if (!c.set) return;
  out += fg ? ";38;" : ";48;";
  if (truecolor) {
    out += "2;" + std::to_string(c.r) + ";" + std::to_string(c.g) + ";" + std::to_string(c.b);
  } else {
    out += "5;" + std::to_string(to256(c));
  }
}

void appendSgr(std::string& out, const Style& s, bool truecolor) {
  out += "\x1b[0";
  if (s.bold) out += ";1";
  if (s.italic) out += ";3";
  if (s.underline) out += ";4";
  appendColor(out, s.fg, true, truecolor);
  appendColor(out, s.bg, false, truecolor);
  out += "m";
}

}  // namespace

void Screen::resize(int width, int height) {
  w_ = std::max(width, 1);
  h_ = std::max(height, 1);
  back_.assign(static_cast<std::size_t>(w_ * h_), Cell{});
  front_.assign(static_cast<std::size_t>(w_ * h_), Cell{});
  fullRedraw_ = true;
}

Cell* Screen::cell(int x, int y) {
  if (x < 0 || y < 0 || x >= w_ || y >= h_) return nullptr;
  return &back_[static_cast<std::size_t>(y * w_ + x)];
}

void Screen::clear(Style style) {
  Cell blank;
  blank.style = style;
  std::fill(back_.begin(), back_.end(), blank);
  cursorVisible_ = false;
}

void Screen::fill(int x, int y, int w, int h, Style style) {
  for (int row = y; row < y + h; ++row) {
    for (int col = x; col < x + w; ++col) {
      Cell* c = cell(col, row);
      if (!c) continue;
      Style merged = style;
      if (!merged.bg.set) merged.bg = c->style.bg;
      if (!merged.fg.set) merged.fg = c->style.fg;
      *c = Cell{U' ', merged, 1};
    }
  }
}

int Screen::put(int x, int y, std::string_view text, Style style, int maxWidth) {
  if (y < 0 || y >= h_) return x;
  int limit = maxWidth < 0 ? w_ : std::min(w_, x + maxWidth);
  for (std::size_t i = 0; i < text.size();) {
    char32_t cp = utf8::decode(text, i);
    int cw = utf8::charWidth(cp);
    if (cw == 0) continue;
    if (x + cw > limit) break;
    if (x >= 0) {
      Cell* c = cell(x, y);
      Style merged = style;
      if (!merged.bg.set) merged.bg = c->style.bg;
      if (!merged.fg.set) merged.fg = c->style.fg;
      // Repair wide characters that this write cuts in half.
      if (c->width == 0) {
        if (Cell* left = cell(x - 1, y)) {
          left->ch = U' ';
          left->width = 1;
        }
      }
      if (Cell* after = cell(x + cw, y); after && after->width == 0) {
        after->ch = U' ';
        after->width = 1;
      }
      *c = Cell{cp, merged, static_cast<std::uint8_t>(cw)};
      if (cw == 2) {
        if (Cell* right = cell(x + 1, y)) *right = Cell{U' ', merged, 0};
      }
    }
    x += cw;
  }
  return x;
}

void Screen::putLine(int x, int y, int w, const Line& line) {
  if (line.bg.set) {
    Style s;
    s.bg = line.bg;
    fill(x, y, w, 1, s);
  }
  int cx = x;
  for (const auto& span : line.spans) {
    if (cx >= x + w) break;
    cx = put(cx, y, span.text, span.style, x + w - cx);
  }
}

void Screen::dim() {
  auto darken = [](Color c) {
    if (!c.set) return c;
    return Color(static_cast<std::uint8_t>(c.r * 55 / 100), static_cast<std::uint8_t>(c.g * 55 / 100),
                 static_cast<std::uint8_t>(c.b * 55 / 100));
  };
  for (auto& c : back_) {
    c.style.fg = darken(c.style.fg);
    c.style.bg = darken(c.style.bg);
    c.style.bold = false;
  }
  cursorVisible_ = false;
}

void Screen::setCursor(int x, int y) {
  cursorVisible_ = x >= 0 && y >= 0 && x < w_ && y < h_;
  cursorX_ = x;
  cursorY_ = y;
}

std::string Screen::rowText(int y) const {
  std::string out;
  if (y < 0 || y >= h_) return out;
  for (int x = 0; x < w_; ++x) {
    const Cell& c = at(x, y);
    if (c.width == 0) continue;
    utf8::append(out, c.ch);
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

std::string Screen::flush(bool truecolor) {
  std::string out = "\x1b[?2026h\x1b[?25l";
  if (fullRedraw_) out += "\x1b[0m\x1b[2J";
  bool haveStyle = false;
  Style current;
  for (int y = 0; y < h_; ++y) {
    int penX = -1;  // column the terminal cursor is at on this row, if known
    for (int x = 0; x < w_; ++x) {
      const std::size_t idx = static_cast<std::size_t>(y * w_ + x);
      const Cell& c = back_[idx];
      if (!fullRedraw_ && c == front_[idx]) continue;
      if (c.width == 0) continue;  // drawn together with its left half
      if (penX != x) out += "\x1b[" + std::to_string(y + 1) + ";" + std::to_string(x + 1) + "H";
      if (!haveStyle || !(c.style == current)) {
        appendSgr(out, c.style, truecolor);
        current = c.style;
        haveStyle = true;
      }
      utf8::append(out, c.ch);
      penX = x + c.width;
    }
  }
  front_ = back_;
  fullRedraw_ = false;
  out += "\x1b[0m";
  if (cursorVisible_)
    out += "\x1b[" + std::to_string(cursorY_ + 1) + ";" + std::to_string(cursorX_ + 1) + "H\x1b[?25h";
  out += "\x1b[?2026l";
  return out;
}

}  // namespace hermit::tui
