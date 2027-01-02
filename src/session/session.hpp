// Conversations and their on-disk store (one private JSON file per session).
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "llm/types.hpp"

namespace hermit {

struct Session {
  std::string id;
  std::string title;
  std::string directory;  // project the session belongs to
  std::string model;
  std::string agent;
  std::int64_t createdMs = 0;
  std::int64_t updatedMs = 0;
  Usage lastUsage;  // of the most recent completion (context size)
  std::vector<Message> messages;
  // Nothing of the session is kept on disk: SessionStore::save() leaves it
  // out. Switched with Engine::setIncognito(); not part of the stored form.
  bool incognito = false;

  Json toJson() const;
  static Session fromJson(const Json& j);
  static Session create(const std::string& directory);
  static bool validId(std::string_view id);
};

struct SessionInfo {
  std::string id;
  std::string title;
  std::int64_t updatedMs = 0;
  std::size_t messageCount = 0;
};

class SessionStore {
 public:
  explicit SessionStore(fs::path dir) : dir_(std::move(dir)) {}

  void save(const Session& session) const;  // atomic, mode 0600; does nothing for an incognito session
  std::optional<Session> load(const std::string& id) const;
  // Sessions of one project directory, most recently updated first.
  std::vector<SessionInfo> list(const std::string& directory) const;
  bool remove(const std::string& id) const;

 private:
  fs::path pathFor(const std::string& id) const;
  fs::path dir_;
};

}  // namespace hermit
