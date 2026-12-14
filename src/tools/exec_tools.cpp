// bash, glob and grep tools.
#include <algorithm>
#include <regex>

#include "core/process.hpp"
#include "tools/schema.hpp"
#include "tools/tool.hpp"

namespace hermit {

namespace {

class BashTool : public Tool {
 public:
  std::string name() const override { return "bash"; }
  std::string description() const override {
    return "Run a shell command with /bin/sh in the project root (or `workdir`). Output of stdout and stderr is returned "
           "together. Commands run non-interactively with no stdin; avoid commands that wait for input. "
           "Use the dedicated read/edit/grep/glob tools instead of cat/sed/grep/find when possible.";
  }
  Json parameters() const override {
    return schema::object({{"command", schema::prop("string", "The command line to execute")},
                           {"description", schema::prop("string", "Short description of what the command does")},
                           {"timeout", schema::prop("integer", "Timeout in milliseconds (default 120000, max 600000)")},
                           {"workdir", schema::prop("string", "Directory to run in (default: project root)")}},
                          {"command"});
  }
  std::string summarize(const Json& args, const ToolContext&) const override { return args["command"].asString(); }

  ToolResult execute(const Json& args, ToolContext& ctx) override {
    const std::string command = stringArg(args, {"command", "cmd"});
    const auto parts = splitShellCommands(command);
    if (parts.empty()) throw ToolError("command must not be empty");
    fs::path cwd = ctx.root;
    if (args["workdir"].isString() && !args["workdir"].asString().empty()) {
      cwd = resolvePath(ctx, args["workdir"].asString());
      std::error_code ec;
      if (!fs::is_directory(cwd, ec)) throw ToolError("workdir is not a directory: " + cwd.string());
    }
    if (ctx.runner && !ctx.runner->canRunIn(cwd))
      throw ToolError("commands run in a sandbox that only contains the project directory; " + cwd.string() +
                      " is not available there");
    if (ctx.permissions) {
      if (!fsutil::isWithin(ctx.root, cwd)) {
        PermissionRequest ext;
        ext.permission = "external_directory";
        ext.patterns = {cwd.string()};
        ext.title = "Run a command outside the project: " + cwd.string();
        ext.alwaysPatterns = {cwd.string(), (cwd / "*").string()};
        ctx.permissions->authorize(ext);
      }
      PermissionRequest req;
      req.permission = "bash";
      req.patterns = parts;  // every simple command must be permitted
      req.title = args["description"].isString() && !args["description"].asString().empty() ? args["description"].asString() : "Run a shell command";
      req.detail = command;
      for (const auto& part : parts) {
        const std::string head = part.substr(0, part.find_first_of(" \t"));
        req.alwaysPatterns.push_back(head);
        req.alwaysPatterns.push_back(head + " *");
      }
      ctx.permissions->authorize(req);
    }
    const int timeoutMs = static_cast<int>(std::clamp<std::int64_t>(args["timeout"].asInt(120000), 1000, 600000));
    ProcessResult pr;
    if (ctx.runner) {
      try {
        pr = ctx.runner->run(command, cwd, timeoutMs, ctx.cancel, 1u << 20);
      } catch (const SandboxError& e) {
        throw ToolError(e.what());
      }
    } else {
      pr = runShell(command, cwd, timeoutMs, ctx.cancel, 1u << 20);
    }
    if (pr.cancelled) throw CancelledError();

    std::string output = utf8::sanitize(pr.output);
    constexpr std::size_t kHead = 16 * 1024, kTail = 32 * 1024;
    if (output.size() > kHead + kTail) {
      const std::size_t omitted = output.size() - kHead - kTail;
      output = output.substr(0, kHead) + "\n\n… [" + std::to_string(omitted) + " bytes omitted] …\n\n" + output.substr(output.size() - kTail);
      output = utf8::sanitize(output);
    }
    if (pr.truncated) output += "\n[output truncated at 1 MB]";
    if (pr.timedOut) output += "\n[command timed out after " + std::to_string(timeoutMs / 1000) + "s and was terminated]";
    else if (pr.exitCode != 0) output += "\n[exit code " + std::to_string(pr.exitCode) + "]";
    if (str::trim(output).empty()) output = "(no output)";
    ToolResult result;
    result.title = command;
    result.output = std::move(output);
    result.isError = pr.timedOut || pr.exitCode != 0;
    return result;
  }
};

struct WalkLimits {
  std::size_t maxFiles = 100000;
};

// Visits regular files below `base`, skipping VCS and dependency directories.
template <class Fn>
void walkFiles(const fs::path& base, const CancelToken& cancel, Fn&& visit) {
  std::error_code ec;
  fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end;
  std::size_t seen = 0;
  for (; !ec && it != end; it.increment(ec)) {
    if ((++seen & 0xff) == 0) cancel.throwIfCancelled();
    if (seen > WalkLimits{}.maxFiles) break;
    std::error_code sec;
    const auto& entry = *it;
    if (entry.is_directory(sec)) {
      if (entry.is_symlink(sec) || isIgnoredDir(entry.path().filename().string())) it.disable_recursion_pending();
      continue;
    }
    if (!entry.is_regular_file(sec)) continue;
    if (!visit(entry)) break;
  }
}

std::string normalizePattern(std::string pattern) {
  if (pattern.rfind("./", 0) == 0) pattern.erase(0, 2);
  if (pattern.find('/') == std::string::npos) pattern = "**/" + pattern;
  return pattern;
}

class GlobTool : public Tool {
 public:
  std::string name() const override { return "glob"; }
  std::string description() const override {
    return "Find files by glob pattern (e.g. \"**/*.cpp\", \"src/**/*.{h,hpp}\"). Returns paths sorted by modification "
           "time, newest first.";
  }
  Json parameters() const override {
    return schema::object({{"pattern", schema::prop("string", "Glob pattern to match file paths against")},
                           {"path", schema::prop("string", "Directory to search in (default: project root)")}},
                          {"pattern"});
  }
  std::string summarize(const Json& args, const ToolContext&) const override { return args["pattern"].asString(); }

  ToolResult execute(const Json& args, ToolContext& ctx) override {
    const std::string raw = stringArg(args, {"pattern"});
    const fs::path base = resolvePath(ctx, args["path"].stringOr("."));
    authorizePath(ctx, "glob", base, "Glob " + raw);
    std::error_code ec;
    if (!fs::is_directory(base, ec)) throw ToolError("not a directory: " + base.string());
    const std::string pattern = normalizePattern(raw);
    std::vector<std::pair<fs::file_time_type, std::string>> hits;
    walkFiles(base, ctx.cancel, [&](const fs::directory_entry& entry) {
      const std::string rel = entry.path().lexically_relative(base).generic_string();
      if (globMatch(pattern, rel)) {
        std::error_code tec;
        hits.emplace_back(entry.last_write_time(tec), entry.path().string());
      }
      return hits.size() < 5000;
    });
    std::sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    constexpr std::size_t kLimit = 200;
    ToolResult result;
    result.title = raw + " · " + std::to_string(hits.size()) + (hits.size() == 1 ? " match" : " matches");
    if (hits.empty()) {
      result.output = "No files found.";
      return result;
    }
    for (std::size_t i = 0; i < hits.size() && i < kLimit; ++i) result.output += hits[i].second + "\n";
    if (hits.size() > kLimit) result.output += "(showing the " + std::to_string(kLimit) + " most recent of " + std::to_string(hits.size()) + " matches; narrow the pattern)\n";
    return result;
  }
};

class GrepTool : public Tool {
 public:
  std::string name() const override { return "grep"; }
  std::string description() const override {
    return "Search file contents with a regular expression (ECMAScript syntax). Returns matching lines as "
           "path:line: text. Use `include` to restrict files by glob (e.g. \"*.cpp\").";
  }
  Json parameters() const override {
    return schema::object({{"pattern", schema::prop("string", "Regular expression to search for")},
                           {"path", schema::prop("string", "File or directory to search (default: project root)")},
                           {"include", schema::prop("string", "Glob of files to include, e.g. \"*.{ts,tsx}\"")}},
                          {"pattern"});
  }
  std::string summarize(const Json& args, const ToolContext&) const override { return args["pattern"].asString(); }

  ToolResult execute(const Json& args, ToolContext& ctx) override {
    const std::string pattern = stringArg(args, {"pattern"});
    const fs::path base = resolvePath(ctx, args["path"].stringOr("."));
    authorizePath(ctx, "grep", base, "Grep " + pattern);
    std::regex re;
    try {
      re.assign(pattern, std::regex::ECMAScript | std::regex::optimize);
    } catch (const std::regex_error& e) {
      throw ToolError(std::string("invalid regular expression: ") + e.what());
    }
    const std::string include = args["include"].isString() && !args["include"].asString().empty() ? normalizePattern(args["include"].asString()) : std::string();

    constexpr std::size_t kMaxMatches = 200, kMaxFileBytes = 2u << 20, kMaxLine = 1000;
    std::string out;
    std::size_t matches = 0, files = 0;
    auto searchFile = [&](const fs::path& file) {
      std::string data;
      try {
        data = fsutil::readFile(file, kMaxFileBytes);
      } catch (const std::exception&) {
        return true;
      }
      if (fsutil::looksBinary(data)) return true;
      bool fileCounted = false;
      std::size_t pos = 0, lineNo = 0;
      while (pos < data.size() && matches < kMaxMatches) {
        auto nl = data.find('\n', pos);
        std::string_view line(data.data() + pos, (nl == std::string::npos ? data.size() : nl) - pos);
        pos = nl == std::string::npos ? data.size() : nl + 1;
        ++lineNo;
        // std::regex recurses per character; bound the input it sees.
        std::string_view probe = line.substr(0, kMaxLine);
        bool hit = false;
        try {
          hit = std::regex_search(probe.begin(), probe.end(), re);
        } catch (const std::regex_error&) {
          throw ToolError("regular expression is too complex");
        }
        if (!hit) continue;
        if (!fileCounted) {
          ++files;
          fileCounted = true;
        }
        ++matches;
        out += fsutil::displayPath(ctx.root, file) + ":" + std::to_string(lineNo) + ": " + utf8::truncate(str::trim(probe), 300) + "\n";
      }
      return matches < kMaxMatches;
    };

    std::error_code ec;
    if (fs::is_regular_file(base, ec)) {
      searchFile(base);
    } else if (fs::is_directory(base, ec)) {
      walkFiles(base, ctx.cancel, [&](const fs::directory_entry& entry) {
        if (!include.empty() && !globMatch(include, entry.path().lexically_relative(base).generic_string())) return true;
        return searchFile(entry.path());
      });
    } else {
      throw ToolError("path not found: " + base.string());
    }
    ToolResult result;
    result.title = pattern + " · " + std::to_string(matches) + (matches == 1 ? " match" : " matches");
    if (matches == 0) {
      result.output = "No matches found.";
      return result;
    }
    if (matches >= kMaxMatches) out += "(stopped after " + std::to_string(kMaxMatches) + " matches; refine the pattern)\n";
    result.output = "Found " + std::to_string(matches) + " matches in " + std::to_string(files) + " files:\n" + out;
    return result;
  }
};

}  // namespace

std::unique_ptr<Tool> makeBashTool() { return std::make_unique<BashTool>(); }
std::unique_ptr<Tool> makeGlobTool() { return std::make_unique<GlobTool>(); }
std::unique_ptr<Tool> makeGrepTool() { return std::make_unique<GrepTool>(); }

}  // namespace hermit
