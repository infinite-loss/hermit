#include "core/util.hpp"

#include <cctype>
#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>

namespace hermit {

namespace str {

std::string trim(std::string_view s) {
  const char* ws = " \t\r\n";
  auto b = s.find_first_not_of(ws);
  if (b == std::string_view::npos) return {};
  auto e = s.find_last_not_of(ws);
  return std::string(s.substr(b, e - b + 1));
}

std::vector<std::string> split(std::string_view s, char sep) {
  std::vector<std::string> out;
  std::size_t start = 0;
  for (;;) {
    auto pos = s.find(sep, start);
    if (pos == std::string_view::npos) {
      out.emplace_back(s.substr(start));
      return out;
    }
    out.emplace_back(s.substr(start, pos - start));
    start = pos + 1;
  }
}

std::string toLower(std::string_view s) {
  std::string out(s);
  for (auto& c : out)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return out;
}

std::string replaceAll(std::string s, std::string_view from, std::string_view to) {
  if (from.empty()) return s;
  std::size_t pos = 0;
  while ((pos = s.find(from, pos)) != std::string::npos) {
    s.replace(pos, from.size(), to);
    pos += to.size();
  }
  return s;
}

bool containsNoCase(std::string_view haystack, std::string_view needle) {
  return toLower(haystack).find(toLower(needle)) != std::string::npos;
}

std::string sanitizeForDisplay(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size();) {
    auto c = static_cast<unsigned char>(s[i]);
    if (c == '\t') {
      out += "    ";
      ++i;
    } else if (c == '\n') {
      out.push_back('\n');
      ++i;
    } else if (c == 0x1b) {
      // Drop CSI / OSC escape sequences entirely.
      ++i;
      if (i < s.size() && s[i] == '[') {
        ++i;
        while (i < s.size() && (static_cast<unsigned char>(s[i]) < 0x40 || static_cast<unsigned char>(s[i]) > 0x7e)) ++i;
        if (i < s.size()) ++i;
      } else if (i < s.size() && s[i] == ']') {
        while (i < s.size() && s[i] != 0x07 && !(s[i] == 0x1b && i + 1 < s.size() && s[i + 1] == '\\')) ++i;
        if (i < s.size()) i += (s[i] == 0x07) ? 1 : 2;
      } else if (i < s.size()) {
        ++i;
      }
    } else if (c < 0x20 || c == 0x7f) {
      ++i;
    } else {
      std::size_t j = i;
      char32_t cp = utf8::decode(s, j);
      if (!(cp >= 0x80 && cp < 0xa0)) utf8::append(out, cp);
      i = j;
    }
  }
  return out;
}

}  // namespace str

bool wildcardMatch(std::string_view p, std::string_view t) {
  std::size_t pi = 0, ti = 0, star = std::string_view::npos, mark = 0;
  while (ti < t.size()) {
    if (pi < p.size() && (p[pi] == '?' || p[pi] == t[ti])) {
      ++pi;
      ++ti;
    } else if (pi < p.size() && p[pi] == '*') {
      star = pi++;
      mark = ti;
    } else if (star != std::string_view::npos) {
      pi = star + 1;
      ti = ++mark;
    } else {
      return false;
    }
  }
  while (pi < p.size() && p[pi] == '*') ++pi;
  return pi == p.size();
}

namespace {

bool globRec(std::string_view p, std::string_view s, int depth) {
  if (depth > 64) return false;
  while (!p.empty()) {
    if (p.substr(0, 3) == "**/") {
      std::string_view rest = p.substr(3);
      if (globRec(rest, s, depth + 1)) return true;
      for (std::size_t i = 0; i < s.size(); ++i)
        if (s[i] == '/' && globRec(rest, s.substr(i + 1), depth + 1)) return true;
      return false;
    }
    if (p == "**") return true;
    char c = p[0];
    if (c == '*') {
      std::string_view rest = p.substr(1);
      for (std::size_t i = 0;; ++i) {
        if (globRec(rest, s.substr(i), depth + 1)) return true;
        if (i >= s.size() || s[i] == '/') return false;
      }
    }
    if (c == '{') {
      auto close = p.find('}');
      if (close != std::string_view::npos) {
        std::string_view rest = p.substr(close + 1);
        for (const auto& alt : str::split(p.substr(1, close - 1), ',')) {
          std::string candidate = alt;
          candidate.append(rest);
          if (globRec(candidate, s, depth + 1)) return true;
        }
        return false;
      }
    }
    if (s.empty()) return false;
    if (c == '?') {
      if (s[0] == '/') return false;
    } else if (c != s[0]) {
      return false;
    }
    p.remove_prefix(1);
    s.remove_prefix(1);
  }
  return s.empty();
}

}  // namespace

bool globMatch(std::string_view pattern, std::string_view path) { return globRec(pattern, path, 0); }

int fuzzyScore(std::string_view needle, std::string_view haystack) {
  if (needle.empty()) return 0;
  std::string n = str::toLower(needle), h = str::toLower(haystack);
  auto pos = h.find(n);
  if (pos != std::string::npos) {
    // Contiguous matches win; prefer matches near the end (file names) and short strings.
    int score = 1000 - static_cast<int>(h.size());
    if (pos == 0 || h[pos - 1] == '/' || h[pos - 1] == ' ') score += 200;
    return std::max(score, 1);
  }
  std::size_t hi = 0;
  int score = 300, gaps = 0;
  for (char c : n) {
    auto found = h.find(c, hi);
    if (found == std::string::npos) return -1;
    gaps += static_cast<int>(found - hi);
    hi = found + 1;
  }
  return std::max(score - gaps - static_cast<int>(h.size()) / 4, 1);
}

namespace utf8 {

char32_t decode(std::string_view s, std::size_t& i) {
  auto b0 = static_cast<unsigned char>(s[i]);
  if (b0 < 0x80) {
    ++i;
    return b0;
  }
  int len = 0;
  char32_t cp = 0;
  char32_t minCp = 0;
  if ((b0 & 0xE0) == 0xC0) {
    len = 2;
    cp = b0 & 0x1F;
    minCp = 0x80;
  } else if ((b0 & 0xF0) == 0xE0) {
    len = 3;
    cp = b0 & 0x0F;
    minCp = 0x800;
  } else if ((b0 & 0xF8) == 0xF0) {
    len = 4;
    cp = b0 & 0x07;
    minCp = 0x10000;
  } else {
    ++i;
    return 0xFFFD;
  }
  std::size_t j = i + 1;
  for (int k = 1; k < len; ++k, ++j) {
    if (j >= s.size() || (static_cast<unsigned char>(s[j]) & 0xC0) != 0x80) {
      ++i;
      return 0xFFFD;
    }
    cp = (cp << 6) | (static_cast<unsigned char>(s[j]) & 0x3F);
  }
  if (cp < minCp || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
    ++i;
    return 0xFFFD;
  }
  i = j;
  return cp;
}

void append(std::string& out, char32_t cp) {
  if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

std::string sanitize(std::string_view s) {
  bool ascii = true;
  for (char c : s) {
    if (static_cast<unsigned char>(c) >= 0x80) {
      ascii = false;
      break;
    }
  }
  if (ascii) return std::string(s);
  std::string out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size();) append(out, decode(s, i));
  return out;
}

std::u32string toU32(std::string_view s) {
  std::u32string out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size();) out.push_back(decode(s, i));
  return out;
}

std::string fromU32(std::u32string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char32_t c : s) append(out, c);
  return out;
}

int charWidth(char32_t c) {
  if (c < 0x20 || (c >= 0x7f && c < 0xa0)) return 0;
  if (c < 0x300) return 1;
  if ((c >= 0x300 && c <= 0x36f) || (c >= 0x1ab0 && c <= 0x1aff) || (c >= 0x1dc0 && c <= 0x1dff) ||
      (c >= 0x20d0 && c <= 0x20ff) || (c >= 0xfe00 && c <= 0xfe0f) || (c >= 0xfe20 && c <= 0xfe2f) ||
      (c >= 0x200b && c <= 0x200f) || c == 0x2060 || c == 0xfeff)
    return 0;
  if ((c >= 0x1100 && c <= 0x115f) || (c >= 0x2e80 && c <= 0x303e) || (c >= 0x3041 && c <= 0x33ff) ||
      (c >= 0x3400 && c <= 0x4dbf) || (c >= 0x4e00 && c <= 0x9fff) || (c >= 0xa000 && c <= 0xa4cf) ||
      (c >= 0xac00 && c <= 0xd7a3) || (c >= 0xf900 && c <= 0xfaff) || (c >= 0xfe30 && c <= 0xfe4f) ||
      (c >= 0xff00 && c <= 0xff60) || (c >= 0xffe0 && c <= 0xffe6) || (c >= 0x1f300 && c <= 0x1f64f) ||
      (c >= 0x1f680 && c <= 0x1f6ff) || (c >= 0x1f900 && c <= 0x1f9ff) || (c >= 0x20000 && c <= 0x3fffd))
    return 2;
  return 1;
}

int width(std::string_view s) {
  int w = 0;
  for (std::size_t i = 0; i < s.size();) w += charWidth(decode(s, i));
  return w;
}

std::string truncate(std::string_view s, int maxWidth) {
  if (maxWidth <= 0) return {};
  if (width(s) <= maxWidth) return std::string(s);
  std::string out;
  int w = 0;
  for (std::size_t i = 0; i < s.size();) {
    std::size_t j = i;
    char32_t cp = decode(s, j);
    int cw = charWidth(cp);
    if (w + cw > maxWidth - 1) break;
    out.append(s.substr(i, j - i));
    w += cw;
    i = j;
  }
  out += "…";
  return out;
}

}  // namespace utf8

namespace fsutil {

std::string readFile(const fs::path& path, std::size_t maxBytes) {
  std::ifstream f(path, std::ios::binary);
  if (!f) throw std::runtime_error("cannot open file: " + path.string());
  std::string out;
  char buf[65536];
  while (f && out.size() < maxBytes) {
    f.read(buf, static_cast<std::streamsize>(std::min(sizeof buf, maxBytes - out.size())));
    out.append(buf, static_cast<std::size_t>(f.gcount()));
  }
  return out;
}

void writeFileAtomic(const fs::path& target, std::string_view data, mode_t mode) {
  fs::path path = target;
  std::error_code ec;
  if (fs::is_symlink(path, ec)) {
    auto resolved = fs::weakly_canonical(path, ec);
    if (!ec) path = resolved;
  }
  if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
  struct stat st {};
  bool existed = ::stat(path.c_str(), &st) == 0;
  if (existed) mode = st.st_mode & 07777;
  std::string tmp = path.string() + ".tmp." + randomHex(4);
  int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
  if (fd < 0) throw std::runtime_error("cannot write " + path.string() + ": " + std::strerror(errno));
  auto failWith = [&](const std::string& what) {
    int saved = errno;
    ::close(fd);
    ::unlink(tmp.c_str());
    throw std::runtime_error(what + " " + path.string() + ": " + std::strerror(saved));
  };
  std::size_t off = 0;
  while (off < data.size()) {
    ssize_t n = ::write(fd, data.data() + off, data.size() - off);
    if (n < 0) {
      if (errno == EINTR) continue;
      failWith("cannot write");
    }
    off += static_cast<std::size_t>(n);
  }
  if (existed) ::fchmod(fd, mode);
  if (::fsync(fd) != 0 && errno != EINVAL && errno != EROFS) failWith("cannot sync");
  ::close(fd);
  if (::rename(tmp.c_str(), path.c_str()) != 0) {
    int saved = errno;
    ::unlink(tmp.c_str());
    throw std::runtime_error("cannot replace " + path.string() + ": " + std::strerror(saved));
  }
}

fs::path homeDir() {
  if (const char* h = std::getenv("HOME"); h && *h) return h;
  if (auto* pw = ::getpwuid(::getuid()); pw && pw->pw_dir) return pw->pw_dir;
  return "/";
}

fs::path expandHome(std::string_view path) {
  if (path == "~") return homeDir();
  if (path.substr(0, 2) == "~/") return homeDir() / path.substr(2);
  return fs::path(path);
}

bool looksBinary(std::string_view data) {
  auto n = std::min<std::size_t>(data.size(), 8192);
  return data.substr(0, n).find('\0') != std::string_view::npos;
}

fs::path normalize(const fs::path& path) {
  std::error_code ec;
  auto p = fs::weakly_canonical(path, ec);
  if (ec) p = fs::absolute(path, ec).lexically_normal();
  return p;
}

bool isWithin(const fs::path& root, const fs::path& path) {
  auto rel = normalize(path).lexically_relative(normalize(root));
  if (rel.empty()) return false;
  auto first = *rel.begin();
  return first != "..";
}

std::string displayPath(const fs::path& root, const fs::path& path) {
  if (isWithin(root, path)) {
    auto rel = normalize(path).lexically_relative(normalize(root));
    return rel.string();
  }
  return path.string();
}

}  // namespace fsutil

std::string randomHex(std::size_t bytes) {
  static thread_local std::mt19937_64 rng{std::random_device{}() ^
                                          static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count())};
  static const char* digits = "0123456789abcdef";
  std::string out;
  for (std::size_t i = 0; i < bytes; ++i) {
    auto b = static_cast<unsigned>(rng() & 0xff);
    out.push_back(digits[b >> 4]);
    out.push_back(digits[b & 15]);
  }
  return out;
}

std::string isoTime(std::time_t t) {
  struct tm tmv {};
  ::localtime_r(&t, &tmv);
  char buf[32];
  std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M", &tmv);
  return buf;
}

std::int64_t nowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

}  // namespace hermit

namespace hermit {

std::string base64Encode(std::string_view data) {
  static const char* table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve((data.size() + 2) / 3 * 4);
  for (std::size_t i = 0; i < data.size(); i += 3) {
    const unsigned b0 = static_cast<unsigned char>(data[i]);
    const unsigned b1 = i + 1 < data.size() ? static_cast<unsigned char>(data[i + 1]) : 0;
    const unsigned b2 = i + 2 < data.size() ? static_cast<unsigned char>(data[i + 2]) : 0;
    out.push_back(table[b0 >> 2]);
    out.push_back(table[((b0 & 3) << 4) | (b1 >> 4)]);
    out.push_back(i + 1 < data.size() ? table[((b1 & 15) << 2) | (b2 >> 6)] : '=');
    out.push_back(i + 2 < data.size() ? table[b2 & 63] : '=');
  }
  return out;
}

std::optional<std::string> base64Decode(std::string_view data) {
  auto value = [](char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
  };
  while (!data.empty() && data.back() == '=') data.remove_suffix(1);
  if (data.size() % 4 == 1) return std::nullopt;
  std::string out;
  out.reserve(data.size() / 4 * 3 + 3);
  unsigned acc = 0;
  int bits = 0;
  for (const char c : data) {
    const int v = value(c);
    if (v < 0) return std::nullopt;
    acc = (acc << 6) | static_cast<unsigned>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<char>((acc >> bits) & 0xff));
    }
  }
  return out;
}

std::string imageMimeType(const fs::path& path) {
  std::string ext = path.extension().string();
  for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (ext == ".png") return "image/png";
  if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
  if (ext == ".gif") return "image/gif";
  if (ext == ".webp") return "image/webp";
  return {};
}

std::string imageMimeFromBytes(std::string_view d) {
  if (d.size() >= 8 && d.substr(0, 8) == std::string_view("\x89PNG\r\n\x1a\n", 8)) return "image/png";
  if (d.size() >= 3 && d.substr(0, 3) == std::string_view("\xff\xd8\xff", 3)) return "image/jpeg";
  if (d.size() >= 6 && (d.substr(0, 6) == "GIF87a" || d.substr(0, 6) == "GIF89a")) return "image/gif";
  if (d.size() >= 12 && d.substr(0, 4) == "RIFF" && d.substr(8, 4) == "WEBP") return "image/webp";
  return {};
}

}  // namespace hermit
