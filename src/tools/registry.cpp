#include "tools/tool.hpp"

namespace hermit {

void TodoList::set(std::vector<TodoItem> items) {
  std::lock_guard lock(mutex_);
  items_ = std::move(items);
}

std::vector<TodoItem> TodoList::get() const {
  std::lock_guard lock(mutex_);
  return items_;
}

std::string Tool::summarize(const Json&, const ToolContext&) const { return {}; }

std::string Tool::stringArg(const Json& args, std::initializer_list<const char*> keys, bool required) {
  for (const char* key : keys)
    if (args[key].isString()) return args[key].asString();
  if (required) throw ToolError(std::string("missing required string parameter '") + *keys.begin() + "'");
  return {};
}

fs::path Tool::resolvePath(const ToolContext& ctx, const std::string& path) {
  if (path.empty()) throw ToolError("path must not be empty");
  if (path.find('\0') != std::string::npos) throw ToolError("invalid path");
  fs::path p = fsutil::expandHome(path);
  if (p.is_relative()) p = ctx.root / p;
  return fsutil::normalize(p);
}

void Tool::authorizePath(ToolContext& ctx, const std::string& permission, const fs::path& path, const std::string& title,
                         const std::string& detail) {
  if (!ctx.permissions) return;
  if (!fsutil::isWithin(ctx.root, path)) {
    PermissionRequest ext;
    ext.permission = "external_directory";
    ext.patterns = {path.string()};
    ext.title = "Access outside the project: " + path.string();
    std::error_code ec;
    const fs::path dir = fs::is_directory(path, ec) ? path : path.parent_path();
    ext.alwaysPatterns = {dir.string(), (dir / "*").string()};
    ctx.permissions->authorize(ext);
  }
  PermissionRequest req;
  req.permission = permission;
  // Rules can be written against either the relative or the absolute path.
  const std::string shown = fsutil::displayPath(ctx.root, path);
  req.patterns = {shown};
  if (shown != path.string()) req.patterns.push_back(path.string());
  req.title = title;
  req.detail = detail;
  req.alwaysPatterns = {"*"};
  // "patterns" are alternatives here: evaluate the most restrictive.
  ctx.permissions->authorize(req);
}

void ToolRegistry::add(std::unique_ptr<Tool> tool) {
  std::lock_guard lock(mutex_);
  tools_.push_back(std::move(tool));
}

bool ToolRegistry::remove(std::string_view name) {
  std::lock_guard lock(mutex_);
  for (auto it = tools_.begin(); it != tools_.end(); ++it) {
    if ((*it)->name() == name) {
      tools_.erase(it);
      return true;
    }
  }
  return false;
}

Tool* ToolRegistry::find(std::string_view name) const {
  std::lock_guard lock(mutex_);
  for (const auto& t : tools_)
    if (t->name() == name) return t.get();
  return nullptr;
}

std::vector<Tool*> ToolRegistry::all() const {
  std::lock_guard lock(mutex_);
  std::vector<Tool*> out;
  for (const auto& t : tools_) out.push_back(t.get());
  return out;
}

std::vector<ToolSpec> ToolRegistry::specs(const Ruleset& rules) const {
  std::lock_guard lock(mutex_);
  std::vector<ToolSpec> out;
  for (const auto& t : tools_) {
    if (rules.disabled(t->permission())) continue;
    out.push_back({t->name(), t->description(), t->parameters()});
  }
  return out;
}

ToolRegistry ToolRegistry::withBuiltins() {
  ToolRegistry r;
  r.add(makeReadTool());
  r.add(makeWriteTool());
  r.add(makeEditTool());
  r.add(makeBashTool());
  r.add(makeBashOutputTool());
  r.add(makeBashStopTool());
  r.add(makeGlobTool());
  r.add(makeGrepTool());
  r.add(makeListTool());
  r.add(makeTodoWriteTool());
  r.add(makeTodoReadTool());
  r.add(makeTaskTool());
  return r;
}

bool isIgnoredDir(std::string_view name) {
  return name == ".git" || name == "node_modules" || name == ".hg" || name == ".svn" || name == "__pycache__" ||
         name == ".venv" || name == ".cache";
}

}  // namespace hermit
