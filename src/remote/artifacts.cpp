#include "remote/artifacts.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <cctype>

#include "net/server.hpp"  // percentDecode
#include "tools/schema.hpp"

namespace hermit::remote {

namespace {

constexpr std::size_t kMaxTextBytes = 8u << 20;
constexpr std::size_t kMaxInlinedBytes = 48u << 20;

std::string lowerExtension(const fs::path& path) {
  std::string ext = path.extension().string();
  for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return ext;
}

bool startsWithNoCase(std::string_view text, std::string_view prefix) {
  if (text.size() < prefix.size()) return false;
  for (std::size_t i = 0; i < prefix.size(); ++i)
    if (std::tolower(static_cast<unsigned char>(text[i])) != std::tolower(static_cast<unsigned char>(prefix[i]))) return false;
  return true;
}

std::string mimeFor(const std::string& type) {
  if (type == "html") return "text/html; charset=utf-8";
  if (type == "svg") return "image/svg+xml";
  if (type == "markdown") return "text/markdown; charset=utf-8";
  return "text/plain; charset=utf-8";
}

std::string humanSize(std::size_t bytes) {
  char buf[32];
  if (bytes >= (1u << 20)) std::snprintf(buf, sizeof buf, "%.1f MB", static_cast<double>(bytes) / (1 << 20));
  else if (bytes >= 1024) std::snprintf(buf, sizeof buf, "%zu KB", (bytes + 512) / 1024);
  else std::snprintf(buf, sizeof buf, "%zu bytes", bytes);
  return buf;
}

// What models call the types.
std::string normalizeType(std::string type) {
  type = str::toLower(str::trim(type));
  if (type == "md") return "markdown";
  if (type == "htm" || type == "page" || type == "webpage" || type == "web") return "html";
  if (type == "img" || type == "picture" || type == "photo" || type == "png" || type == "jpeg" || type == "jpg") return "image";
  if (type == "txt" || type == "plain" || type == "log") return "text";
  if (type == "source" || type == "file") return "code";
  return type;
}

struct HtmlAttr {
  std::string name;  // lower case
  std::size_t begin = 0, end = 0;  // the value, without quotes
};

// Attributes of the tag whose name ends at `pos`; stops at '>' and leaves `pos` after it.
std::vector<HtmlAttr> parseAttributes(const std::string& html, std::size_t& pos) {
  std::vector<HtmlAttr> out;
  const std::size_t n = html.size();
  auto space = [&](std::size_t i) { return std::isspace(static_cast<unsigned char>(html[i])) != 0; };
  while (pos < n && html[pos] != '>') {
    if (space(pos) || html[pos] == '/') {
      ++pos;
      continue;
    }
    HtmlAttr attr;
    while (pos < n && !space(pos) && html[pos] != '=' && html[pos] != '>' && html[pos] != '/')
      attr.name.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(html[pos++]))));
    while (pos < n && space(pos)) ++pos;
    if (pos < n && html[pos] == '=') {
      ++pos;
      while (pos < n && space(pos)) ++pos;
      if (pos < n && (html[pos] == '"' || html[pos] == '\'')) {
        const char quote = html[pos++];
        attr.begin = pos;
        while (pos < n && html[pos] != quote) ++pos;
        attr.end = pos;
        if (pos < n) ++pos;
      } else {
        attr.begin = pos;
        while (pos < n && !space(pos) && html[pos] != '>') ++pos;
        attr.end = pos;
      }
    }
    if (!attr.name.empty()) out.push_back(std::move(attr));
  }
  if (pos < n) ++pos;
  return out;
}

bool isRemoteUrl(std::string_view url) {
  if (url.rfind("//", 0) == 0) return true;
  const auto colon = url.find(':');
  if (colon == std::string_view::npos || colon == 0) return false;
  for (std::size_t i = 0; i < colon; ++i)
    if (!std::isalnum(static_cast<unsigned char>(url[i])) && url[i] != '+' && url[i] != '-' && url[i] != '.') return false;
  return true;  // has a scheme
}

class ArtifactTool : public Tool {
 public:
  explicit ArtifactTool(ArtifactStore& store) : store_(store) {}

  std::string name() const override { return kArtifactToolName; }
  std::string description() const override {
    return "Show something to the user in the web interface, in a panel next to the conversation: an image, a web page, "
           "a document or a file. Use it whenever the user asks to see something (a picture, a render, a plot, a "
           "screenshot, a diagram, a report, a preview) and for results that are better looked at than read in the chat. "
           "Give EITHER `path`, a file in the project (PNG, JPEG, GIF, WebP or SVG image; .html page; .md document; any "
           "text file), OR `content` together with `type`: \"html\" (one complete, self-contained page: styles and "
           "scripts inline; it has no network access, only <img> tags that point to image files of the project keep "
           "working), \"markdown\", \"svg\", \"code\" or \"text\". Images can only be given by `path`. The file is copied "
           "when you call the tool: to show a changed file or a new revision, call it again with the `id` you got back, "
           "which adds a version instead of a new artifact. The user sees the artifact at once, so do not repeat its "
           "content in your reply.";
  }
  Json parameters() const override {
    return schema::object(
        {{"title", schema::prop("string", "Short title shown to the user")},
         {"path", schema::prop("string", "File to show, absolute or relative to the project root")},
         {"content", schema::prop("string", "The content itself, instead of a path")},
         {"type", Json::object()
                      .set("type", "string")
                      .set("enum", Json::array().push("html").push("markdown").push("svg").push("code").push("text").push("image"))
                      .set("description", "Kind of content. Required with `content`; with `path` it is taken from the file")},
         {"language", schema::prop("string", "For type \"code\": the language, e.g. \"python\"")},
         {"id", schema::prop("string", "Id of an artifact you published before, to replace it with a new version")}},
        {"title"});
  }
  std::string summarize(const Json& args, const ToolContext&) const override {
    const std::string title = str::trim(args["title"].asString());
    if (!title.empty()) return title;
    return stringArg(args, {"path", "filePath", "file_path"}, false);
  }

  ToolResult execute(const Json& args, ToolContext& ctx) override {
    const std::string pathArg = str::trim(stringArg(args, {"path", "filePath", "file_path", "file"}, false));
    const bool hasContent = args["content"].isString() && !args["content"].asString().empty();
    if (pathArg.empty() && !hasContent) throw ToolError("give either 'path' (a file to show) or 'content' with a 'type'");
    if (!pathArg.empty() && hasContent) throw ToolError("give either 'path' or 'content', not both");

    std::string id = str::trim(args["id"].asString());
    if (!id.empty() && !ArtifactStore::validId(id)) throw ToolError("invalid artifact id '" + id + "'");
    ArtifactVersion version;
    version.type = normalizeType(args["type"].asString());
    version.language = str::trim(args["language"].asString());
    version.title = str::trim(args["title"].asString());
    if (!id.empty()) {
      const auto previous = store_.read(id, 0);
      if (!previous) throw ToolError("there is no artifact '" + id + "' in this session; leave 'id' out to create a new one");
      // A new version is the same thing again unless the model says otherwise.
      if (version.title.empty()) version.title = previous->info.title;
      if (version.type.empty() && previous->info.type != "image") version.type = previous->info.type;
      if (version.language.empty()) version.language = previous->info.language;
    }
    std::string content;
    fs::path baseDir = ctx.root;

    if (!pathArg.empty()) {
      const fs::path path = resolvePath(ctx, pathArg);
      const std::string shown = fsutil::displayPath(ctx.root, path);
      // In sandbox mode commands see the project directory and nothing else of this machine,
      // so a file they wrote elsewhere (/tmp, say) does not exist here. Say so, or the model
      // will try the same path again.
      const bool elsewhere = ctx.runner && !fsutil::isWithin(ctx.root, path);
      const char* const hint = " (commands run in a sandbox that shares only the project directory: write the file inside the project and show that)";
      try {
        authorizePath(ctx, "read", path, "Show " + shown + " to the user");
      } catch (const PermissionDenied& e) {
        if (!elsewhere) throw;
        throw PermissionDenied(std::string(e.what()) + hint);
      }
      std::error_code ec;
      if (!fs::exists(path, ec)) throw ToolError("file not found: " + shown + (elsewhere ? hint : ""));
      if (!fs::is_regular_file(path, ec)) throw ToolError(shown + " is not a regular file");
      const auto size = fs::file_size(path, ec);
      const std::string ext = lowerExtension(path);
      const bool image = !imageMimeType(path).empty();
      if (!ec && size > (image ? kMaxImageBytes : kMaxTextBytes))
        throw ToolError(shown + " is too large to show (" + humanSize(size) + ")");
      content = fsutil::readFile(path, kMaxImageBytes);
      version.source = shown;
      baseDir = path.parent_path();
      if (version.title.empty()) version.title = path.filename().string();
      if (image) {
        version.mime = imageMimeFromBytes(content);
        if (version.mime.empty()) throw ToolError(shown + " is not a valid PNG, JPEG, GIF or WebP image");
        version.type = "image";
      } else if (version.type == "image") {
        throw ToolError(shown + " is not an image file (PNG, JPEG, GIF, WebP or SVG)");
      } else if (fsutil::looksBinary(content)) {
        throw ToolError(shown + " looks like a binary file; only images and text files can be shown");
      } else if (ext == ".svg") {
        version.type = "svg";
      } else if (ext == ".html" || ext == ".htm") {
        version.type = "html";
      } else if (ext == ".md" || ext == ".markdown") {
        version.type = "markdown";
      } else if (version.type != "text" && version.type != "markdown" && version.type != "html" && version.type != "svg") {
        version.type = (ext.empty() || ext == ".txt" || ext == ".log") ? "text" : "code";
        if (version.language.empty() && ext.size() > 1) version.language = ext.substr(1);
      }
    } else {
      content = args["content"].asString();
      if (content.size() > kMaxTextBytes) throw ToolError("content is too large (" + humanSize(content.size()) + ")");
      const std::string head = str::trim(std::string_view(content).substr(0, 512));
      if (version.type.empty()) {
        // Lenient: models leave the type out more often than they get it wrong.
        if (startsWithNoCase(head, "<!doctype html") || startsWithNoCase(head, "<html")) version.type = "html";
        else if (startsWithNoCase(head, "<svg") || (startsWithNoCase(head, "<?xml") && content.find("<svg") != std::string::npos)) version.type = "svg";
        else version.type = "markdown";
      }
      if (version.type == "image")
        throw ToolError("images are shown by 'path': write the image to a file in the project and pass its path "
                        "(or use type \"svg\" with the SVG source as content)");
      if (version.title.empty()) throw ToolError("missing required string parameter 'title'");
    }
    static const char* kTypes[] = {"image", "html", "markdown", "svg", "code", "text"};
    if (std::find(std::begin(kTypes), std::end(kTypes), version.type) == std::end(kTypes))
      throw ToolError("unknown type '" + version.type + "'; use html, markdown, svg, code or text");
    if (version.type == "svg" && content.find("<svg") == std::string::npos) throw ToolError("the content is not an SVG document (no <svg> element)");

    std::string note;
    if (version.type == "html") {
      std::vector<std::string> blocked;
      auto allowed = [&](const fs::path& file) {
        try {
          authorizePath(ctx, "read", file, "Show " + fsutil::displayPath(ctx.root, file) + " to the user");
          return true;
        } catch (const PermissionDenied&) {
          return false;
        }
      };
      content = inlineLocalImages(content, baseDir, ctx.root, allowed, blocked);
      if (!blocked.empty()) {
        std::string names;
        for (std::size_t i = 0; i < blocked.size() && i < 6; ++i) names += (i ? ", " : "") + utf8::truncate(blocked[i], 80);
        if (blocked.size() > 6) names += ", …";
        note = "\nWarning: the page refers to " + std::to_string(blocked.size()) + (blocked.size() == 1 ? " resource" : " resources") +
               " that will NOT load (" + names + "). Artifact pages have no network or file access: put scripts and styles "
               "inline, and publish a new version with the same id.";
      }
    }
    if (version.type != "image") {
      content = utf8::sanitize(content);
      if (version.mime.empty()) version.mime = mimeFor(version.type);
    }

    Artifact artifact;
    try {
      artifact = store_.publish(id, version, content);
    } catch (const std::exception& e) {
      throw ToolError(std::string("could not publish the artifact: ") + e.what());
    }
    const ArtifactVersion& saved = artifact.versions.back();
    ToolResult result;
    result.title = saved.title + " · " + saved.type;
    result.output = "The user now sees \"" + saved.title + "\" (" + saved.type + ", " + humanSize(saved.bytes) + ") as artifact " +
                    artifact.id + ", version " + std::to_string(saved.version) + ". To replace it with a new version, call this tool " +
                    "again with \"id\": \"" + artifact.id + "\"." + note;
    result.meta = Json::object().set(
        "artifact", Json::object().set("id", artifact.id).set("version", saved.version).set("type", saved.type).set("title", saved.title));
    return result;
  }

 private:
  ArtifactStore& store_;
};

}  // namespace

Json ArtifactVersion::toJson() const {
  Json j = Json::object();
  j.set("version", version).set("type", type).set("title", title).set("mime", mime).set("created", createdMs);
  j.set("bytes", static_cast<std::int64_t>(bytes));
  if (!language.empty()) j.set("language", language);
  if (!source.empty()) j.set("source", source);
  return j;
}

Json Artifact::toJson() const {
  Json list = Json::array();
  for (const auto& v : versions) list.push(v.toJson());
  return Json::object().set("id", id).set("versions", std::move(list));
}

bool ArtifactStore::validId(std::string_view id) {
  if (id.empty() || id.size() > 32) return false;
  return std::all_of(id.begin(), id.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; });
}

fs::path ArtifactStore::sessionDir() const { return dir_ / sessionId_; }

void ArtifactStore::setOnPublish(std::function<void(const Artifact&)> callback) {
  std::lock_guard lock(mutex_);
  onPublish_ = std::move(callback);
}

void ArtifactStore::open(const std::string& sessionId, bool persistent) {
  std::lock_guard lock(mutex_);
  sessionId_ = sessionId;
  persistent_ = persistent;
  memory_.clear();
  artifacts_.clear();
  if (!persistent) return;  // such a session has nothing on disk
  try {
    const fs::path index = sessionDir() / "index.json";
    std::error_code ec;
    if (!fs::exists(index, ec)) return;
    const Json j = Json::parse(fsutil::readFile(index, 4u << 20));
    for (const auto& a : j["artifacts"].items()) {
      Artifact artifact;
      artifact.id = a["id"].asString();
      if (!validId(artifact.id)) continue;
      for (const auto& v : a["versions"].items()) {
        ArtifactVersion version;
        version.version = static_cast<int>(v["version"].asInt());
        version.type = v["type"].asString();
        version.title = v["title"].asString();
        version.mime = v["mime"].asString();
        version.language = v["language"].asString();
        version.source = v["source"].asString();
        version.createdMs = v["created"].asInt();
        version.bytes = static_cast<std::size_t>(v["bytes"].asInt());
        if (version.version > 0) artifact.versions.push_back(std::move(version));
      }
      if (!artifact.versions.empty()) artifacts_.push_back(std::move(artifact));
    }
  } catch (const std::exception&) {
    artifacts_.clear();  // an unreadable index only loses the list, never a session
  }
}

void ArtifactStore::setPersistent(bool persistent) {
  std::lock_guard lock(mutex_);
  if (persistent == persistent_ || sessionId_.empty()) {
    persistent_ = persistent;
    return;
  }
  if (!persistent) {
    std::map<std::string, std::string> loaded;
    for (const auto& a : artifacts_)
      for (const auto& v : a.versions) {
        const std::string name = a.id + "." + std::to_string(v.version);
        loaded[name] = fsutil::readFile(sessionDir() / name, 128u << 20);
      }
    std::error_code ec;
    fs::remove_all(sessionDir(), ec);
    if (ec) throw std::runtime_error("could not remove the saved artifacts in " + sessionDir().string());
    memory_ = std::move(loaded);
    persistent_ = false;
    return;
  }
  if (!artifacts_.empty()) {
    std::error_code ec;
    fs::create_directories(sessionDir(), ec);
    ::chmod(dir_.c_str(), 0700);
    ::chmod(sessionDir().c_str(), 0700);
    for (const auto& [name, content] : memory_) fsutil::writeFileAtomic(sessionDir() / name, content, 0600);
    saveIndex();
  }
  memory_.clear();
  persistent_ = true;
}

void ArtifactStore::saveIndex() const {
  Json list = Json::array();
  for (const auto& a : artifacts_) list.push(a.toJson());
  fsutil::writeFileAtomic(sessionDir() / "index.json", Json::object().set("version", 1).set("artifacts", std::move(list)).dump(1), 0600);
}

Artifact ArtifactStore::publish(const std::string& id, ArtifactVersion version, const std::string& content) {
  Artifact copy;
  std::function<void(const Artifact&)> callback;
  {
    std::lock_guard lock(mutex_);
    if (sessionId_.empty()) throw std::runtime_error("no session is open");
    Artifact* target = nullptr;
    for (auto& a : artifacts_)
      if (a.id == id) target = &a;
    if (!id.empty() && !target) throw std::runtime_error("unknown artifact '" + id + "'");
    std::string newId = id;
    if (!target) {
      for (std::size_t n = artifacts_.size() + 1;; ++n) {
        newId = "a" + std::to_string(n);
        if (std::none_of(artifacts_.begin(), artifacts_.end(), [&](const Artifact& a) { return a.id == newId; })) break;
      }
    }
    version.version = target ? target->versions.back().version + 1 : 1;
    version.createdMs = nowMs();
    version.bytes = content.size();
    if (version.title.empty()) version.title = target ? target->versions.back().title : std::string("Untitled");

    const std::string name = newId + "." + std::to_string(version.version);
    if (persistent_) {
      std::error_code ec;
      fs::create_directories(sessionDir(), ec);
      ::chmod(dir_.c_str(), 0700);
      ::chmod(sessionDir().c_str(), 0700);
      fsutil::writeFileAtomic(sessionDir() / name, content, 0600);
    } else {
      memory_[name] = content;
    }
    if (!target) {
      artifacts_.push_back(Artifact{newId, {}});
      target = &artifacts_.back();
    }
    target->versions.push_back(std::move(version));
    if (persistent_) saveIndex();
    copy = *target;
    callback = onPublish_;
  }
  if (callback) callback(copy);
  return copy;
}

std::vector<Artifact> ArtifactStore::list() const {
  std::lock_guard lock(mutex_);
  return artifacts_;
}

std::optional<ArtifactContent> ArtifactStore::read(const std::string& id, int version) const {
  std::lock_guard lock(mutex_);
  for (const auto& a : artifacts_) {
    if (a.id != id) continue;
    for (const auto& v : a.versions) {
      if (version != 0 ? v.version != version : &v != &a.versions.back()) continue;
      const std::string name = a.id + "." + std::to_string(v.version);
      if (!persistent_) {
        const auto it = memory_.find(name);
        if (it == memory_.end()) return std::nullopt;
        return ArtifactContent{v, it->second};
      }
      try {
        return ArtifactContent{v, fsutil::readFile(sessionDir() / name, 128u << 20)};
      } catch (const std::exception&) {
        return std::nullopt;
      }
    }
  }
  return std::nullopt;
}

void ArtifactStore::removeSession(const std::string& sessionId) const {
  if (sessionId.empty() || sessionId.find('/') != std::string::npos || sessionId[0] == '.') return;
  std::error_code ec;
  fs::remove_all(dir_ / sessionId, ec);
}

std::string inlineLocalImages(const std::string& html, const fs::path& baseDir, const fs::path& root,
                              const std::function<bool(const fs::path&)>& allowed, std::vector<std::string>& blocked) {
  std::string out;
  out.reserve(html.size());
  std::size_t copied = 0, pos = 0, inlined = 0;
  auto tagIs = [&](std::size_t at, std::string_view name) {
    if (!startsWithNoCase(std::string_view(html).substr(at + 1), name)) return false;
    const std::size_t after = at + 1 + name.size();
    return after >= html.size() || std::isspace(static_cast<unsigned char>(html[after])) || html[after] == '>' || html[after] == '/';
  };
  auto block = [&](std::string_view url) {
    const std::string u(url);
    if (std::find(blocked.begin(), blocked.end(), u) == blocked.end()) blocked.push_back(u);
  };
  while ((pos = html.find('<', pos)) != std::string::npos) {
    if (html.compare(pos, 4, "<!--") == 0) {
      const auto end = html.find("-->", pos + 4);
      pos = end == std::string::npos ? html.size() : end + 3;
      continue;
    }
    const bool img = tagIs(pos, "img");
    const bool script = tagIs(pos, "script");
    const bool style = tagIs(pos, "style");
    const bool link = tagIs(pos, "link");
    const bool media = tagIs(pos, "source") || tagIs(pos, "video") || tagIs(pos, "audio") || tagIs(pos, "iframe") || tagIs(pos, "embed");
    if (!img && !script && !style && !link && !media) {
      ++pos;
      continue;
    }
    std::size_t cursor = pos + 1;
    while (cursor < html.size() && std::isalnum(static_cast<unsigned char>(html[cursor]))) ++cursor;
    const std::vector<HtmlAttr> attrs = parseAttributes(html, cursor);
    for (const auto& attr : attrs) {
      const std::string_view value = std::string_view(html).substr(attr.begin, attr.end - attr.begin);
      const std::string url = str::trim(value);
      if (url.empty() || url[0] == '#' || startsWithNoCase(url, "data:") || startsWithNoCase(url, "blob:")) continue;
      if (link && attr.name == "href") {
        block(url);
      } else if ((script || media) && attr.name == "src") {
        block(url);
      } else if (img && attr.name == "src") {
        if (isRemoteUrl(url)) {
          block(url);
          continue;
        }
        const std::string file = percentDecode(url.substr(0, url.find_first_of("?#")));
        if (file.empty()) continue;
        const fs::path path = fsutil::normalize(file[0] == '/' ? root / file.substr(1) : baseDir / file);
        std::error_code ec;
        std::string mime = imageMimeType(path);
        if (mime.empty() && lowerExtension(path) == ".svg") mime = "image/svg+xml";
        if (mime.empty() || !fsutil::isWithin(root, path) || !fs::is_regular_file(path, ec) || fs::file_size(path, ec) > kMaxImageBytes ||
            !allowed(path)) {
          block(url);
          continue;
        }
        std::string bytes;
        try {
          bytes = fsutil::readFile(path, kMaxImageBytes);
        } catch (const std::exception&) {
          block(url);
          continue;
        }
        if (inlined + bytes.size() > kMaxInlinedBytes) {
          block(url);
          continue;
        }
        inlined += bytes.size();
        out.append(html, copied, attr.begin - copied);
        out += "data:" + mime + ";base64," + base64Encode(bytes);
        copied = attr.end;
      }
    }
    pos = cursor;
    // Markup inside scripts and styles is text, not tags.
    if (script || style) {
      const char* close = script ? "</script" : "</style";
      std::size_t end = pos;
      for (;; ++end) {
        end = html.find('<', end);
        if (end == std::string::npos || startsWithNoCase(std::string_view(html).substr(end), close)) break;
      }
      pos = end == std::string::npos ? html.size() : end;
    }
  }
  out.append(html, copied, std::string::npos);
  return out;
}

std::unique_ptr<Tool> makeArtifactTool(ArtifactStore& store) { return std::make_unique<ArtifactTool>(store); }

}  // namespace hermit::remote
