// Rule based permissions, modelled on opencode's allow / ask / deny scheme.
//
// A rule is (permission, pattern, action). Both permission and pattern are
// wildcards. For a given request the LAST matching rule wins, so later, more
// specific layers (agent, model, session approvals) override earlier ones.
#pragma once

#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "core/json.hpp"

namespace hermit {

enum class Action { Allow, Ask, Deny };

std::string_view actionName(Action action);
std::optional<Action> actionFromName(std::string_view name);

struct Rule {
  std::string permission;
  std::string pattern;
  Action action = Action::Allow;
  bool operator==(const Rule&) const = default;
};

class Ruleset {
 public:
  Ruleset() = default;
  // {"edit": "ask", "bash": {"*": "allow", "rm *": "deny"}}; throws on bad input.
  static Ruleset fromJson(const Json& json);
  static Ruleset defaults();

  void add(Rule rule) { rules_.push_back(std::move(rule)); }
  void append(const Ruleset& other);
  const std::vector<Rule>& rules() const { return rules_; }

  std::optional<Action> match(std::string_view permission, std::string_view pattern) const;
  Action evaluate(std::string_view permission, std::string_view pattern, Action fallback = Action::Allow) const;
  // True when the permission is denied outright, i.e. the tool should not
  // even be offered to the model.
  bool disabled(std::string_view permission) const;

 private:
  std::vector<Rule> rules_;
};

struct PermissionRequest {
  std::string permission;             // "bash", "edit", "external_directory", ...
  std::vector<std::string> patterns;  // what is being accessed (command, path)
  std::string title;                  // human readable one-liner
  std::string detail;                 // optional extra context (command, diff)
  std::vector<std::string> alwaysPatterns;  // approved for the session on "always"
};

enum class Reply { Once, Always, Reject };

// Implemented by the UI: asks the human. May block.
class PermissionPrompter {
 public:
  virtual ~PermissionPrompter() = default;
  virtual Reply ask(const PermissionRequest& request) = 0;
};

class PermissionDenied : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

class PermissionService {
 public:
  explicit PermissionService(PermissionPrompter* prompter = nullptr) : prompter_(prompter) {}

  void setPrompter(PermissionPrompter* prompter);
  void setRules(Ruleset rules);  // configured layers; keeps session approvals
  void clearApprovals();
  Ruleset effective() const;  // rules + session approvals
  Ruleset approvals() const;

  Action evaluate(std::string_view permission, std::string_view pattern) const;
  // Throws PermissionDenied when a rule denies or the user rejects.
  void authorize(const PermissionRequest& request);

 private:
  mutable std::mutex mutex_;
  Ruleset rules_ = Ruleset::defaults();
  Ruleset approvals_;
  PermissionPrompter* prompter_;
};

// Splits a shell command line into its simple commands (on ; && || | and
// newlines, respecting quotes) so each can be checked on its own.
std::vector<std::string> splitShellCommands(std::string_view command);

}  // namespace hermit
