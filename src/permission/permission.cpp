#include "permission/permission.hpp"

#include "core/util.hpp"

namespace hermit {

std::string_view actionName(Action action) {
  switch (action) {
    case Action::Allow: return "allow";
    case Action::Ask: return "ask";
    case Action::Deny: return "deny";
  }
  return "allow";
}

std::optional<Action> actionFromName(std::string_view name) {
  const std::string n = str::toLower(str::trim(name));
  if (n == "allow") return Action::Allow;
  if (n == "ask") return Action::Ask;
  if (n == "deny") return Action::Deny;
  return std::nullopt;
}

Ruleset Ruleset::fromJson(const Json& json) {
  Ruleset out;
  if (json.isNull()) return out;
  auto parse = [](const Json& v, const std::string& where) {
    auto action = v.isString() ? actionFromName(v.asString()) : std::nullopt;
    if (!action) throw std::runtime_error("permission '" + where + "' must be \"allow\", \"ask\" or \"deny\"");
    return *action;
  };
  if (json.isString()) {
    out.add({"*", "*", parse(json, "*")});
    return out;
  }
  if (!json.isObject()) throw std::runtime_error("permission must be an object or a string");
  for (const auto& [permission, value] : json.members()) {
    if (value.isObject()) {
      for (const auto& [pattern, action] : value.members())
        out.add({permission, pattern, parse(action, permission + "." + pattern)});
    } else {
      out.add({permission, "*", parse(value, permission)});
    }
  }
  return out;
}

Ruleset Ruleset::defaults() {
  Ruleset out;
  out.add({"*", "*", Action::Allow});
  out.add({"external_directory", "*", Action::Ask});
  out.add({"doom_loop", "*", Action::Ask});
  return out;
}

void Ruleset::append(const Ruleset& other) { rules_.insert(rules_.end(), other.rules_.begin(), other.rules_.end()); }

std::optional<Action> Ruleset::match(std::string_view permission, std::string_view pattern) const {
  for (auto it = rules_.rbegin(); it != rules_.rend(); ++it)
    if (wildcardMatch(it->permission, permission) && wildcardMatch(it->pattern, pattern)) return it->action;
  return std::nullopt;
}

Action Ruleset::evaluate(std::string_view permission, std::string_view pattern, Action fallback) const {
  return match(permission, pattern).value_or(fallback);
}

bool Ruleset::disabled(std::string_view permission) const {
  // Denied only if the catch-all for this permission is "deny" and no more
  // specific rule re-allows part of it afterwards.
  for (auto it = rules_.rbegin(); it != rules_.rend(); ++it) {
    if (!wildcardMatch(it->permission, permission)) continue;
    if (it->pattern == "*") return it->action == Action::Deny;
    if (it->action != Action::Deny) return false;
  }
  return false;
}

void PermissionService::setPrompter(PermissionPrompter* prompter) {
  std::lock_guard lock(mutex_);
  prompter_ = prompter;
}

void PermissionService::setRules(Ruleset rules) {
  std::lock_guard lock(mutex_);
  rules_ = std::move(rules);
}

void PermissionService::clearApprovals() {
  std::lock_guard lock(mutex_);
  approvals_ = Ruleset();
}

Ruleset PermissionService::effective() const {
  std::lock_guard lock(mutex_);
  Ruleset out = rules_;
  out.append(approvals_);
  return out;
}

Ruleset PermissionService::approvals() const {
  std::lock_guard lock(mutex_);
  return approvals_;
}

Action PermissionService::evaluate(std::string_view permission, std::string_view pattern) const {
  return effective().evaluate(permission, pattern);
}

void PermissionService::authorize(const PermissionRequest& request) {
  const Ruleset rules = effective();
  bool needsAsk = false;
  std::vector<std::string> patterns = request.patterns;
  if (patterns.empty()) patterns.push_back("*");
  for (const auto& pattern : patterns) {
    switch (rules.evaluate(request.permission, pattern)) {
      case Action::Deny:
        throw PermissionDenied("Permission denied by configuration: " + request.permission + " (" + pattern +
                               "). Do not retry this; pick a different approach or ask the user.");
      case Action::Ask: needsAsk = true; break;
      case Action::Allow: break;
    }
  }
  if (!needsAsk) return;

  PermissionPrompter* prompter = nullptr;
  {
    std::lock_guard lock(mutex_);
    prompter = prompter_;
  }
  if (!prompter)
    throw PermissionDenied("Permission '" + request.permission + "' requires approval, but nobody is available to ask.");
  switch (prompter->ask(request)) {
    case Reply::Once: return;
    case Reply::Always: {
      std::lock_guard lock(mutex_);
      const auto& always = request.alwaysPatterns.empty() ? patterns : request.alwaysPatterns;
      for (const auto& p : always) approvals_.add({request.permission, p, Action::Allow});
      return;
    }
    case Reply::Reject:
      throw PermissionDenied("The user rejected this " + request.permission +
                             " request. Do not retry it; continue without it or ask the user how to proceed.");
  }
}

std::vector<std::string> splitShellCommands(std::string_view command) {
  std::vector<std::string> out;
  std::string current;
  char quote = 0;
  auto flush = [&] {
    std::string t = str::trim(current);
    if (!t.empty()) out.push_back(std::move(t));
    current.clear();
  };
  for (std::size_t i = 0; i < command.size(); ++i) {
    char c = command[i];
    if (quote) {
      current.push_back(c);
      if (c == '\\' && quote == '"' && i + 1 < command.size()) current.push_back(command[++i]);
      else if (c == quote) quote = 0;
      continue;
    }
    if (c == '\\' && i + 1 < command.size()) {
      current.push_back(c);
      current.push_back(command[++i]);
    } else if (c == '\'' || c == '"') {
      quote = c;
      current.push_back(c);
    } else if (c == ';' || c == '\n') {
      flush();
    } else if (c == '&' || c == '|') {
      // "&&", "||", "|", "|&" and a trailing "&" all separate commands; keep
      // redirections such as "2>&1" and ">&2" intact.
      bool redirect = c == '&' && ((!current.empty() && current.back() == '>') ||
                                   (i + 1 < command.size() && command[i + 1] == '>'));
      if (redirect) {
        current.push_back(c);
      } else {
        flush();
        if (i + 1 < command.size() && (command[i + 1] == c || (c == '|' && command[i + 1] == '&'))) ++i;
      }
    } else {
      current.push_back(c);
    }
  }
  flush();
  return out;
}

}  // namespace hermit
