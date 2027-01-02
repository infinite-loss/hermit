#include "session/session.hpp"

#include <sys/stat.h>

#include <algorithm>

namespace hermit {

Json Session::toJson() const {
  Json j = Json::object();
  j.set("version", 1).set("id", id).set("title", title).set("directory", directory).set("model", model).set("agent", agent);
  j.set("created", createdMs).set("updated", updatedMs);
  j.set("usage", Json::object().set("prompt", lastUsage.promptTokens).set("completion", lastUsage.completionTokens).set("total", lastUsage.totalTokens));
  Json msgs = Json::array();
  for (const auto& m : messages) msgs.push(m.toJson());
  j.set("messages", std::move(msgs));
  return j;
}

Session Session::fromJson(const Json& j) {
  Session s;
  s.id = j["id"].asString();
  s.title = j["title"].asString();
  s.directory = j["directory"].asString();
  s.model = j["model"].asString();
  s.agent = j["agent"].asString();
  s.createdMs = j["created"].asInt();
  s.updatedMs = j["updated"].asInt();
  s.lastUsage.promptTokens = j["usage"]["prompt"].asInt();
  s.lastUsage.completionTokens = j["usage"]["completion"].asInt();
  s.lastUsage.totalTokens = j["usage"]["total"].asInt();
  for (const auto& m : j["messages"].items()) s.messages.push_back(Message::fromJson(m));
  return s;
}

Session Session::create(const std::string& directory) {
  Session s;
  s.createdMs = s.updatedMs = nowMs();
  char stamp[32];
  std::time_t t = static_cast<std::time_t>(s.createdMs / 1000);
  struct tm tmv {};
  ::gmtime_r(&t, &tmv);
  std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tmv);
  s.id = std::string(stamp) + "-" + randomHex(4);
  s.directory = directory;
  return s;
}

bool Session::validId(std::string_view id) {
  if (id.empty() || id.size() > 64) return false;
  return std::all_of(id.begin(), id.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
  });
}

fs::path SessionStore::pathFor(const std::string& id) const {
  if (!Session::validId(id)) throw std::runtime_error("invalid session id");
  return dir_ / (id + ".json");
}

void SessionStore::save(const Session& session) const {
  // Here rather than at the callers: whatever saves sessions, now or later,
  // cannot write one that was promised to stay off the disk.
  if (session.incognito) return;
  std::error_code ec;
  fs::create_directories(dir_, ec);
  ::chmod(dir_.c_str(), 0700);
  fsutil::writeFileAtomic(pathFor(session.id), session.toJson().dump(1), 0600);
}

std::optional<Session> SessionStore::load(const std::string& id) const {
  try {
    const fs::path path = pathFor(id);
    std::error_code ec;
    if (!fs::exists(path, ec)) return std::nullopt;
    Session s = Session::fromJson(Json::parse(fsutil::readFile(path)));
    if (s.id != id) return std::nullopt;
    return s;
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

std::vector<SessionInfo> SessionStore::list(const std::string& directory) const {
  std::vector<SessionInfo> out;
  std::error_code ec;
  for (fs::directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->path().extension() != ".json") continue;
    try {
      Json j = Json::parse(fsutil::readFile(it->path()));
      if (j["directory"].asString() != directory) continue;
      if (!Session::validId(j["id"].asString())) continue;
      out.push_back({j["id"].asString(), j["title"].stringOr("Untitled"), j["updated"].asInt(), j["messages"].size()});
    } catch (const std::exception&) {
      continue;  // skip unreadable or corrupt files
    }
  }
  std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.updatedMs > b.updatedMs; });
  return out;
}

bool SessionStore::remove(const std::string& id) const {
  std::error_code ec;
  return fs::remove(pathFor(id), ec);
}

}  // namespace hermit
