#include "test.hpp"
#include "tui/dialogs.hpp"
#include "tui/editor.hpp"
#include "tui/input.hpp"
#include "tui/screen.hpp"
#include "tui/text.hpp"
#include "tui/transcript.hpp"

using namespace hermit;
using namespace hermit::tui;

namespace {
std::string plain(const Line& line) {
  std::string out;
  for (const auto& s : line.spans) out += s.text;
  return out;
}
KeyEvent ch(char32_t c) {
  KeyEvent e;
  e.key = Key::Char;
  e.ch = c;
  return e;
}
KeyEvent key(Key k) {
  KeyEvent e;
  e.key = k;
  return e;
}
KeyEvent ctrl(char32_t c) {
  KeyEvent e = ch(c);
  e.ctrl = true;
  return e;
}
void type(PromptEditor& ed, const std::string& text, int width = 40) {
  for (char32_t c : utf8::toU32(text)) ed.handleKey(ch(c), width);
}
}  // namespace

TEST(input_decodes_plain_keys_and_utf8) {
  InputDecoder d;
  auto ev = d.feed("a\r\t\x7f\x03");
  CHECK_EQ(ev.size(), std::size_t(5));
  CHECK(ev[0].isChar(U'a'));
  CHECK(ev[1].key == Key::Enter);
  CHECK(ev[2].key == Key::Tab);
  CHECK(ev[3].key == Key::Backspace);
  CHECK(ev[4].isCtrl(U'c'));
  // A multi-byte character split across reads.
  CHECK(d.feed("\xE6\x97").empty());
  auto rest = d.feed("\xA5");
  CHECK_EQ(rest.size(), std::size_t(1));
  CHECK(rest[0].ch == U'日');
}

TEST(input_decodes_escape_sequences) {
  InputDecoder d;
  auto ev = d.feed("\x1b[A\x1b[B\x1b[1;5C\x1b[3~\x1b[5~\x1b[Z\x1bOH\x1b[13;2u\x1b[27;2;13~");
  CHECK_EQ(ev.size(), std::size_t(9));
  CHECK(ev[0].key == Key::Up);
  CHECK(ev[1].key == Key::Down);
  CHECK(ev[2].key == Key::Right && ev[2].ctrl);
  CHECK(ev[3].key == Key::Delete);
  CHECK(ev[4].key == Key::PageUp);
  CHECK(ev[5].key == Key::BackTab);
  CHECK(ev[6].key == Key::Home);
  CHECK(ev[7].key == Key::Enter && ev[7].shift);
  CHECK(ev[8].key == Key::Enter && ev[8].shift);
}

TEST(input_lone_escape_needs_flush_and_alt_keys) {
  InputDecoder d;
  CHECK(d.feed("\x1b").empty());
  CHECK(d.pending());
  auto esc = d.flush();
  CHECK_EQ(esc.size(), std::size_t(1));
  CHECK(esc[0].key == Key::Escape);
  auto alt = d.feed("\x1b\r\x1b" "b");
  CHECK_EQ(alt.size(), std::size_t(2));
  CHECK(alt[0].key == Key::Enter && alt[0].alt);
  CHECK(alt[1].isAlt(U'b'));
  // Escape immediately followed by a control key is two key presses.
  auto two = d.feed("\x1b\x03");
  CHECK_EQ(two.size(), std::size_t(2));
  CHECK(two[0].key == Key::Escape);
  CHECK(two[1].isCtrl(U'c'));
  // Sequence split across reads is reassembled, not misread as Escape.
  CHECK(d.feed("\x1b[").empty());
  auto up = d.feed("A");
  CHECK(up.size() == 1 && up[0].key == Key::Up);
}

TEST(input_bracketed_paste_and_mouse_wheel) {
  InputDecoder d;
  auto ev = d.feed("\x1b[200~line1\nli");
  CHECK(ev.empty());
  CHECK(!d.pending());  // waiting for paste end must not trigger the escape timeout
  ev = d.feed("ne2 \x1b[A\x1b[20");
  CHECK(ev.empty());
  ev = d.feed("1~x");
  CHECK_EQ(ev.size(), std::size_t(2));
  CHECK(ev[0].key == Key::Paste);
  CHECK_EQ(ev[0].text, std::string("line1\nline2 \x1b[A"));  // escapes inside a paste are data
  CHECK(ev[1].isChar(U'x'));
  auto wheel = d.feed("\x1b[<64;10;5M\x1b[<65;10;5M\x1b[<0;1;1M\x1b[<0;1;1m");
  CHECK_EQ(wheel.size(), std::size_t(2));
  CHECK(wheel[0].key == Key::WheelUp);
  CHECK(wheel[1].key == Key::WheelDown);
}

TEST(input_survives_garbage) {
  InputDecoder d;
  std::string junk = "\x1b[999999999999;;;;;;;;;~\x1b[\xff\xfe\x80\x1b]\x1bOZ";
  d.feed(junk);
  d.flush();
  auto ev = d.feed("ok");
  CHECK_EQ(ev.size(), std::size_t(2));
}

TEST(editor_basic_editing_and_word_motions) {
  PromptEditor ed;
  type(ed, "hello brave world");
  CHECK_EQ(ed.text(), std::string("hello brave world"));
  ed.handleKey(ctrl(U'w'), 40);
  CHECK_EQ(ed.text(), std::string("hello brave "));
  ed.handleKey(ctrl(U'a'), 40);
  type(ed, ">> ");
  CHECK_EQ(ed.text(), std::string(">> hello brave "));
  ed.handleKey(ctrl(U'e'), 40);
  ed.handleKey(key(Key::Backspace), 40);
  ed.handleKey(ctrl(U'u'), 40);
  CHECK(ed.empty());
  type(ed, "ab");
  ed.handleKey(key(Key::Left), 40);
  ed.handleKey(key(Key::Delete), 40);
  CHECK_EQ(ed.text(), std::string("a"));
  ed.handleKey(key(Key::Delete), 40);  // at end: no-op
  ed.handleKey(key(Key::Home), 40);
  ed.handleKey(key(Key::Backspace), 40);  // at start: no-op
  CHECK_EQ(ed.text(), std::string("a"));
}

TEST(editor_multiline_navigation_and_unicode) {
  PromptEditor ed;
  type(ed, "first");
  ed.handleKey(ctrl(U'j'), 40);
  type(ed, "日本語");
  CHECK_EQ(ed.text(), std::string("first\n日本語"));
  auto lay = ed.layout(40);
  CHECK_EQ(lay.rows.size(), std::size_t(2));
  CHECK_EQ(lay.cursorRow, std::size_t(1));
  CHECK_EQ(lay.cursorCol, 6);  // three wide characters
  ed.handleKey(key(Key::Up), 40);
  CHECK_EQ(ed.layout(40).cursorRow, std::size_t(0));
  type(ed, "!");
  CHECK_EQ(ed.text(), std::string("first!\n日本語"));
  KeyEvent paste = key(Key::Paste);
  paste.text = "a\r\nb\tc\x1b";
  ed.clear();
  ed.handleKey(paste, 40);
  CHECK_EQ(ed.text(), std::string("a\nb  c"));  // CR, tabs and control chars normalised
}

TEST(editor_soft_wrap_layout) {
  PromptEditor ed;
  type(ed, "aaaa bbbb cccc dddd", 10);
  auto lay = ed.layout(10);
  CHECK_EQ(lay.rows.size(), std::size_t(3));
  CHECK_EQ(ed.rowText(lay.rows[0]), std::string("aaaa "));
  CHECK_EQ(ed.rowText(lay.rows[2]), std::string("cccc dddd"));
  CHECK_EQ(lay.cursorRow, std::size_t(2));
  CHECK_EQ(lay.cursorCol, 9);
  ed.clear();
  type(ed, std::string(25, 'x'), 10);  // unbreakable word
  CHECK_EQ(ed.layout(10).rows.size(), std::size_t(3));
  for (int w : {1, 2, 3}) CHECK(!ed.layout(w).rows.empty());  // degenerate widths are safe
}

TEST(editor_history) {
  PromptEditor ed;
  ed.addHistory("one");
  ed.addHistory("two");
  ed.addHistory("two");  // de-duplicated
  CHECK_EQ(ed.history().size(), std::size_t(2));
  type(ed, "draft");
  ed.handleKey(key(Key::Up), 40);
  CHECK_EQ(ed.text(), std::string("two"));
  ed.handleKey(key(Key::Up), 40);
  CHECK_EQ(ed.text(), std::string("one"));
  ed.handleKey(key(Key::Up), 40);
  CHECK_EQ(ed.text(), std::string("one"));
  ed.handleKey(key(Key::Down), 40);
  ed.handleKey(key(Key::Down), 40);
  CHECK_EQ(ed.text(), std::string("draft"));
}

TEST(wrap_breaks_at_spaces_and_hard_wraps_long_words) {
  auto rows = wrapLine(Line("the quick brown fox", Style{}), 10);
  CHECK_EQ(rows.size(), std::size_t(2));
  CHECK_EQ(plain(rows[0]), std::string("the quick"));
  CHECK_EQ(plain(rows[1]), std::string("brown fox"));
  auto hard = wrapLine(Line(std::string(23, 'x'), Style{}), 10);
  CHECK_EQ(hard.size(), std::size_t(3));
  CHECK_EQ(plain(hard[2]), std::string("xxx"));
  auto hang = wrapLine(Line("- item text that wraps", Style{}), 12, 2);
  CHECK_EQ(plain(hang[1]).substr(0, 2), std::string("  "));
  for (const auto& r : hang) CHECK(lineWidth(r) <= 12);
  CHECK_EQ(wrapLine(Line(), 10).size(), std::size_t(1));
  auto wide = wrapLine(Line("日本語日本語", Style{}), 5);
  for (const auto& r : wide) CHECK(lineWidth(r) <= 5);
  CHECK_EQ(wrapLine(Line("abc", Style{}), 0).size(), std::size_t(3));  // width clamps to 1
}

TEST(wrap_preserves_styles_across_rows) {
  Style bold = Style{}.withBold();
  Line line("plain ", Style{});
  line.add("bold words here", bold);
  auto rows = wrapLine(line, 11);
  CHECK(rows.size() >= 2);
  CHECK(rows[0].spans.back().style.bold);
  CHECK(rows[1].spans.front().style.bold);
}

TEST(markdown_blocks_and_inline_styles) {
  const Theme& theme = ThemeRegistry::find("hermit");
  auto lines = renderMarkdown("# Title\n\nSome **bold** and `code` and *it*.\n\n- one\n- two\n3. three\n\n> quote\n\n```cpp\nint x = 1;\n```\n---\n[site](http://x.test)", 60, theme);
  std::vector<std::string> text;
  for (const auto& l : lines) text.push_back(plain(l));
  CHECK_EQ(text.at(0), std::string("Title"));
  CHECK(lines[0].spans[0].style.bold);
  CHECK_EQ(text.at(2), std::string("Some bold and code and it."));
  bool sawBold = false, sawCode = false, sawItalic = false;
  for (const auto& s : lines[2].spans) {
    if (s.text == "bold") sawBold = s.style.bold;
    if (s.text == "code") sawCode = s.style.fg == theme.info;
    if (s.text == "it") sawItalic = s.style.italic;
  }
  CHECK(sawBold && sawCode && sawItalic);
  CHECK_EQ(text.at(4), std::string("• one"));
  CHECK_EQ(text.at(6), std::string("3. three"));
  CHECK_EQ(text.at(8), std::string("│ quote"));
  CHECK_EQ(text.at(10), std::string(" cpp"));
  CHECK_EQ(text.at(11), std::string(" int x = 1;"));
  CHECK(lines[11].bg == theme.panel);
  CHECK(text.at(12).find("─") == 0);
  CHECK_EQ(text.at(13), std::string("site (http://x.test)"));
}

TEST(markdown_is_robust_to_partial_and_odd_input) {
  const Theme& theme = ThemeRegistry::find("hermit");
  // Streaming: unterminated fence and emphasis must not crash or eat text.
  auto open = renderMarkdown("```\nint a;\nint b;", 40, theme);
  CHECK_EQ(open.size(), std::size_t(2));
  CHECK_EQ(plain(renderMarkdown("2 * 3 = 6 and **unclosed", 40, theme).at(0)), std::string("2 * 3 = 6 and **unclosed"));
  CHECK_EQ(plain(renderMarkdown("snake_case_name stays", 40, theme).at(0)), std::string("snake_case_name stays"));
  CHECK_EQ(plain(renderMarkdown("a `b", 40, theme).at(0)), std::string("a `b"));
  CHECK(renderMarkdown("", 40, theme).empty());
  for (int w : {1, 2, 5}) renderMarkdown("# h\n- item **x**\n> q\n```\ncode\n```", w, theme);
}

TEST(screen_diff_only_emits_changes) {
  Screen s;
  s.resize(20, 3);
  s.clear(Style{});
  s.put(0, 0, "hello", Style{});
  const std::string first = s.flush(true);
  CHECK(first.find("hello") != std::string::npos);
  s.clear(Style{});
  s.put(0, 0, "hello", Style{});
  const std::string second = s.flush(true);
  CHECK(second.find("hello") == std::string::npos);  // nothing changed
  s.clear(Style{});
  s.put(0, 0, "hellO", Style{});
  const std::string third = s.flush(true);
  CHECK(third.find("O") != std::string::npos);
  CHECK(third.find("hell") == std::string::npos);
  CHECK(third.find("\x1b[1;5H") != std::string::npos);  // cursor jumps to the changed cell
}

TEST(screen_clips_and_handles_wide_characters) {
  Screen s;
  s.resize(6, 2);
  s.clear(Style{});
  s.put(4, 0, "abcdef", Style{});
  CHECK_EQ(s.rowText(0), std::string("    ab"));
  s.put(-2, 1, "xyz", Style{});  // partially off-screen on the left
  CHECK_EQ(s.rowText(1), std::string("z"));
  s.put(0, 5, "off", Style{});   // off-screen row: ignored
  s.put(0, -1, "off", Style{});
  s.clear(Style{});
  s.put(0, 0, "日本", Style{});
  CHECK_EQ(s.at(0, 0).width, 2);
  CHECK_EQ(s.at(1, 0).width, 0);
  s.put(1, 0, "x", Style{});  // overwrite the right half of a wide char
  CHECK_EQ(s.rowText(0), std::string(" x本"));
  s.put(5, 0, "日", Style{});  // does not fit in the last column
  CHECK(s.at(5, 0).ch == U' ');
  s.put(0, 1, "abcdef", Style{}, 3);
  CHECK_EQ(s.rowText(1), std::string("abc"));
}

TEST(screen_color_modes_and_style_inheritance) {
  Screen s;
  s.resize(4, 1);
  Style base{Color(1, 2, 3), Color(10, 20, 30)};
  s.clear(base);
  Style fgOnly = fgStyle(Color(200, 0, 0));
  s.put(0, 0, "x", fgOnly);
  CHECK(s.at(0, 0).style.bg == Color(10, 20, 30));  // background shows through
  const std::string tc = s.flush(true);
  CHECK(tc.find("38;2;200;0;0") != std::string::npos);
  s.invalidate();
  const std::string c256 = s.flush(false);
  CHECK(c256.find("38;5;") != std::string::npos);
  CHECK(c256.find("38;2;") == std::string::npos);
}

TEST(select_dialog_filters_navigates_and_selects) {
  std::string chosen;
  std::vector<SelectItem> items = {{"alpha", "", "Group A", "a"}, {"beta", "", "Group A", "b"}, {"info row", "", "Group B", "", true}, {"gamma", "", "Group B", "g"}};
  SelectDialog d("Pick", items, [&](const SelectItem& item) { chosen = item.value; });
  CHECK_EQ(d.highlighted()->value, std::string("a"));
  d.onKey(key(Key::Down));
  d.onKey(key(Key::Down));
  CHECK_EQ(d.highlighted()->value, std::string("g"));  // skips the disabled row
  d.onKey(key(Key::Down));
  CHECK_EQ(d.highlighted()->value, std::string("a"));  // wraps around
  d.onKey(ch(U'e'));
  d.onKey(ch(U't'));
  CHECK_EQ(d.visibleItems().size(), std::size_t(1));
  CHECK_EQ(d.highlighted()->value, std::string("b"));
  d.onKey(key(Key::Backspace));
  d.onKey(key(Key::Backspace));
  CHECK_EQ(d.visibleItems().size(), std::size_t(4));
  d.selectValue("g");
  d.onKey(key(Key::Enter));
  CHECK(d.closed());
  CHECK_EQ(chosen, std::string("g"));

  bool cancelled = false;
  SelectDialog e("Empty", {}, [&](const SelectItem&) { chosen = "never"; });
  e.onCancel = [&] { cancelled = true; };
  e.onKey(key(Key::Enter));  // nothing to select
  CHECK(!e.closed());
  e.onKey(key(Key::Down));
  e.onKey(key(Key::Escape));
  CHECK(e.closed() && cancelled);
  CHECK_EQ(chosen, std::string("g"));
}

TEST(dialogs_render_at_any_size_without_crashing) {
  const Theme& theme = ThemeRegistry::find("hermit");
  std::vector<SelectItem> items;
  for (int i = 0; i < 50; ++i) items.push_back({"item " + std::to_string(i), "hint", i % 2 ? "odd" : "even", std::to_string(i)});
  SelectDialog d("Many", items, nullptr);
  InputDialog in("Key", "A fairly long description that needs to wrap on narrow terminals.", "placeholder", true, nullptr);
  in.onKey(ch(U's'));
  in.onKey(ch(U'k'));
  for (auto [w, h] : {std::pair{80, 24}, std::pair{30, 10}, std::pair{10, 4}, std::pair{1, 1}, std::pair{200, 60}}) {
    Screen s;
    s.resize(w, h);
    s.clear(theme.base());
    for (int i = 0; i < 60; ++i) {
      d.onKey(key(Key::Down));
      d.render(s, theme);
    }
    in.render(s, theme);
    s.flush(true);
  }
  // Masked input never draws the secret.
  Screen s;
  s.resize(80, 24);
  s.clear(theme.base());
  in.render(s, theme);
  for (int y = 0; y < 24; ++y) CHECK(s.rowText(y).find("sk") == std::string::npos);
}

TEST(select_dialog_scrolls_informational_lists) {
  const Theme& theme = ThemeRegistry::find("hermit");
  std::vector<SelectItem> items;
  for (int i = 0; i < 40; ++i) items.push_back({"row " + std::to_string(i), "", "", "", true});
  SelectDialog d("Info", items, nullptr);
  Screen s;
  s.resize(80, 24);
  auto shows = [&](const std::string& needle) {
    s.clear(theme.base());
    d.render(s, theme);
    for (int y = 0; y < 24; ++y)
      if (s.rowText(y).find(needle) != std::string::npos) return true;
    return false;
  };
  CHECK(shows("row 0"));
  CHECK(!shows("row 39"));
  for (int i = 0; i < 100; ++i) d.onKey(key(Key::Down));  // far past the end: clamped
  CHECK(shows("row 39"));
  CHECK(!shows("row 0"));
  d.onKey(key(Key::Enter));  // nothing selectable
  CHECK(!d.closed());
  for (int i = 0; i < 100; ++i) d.onKey(key(Key::Up));
  CHECK(shows("row 0"));
}

TEST(input_dialog_submits_trimmed_value) {
  std::string got = "unset";
  InputDialog d("URL", "", "http://localhost", false, [&](const std::string& v) { got = v; });
  KeyEvent paste = key(Key::Paste);
  paste.text = " http://h/v1\n";
  d.onKey(paste);
  d.onKey(key(Key::Enter));
  CHECK(d.closed());
  CHECK_EQ(got, std::string("http://h/v1"));
}

TEST(transcript_renders_blocks) {
  const Theme& theme = ThemeRegistry::find("hermit");
  RenderOptions opt;
  Block user;
  user.kind = Block::Kind::User;
  user.text = "fix the bug";
  auto rows = Transcript::renderBlock(user, 40, theme, opt);
  CHECK_EQ(rows.size(), std::size_t(3));  // padded panel
  CHECK_EQ(plain(rows[1].second), std::string("┃ fix the bug"));
  CHECK(rows[1].second.bg == theme.panel);

  Block bash;
  bash.kind = Block::Kind::Tool;
  bash.toolName = "bash";
  bash.title = "make test";
  bash.status = Block::ToolStatus::Done;
  for (int i = 0; i < 30; ++i) bash.output += "line " + std::to_string(i) + "\n";
  rows = Transcript::renderBlock(bash, 60, theme, opt);
  CHECK_EQ(rows.size(), std::size_t(12));  // command + note + last 10 lines
  CHECK_EQ(plain(rows[0].second), std::string(" $ make test"));
  CHECK(plain(rows[1].second).find("20 earlier lines") != std::string::npos);
  CHECK_EQ(plain(rows.back().second), std::string(" line 29"));
  opt.details = true;
  CHECK_EQ(Transcript::renderBlock(bash, 60, theme, opt).size(), std::size_t(31));
  opt.details = false;

  Block edit;
  edit.kind = Block::Kind::Tool;
  edit.toolName = "edit";
  edit.title = "a.cpp";
  edit.status = Block::ToolStatus::Done;
  edit.diff = "--- a.cpp\n+++ a.cpp\n@@ -1,1 +1,1 @@\n-old\n+new\n";
  rows = Transcript::renderBlock(edit, 60, theme, opt);
  CHECK_EQ(rows.size(), std::size_t(4));
  CHECK_EQ(plain(rows[0].second), std::string("← Edit a.cpp"));
  CHECK(rows[2].second.bg == theme.diffRemovedBg);
  CHECK(rows[3].second.bg == theme.diffAddedBg);

  Block failed;
  failed.kind = Block::Kind::Tool;
  failed.toolName = "read";
  failed.title = "x";
  failed.status = Block::ToolStatus::Failed;
  failed.output = "Error: file not found";
  rows = Transcript::renderBlock(failed, 60, theme, opt);
  CHECK(plain(rows[0].second).find("✗ Read") == 0);
  CHECK(plain(rows[1].second).find("file not found") != std::string::npos);

  Block thinking;
  thinking.kind = Block::Kind::Reasoning;
  thinking.text = "hmm";
  CHECK_EQ(Transcript::renderBlock(thinking, 60, theme, opt).size(), std::size_t(1));
  opt.thinking = false;
  CHECK(Transcript::renderBlock(thinking, 60, theme, opt).empty());
}

TEST(transcript_folds_reasoning_and_tool_calls_into_summaries) {
  const Theme& theme = ThemeRegistry::find("hermit");
  auto tool = [](const char* name, const char* title, Block::ToolStatus status) {
    Block b;
    b.kind = Block::Kind::Tool;
    b.toolName = name;
    b.title = title;
    b.status = status;
    b.output = "line1\nline2";
    return b;
  };
  Block thinking;
  thinking.kind = Block::Kind::Reasoning;
  thinking.text = "let me look";
  Block r1 = tool("read", "src/a.cpp", Block::ToolStatus::Done), r2 = tool("read", "src/b.cpp", Block::ToolStatus::Done);
  Block e1 = tool("edit", "src/a.cpp", Block::ToolStatus::Done), e2 = tool("write", "src/a.cpp", Block::ToolStatus::Done);
  Block sh = tool("bash", "make test", Block::ToolStatus::Failed);
  RenderOptions opt;
  auto rows = Transcript::renderActivity({&thinking, &r1, &r2, &e1, &e2, &sh}, 120, theme, opt);
  CHECK_EQ(rows.size(), std::size_t(1));
  CHECK_EQ(plain(rows[0].second), std::string("▸ Thought, read 2 files, edited a.cpp, ran 1 command · 1 tool call failed"));

  Block running = tool("bash", "make", Block::ToolStatus::Running);
  rows = Transcript::renderActivity({&r1, &running}, 120, theme, opt);
  CHECK(plain(rows.at(0).second).find("Bash make  · read 1 file") != std::string::npos);

  Block empty;
  empty.kind = Block::Kind::Reasoning;
  CHECK(Transcript::renderActivity({&empty}, 120, theme, opt).empty());

  // Collapsed: the user sees prompt, one summary, and the answer.
  Transcript t;
  Block user;
  user.kind = Block::Kind::User;
  user.text = "fix it";
  Block answer;
  answer.kind = Block::Kind::Assistant;
  answer.text = "Fixed the bug.";
  for (const Block& b : {user, thinking, r1, sh, answer}) t.add(b);
  Screen s;
  s.resize(80, 20);
  auto screenText = [&](const RenderOptions& o) {
    s.clear(theme.base());
    t.render(s, theme, 0, 0, 78, 20, o);
    std::string all;
    for (int y = 0; y < 20; ++y) all += s.rowText(y) + "\n";
    return all;
  };
  opt.collapseActivity = true;
  std::string text = screenText(opt);
  CHECK(text.find("▸ Thought, read 1 file, ran 1 command") != std::string::npos);
  CHECK(text.find("Fixed the bug.") != std::string::npos);
  CHECK(text.find("let me look") == std::string::npos);
  CHECK(text.find("make test") == std::string::npos);
  opt.collapseActivity = false;
  text = screenText(opt);
  CHECK(text.find("let me look") != std::string::npos);
  CHECK(text.find("make test") != std::string::npos);
}

TEST(transcript_neutralises_escape_sequences_from_tools_and_models) {
  const Theme& theme = ThemeRegistry::find("hermit");
  Block b;
  b.kind = Block::Kind::Assistant;
  b.text = "safe\x1b[2J\x1b]0;pwned\x07 text";
  auto rows = Transcript::renderBlock(b, 60, theme, RenderOptions{});
  CHECK_EQ(plain(rows.at(0).second), std::string("safe text"));
}

TEST(transcript_scrolls_follows_and_loads_sessions) {
  const Theme& theme = ThemeRegistry::find("hermit");
  Transcript t;
  for (int i = 0; i < 40; ++i) {
    Block b;
    b.kind = Block::Kind::Info;
    b.text = "msg " + std::to_string(i);
    t.add(b);
  }
  Screen s;
  s.resize(40, 10);
  auto draw = [&] {
    s.clear(theme.base());
    t.render(s, theme, 0, 0, 38, 10, RenderOptions{});
  };
  auto contains = [&](const std::string& needle) {
    for (int y = 0; y < 10; ++y)
      if (s.rowText(y).find(needle) != std::string::npos) return true;
    return false;
  };
  draw();
  CHECK(contains("msg 39"));
  CHECK(!contains("msg 0"));
  CHECK(t.following());
  t.scrollBy(1 << 20);
  draw();
  CHECK(contains("msg 0"));
  CHECK(!t.following());
  Block more;
  more.kind = Block::Kind::Info;
  more.text = "late arrival";
  t.add(more);
  draw();
  CHECK(contains("msg 0"));  // viewport stays put while scrolled back
  t.scrollBy(-(1 << 20));
  draw();
  CHECK(contains("late arrival"));
  for (auto [w, h] : {std::pair{8, 1}, std::pair{3, 3}, std::pair{12, 2}}) {  // tiny sizes are safe
    s.resize(w + 2, h);
    s.clear(theme.base());
    t.render(s, theme, 0, 0, w, h, RenderOptions{});
  }

  Session session;
  session.messages.push_back(Message{Role::User, "expanded with file", {}, {}, {}, Json::object().set("display", "short")});
  Message a;
  a.role = Role::Assistant;
  a.content = "calling";
  a.toolCalls.push_back({"c1", "bash", "{}"});
  session.messages.push_back(a);
  Message r;
  r.role = Role::Tool;
  r.toolCallId = "c1";
  r.content = "out";
  r.meta = Json::object().set("title", "ls");
  session.messages.push_back(r);
  Transcript loaded;
  loaded.load(session, 0);
  CHECK_EQ(loaded.blocks().size(), std::size_t(3));
  CHECK_EQ(loaded.blocks()[0].text, std::string("short"));
  CHECK(loaded.blocks()[2].status == Block::ToolStatus::Done);
  CHECK_EQ(loaded.blocks()[2].title, std::string("ls"));
  CHECK(loaded.toMarkdown().find("## User") != std::string::npos);
}

TEST(themes_are_complete) {
  CHECK(ThemeRegistry::all().size() >= 5);
  for (const auto& t : ThemeRegistry::all()) {
    CHECK(t.background.set && t.text.set && t.primary.set && t.panel.set && t.diffAddedBg.set);
    CHECK(!(t.background == t.text));
  }
  CHECK_EQ(ThemeRegistry::find("does-not-exist").name, std::string("hermit"));
}
