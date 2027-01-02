// Remote control: hermit as a web application instead of a terminal UI.
// `hermit remote` serves one page; every browser that opens it sees and
// drives the same session. State changes reach the browsers as server-sent
// events, commands come back as small JSON requests.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#include "app/engine.hpp"
#include "net/server.hpp"
#include "remote/artifacts.hpp"

namespace hermit::remote {

struct RemoteOptions {
  std::string resumeSessionId;  // open this session
  bool continueLast = false;    // open the most recent session
  std::string initialPrompt;    // submit immediately
  std::string model;            // "provider/model" override
  std::string agent;
  std::optional<std::string> bind;  // overrides config "remote.bind"
  std::optional<int> port;          // overrides config "remote.port"
  bool noAuth = false;              // overrides config "remote.auth"
  bool incognito = false;           // start with a session that is not saved
};

class RemoteApp : private PermissionPrompter {
 public:
  RemoteApp(Engine& engine, RemoteOptions options);
  ~RemoteApp() override;
  RemoteApp(const RemoteApp&) = delete;
  RemoteApp& operator=(const RemoteApp&) = delete;

  // Listens, prints where, and serves until `stop` is cancelled. Returns the exit code.
  int serve(const CancelToken& stop);

  // Answers one HTTP request. serve() routes every request here; tests call it directly.
  void handle(const ServerRequest& request, ServerResponse& response);

  const std::string& token() const { return token_; }
  bool authRequired() const { return auth_; }
  // Nothing running and nothing queued.
  bool idle() const;

 private:
  // One entry of the conversation as the browsers show it.
  struct Item {
    std::int64_t id = 0;
    std::string kind;  // user | assistant | reasoning | tool | info | error | footer
    std::string text;
    std::string agent;  // user and footer: which agent, for the tint
    // tool
    std::string callId, tool, title, status, output, diff;  // status: running | done | failed
    Json artifact;  // what an artifact call published: {id, version, type, title}
    std::vector<std::pair<std::string, std::string>> images;  // blob id, label

    Json toJson() const;
  };
  struct Blob {
    std::string mime;
    std::string bytes;
  };
  struct Job {
    enum class Kind { Prompt, Compact } kind = Kind::Prompt;
    std::int64_t id = 0;
    std::string text;
    std::vector<ImagePart> images;
  };
  struct PendingPermission {
    std::int64_t id = 0;
    PermissionRequest request;
    std::optional<Reply> reply;
  };
  struct Subscriber {
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<std::string> queue;
    std::size_t bytes = 0;
    bool closed = false;
  };
  class Listener;
  friend class Listener;

  // --- worker thread
  void workerLoop();
  void finishJob(const Job& job, const AgentOutcome& outcome);
  std::vector<UserInput> takeQueued();
  bool sendNowWanted();
  Reply ask(const PermissionRequest& request) override;

  // --- conversation (mutex_ held)
  Item& addItem(Item item);
  void itemChanged(const Item& item);
  void appendStream(const std::string& kind, std::string_view text);
  void setStatus(const std::string& status);
  void loadItemsFromSession();
  std::vector<std::pair<std::string, std::string>> storeImages(const std::vector<ImagePart>& images);
  void openSessionLocked(Session session, bool initial = false);

  // --- state for the browsers (mutex_ held)
  Json stateJson() const;
  Json configJson() const;
  Json snapshotJson() const;
  Json modelsJson() const;
  void emit(const Json& event);
  void emitState();
  void emitConfig();
  void emitSnapshot();
  void toast(const std::string& text, const std::string& level = "info");
  std::shared_ptr<Subscriber> subscribe();
  void unsubscribe(const std::shared_ptr<Subscriber>& subscriber);

  // --- helpers (mutex_ held)
  bool idleLocked() const { return !busy_ && queue_.empty(); }
  const std::string& agentName() const;
  ModelRef effectiveModel() const;
  void pickInitialModel();
  void fetchModels();
  void saveState();

  // --- HTTP
  bool authorized(const ServerRequest& request) const;
  bool hostAllowed(const ServerRequest& request) const;
  void serveEvents(const ServerRequest& request, ServerResponse& response);
  void serveApiGet(const ServerRequest& request, ServerResponse& response);
  void serveApiPost(const ServerRequest& request, ServerResponse& response);
  void serveArtifact(const ServerRequest& request, ServerResponse& response, const std::string& rest);
  void serveProjectImage(const ServerRequest& request, ServerResponse& response);
  std::vector<std::string> matchFiles(const std::string& needle);
  std::string exportMarkdown() const;

  Engine& engine_;
  RemoteOptions options_;
  ArtifactStore artifacts_;
  std::string token_;
  bool auth_ = true;
  std::string cookieName_ = "hermit_token";

  mutable std::mutex mutex_;
  std::condition_variable wake_;        // worker: a job arrived or shutdown
  std::condition_variable permission_;  // worker: a permission was answered
  bool stopping_ = false;

  Session session_;  // owned by the worker thread while busy_, otherwise guarded by mutex_
  std::string sessionId_, title_;
  std::vector<Item> items_;
  std::int64_t nextId_ = 1;
  std::map<std::string, std::shared_ptr<Blob>> blobs_;
  Usage usage_;
  ModelRef model_;
  std::size_t agentIndex_ = 0;
  std::vector<std::string> history_;       // what the browsers recall with the arrow keys
  std::vector<std::string> savedHistory_;  // what is saved of it: without incognito prompts
  // Incognito mode, as in the terminal UI: the open session (Session::incognito),
  // its artifacts and the prompts typed in it are not kept on disk.
  bool incognito_ = false;

  bool busy_ = false;
  bool compacting_ = false;
  std::string status_;
  CancelToken cancel_;
  std::int64_t runStartMs_ = 0;
  std::int64_t genTokens_ = 0, genMs_ = 0;
  std::deque<Job> queue_;
  // The model is to read the queued prompts now, not after the command it is
  // waiting for (that one moves to the background). Until they are taken.
  bool sendNow_ = false;
  std::vector<std::shared_ptr<PendingPermission>> permissions_;

  std::map<std::string, std::vector<std::string>> discovered_;  // provider -> model ids
  std::map<std::string, std::string> discoveryErrors_;
  int fetching_ = 0;
  std::vector<std::thread> background_;
  CancelToken shutdown_;

  // Subscribers have their own lock so that MCP status changes, which arrive on
  // MCP threads, never wait for mutex_. Lock order: mutex_ before subscribersMutex_.
  mutable std::mutex subscribersMutex_;
  std::vector<std::shared_ptr<Subscriber>> subscribers_;

  std::mutex filesMutex_;
  std::vector<std::string> fileIndex_;
  std::int64_t fileIndexAt_ = 0;

  std::unique_ptr<Listener> listener_;
  std::thread worker_;
};

// Addresses a browser on another machine can use to reach a server bound to `bind`.
std::vector<std::string> reachableAddresses(const std::string& bind);

}  // namespace hermit::remote
