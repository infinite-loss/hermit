// The interactive application: owns the terminal, routes input, draws the
// views and mediates between the UI thread and the agent worker thread.
#pragma once

#include <atomic>
#include <algorithm>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#include "app/engine.hpp"
#include "tui/dialogs.hpp"
#include "tui/editor.hpp"
#include "tui/input.hpp"
#include "tui/screen.hpp"
#include "tui/terminal.hpp"
#include "tui/theme.hpp"
#include "tui/transcript.hpp"

namespace hermit::tui {

struct AppOptions {
  std::string resumeSessionId;  // open this session
  bool continueLast = false;    // open the most recent session
  std::string initialPrompt;    // submit immediately
  std::string model;            // "provider/model" override
  std::string agent;
  bool incognito = false;       // start with a session that is not saved
};

class App : private PermissionPrompter {
 public:
  App(Engine& engine, AppOptions options);
  ~App() override;

  int run();

 private:
  // A user-invocable action (Command pattern); reachable by slash command,
  // leader key and the command palette.
  struct Command {
    std::string name;         // "/name"
    std::string description;
    char32_t leaderKey = 0;   // ctrl+x <key>
    bool needsIdle = false;   // not while the agent is working
    std::function<void()> action;
    std::vector<std::string> aliases = {};  // other names that run it ("/quit")
    bool matches(std::string_view n) const {
      return n == name || std::find(aliases.begin(), aliases.end(), n) != aliases.end();
    }
  };
  struct PendingPermission {
    PermissionRequest request;
    std::promise<Reply> promise;
    int selected = 0;
  };
  struct Completion {
    enum class Kind { None, Command, File } kind = Kind::None;
    std::vector<SelectItem> items;
    std::size_t selected = 0;
    std::size_t tokenStart = 0;  // code point offset of the token being completed
  };
  class Listener;
  friend class Listener;

  // --- threading
  void post(std::function<void()> fn);  // run fn on the UI thread
  void processEvents();
  Reply ask(const PermissionRequest& request) override;  // worker thread

  // --- input
  void handleKey(const KeyEvent& key);
  bool handlePermissionKey(const KeyEvent& key);
  void submit();
  void runSlashCommand(const std::string& line);
  void runCommand(const Command& command);
  void updateCompletion();
  void acceptCompletion();
  void cycleAgent(int delta);

  // --- agent events (UI thread)
  void appendStream(Block::Kind kind, const std::string& text);
  void toolStarted(const ToolCall& call, const std::string& summary);
  void toolEnded(const ToolCall& call, const ToolResult& result);

  // --- actions
  void registerCommands();
  void startRun(const std::string& text);
  void finishRun(const AgentOutcome& outcome);
  void startNextQueued(const AgentOutcome& outcome);
  void addUserBlock(const std::string& text);
  std::vector<UserInput> takeQueued();
  bool sendNowWanted();
  void sendQueuedNow();
  void interrupt();
  void newSession();
  void openSession(const std::string& id);
  void openModelDialog();
  void openSessionDialog();
  void openThemeDialog();
  void openAgentDialog();
  void openPalette();
  void openPermissionsDialog();
  void openMcpDialog();
  void openJobsDialog();
  void onMcpChanged();
  void startConnect();
  void compact();
  void toggleIncognito();
  void exportTranscript();
  void reloadConfig();
  void fetchModels();
  std::vector<SelectItem> modelItems() const;
  void pickInitialModel();
  void setModel(const ModelRef& ref);
  void toast(const std::string& message, Color color = Color());
  void saveState();
  const std::string& agentName() const;
  ModelRef effectiveModel() const;

  // --- drawing
  void draw();
  void drawHome(int x, int y, int w, int bottomH);
  std::vector<Line> permissionLines(int w) const;
  void drawHeader();
  int promptHeight() const;
  int promptWidth() const;
  void drawPrompt(int x, int y, int w);
  int permissionHeight(int w) const;
  void drawPermission(int x, int y, int w);
  void drawCompletion(int x, int bottom, int w);
  void drawFooter();
  void drawToast();

  Engine& engine_;
  AppOptions options_;
  Terminal term_;
  Screen screen_;
  InputDecoder decoder_;
  const Theme* theme_;
  std::string themeBeforePreview_;

  PromptEditor editor_;
  Transcript transcript_;
  Completion completion_;
  std::vector<Command> commands_;
  std::vector<std::unique_ptr<Dialog>> dialogs_;
  SelectDialog* modelDialog_ = nullptr;

  Session session_;
  // Incognito mode: the session is not kept on disk (Session::incognito), nor
  // are the prompts typed in it. It stays on for new sessions until it is
  // switched off or a saved session is opened.
  bool incognito_ = false;
  std::vector<std::string> savedHistory_;  // the prompt history as it is saved: without incognito prompts
  std::string title_;
  Usage usage_;
  ModelRef model_;
  std::size_t agentIndex_ = 0;
  std::map<std::string, std::vector<std::string>> discovered_;  // provider -> model ids
  std::map<std::string, std::string> discoveryErrors_;
  bool fetchingModels_ = false;
  std::vector<std::string> mcpReported_;  // failures already shown
  std::vector<std::string> fileIndex_;
  bool fileIndexBuilt_ = false;

  // run state (UI thread)
  bool busy_ = false;
  bool compacting_ = false;
  CancelToken cancel_;
  std::int64_t runStartMs_ = 0;
  std::int64_t genTokens_ = 0, genMs_ = 0;  // output tokens and streaming time of the current run
  std::string status_;
  // Prompts typed while the agent works. The run takes them between its steps
  // (on the worker thread), hence the lock.
  std::mutex queuedMutex_;
  std::deque<std::string> queued_;
  // Enter on the empty prompt: the model is to read what is queued now, not
  // after the command it is waiting for (that one moves to the background).
  bool sendNow_ = false;
  std::thread worker_;
  std::vector<std::thread> background_;
  CancelToken shutdown_;
  std::unique_ptr<Listener> listener_;

  std::deque<std::shared_ptr<PendingPermission>> permissions_;
  // 0: reasoning and tool calls folded into summary lines, 1: shown, 2: shown with full tool output.
  int detailLevel_ = 0;
  bool showThinking_ = true;
  bool leader_ = false;
  std::int64_t escArmedAt_ = 0;
  std::string toast_;
  Color toastColor_;
  std::int64_t toastUntil_ = 0;
  int spinner_ = 0;
  bool quit_ = false;

  std::mutex queueMutex_;
  std::deque<std::function<void()>> queue_;
};

}  // namespace hermit::tui
