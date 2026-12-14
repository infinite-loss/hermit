// Word wrapping of styled text and a small markdown renderer.
#pragma once

#include <string_view>
#include <vector>

#include "tui/style.hpp"
#include "tui/theme.hpp"

namespace hermit::tui {

// Wraps one logical line to `width` columns. Continuation rows are indented
// by `hangingIndent` columns. Always returns at least one line.
std::vector<Line> wrapLine(const Line& line, int width, int hangingIndent = 0);
// Wraps plain multi-line text.
std::vector<Line> wrapText(std::string_view text, Style style, int width);
// Renders a practical subset of markdown: headings, lists, quotes, fenced
// code, rules, bold/italic/inline code and links.
std::vector<Line> renderMarkdown(std::string_view text, int width, const Theme& theme);
int lineWidth(const Line& line);

}  // namespace hermit::tui
