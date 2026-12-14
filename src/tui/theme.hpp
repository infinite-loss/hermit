#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "tui/style.hpp"

namespace hermit::tui {

struct Theme {
  std::string name;
  Color background, panel, element;
  Color border, borderActive;
  Color text, textMuted;
  Color primary, secondary, accent;
  Color error, warning, success, info;
  Color diffAdded, diffRemoved, diffAddedBg, diffRemovedBg;

  Style base() const { return Style{text, background}; }
  Style muted() const { return Style{textMuted, Color()}; }
  // Rotating color per agent, like opencode's agent tint.
  Color agentColor(std::size_t index) const;
};

// Built-in themes (Flyweight-style registry of immutable themes).
class ThemeRegistry {
 public:
  static const std::vector<Theme>& all();
  static const Theme& find(std::string_view name);  // falls back to the default
};

}  // namespace hermit::tui
