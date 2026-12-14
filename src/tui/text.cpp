#include "tui/text.hpp"

#include <algorithm>

#include "core/util.hpp"

namespace hermit::tui {

namespace {

struct Glyph {
  char32_t cp;
  int width;
  Style style;
};

Line buildLine(const std::vector<Glyph>& glyphs, std::size_t begin, std::size_t end, int indent, Color bg) {
  Line line;
  line.bg = bg;
  if (indent > 0) line.spans.push_back({std::string(static_cast<std::size_t>(indent), ' '), Style{}});
  for (std::size_t i = begin; i < end; ++i) {
    if (line.spans.empty() || !(line.spans.back().style == glyphs[i].style) || (indent > 0 && line.spans.size() == 1))
      line.spans.push_back({std::string(), glyphs[i].style});
    utf8::append(line.spans.back().text, glyphs[i].cp);
  }
  return line;
}

bool startsWith(std::string_view s, std::string_view prefix) { return s.substr(0, prefix.size()) == prefix; }

// Parses inline markdown into spans.
void parseInline(std::string_view text, Style base, const Theme& theme, Line& out) {
  Style current = base;
  std::string pending;
  auto flush = [&] {
    if (!pending.empty()) out.spans.push_back({std::move(pending), current});
    pending.clear();
  };
  bool bold = false, italic = false;
  auto restyle = [&] {
    current = base;
    current.bold = base.bold || bold;
    current.italic = base.italic || italic;
  };
  for (std::size_t i = 0; i < text.size();) {
    char c = text[i];
    if (c == '\\' && i + 1 < text.size() && std::string_view("*_`[]\\#").find(text[i + 1]) != std::string_view::npos) {
      pending.push_back(text[i + 1]);
      i += 2;
    } else if (c == '`') {
      std::size_t ticks = 1;
      while (i + ticks < text.size() && text[i + ticks] == '`') ++ticks;
      auto close = text.find(std::string(ticks, '`'), i + ticks);
      if (close == std::string_view::npos) {
        pending.append(text.substr(i, ticks));
        i += ticks;
        continue;
      }
      flush();
      Style code = base;
      code.fg = theme.info;
      code.italic = false;
      out.spans.push_back({std::string(text.substr(i + ticks, close - i - ticks)), code});
      i = close + ticks;
    } else if (startsWith(text.substr(i), "**")) {
      if (bold || text.find("**", i + 2) != std::string_view::npos) {
        flush();
        bold = !bold;
        restyle();
        i += 2;
      } else {
        pending += "**";
        i += 2;
      }
    } else if (c == '*') {
      const bool opening = !italic && i + 1 < text.size() && text[i + 1] != ' ' && text.find('*', i + 1) != std::string_view::npos;
      if (italic || opening) {
        flush();
        italic = !italic;
        restyle();
      } else {
        pending.push_back(c);
      }
      ++i;
    } else if (c == '[') {
      auto closeBracket = text.find(']', i + 1);
      if (closeBracket != std::string_view::npos && closeBracket + 1 < text.size() && text[closeBracket + 1] == '(') {
        auto closeParen = text.find(')', closeBracket + 2);
        if (closeParen != std::string_view::npos) {
          flush();
          Style link = current;
          link.fg = theme.secondary;
          link.underline = true;
          std::string_view label = text.substr(i + 1, closeBracket - i - 1);
          std::string_view url = text.substr(closeBracket + 2, closeParen - closeBracket - 2);
          out.spans.push_back({std::string(label), link});
          if (url != label) {
            Style dim = base;
            dim.fg = theme.textMuted;
            out.spans.push_back({" (" + std::string(url) + ")", dim});
          }
          i = closeParen + 1;
          continue;
        }
      }
      pending.push_back(c);
      ++i;
    } else {
      pending.push_back(c);
      ++i;
    }
  }
  flush();
}

}  // namespace

int lineWidth(const Line& line) {
  int w = 0;
  for (const auto& s : line.spans) w += utf8::width(s.text);
  return w;
}

std::vector<Line> wrapLine(const Line& line, int width, int hangingIndent) {
  width = std::max(width, 1);
  std::vector<Glyph> glyphs;
  for (const auto& span : line.spans) {
    for (std::size_t i = 0; i < span.text.size();) {
      char32_t cp = utf8::decode(span.text, i);
      int w = utf8::charWidth(cp);
      if (w > 0) glyphs.push_back({cp, w, span.style});
    }
  }
  std::vector<Line> out;
  std::size_t start = 0;
  bool first = true;
  do {
    const int indent = first ? 0 : std::min(hangingIndent, width - 1);
    const int avail = std::max(width - indent, 1);
    int w = 0;
    std::size_t i = start, lastSpace = std::string::npos;
    while (i < glyphs.size() && w + glyphs[i].width <= avail) {
      w += glyphs[i].width;
      if (glyphs[i].cp == U' ') lastSpace = i;
      ++i;
    }
    std::size_t end = i, next = i;
    if (i < glyphs.size()) {
      if (glyphs[i].cp == U' ') {
        next = i + 1;
      } else if (lastSpace != std::string::npos && lastSpace > start) {
        end = lastSpace;
        next = lastSpace + 1;
      }
      if (end == start) {  // a glyph wider than the row
        end = start + 1;
        next = end;
      }
    }
    out.push_back(buildLine(glyphs, start, end, indent, line.bg));
    start = next;
    first = false;
  } while (start < glyphs.size());
  return out;
}

std::vector<Line> wrapText(std::string_view text, Style style, int width) {
  std::vector<Line> out;
  for (const auto& raw : str::split(text, '\n')) {
    auto rows = wrapLine(Line(raw, style), width);
    out.insert(out.end(), std::make_move_iterator(rows.begin()), std::make_move_iterator(rows.end()));
  }
  return out;
}

std::vector<Line> renderMarkdown(std::string_view text, int width, const Theme& theme) {
  std::vector<Line> out;
  const Style base = fgStyle(theme.text);
  const Style muted = fgStyle(theme.textMuted);
  bool inCode = false;
  auto emit = [&](const Line& line, int hang = 0) {
    auto rows = wrapLine(line, width, hang);
    out.insert(out.end(), std::make_move_iterator(rows.begin()), std::make_move_iterator(rows.end()));
  };

  for (const auto& rawLine : str::split(text, '\n')) {
    std::string_view line = rawLine;
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    const auto firstNonSpace = line.find_first_not_of(' ');
    std::string_view trimmed = firstNonSpace == std::string_view::npos ? std::string_view{} : line.substr(firstNonSpace);

    if (startsWith(trimmed, "```") || startsWith(trimmed, "~~~")) {
      inCode = !inCode;
      std::string_view lang = trimmed.substr(3);
      if (inCode && !str::trim(lang).empty()) {
        Line label(" " + str::trim(lang), muted);
        label.bg = theme.panel;
        out.push_back(std::move(label));
      }
      continue;
    }
    if (inCode) {
      Line code(" " + std::string(line), fgStyle(theme.text));
      code.bg = theme.panel;
      emit(code, 1);
      continue;
    }
    if (trimmed.empty()) {
      out.emplace_back();
      continue;
    }
    // Horizontal rule
    if (trimmed.size() >= 3 && (trimmed.find_first_not_of("- ") == std::string_view::npos ||
                                trimmed.find_first_not_of("* ") == std::string_view::npos ||
                                trimmed.find_first_not_of("_ ") == std::string_view::npos) &&
        std::count_if(trimmed.begin(), trimmed.end(), [](char c) { return c != ' '; }) >= 3) {
      std::string rule;
      for (int i = 0; i < std::min(width, 60); ++i) rule += "─";
      out.emplace_back(rule, fgStyle(theme.border));
      continue;
    }
    // Heading
    if (trimmed[0] == '#') {
      std::size_t level = trimmed.find_first_not_of('#');
      if (level != std::string_view::npos && level <= 6 && trimmed[level] == ' ') {
        Style h = fgStyle(level <= 2 ? theme.primary : theme.text).withBold();
        Line heading;
        parseInline(str::trim(trimmed.substr(level)), h, theme, heading);
        emit(heading);
        continue;
      }
    }
    // Block quote
    if (trimmed[0] == '>') {
      std::string_view body = trimmed.substr(1);
      if (!body.empty() && body[0] == ' ') body.remove_prefix(1);
      Line quote("│ ", fgStyle(theme.border));
      Style q = muted;
      q.italic = true;
      parseInline(body, q, theme, quote);
      auto rows = wrapLine(quote, width, 2);
      for (std::size_t i = 1; i < rows.size(); ++i) rows[i].spans.front() = Span{"│ ", fgStyle(theme.border)};
      out.insert(out.end(), rows.begin(), rows.end());
      continue;
    }
    // List item
    {
      const std::size_t indent = firstNonSpace;
      std::size_t markerLen = 0;
      std::string marker;
      if (trimmed.size() >= 2 && (trimmed[0] == '-' || trimmed[0] == '*' || trimmed[0] == '+') && trimmed[1] == ' ') {
        markerLen = 2;
        marker = "• ";
      } else {
        std::size_t d = 0;
        while (d < trimmed.size() && trimmed[d] >= '0' && trimmed[d] <= '9') ++d;
        if (d > 0 && d <= 3 && d + 1 < trimmed.size() && (trimmed[d] == '.' || trimmed[d] == ')') && trimmed[d + 1] == ' ') {
          markerLen = d + 2;
          marker = std::string(trimmed.substr(0, d)) + ". ";
        }
      }
      if (markerLen > 0) {
        std::string_view body = trimmed.substr(markerLen);
        Line item(std::string(std::min<std::size_t>(indent, 12), ' ') + marker, fgStyle(theme.primary));
        // Task list checkboxes
        if (startsWith(body, "[ ] ")) {
          item.add("☐ ", muted);
          body.remove_prefix(4);
        } else if (startsWith(body, "[x] ") || startsWith(body, "[X] ")) {
          item.add("☑ ", fgStyle(theme.success));
          body.remove_prefix(4);
        }
        const int hang = lineWidth(item);
        parseInline(body, base, theme, item);
        emit(item, hang);
        continue;
      }
    }
    Line para;
    parseInline(line, base, theme, para);
    emit(para);
  }
  // Drop trailing blank lines.
  while (!out.empty() && out.back().spans.empty() && !out.back().bg.set) out.pop_back();
  return out;
}

}  // namespace hermit::tui
