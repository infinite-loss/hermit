#include "core/diff.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace hermit {

namespace {

struct Op {
  char kind;  // ' ', '-', '+'
  std::string_view text;
};

std::vector<std::string_view> splitLines(std::string_view s) {
  std::vector<std::string_view> out;
  std::size_t start = 0;
  while (start < s.size()) {
    auto pos = s.find('\n', start);
    if (pos == std::string_view::npos) {
      out.push_back(s.substr(start));
      break;
    }
    out.push_back(s.substr(start, pos - start));
    start = pos + 1;
  }
  return out;
}

}  // namespace

std::string unifiedDiff(std::string_view before, std::string_view after, std::string_view label, int context) {
  if (before == after) return {};
  auto a = splitLines(before), b = splitLines(after);
  std::size_t pre = 0;
  while (pre < a.size() && pre < b.size() && a[pre] == b[pre]) ++pre;
  std::size_t suf = 0;
  while (suf < a.size() - pre && suf < b.size() - pre && a[a.size() - 1 - suf] == b[b.size() - 1 - suf]) ++suf;
  const std::size_t n = a.size() - pre - suf, m = b.size() - pre - suf;

  std::vector<Op> ops;
  ops.reserve(a.size() + m);
  for (std::size_t i = 0; i < pre; ++i) ops.push_back({' ', a[i]});

  if (n * m > 4'000'000) {
    for (std::size_t i = 0; i < n; ++i) ops.push_back({'-', a[pre + i]});
    for (std::size_t j = 0; j < m; ++j) ops.push_back({'+', b[pre + j]});
  } else {
    // Longest common subsequence over the differing middle.
    std::vector<std::uint32_t> lcs((n + 1) * (m + 1), 0);
    auto at = [&](std::size_t i, std::size_t j) -> std::uint32_t& { return lcs[i * (m + 1) + j]; };
    for (std::size_t i = n; i-- > 0;)
      for (std::size_t j = m; j-- > 0;)
        at(i, j) = a[pre + i] == b[pre + j] ? at(i + 1, j + 1) + 1 : std::max(at(i + 1, j), at(i, j + 1));
    std::size_t i = 0, j = 0;
    while (i < n && j < m) {
      if (a[pre + i] == b[pre + j]) {
        ops.push_back({' ', a[pre + i]});
        ++i;
        ++j;
      } else if (at(i + 1, j) >= at(i, j + 1)) {
        ops.push_back({'-', a[pre + i++]});
      } else {
        ops.push_back({'+', b[pre + j++]});
      }
    }
    while (i < n) ops.push_back({'-', a[pre + i++]});
    while (j < m) ops.push_back({'+', b[pre + j++]});
  }
  for (std::size_t i = 0; i < suf; ++i) ops.push_back({' ', a[a.size() - suf + i]});

  std::string out = "--- " + std::string(label) + "\n+++ " + std::string(label) + "\n";
  const std::size_t ctx = static_cast<std::size_t>(std::max(context, 0));
  std::size_t k = 0, oldLine = 1, newLine = 1;
  while (k < ops.size()) {
    if (ops[k].kind == ' ') {
      ++k;
      ++oldLine;
      ++newLine;
      continue;
    }
    // Start a hunk `ctx` lines before the change.
    std::size_t start = k >= ctx ? k - ctx : 0;
    std::size_t hunkOld = oldLine - (k - start), hunkNew = newLine - (k - start);
    std::size_t end = k, lastChange = k;
    while (end < ops.size()) {
      if (ops[end].kind != ' ') lastChange = end;
      else if (end - lastChange > 2 * ctx) break;
      ++end;
    }
    end = std::min(ops.size(), lastChange + ctx + 1);
    std::size_t oldCount = 0, newCount = 0;
    std::string body;
    for (std::size_t p = start; p < end; ++p) {
      body.push_back(ops[p].kind);
      body.append(ops[p].text);
      body.push_back('\n');
      if (ops[p].kind != '+') ++oldCount;
      if (ops[p].kind != '-') ++newCount;
    }
    out += "@@ -" + std::to_string(hunkOld) + "," + std::to_string(oldCount) + " +" + std::to_string(hunkNew) + "," +
           std::to_string(newCount) + " @@\n" + body;
    for (std::size_t p = k; p < end; ++p) {
      if (ops[p].kind != '+') ++oldLine;
      if (ops[p].kind != '-') ++newLine;
    }
    k = end;
  }
  return out;
}

}  // namespace hermit
