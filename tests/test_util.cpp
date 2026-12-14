#include "core/diff.hpp"
#include "core/process.hpp"
#include "core/util.hpp"
#include "test.hpp"

using namespace hermit;

TEST(wildcard_matching) {
  CHECK(wildcardMatch("*", ""));
  CHECK(wildcardMatch("*", "anything at/all"));
  CHECK(wildcardMatch("git *", "git status --short"));
  CHECK(!wildcardMatch("git *", "git"));
  CHECK(wildcardMatch("git*", "git"));
  CHECK(wildcardMatch("rm -rf *", "rm -rf /"));
  CHECK(wildcardMatch("?at", "cat"));
  CHECK(!wildcardMatch("?at", "at"));
  CHECK(wildcardMatch("*.env", "config/.env"));
  CHECK(wildcardMatch("a*b*c", "aXXbYYc"));
  CHECK(!wildcardMatch("a*b*c", "aXXbYY"));
}

TEST(glob_matching) {
  CHECK(globMatch("*.cpp", "main.cpp"));
  CHECK(!globMatch("*.cpp", "src/main.cpp"));
  CHECK(globMatch("**/*.cpp", "src/a/b/main.cpp"));
  CHECK(globMatch("**/*.cpp", "main.cpp"));
  CHECK(globMatch("src/**", "src/a/b.txt"));
  CHECK(globMatch("src/**/test_*.cpp", "src/x/y/test_a.cpp"));
  CHECK(globMatch("**/*.{h,hpp}", "inc/a.hpp"));
  CHECK(!globMatch("**/*.{h,hpp}", "inc/a.cpp"));
  CHECK(globMatch("a?c/*.txt", "abc/x.txt"));
  CHECK(!globMatch("a?c/*.txt", "a/c/x.txt"));
}

TEST(fuzzy_scoring_prefers_contiguous_matches) {
  CHECK(fuzzyScore("xyz", "abc") < 0);
  CHECK(fuzzyScore("mod", "models") > fuzzyScore("mod", "my old dog"));
  CHECK(fuzzyScore("mcp", "src/main.cpp") > 0);
  CHECK_EQ(fuzzyScore("", "anything"), 0);
}

TEST(utf8_decode_handles_invalid_sequences) {
  CHECK_EQ(utf8::sanitize("ok"), std::string("ok"));
  CHECK_EQ(utf8::sanitize("\xC3"), std::string("\xEF\xBF\xBD"));           // truncated
  CHECK_EQ(utf8::sanitize("\xC0\xAF"), std::string("\xEF\xBF\xBD\xEF\xBF\xBD"));  // overlong
  CHECK_EQ(utf8::sanitize("\xED\xA0\x80").substr(0, 3), std::string("\xEF\xBF\xBD"));  // surrogate
  CHECK_EQ(utf8::fromU32(utf8::toU32("héllo 日本")), std::string("héllo 日本"));
}

TEST(utf8_display_width_and_truncate) {
  CHECK_EQ(utf8::width("abc"), 3);
  CHECK_EQ(utf8::width("日本"), 4);
  CHECK_EQ(utf8::width("e\xCC\x81"), 1);  // combining accent
  CHECK_EQ(utf8::truncate("hello world", 8), std::string("hello w…"));
  CHECK_EQ(utf8::truncate("hi", 8), std::string("hi"));
  CHECK(utf8::width(utf8::truncate("日本語日本語", 5)) <= 5);
}

TEST(sanitize_for_display_strips_terminal_escapes) {
  CHECK_EQ(str::sanitizeForDisplay("a\tb"), std::string("a    b"));
  CHECK_EQ(str::sanitizeForDisplay("\x1b[31mred\x1b[0m"), std::string("red"));
  CHECK_EQ(str::sanitizeForDisplay("t\x1b]0;evil title\x07x"), std::string("tx"));
  CHECK_EQ(str::sanitizeForDisplay("a\r\nb\x07"), std::string("a\nb"));
  CHECK_EQ(str::sanitizeForDisplay("x\x1b"), std::string("x"));
}

TEST(string_helpers) {
  CHECK_EQ(str::trim("  a b \n"), std::string("a b"));
  CHECK_EQ(str::split("a,,b", ',').size(), std::size_t(3));
  CHECK_EQ(str::replaceAll("aaa", "a", "bb"), std::string("bbbbbb"));
  CHECK_EQ(str::replaceAll("abc", "", "x"), std::string("abc"));
  CHECK(str::containsNoCase("Text/Event-Stream", "event-stream"));
}

TEST(diff_marks_changes_with_context) {
  std::string a = "1\n2\n3\n4\n5\n6\n7\n8\n9\n";
  std::string b = "1\n2\n3\n4\nFIVE\n6\n7\n8\n9\n";
  std::string d = unifiedDiff(a, b, "f.txt", 1);
  CHECK(d.find("--- f.txt") == 0);
  CHECK(d.find("@@ -4,3 +4,3 @@\n 4\n-5\n+FIVE\n 6\n") != std::string::npos);
  CHECK(d.find(" 2\n") == std::string::npos);
  CHECK(unifiedDiff(a, a, "f").empty());
}

TEST(diff_handles_creation_and_separate_hunks) {
  std::string created = unifiedDiff("", "a\nb\n", "new");
  CHECK(created.find("@@ -1,0 +1,2 @@\n+a\n+b\n") != std::string::npos);
  std::string a, b;
  for (int i = 0; i < 40; ++i) {
    a += std::to_string(i) + "\n";
    b += (i == 2 || i == 35 ? "x" : std::to_string(i)) + "\n";
  }
  std::string d = unifiedDiff(a, b, "f", 2);
  std::size_t hunks = 0;
  for (std::size_t p = d.find("@@ -"); p != std::string::npos; p = d.find("@@ -", p + 1)) ++hunks;
  CHECK_EQ(hunks, std::size_t(2));
  CHECK(d.find("@@ -34,5 +34,5 @@") != std::string::npos);
}

TEST(fs_atomic_write_and_containment) {
  test::TempDir tmp;
  auto file = tmp.path() / "sub" / "a.txt";
  fsutil::writeFileAtomic(file, "hello", 0600);
  CHECK_EQ(fsutil::readFile(file), std::string("hello"));
  CHECK_EQ(static_cast<int>(fs::status(file).permissions() & fs::perms::mask), 0600);
  fsutil::writeFileAtomic(file, "again", 0644);  // keeps the existing mode
  CHECK_EQ(static_cast<int>(fs::status(file).permissions() & fs::perms::mask), 0600);
  CHECK_EQ(fsutil::readFile(file, 2), std::string("ag"));
  std::size_t entries = 0;
  for ([[maybe_unused]] const auto& e : fs::directory_iterator(tmp.path() / "sub")) ++entries;
  CHECK_EQ(entries, std::size_t(1));  // no temp file left behind

  CHECK(fsutil::isWithin(tmp.path(), file));
  CHECK(fsutil::isWithin(tmp.path(), tmp.path()));
  CHECK(!fsutil::isWithin(tmp.path(), tmp.path() / ".." / "x"));
  CHECK(!fsutil::isWithin(tmp.path() / "sub", tmp.path() / "subway"));
  fs::create_symlink("/etc", tmp.path() / "link");
  CHECK(!fsutil::isWithin(tmp.path(), tmp.path() / "link" / "passwd"));  // symlink escape
  CHECK(fsutil::looksBinary(std::string("a\0b", 3)));
  CHECK(!fsutil::looksBinary("plain"));
}

TEST(process_captures_output_and_exit_code) {
  test::TempDir tmp;
  auto r = runShell("echo out; echo err 1>&2; pwd; exit 3", tmp.path(), 5000, CancelToken(), 1 << 20);
  CHECK_EQ(r.exitCode, 3);
  CHECK(r.output.find("out\n") != std::string::npos);
  CHECK(r.output.find("err\n") != std::string::npos);
  CHECK(r.output.find(tmp.path().string()) != std::string::npos);
  CHECK(!r.timedOut);
}

TEST(process_times_out_and_kills_the_group) {
  test::TempDir tmp;
  const auto start = nowMs();
  auto r = runShell("sleep 30 & sleep 30", tmp.path(), 300, CancelToken(), 1 << 20);
  CHECK(r.timedOut);
  CHECK(nowMs() - start < 5000);
}

TEST(process_can_be_cancelled_and_bounds_output) {
  test::TempDir tmp;
  CancelToken cancel;
  cancel.cancel();
  auto r = runShell("sleep 30", tmp.path(), 60000, cancel, 1 << 20);
  CHECK(r.cancelled);
  auto big = runShell("head -c 200000 /dev/zero | tr '\\0' 'x'", tmp.path(), 10000, CancelToken(), 1000);
  CHECK(big.truncated);
  CHECK_EQ(big.output.size(), std::size_t(1000));
}

TEST(process_has_no_stdin_and_survives_background_children) {
  test::TempDir tmp;
  auto r = runShell("cat; echo done", tmp.path(), 5000, CancelToken(), 1 << 20);
  CHECK_EQ(r.output, std::string("done\n"));
  const auto start = nowMs();
  auto bg = runShell("(sleep 3 &) ; echo started", tmp.path(), 10000, CancelToken(), 1 << 20);
  CHECK(bg.output.find("started") != std::string::npos);
  CHECK(nowMs() - start < 4000);  // does not wait for the daemonised child
}
