// Colors, styles and styled text shared by all TUI components.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace hermit::tui {

struct Color {
  std::uint8_t r = 0, g = 0, b = 0;
  bool set = false;  // unset = keep what is underneath / terminal default

  constexpr Color() = default;
  constexpr Color(std::uint8_t red, std::uint8_t green, std::uint8_t blue) : r(red), g(green), b(blue), set(true) {}
  // 0xRRGGBB
  static constexpr Color hex(std::uint32_t v) {
    return Color(static_cast<std::uint8_t>(v >> 16), static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v));
  }
  constexpr bool operator==(const Color&) const = default;
};

struct Style {
  Color fg, bg;
  bool bold = false, italic = false, underline = false;

  constexpr bool operator==(const Style&) const = default;
  constexpr Style withBg(Color c) const {
    Style s = *this;
    s.bg = c;
    return s;
  }
  constexpr Style withBold() const {
    Style s = *this;
    s.bold = true;
    return s;
  }
};

constexpr Style fgStyle(Color fg) {
  Style s;
  s.fg = fg;
  return s;
}

struct Span {
  std::string text;
  Style style;
};

// One visual row of styled text. `bg`, when set, fills the whole row.
struct Line {
  std::vector<Span> spans;
  Color bg;

  Line() = default;
  Line(std::string text, Style style) { spans.push_back({std::move(text), style}); }
  Line& add(std::string text, Style style) {
    spans.push_back({std::move(text), style});
    return *this;
  }
};

}  // namespace hermit::tui
