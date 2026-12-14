// read, write, edit and list tools.
#include <algorithm>

#include "core/diff.hpp"
#include "tools/schema.hpp"
#include "tools/tool.hpp"

namespace hermit {

namespace {

constexpr std::size_t kMaxReadBytes = 8u << 20;
constexpr std::size_t kMaxLineChars = 2000;
constexpr std::int64_t kDefaultReadLines = 2000;
constexpr std::size_t kMaxOutputBytes = 256 * 1024;

std::string pathArg(const Json& args) { return args["filePath"].isString() ? args["filePath"].asString() : (args["file_path"].isString() ? args["file_path"].asString() : args["path"].asString()); }

class ReadTool : public Tool {
 public:
  std::string name() const override { return "read"; }
  std::string description() const override {
    return "Read a file. Text files are returned as numbered lines; use offset (1-based line) and limit to page through "
           "large files. PNG, JPEG, GIF and WebP images are shown to you as images when the model supports it.";
  }
  Json parameters() const override {
    return schema::object({{"filePath", schema::prop("string", "Path of the file, absolute or relative to the project root")},
                           {"offset", schema::prop("integer", "First line to read, 1-based (default 1)")},
                           {"limit", schema::prop("integer", "Maximum number of lines (default 2000)")}},
                          {"filePath"});
  }
  std::string summarize(const Json& args, const ToolContext&) const override { return pathArg(args); }

  ToolResult execute(const Json& args, ToolContext& ctx) override {
    const fs::path path = resolvePath(ctx, stringArg(args, {"filePath", "file_path", "path"}));
    const std::string shown = fsutil::displayPath(ctx.root, path);
    authorizePath(ctx, "read", path, "Read " + shown);
    std::error_code ec;
    if (!fs::exists(path, ec)) throw ToolError("file not found: " + shown);
    if (fs::is_directory(path, ec)) throw ToolError(shown + " is a directory; use the list tool");
    if (!fs::is_regular_file(path, ec)) throw ToolError(shown + " is not a regular file");
    const auto size = fs::file_size(path, ec);
    if (const std::string mime = imageMimeType(path); !mime.empty()) {
      if (!ctx.vision)
        throw ToolError(shown + " is an image, and the current model is not configured to accept images "
                                "(set \"vision\": true for it in hermit.json)");
      if (!ec && size > kMaxImageBytes) throw ToolError(shown + " is too large to show (" + std::to_string(size >> 20) + " MB)");
      const std::string bytes = fsutil::readFile(path, kMaxImageBytes);
      const std::string actual = imageMimeFromBytes(bytes);
      if (actual.empty()) throw ToolError(shown + " is not a valid PNG, JPEG, GIF or WebP image");
      ToolResult result;
      result.title = shown + " · image";
      result.output = "Image " + shown + " (" + actual + ", " + std::to_string((bytes.size() + 1023) / 1024) +
                      " KB) is attached below.";
      result.images.push_back({actual, base64Encode(bytes), shown});
      return result;
    }
    const std::string data = fsutil::readFile(path, kMaxReadBytes);
    if (fsutil::looksBinary(data)) throw ToolError(shown + " looks like a binary file");

    const std::int64_t offset = std::max<std::int64_t>(1, args["offset"].asInt(1));
    const std::int64_t limit = std::clamp<std::int64_t>(args["limit"].asInt(kDefaultReadLines), 1, 20000);
    std::string out;
    std::int64_t lineNo = 0, emitted = 0;
    std::size_t pos = 0;
    bool more = false;
    while (pos < data.size()) {
      auto nl = data.find('\n', pos);
      std::string_view line(data.data() + pos, (nl == std::string::npos ? data.size() : nl) - pos);
      pos = nl == std::string::npos ? data.size() : nl + 1;
      ++lineNo;
      if (lineNo < offset) continue;
      if (emitted >= limit || out.size() > kMaxOutputBytes) {
        more = true;
        break;
      }
      if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
      char prefix[24];
      std::snprintf(prefix, sizeof prefix, "%5lld| ", static_cast<long long>(lineNo));
      out += prefix;
      if (line.size() > kMaxLineChars) {
        out.append(line.substr(0, kMaxLineChars));
        out += " …[line truncated]";
      } else {
        out.append(line);
      }
      out.push_back('\n');
      ++emitted;
    }
    ToolResult result;
    result.title = shown;
    if (emitted == 0) {
      result.output = data.empty() ? "(file is empty)" : "(no lines at offset " + std::to_string(offset) + "; file has " + std::to_string(lineNo) + " lines)";
      return result;
    }
    if (more || (!ec && size > kMaxReadBytes))
      out += "\n(more content follows; continue with offset=" + std::to_string(offset + emitted) + ")";
    result.output = std::move(out);
    return result;
  }
};

class WriteTool : public Tool {
 public:
  std::string name() const override { return "write"; }
  std::string permission() const override { return "edit"; }
  std::string description() const override {
    return "Create a file or overwrite it completely with the given content. Parent directories are created. "
           "Prefer the edit tool for changing existing files.";
  }
  Json parameters() const override {
    return schema::object({{"filePath", schema::prop("string", "Path of the file, absolute or relative to the project root")},
                           {"content", schema::prop("string", "Full new content of the file")}},
                          {"filePath", "content"});
  }
  std::string summarize(const Json& args, const ToolContext&) const override { return pathArg(args); }

  ToolResult execute(const Json& args, ToolContext& ctx) override {
    const fs::path path = resolvePath(ctx, stringArg(args, {"filePath", "file_path", "path"}));
    if (!args["content"].isString()) throw ToolError("missing required string parameter 'content'");
    const std::string& content = args["content"].asString();
    const std::string shown = fsutil::displayPath(ctx.root, path);
    std::error_code ec;
    if (fs::is_directory(path, ec)) throw ToolError(shown + " is a directory");
    std::string before;
    const bool existed = fs::exists(path, ec);
    if (existed) before = fsutil::readFile(path, kMaxReadBytes);
    const std::string diff = fsutil::looksBinary(before) ? std::string() : unifiedDiff(before, content, shown);
    authorizePath(ctx, "edit", path, (existed ? "Overwrite " : "Create ") + shown, diff);
    fsutil::writeFileAtomic(path, content);
    ToolResult result;
    result.title = shown;
    result.diff = diff;
    result.output = (existed ? "Overwrote " : "Created ") + shown + " (" + std::to_string(content.size()) + " bytes).";
    return result;
  }
};

class EditTool : public Tool {
 public:
  std::string name() const override { return "edit"; }
  std::string description() const override {
    return "Replace an exact string in a file. oldString must match the file contents exactly, including whitespace, "
           "and must be unique unless replaceAll is true. Read the file first. An empty oldString creates a new file.";
  }
  Json parameters() const override {
    return schema::object({{"filePath", schema::prop("string", "Path of the file to modify")},
                           {"oldString", schema::prop("string", "Exact text to replace")},
                           {"newString", schema::prop("string", "Replacement text")},
                           {"replaceAll", schema::prop("boolean", "Replace every occurrence (default false)")}},
                          {"filePath", "oldString", "newString"});
  }
  std::string summarize(const Json& args, const ToolContext&) const override { return pathArg(args); }

  ToolResult execute(const Json& args, ToolContext& ctx) override {
    const fs::path path = resolvePath(ctx, stringArg(args, {"filePath", "file_path", "path"}));
    const std::string oldString = stringArg(args, {"oldString", "old_string"});
    const std::string newString = stringArg(args, {"newString", "new_string"});
    const bool replaceAll = args["replaceAll"].asBool(args["replace_all"].asBool(false));
    const std::string shown = fsutil::displayPath(ctx.root, path);
    if (oldString == newString) throw ToolError("oldString and newString are identical");

    std::error_code ec;
    const bool exists = fs::exists(path, ec);
    std::string before, after;
    if (oldString.empty()) {
      if (exists && fs::file_size(path, ec) > 0) throw ToolError("oldString is empty but " + shown + " already has content");
      after = newString;
    } else {
      if (!exists) throw ToolError("file not found: " + shown);
      if (!fs::is_regular_file(path, ec)) throw ToolError(shown + " is not a regular file");
      if (fs::file_size(path, ec) > kMaxReadBytes) throw ToolError(shown + " is too large to edit");
      before = fsutil::readFile(path, kMaxReadBytes);
      if (fsutil::looksBinary(before)) throw ToolError(shown + " looks like a binary file");
      std::size_t count = 0;
      for (std::size_t p = before.find(oldString); p != std::string::npos; p = before.find(oldString, p + oldString.size())) ++count;
      if (count == 0)
        throw ToolError("oldString was not found in " + shown + ". It must match exactly, including indentation; re-read the file.");
      if (count > 1 && !replaceAll)
        throw ToolError("oldString occurs " + std::to_string(count) + " times in " + shown +
                        ". Add surrounding context to make it unique, or set replaceAll.");
      after = before;
      if (replaceAll) {
        after = str::replaceAll(std::move(after), oldString, newString);
      } else {
        after.replace(after.find(oldString), oldString.size(), newString);
      }
    }
    const std::string diff = unifiedDiff(before, after, shown);
    authorizePath(ctx, "edit", path, "Edit " + shown, diff);
    fsutil::writeFileAtomic(path, after);
    ToolResult result;
    result.title = shown;
    result.diff = diff;
    result.output = "Edited " + shown + ".";
    return result;
  }
};

class ListTool : public Tool {
 public:
  std::string name() const override { return "list"; }
  std::string description() const override {
    return "List files and directories as a tree (up to 3 levels deep). Defaults to the project root.";
  }
  Json parameters() const override {
    return schema::object({{"path", schema::prop("string", "Directory to list (default: project root)")}}, {});
  }
  std::string summarize(const Json& args, const ToolContext&) const override { return args["path"].stringOr("."); }

  ToolResult execute(const Json& args, ToolContext& ctx) override {
    const fs::path dir = resolvePath(ctx, args["path"].stringOr("."));
    const std::string shown = fsutil::displayPath(ctx.root, dir);
    authorizePath(ctx, "list", dir, "List " + shown);
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) throw ToolError(shown + " is not a directory");
    std::string out = dir.string() + "/\n";
    std::size_t count = 0;
    walk(dir, 1, out, count, ctx);
    if (count >= kMaxEntries) out += "(listing truncated at " + std::to_string(kMaxEntries) + " entries)\n";
    ToolResult result;
    result.title = shown;
    result.output = std::move(out);
    return result;
  }

 private:
  static constexpr std::size_t kMaxEntries = 400;

  static void walk(const fs::path& dir, int depth, std::string& out, std::size_t& count, ToolContext& ctx) {
    std::vector<fs::directory_entry> entries;
    std::error_code ec;
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
      entries.push_back(*it);
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.path().filename() < b.path().filename(); });
    for (const auto& entry : entries) {
      ctx.cancel.throwIfCancelled();
      if (count >= kMaxEntries) return;
      const std::string name = entry.path().filename().string();
      std::error_code sec;
      const bool isDir = entry.is_directory(sec) && !entry.is_symlink(sec);
      out.append(static_cast<std::size_t>(depth) * 2, ' ');
      out += name + (isDir ? "/\n" : "\n");
      ++count;
      if (isDir && depth < 3 && !isIgnoredDir(name)) walk(entry.path(), depth + 1, out, count, ctx);
    }
  }
};

class TodoWriteTool : public Tool {
 public:
  std::string name() const override { return "todowrite"; }
  std::string permission() const override { return "todo"; }
  std::string description() const override {
    return "Replace the session todo list. Use it to plan multi-step work and keep the user informed. "
           "Statuses: pending, in_progress, completed, cancelled.";
  }
  Json parameters() const override {
    Json item = schema::object({{"content", schema::prop("string", "What needs to be done")},
                                {"status", schema::prop("string", "pending | in_progress | completed | cancelled")}},
                               {"content", "status"});
    Json todos = Json::object().set("type", "array").set("description", "The complete, updated list").set("items", item);
    return schema::object({{"todos", todos}}, {"todos"});
  }
  ToolResult execute(const Json& args, ToolContext& ctx) override {
    if (!args["todos"].isArray()) throw ToolError("missing required array parameter 'todos'");
    std::vector<TodoItem> items;
    for (const auto& t : args["todos"].items()) {
      TodoItem item{t["content"].asString(), t["status"].stringOr("pending")};
      if (item.content.empty()) continue;
      if (item.status != "pending" && item.status != "in_progress" && item.status != "completed" && item.status != "cancelled")
        item.status = "pending";
      items.push_back(std::move(item));
    }
    std::size_t open = 0;
    std::string listing;
    for (const auto& item : items) {
      if (item.status == "pending" || item.status == "in_progress") ++open;
      listing += std::string(item.status == "completed" ? "[x] " : item.status == "in_progress" ? "[~] " : item.status == "cancelled" ? "[-] " : "[ ] ") + item.content + "\n";
    }
    if (ctx.todos) ctx.todos->set(items);
    ToolResult result;
    result.title = std::to_string(open) + " open";
    result.output = listing.empty() ? "Todo list cleared." : listing;
    return result;
  }
};

class TodoReadTool : public Tool {
 public:
  std::string name() const override { return "todoread"; }
  std::string permission() const override { return "todo"; }
  std::string description() const override { return "Read the current session todo list."; }
  Json parameters() const override { return schema::object({}, {}); }
  ToolResult execute(const Json&, ToolContext& ctx) override {
    ToolResult result;
    Json list = Json::array();
    if (ctx.todos)
      for (const auto& item : ctx.todos->get()) list.push(Json::object().set("content", item.content).set("status", item.status));
    result.title = std::to_string(list.size()) + " items";
    result.output = list.dump(2);
    return result;
  }
};

}  // namespace

std::unique_ptr<Tool> makeReadTool() { return std::make_unique<ReadTool>(); }
std::unique_ptr<Tool> makeWriteTool() { return std::make_unique<WriteTool>(); }
std::unique_ptr<Tool> makeEditTool() { return std::make_unique<EditTool>(); }
std::unique_ptr<Tool> makeListTool() { return std::make_unique<ListTool>(); }
std::unique_ptr<Tool> makeTodoWriteTool() { return std::make_unique<TodoWriteTool>(); }
std::unique_ptr<Tool> makeTodoReadTool() { return std::make_unique<TodoReadTool>(); }

}  // namespace hermit
