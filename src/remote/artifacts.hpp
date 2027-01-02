// Artifacts: things the model shows to the user in the web interface (images,
// pages, documents, files), kept as versioned snapshots per session.
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "core/json.hpp"
#include "core/util.hpp"
#include "tools/tool.hpp"

namespace hermit::remote {

struct ArtifactVersion {
  int version = 1;
  std::string type;      // image | html | markdown | svg | code | text
  std::string title;
  std::string mime;      // what the bytes are served as
  std::string language;  // code: file extension or the name the model gave
  std::string source;    // project path the content was read from; empty for inline content
  std::int64_t createdMs = 0;
  std::size_t bytes = 0;

  Json toJson() const;
};

struct Artifact {
  std::string id;  // "a1", "a2", ... within a session
  std::vector<ArtifactVersion> versions;

  Json toJson() const;
};

struct ArtifactContent {
  ArtifactVersion info;
  std::string bytes;
};

// Thread-safe. One session is open at a time; its artifacts live in
// <dir>/<session id>/ (index.json plus one file per version, owner-only), or
// in memory only when the session is not to be kept on disk (incognito).
class ArtifactStore {
 public:
  explicit ArtifactStore(fs::path dir) : dir_(std::move(dir)) {}

  void open(const std::string& sessionId, bool persistent = true);
  // Moves the artifacts of the open session from the disk into memory (false)
  // or back (true). Throws when that fails; nothing is lost then.
  void setPersistent(bool persistent);
  // Adds a new artifact, or a new version when `id` names an existing one.
  // `version.version`, `createdMs` and `bytes` are filled in. Throws std::runtime_error.
  Artifact publish(const std::string& id, ArtifactVersion version, const std::string& content);
  std::vector<Artifact> list() const;
  // version 0: the latest.
  std::optional<ArtifactContent> read(const std::string& id, int version) const;
  void removeSession(const std::string& sessionId) const;

  // Called after every publish, on the publishing thread.
  void setOnPublish(std::function<void(const Artifact&)> callback);

  static bool validId(std::string_view id);

 private:
  fs::path sessionDir() const;
  void saveIndex() const;

  fs::path dir_;
  mutable std::mutex mutex_;
  std::string sessionId_;
  bool persistent_ = true;
  std::map<std::string, std::string> memory_;  // "<id>.<version>" -> content, while not persistent
  std::vector<Artifact> artifacts_;
  std::function<void(const Artifact&)> onPublish_;
};

// Rewrites <img src> references to image files of the project into data: URLs,
// because artifact pages are shown without access to files or the network.
// `allowed` decides per file (permissions). `blocked` receives the references
// that will not load (other files, URLs).
std::string inlineLocalImages(const std::string& html, const fs::path& baseDir, const fs::path& root,
                              const std::function<bool(const fs::path&)>& allowed, std::vector<std::string>& blocked);

// The `artifact` tool, publishing into `store`.
std::unique_ptr<Tool> makeArtifactTool(ArtifactStore& store);

inline constexpr const char* kArtifactToolName = "artifact";

}  // namespace hermit::remote
