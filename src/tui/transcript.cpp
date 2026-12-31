#include "tui/transcript.hpp"

#include <algorithm>
#include <cctype>
#include <functional>

#include "core/util.hpp"
#include "tui/text.hpp"

namespace hermit::tui {

namespace {

using Rows = std::vector<std::pair<int, Line>>;

void append(Rows& rows, std::vector<Line> lines, int indent) {
  for (auto& l : lines) rows.emplace_back(indent, std::move(l));
}

std::string capitalize(std::string s) {
  if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = static_cast<char>(s[0] - 'a' + 'A');
  return s;
}

// A panel with a colored bar on the left, used for prompts and errors.
void barPanel(Rows& rows, const std::vector<Line>& content, Color bar, const Theme& theme, bool padded) {
  auto row = [&](const Line* inner) {
    Line line("┃ ", fgStyle(bar));
    line.bg = theme.panel;
    if (inner)
      for (const auto& s : inner->spans) line.spans.push_back(s);
    rows.emplace_back(0, std::move(line));
  };
  if (padded) row(nullptr);
  for (const auto& l : content) row(&l);
  if (padded) row(nullptr);
}

// The three tools that show a command and its output.
bool shellTool(const std::string& tool) { return tool == "bash" || tool == "bash_output" || tool == "bash_stop"; }

bool inlineTool(const Block& b) {
  if (b.kind != Block::Kind::Tool || b.status == Block::ToolStatus::Failed) return false;
  if (b.status == Block::ToolStatus::Running) return true;
  return !shellTool(b.toolName) && b.diff.empty() && b.toolName != "todowrite";
}

std::vector<std::string> splitLinesTrimmed(const std::string& text) {
  auto lines = str::split(str::sanitizeForDisplay(text), '\n');
  while (!lines.empty() && str::trim(lines.back()).empty()) lines.pop_back();
  return lines;
}

void renderTool(Rows& rows, const Block& b, int width, const Theme& theme, const RenderOptions& opt) {
  const Style muted = fgStyle(theme.textMuted);
  // Built-in tools read as verbs ("Read"); MCP tool names are shown verbatim.
  const std::string name = toolIcon(b.toolName) == "⚙" ? b.toolName : capitalize(b.toolName);
  const std::string title = str::replaceAll(str::sanitizeForDisplay(b.title), "\n", " ");

  if (b.status == Block::ToolStatus::Running) {
    Line line(std::string(spinnerFrame(opt.spinnerFrame)) + " ", fgStyle(theme.primary));
    line.add(name + " ", fgStyle(theme.text));
    line.add(title, muted);
    append(rows, wrapLine(line, width - 2, 2), 2);
    return;
  }
  if (b.status == Block::ToolStatus::Failed) {
    Line line("✗ ", fgStyle(theme.error));
    line.add(name + " ", fgStyle(theme.error));
    line.add(title, muted);
    append(rows, wrapLine(line, width - 2, 2), 2);
    auto lines = splitLinesTrimmed(b.output);
    const std::size_t limit = opt.details ? 200 : 4;
    for (std::size_t i = 0; i < lines.size() && i < limit; ++i) append(rows, wrapLine(Line(lines[i], muted), width - 4), 4);
    if (lines.size() > limit) rows.emplace_back(4, Line("… " + std::to_string(lines.size() - limit) + " more lines", muted));
    return;
  }

  if (shellTool(b.toolName)) {
    Rows inner;
    Line cmd("$ ", fgStyle(theme.primary));
    cmd.add(title, fgStyle(theme.text));
    cmd.bg = theme.panel;
    std::vector<Line> content = wrapLine(cmd, width - 4, 2);
    auto lines = splitLinesTrimmed(b.output);
    if (lines.size() == 1 && lines[0] == "(no output)") lines.clear();
    const std::size_t limit = opt.details ? 2000 : 10;
    // Show the tail: that is where errors and results usually are.
    const std::size_t skip = lines.size() > limit ? lines.size() - limit : 0;
    if (skip > 0) content.emplace_back("… " + std::to_string(skip) + " earlier lines (toggle with /details)", muted);
    for (std::size_t i = skip; i < lines.size(); ++i) {
      auto wrapped = wrapLine(Line(lines[i], muted), width - 4);
      content.insert(content.end(), wrapped.begin(), wrapped.end());
    }
    for (auto& l : content) {
      Line padded(" ", Style{});
      padded.bg = theme.panel;
      for (auto& s : l.spans) padded.spans.push_back(std::move(s));
      rows.emplace_back(2, std::move(padded));
    }
    return;
  }

  Line head(toolIcon(b.toolName) + " ", muted);
  head.add(name + " ", b.diff.empty() && b.toolName != "todowrite" ? muted : fgStyle(theme.text));
  head.add(title, muted);
  append(rows, wrapLine(head, width - 2, 2), 2);

  if (b.toolName == "todowrite") {
    for (const auto& raw : splitLinesTrimmed(b.output)) {
      if (raw.size() < 4 || raw[0] != '[') continue;
      const char mark = raw[1];
      Line item;
      if (mark == 'x') item.add("☑ ", fgStyle(theme.success)).add(raw.substr(4), muted);
      else if (mark == '~') item.add("◐ ", fgStyle(theme.warning)).add(raw.substr(4), fgStyle(theme.text).withBold());
      else if (mark == '-') item.add("☒ ", muted).add(raw.substr(4), muted);
      else item.add("☐ ", muted).add(raw.substr(4), fgStyle(theme.text));
      append(rows, wrapLine(item, width - 4, 2), 4);
    }
    return;
  }

  if (!b.diff.empty()) {
    auto lines = splitLinesTrimmed(b.diff);
    const std::size_t limit = opt.details ? 5000 : 40;
    std::size_t shown = 0, total = 0;
    for (const auto& raw : lines) {
      if (raw.rfind("--- ", 0) == 0 || raw.rfind("+++ ", 0) == 0) continue;
      ++total;
      if (shown >= limit) continue;
      ++shown;
      Line l;
      if (raw.rfind("@@", 0) == 0) {
        l = Line(" " + raw, fgStyle(theme.info));
        l.bg = theme.panel;
      } else if (!raw.empty() && raw[0] == '+') {
        l = Line(" " + raw, fgStyle(theme.diffAdded));
        l.bg = theme.diffAddedBg;
      } else if (!raw.empty() && raw[0] == '-') {
        l = Line(" " + raw, fgStyle(theme.diffRemoved));
        l.bg = theme.diffRemovedBg;
      } else {
        l = Line(" " + raw, muted);
        l.bg = theme.panel;
      }
      append(rows, wrapLine(l, width - 4, 2), 2);
    }
    if (total > shown) rows.emplace_back(2, Line("… " + std::to_string(total - shown) + " more diff lines (toggle with /details)", muted));
  }
}

}  // namespace

const char* spinnerFrame(int frame) {
  static const char* frames[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
  return frames[static_cast<std::size_t>(frame) % 10];
}

std::string toolIcon(const std::string& tool) {
  if (tool == "read" || tool == "list") return "→";
  if (tool == "edit" || tool == "write") return "←";
  if (tool == "glob" || tool == "grep") return "✱";
  if (shellTool(tool)) return "$";
  if (tool == "todowrite" || tool == "todoread") return "☰";
  if (tool == "task") return "◈";
  return "⚙";
}

namespace {

bool isActivity(const Block& b) { return b.kind == Block::Kind::Reasoning || b.kind == Block::Kind::Tool; }

std::string joinList(const std::vector<std::string>& parts) {
  std::string out;
  for (const auto& p : parts) out += (out.empty() ? "" : ", ") + p;
  return out;
}

std::string plural(std::size_t n, const char* one, const char* many) {
  return std::to_string(n) + " " + (n == 1 ? one : many);
}

}  // namespace

Rows Transcript::renderActivity(const std::vector<const Block*>& group, int width, const Theme& theme, const RenderOptions& opt) {
  Rows rows;
  width = std::max(width, 12);
  const Style muted = fgStyle(theme.textMuted);
  bool thought = false, todos = false;
  std::size_t reads = 0, commands = 0, checks = 0, searches = 0, tasks = 0, other = 0, failed = 0;
  std::vector<std::string> edited;
  const Block* running = nullptr;
  for (const Block* b : group) {
    if (b->kind == Block::Kind::Reasoning) {
      thought = thought || !str::trim(b->text).empty();
      continue;
    }
    if (b->status == Block::ToolStatus::Running) {
      running = b;
      continue;
    }
    if (b->status == Block::ToolStatus::Failed) ++failed;
    const std::string& t = b->toolName;
    if (t == "read") ++reads;
    else if (t == "edit" || t == "write") {
      const std::string name = fs::path(b->title).filename().string();
      if (std::find(edited.begin(), edited.end(), name) == edited.end()) edited.push_back(name);
    } else if (t == "bash") ++commands;
    else if (t == "bash_output" || t == "bash_stop") ++checks;
    else if (t == "glob" || t == "grep" || t == "list") ++searches;
    else if (t == "todowrite" || t == "todoread") todos = true;
    else if (t == "task") ++tasks;
    else ++other;
  }
  std::vector<std::string> parts;
  if (thought) parts.push_back("thought");
  if (reads) parts.push_back("read " + plural(reads, "file", "files"));
  if (searches) parts.push_back("searched " + plural(searches, "time", "times"));
  if (!edited.empty())
    parts.push_back("edited " + (edited.size() <= 3 ? joinList(edited) : plural(edited.size(), "file", "files")));
  if (commands) parts.push_back("ran " + plural(commands, "command", "commands"));
  if (checks) parts.push_back("checked background commands");
  if (tasks) parts.push_back("ran " + plural(tasks, "sub-agent", "sub-agents"));
  if (other) parts.push_back("used " + plural(other, "other tool", "other tools"));
  if (todos) parts.push_back("updated the todo list");

  Line line;
  if (running) {
    const std::string name = toolIcon(running->toolName) == "⚙" ? running->toolName : capitalize(running->toolName);
    line.add(std::string(spinnerFrame(opt.spinnerFrame)) + " ", fgStyle(theme.primary));
    line.add(name + " ", fgStyle(theme.text));
    line.add(str::replaceAll(str::sanitizeForDisplay(running->title), "\n", " "), muted);
    if (!parts.empty()) line.add("  · " + joinList(parts), muted);
  } else {
    if (parts.empty()) return rows;  // e.g. empty reasoning
    std::string text = joinList(parts);
    text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
    line.add("▸ ", muted).add(text, muted);
  }
  if (failed) line.add(" · " + plural(failed, "tool call failed", "tool calls failed"), fgStyle(theme.warning));
  append(rows, wrapLine(line, width - 2, 2), 2);
  return rows;
}

Rows Transcript::renderBlock(const Block& b, int width, const Theme& theme, const RenderOptions& opt) {
  Rows rows;
  width = std::max(width, 12);
  switch (b.kind) {
    case Block::Kind::User: {
      auto content = wrapText(str::sanitizeForDisplay(b.text), fgStyle(theme.text), width - 4);
      barPanel(rows, content, theme.agentColor(b.agentIndex), theme, true);
      break;
    }
    case Block::Kind::Assistant:
      append(rows, renderMarkdown(str::sanitizeForDisplay(b.text), width - 4, theme), 2);
      break;
    case Block::Kind::Reasoning: {
      if (!opt.thinking) break;
      Style s = fgStyle(theme.textMuted);
      s.italic = true;
      const std::string text = str::trim(str::sanitizeForDisplay(b.text));
      if (text.empty()) break;
      for (auto& l : wrapText("Thinking: " + text, s, width - 6)) {
        Line line("│ ", fgStyle(theme.border));
        for (auto& sp : l.spans) line.spans.push_back(std::move(sp));
        rows.emplace_back(2, std::move(line));
      }
      break;
    }
    case Block::Kind::Tool: renderTool(rows, b, width, theme, opt); break;
    case Block::Kind::Error: {
      Line head("Error: ", fgStyle(theme.error).withBold());
      auto content = wrapLine(head.add(str::replaceAll(str::sanitizeForDisplay(b.text), "\n", " "), fgStyle(theme.text)), width - 4);
      barPanel(rows, content, theme.error, theme, true);
      break;
    }
    case Block::Kind::Info: append(rows, wrapText(str::sanitizeForDisplay(b.text), fgStyle(theme.textMuted), width - 4), 2); break;
    case Block::Kind::Footer: {
      Line line("▣ ", fgStyle(theme.agentColor(b.agentIndex)));
      line.add(str::sanitizeForDisplay(b.text), fgStyle(theme.textMuted));
      rows.emplace_back(2, std::move(line));
      break;
    }
  }
  return rows;
}

void Transcript::clear() {
  blocks_.clear();
  offset_ = 0;
}

Block& Transcript::add(Block block) {
  blocks_.push_back(std::move(block));
  return blocks_.back();
}

Block* Transcript::findTool(const std::string& callId) {
  for (auto it = blocks_.rbegin(); it != blocks_.rend(); ++it)
    if (it->kind == Block::Kind::Tool && it->callId == callId) return &*it;
  return nullptr;
}

void Transcript::load(const Session& session, std::size_t agentIndex) {
  clear();
  for (const auto& m : session.messages) {
    switch (m.role) {
      case Role::User: {
        Block b;
        if (m.meta["notice"].isString()) {  // added by the agent loop, not typed by the user
          b.kind = Block::Kind::Info;
          b.text = m.meta["notice"].asString();
          add(std::move(b));
          break;
        }
        b.kind = Block::Kind::User;
        b.agentIndex = agentIndex;
        b.text = m.meta["display"].isString() ? m.meta["display"].asString() : m.content;
        add(std::move(b));
        break;
      }
      case Role::Assistant: {
        if (!m.reasoning.empty()) {
          Block r;
          r.kind = Block::Kind::Reasoning;
          r.text = m.reasoning;
          add(std::move(r));
        }
        if (!str::trim(m.content).empty()) {
          Block a;
          a.kind = Block::Kind::Assistant;
          a.text = m.content;
          add(std::move(a));
        }
        for (const auto& call : m.toolCalls) {
          Block t;
          t.kind = Block::Kind::Tool;
          t.callId = call.id;
          t.toolName = call.name;
          t.status = Block::ToolStatus::Failed;  // until its result is seen
          t.output = "(no result recorded)";
          add(std::move(t));
        }
        break;
      }
      case Role::Tool:
        if (Block* t = findTool(m.toolCallId)) {
          t->status = m.meta["error"].asBool(false) ? Block::ToolStatus::Failed : Block::ToolStatus::Done;
          t->title = m.meta["title"].asString();
          t->diff = m.meta["diff"].asString();
          t->output = m.content;
          ++t->version;
        }
        break;
      case Role::System: break;
    }
  }
}

void Transcript::scrollBy(int lines) {
  const int maxOffset = std::max(0, lastTotal_ - lastHeight_);
  offset_ = std::clamp(offset_ + lines, 0, maxOffset);
}

void Transcript::render(Screen& screen, const Theme& theme, int x, int y, int w, int h, const RenderOptions& opt) {
  if (w < 8 || h < 1) return;
  const std::uint64_t key = static_cast<std::uint64_t>(w) * 1000003u ^ std::hash<std::string>{}(theme.name) ^
                            (opt.details ? 0x9e3779b97f4a7c15ull : 0) ^ (opt.thinking ? 0x7f4a7c159e3779b9ull : 0);
  // Refresh caches, fold activity runs, and measure.
  struct Item {
    const Rows* rows;
    bool inlineTool;
  };
  std::vector<Item> items;
  std::deque<Rows> summaries;  // deque: pointers stay valid
  std::vector<const Block*> group;
  auto flushGroup = [&] {
    if (group.empty()) return;
    summaries.push_back(renderActivity(group, w, theme, opt));
    if (!summaries.back().empty()) items.push_back({&summaries.back(), false});
    group.clear();
  };
  for (auto& b : blocks_) {
    if (opt.collapseActivity && isActivity(b)) {
      group.push_back(&b);
      continue;
    }
    flushGroup();
    const bool running = b.kind == Block::Kind::Tool && b.status == Block::ToolStatus::Running;
    if (running || b.cachedVersion != b.version || b.cachedKey != key) {
      b.cached = renderBlock(b, w, theme, opt);
      b.cachedVersion = b.version;
      b.cachedKey = key;
    }
    if (!b.cached.empty()) items.push_back({&b.cached, inlineTool(b)});
  }
  flushGroup();

  int total = 0;
  std::vector<int> gaps(items.size(), 0);
  for (std::size_t i = 0; i < items.size(); ++i) {
    gaps[i] = (i > 0 && items[i - 1].inlineTool && items[i].inlineTool) ? 0 : 1;
    total += gaps[i] + static_cast<int>(items[i].rows->size());
  }
  total += 1;  // breathing room at the bottom
  // While scrolled back, keep the viewport anchored as new output arrives.
  if (offset_ > 0 && total > lastTotal_ && lastTotal_ > 0) offset_ += total - lastTotal_;
  lastTotal_ = total;
  lastHeight_ = h;
  offset_ = std::clamp(offset_, 0, std::max(0, total - h));

  const int first = std::max(0, total - h - offset_);  // first visible virtual row
  int row = 0;
  for (std::size_t i = 0; i < items.size(); ++i) {
    row += gaps[i];
    for (const auto& [indent, line] : *items[i].rows) {
      const int sy = y + row - first;
      if (sy >= y && sy < y + h) screen.putLine(x + indent, sy, w - indent, line);
      ++row;
    }
    if (row - first >= h) break;
  }
  // Scroll indicator
  if (total > h) {
    const int thumb = std::max(1, h * h / total);
    const int top = (h - thumb) * first / std::max(1, total - h);
    for (int i = 0; i < thumb; ++i) screen.put(x + w, y + top + i, "▐", fgStyle(theme.border));
  }
}

std::string Transcript::toMarkdown() const {
  std::string out;
  for (const auto& b : blocks_) {
    switch (b.kind) {
      case Block::Kind::User: out += "## User\n\n" + b.text + "\n\n"; break;
      case Block::Kind::Assistant: out += "## Assistant\n\n" + b.text + "\n\n"; break;
      case Block::Kind::Tool:
        out += "**Tool: " + b.toolName + "** `" + str::replaceAll(b.title, "\n", " ") + "`\n\n";
        if (!b.diff.empty()) out += "```diff\n" + b.diff + "\n```\n\n";
        else if (!b.output.empty()) out += "```\n" + utf8::truncate(b.output, 4000) + "\n```\n\n";
        break;
      case Block::Kind::Error: out += "> **Error:** " + b.text + "\n\n"; break;
      default: break;
    }
  }
  return out;
}

}  // namespace hermit::tui
