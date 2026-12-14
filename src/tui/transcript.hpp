// The scrollable conversation view: a list of blocks (user prompt,
// assistant text, tool calls, ...) rendered to wrapped, styled lines.
#pragma once

#include <deque>
#include <string>
#include <vector>

#include "session/session.hpp"
#include "tui/screen.hpp"
#include "tui/theme.hpp"

namespace hermit::tui {

struct Block {
  enum class Kind { User, Assistant, Reasoning, Tool, Error, Info, Footer };
  enum class ToolStatus { Running, Done, Failed };

  Kind kind = Kind::Info;
  std::string text;
  std::size_t agentIndex = 0;  // tint for User / Footer blocks
  // Tool blocks
  std::string callId, toolName, title, output, diff;
  ToolStatus status = ToolStatus::Running;

  // Render cache
  std::uint64_t version = 1, cachedVersion = 0;
  std::uint64_t cachedKey = 0;
  std::vector<std::pair<int, Line>> cached;  // indent, line
};

struct RenderOptions {
  bool details = false;   // full tool output
  bool thinking = true;   // show reasoning
  // Fold each run of reasoning and tool calls into one summary line, so the
  // conversation reads as what the model says to the user.
  bool collapseActivity = false;
  int spinnerFrame = 0;
};

class Transcript {
 public:
  bool empty() const { return blocks_.empty(); }
  void clear();
  Block& add(Block block);
  Block* last() { return blocks_.empty() ? nullptr : &blocks_.back(); }
  Block* findTool(const std::string& callId);
  std::deque<Block>& blocks() { return blocks_; }
  // Rebuilds the view from a stored session.
  void load(const Session& session, std::size_t agentIndex);

  void scrollBy(int lines);  // positive scrolls up (back in time)
  void scrollToBottom() { offset_ = 0; }
  bool following() const { return offset_ == 0; }

  void render(Screen& screen, const Theme& theme, int x, int y, int w, int h, const RenderOptions& options);
  // Lines for one block at a given width (exposed for tests).
  static std::vector<std::pair<int, Line>> renderBlock(const Block& block, int width, const Theme& theme, const RenderOptions& options);
  // The summary line for a run of reasoning / tool blocks (exposed for tests).
  static std::vector<std::pair<int, Line>> renderActivity(const std::vector<const Block*>& group, int width, const Theme& theme,
                                                          const RenderOptions& options);
  std::string toMarkdown() const;

 private:
  std::deque<Block> blocks_;  // deque: references stay valid on push_back
  int offset_ = 0;            // lines scrolled up from the bottom
  int lastTotal_ = 0, lastHeight_ = 0;
};

const char* spinnerFrame(int frame);
std::string toolIcon(const std::string& tool);

}  // namespace hermit::tui
