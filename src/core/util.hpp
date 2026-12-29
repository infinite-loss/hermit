// Small shared utilities: cancellation, strings, UTF-8, wildcard/glob
// matching, filesystem helpers.
#pragma once

#include <sys/types.h>

#include <atomic>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace hermit {

namespace fs = std::filesystem;

class CancelledError : public std::runtime_error {
 public:
  CancelledError() : std::runtime_error("cancelled") {}
};

// Cheap, copyable, thread-safe cancellation flag shared between threads.
class CancelToken {
 public:
  CancelToken() : flag_(std::make_shared<std::atomic<bool>>(false)) {}
  void cancel() const { flag_->store(true); }
  bool cancelled() const { return flag_->load(); }
  void throwIfCancelled() const {
    if (cancelled()) throw CancelledError();
  }

 private:
  std::shared_ptr<std::atomic<bool>> flag_;
};

namespace str {
std::string trim(std::string_view s);
std::vector<std::string> split(std::string_view s, char sep);
std::string toLower(std::string_view s);
std::string replaceAll(std::string s, std::string_view from, std::string_view to);
bool containsNoCase(std::string_view haystack, std::string_view needle);
// Expands tabs and strips control characters / escape sequences so that text
// from files, models and subprocesses can never corrupt the terminal.
std::string sanitizeForDisplay(std::string_view s);
}  // namespace str

// `*` matches any run of characters (including '/'), `?` exactly one.
bool wildcardMatch(std::string_view pattern, std::string_view text);
// Path glob: `*` and `?` stay within a path segment, `**` spans segments,
// `{a,b}` alternation.
bool globMatch(std::string_view pattern, std::string_view path);
// Subsequence fuzzy score; negative when `needle` does not match.
int fuzzyScore(std::string_view needle, std::string_view haystack);

namespace utf8 {
// Decodes one code point at s[i], advancing i. Invalid input yields U+FFFD.
char32_t decode(std::string_view s, std::size_t& i);
void append(std::string& out, char32_t cp);
std::string sanitize(std::string_view s);
std::u32string toU32(std::string_view s);
std::string fromU32(std::u32string_view s);
int charWidth(char32_t cp);
int width(std::string_view s);
// Truncates to at most maxWidth columns, appending an ellipsis if cut.
std::string truncate(std::string_view s, int maxWidth);
}  // namespace utf8

namespace fsutil {
std::string readFile(const fs::path& path, std::size_t maxBytes = SIZE_MAX);
// Write via temp file + rename. Keeps the mode of an existing file.
void writeFileAtomic(const fs::path& path, std::string_view data, mode_t mode = 0644);
fs::path homeDir();
fs::path expandHome(std::string_view path);
bool looksBinary(std::string_view data);
bool isWithin(const fs::path& root, const fs::path& path);
// Path relative to root when inside it, absolute otherwise.
std::string displayPath(const fs::path& root, const fs::path& path);
fs::path normalize(const fs::path& path);
}  // namespace fsutil

std::string randomHex(std::size_t bytes);
std::string base64Encode(std::string_view data);
// Strict decoder (padding optional, no whitespace); nullopt for invalid input.
std::optional<std::string> base64Decode(std::string_view data);

// Images the model can be shown: PNG, JPEG, GIF, WebP.
inline constexpr std::size_t kMaxImageBytes = 20u << 20;
// MIME type by file extension, "" when not a supported image.
std::string imageMimeType(const fs::path& path);
// MIME type by magic bytes, "" when not a supported image.
std::string imageMimeFromBytes(std::string_view data);
std::string isoTime(std::time_t t);
std::int64_t nowMs();

}  // namespace hermit
