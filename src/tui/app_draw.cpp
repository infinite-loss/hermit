// Rendering for App: home view, session view, prompt, permission request,
// completion popup, footer and toasts.
#include <algorithm>

#include "tui/app.hpp"
#include "tui/text.hpp"

namespace hermit::tui {

namespace {

const char* kLogo[] = {
    "█ █ █▀▀ █▀█ █▀▄▀█ █ ▀█▀",
    "█▀█ ██▄ █▀▄ █ ▀ █ █  █ ",
};

std::string formatTokens(std::int64_t n) {
  char buf[32];
  if (n >= 1000000) std::snprintf(buf, sizeof buf, "%.1fM", static_cast<double>(n) / 1e6);
  else if (n >= 1000) std::snprintf(buf, sizeof buf, "%.1fK", static_cast<double>(n) / 1e3);
  else std::snprintf(buf, sizeof buf, "%lld", static_cast<long long>(n));
  return buf;
}

std::string shortPath(const fs::path& path) {
  const std::string home = fsutil::homeDir().string();
  std::string p = path.string();
  if (home.size() > 1 && p.rfind(home, 0) == 0) p = "~" + p.substr(home.size());
  return p;
}

constexpr int kMaxPromptRows = 8;

}  // namespace

int App::promptWidth() const {
  const int w = screen_.width() - 4;
  return std::max(20, transcript_.empty() ? std::min(w, 78) : w);
}

int App::promptHeight() const {
  const auto rows = static_cast<int>(editor_.layout(promptWidth() - 4).rows.size());
  return std::clamp(rows, 1, kMaxPromptRows) + 4;
}

void App::draw() {
  const int W = screen_.width(), H = screen_.height();
  screen_.clear(theme_->base());
  if (W < 30 || H < 10) {
    screen_.put(0, 0, "Terminal too small", fgStyle(theme_->warning));
    term_.write(screen_.flush(term_.truecolor()));
    return;
  }
  const bool home = transcript_.empty();
  const int pw = promptWidth();
  const int px = home ? (W - pw) / 2 : 2;
  const int bottomH = permissions_.empty() ? promptHeight() : permissionHeight(pw);
  int promptY;
  if (home) {
    const int total = 2 + 2 + bottomH + 4;  // logo, gap, prompt, hints
    const int top = std::max(1, (H - 1 - total) / 2);
    promptY = top + 4;
    drawHome(px, top, pw, bottomH);
  } else {
    promptY = H - 2 - bottomH;
    drawHeader();
    RenderOptions opt;
    opt.details = detailLevel_ == 2;
    opt.collapseActivity = detailLevel_ == 0;
    opt.thinking = showThinking_;
    opt.spinnerFrame = static_cast<int>(nowMs() / 80);
    transcript_.render(screen_, *theme_, 2, 1, W - 5, std::max(1, promptY - 1), opt);
  }
  if (permissions_.empty()) {
    drawPrompt(px, promptY, pw);
    drawCompletion(px, promptY, pw);
  } else {
    drawPermission(px, promptY, pw);
  }
  drawFooter();
  if (!dialogs_.empty()) {
    screen_.dim();
    dialogs_.back()->render(screen_, *theme_);
  }
  drawToast();
  term_.write(screen_.flush(term_.truecolor()));
}

void App::drawHome(int x, int y, int w, int bottomH) {
  const int W = screen_.width();
  const int logoW = utf8::width(kLogo[0]);
  for (int i = 0; i < 2; ++i) screen_.put((W - logoW) / 2, y + i, kLogo[i], fgStyle(i == 0 ? theme_->text : theme_->textMuted));

  int hy = y + 4 + bottomH + 1;
  auto hint = [&](const std::vector<std::pair<std::string, std::string>>& parts) {
    int total = 0;
    for (const auto& [key, label] : parts) total += utf8::width(key) + 1 + utf8::width(label) + 3;
    int cx = x + std::max(0, (w - (total - 3)) / 2);
    for (const auto& [key, label] : parts) {
      cx = screen_.put(cx, hy, key, fgStyle(theme_->text).withBold());
      cx = screen_.put(cx + 1, hy, label, fgStyle(theme_->textMuted)) + 3;
    }
    ++hy;
  };
  if (engine_.config().providers.empty()) {
    const std::string msg = "No endpoint configured. Type /connect to add an OpenAI-compatible API.";
    screen_.put(x + std::max(0, (w - utf8::width(msg)) / 2), hy++, msg, fgStyle(theme_->warning), w);
    ++hy;
  }
  hint({{"/connect", "endpoint"}, {"/models", "model"}, {"/sessions", "history"}});
  hint({{"tab", "agents"}, {"ctrl+p", "commands"}, {"@", "files"}});
}

void App::drawHeader() {
  const int W = screen_.width();
  screen_.fill(0, 0, W, 1, Style{theme_->text, theme_->panel});
  std::string right;
  const ModelRef model = effectiveModel();
  if (usage_.totalTokens > 0) {
    right = formatTokens(usage_.totalTokens) + " tokens";
    if (const ProviderConfig* p = engine_.config().findProvider(model.provider))
      if (const ModelConfig* m = p->findModel(model.model); m && m->contextWindow > 0)
        right += " · " + std::to_string(usage_.totalTokens * 100 / m->contextWindow) + "%";
  }
  if (const SandboxConfig& sb = engine_.config().sandbox; sb.enabled)
    right = std::string(sb.network ? "⬡ sandbox+net" : "⬡ sandbox") + (right.empty() ? "" : "  ") + right;
  if (incognito_) right = std::string("◌ incognito") + (right.empty() ? "" : "  ") + right;
  const int rightW = utf8::width(right);
  int cx = screen_.put(2, 0, "# ", fgStyle(theme_->textMuted));
  screen_.put(cx, 0, utf8::truncate(title_.empty() ? "New session" : title_, std::max(8, W - rightW - 8)), fgStyle(theme_->text).withBold());
  if (rightW > 0) screen_.put(W - rightW - 2, 0, right, fgStyle(theme_->textMuted));
}

void App::drawPrompt(int x, int y, int w) {
  const int h = promptHeight();
  const Color tint = theme_->agentColor(agentIndex_);
  screen_.fill(x, y, w, h, Style{theme_->text, theme_->panel});
  for (int i = 0; i < h; ++i) screen_.put(x, y + i, "┃", fgStyle(tint));

  const int textW = w - 4;
  const auto lay = editor_.layout(textW);
  const auto rows = static_cast<int>(lay.rows.size());
  const int visible = std::clamp(rows, 1, kMaxPromptRows);
  const int cursorRow = static_cast<int>(lay.cursorRow);
  const int first = std::clamp(cursorRow - visible + 1, 0, std::max(0, rows - visible));
  if (editor_.empty()) {
    const char* placeholder = busy_ ? "Type to queue a follow-up…" : "Ask anything…  \"Explain how the build works\"";
    screen_.put(x + 2, y + 1, placeholder, fgStyle(theme_->textMuted), textW);
  } else {
    for (int i = 0; i < visible && first + i < rows; ++i)
      screen_.put(x + 2, y + 1 + i, editor_.rowText(lay.rows[static_cast<std::size_t>(first + i)]), fgStyle(theme_->text), textW);
  }
  if (dialogs_.empty()) screen_.setCursor(x + 2 + lay.cursorCol, y + 1 + cursorRow - first);

  // Agent and model line.
  const int infoY = y + h - 2;
  std::string agent = agentName();
  if (!agent.empty()) agent[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(agent[0])));
  int cx = screen_.put(x + 2, infoY, agent, fgStyle(tint).withBold());
  const ModelRef model = effectiveModel();
  if (model.valid()) {
    const ProviderConfig* provider = engine_.config().findProvider(model.provider);
    const ModelConfig* mc = provider ? provider->findModel(model.model) : nullptr;
    cx = screen_.put(cx + 2, infoY, utf8::truncate(mc ? mc->name : model.model, std::max(8, w - 30)), fgStyle(theme_->text));
    screen_.put(cx + 1, infoY, provider ? provider->name : model.provider, fgStyle(theme_->textMuted), x + w - cx - 2);
  } else {
    screen_.put(cx + 2, infoY, fetchingModels_ ? "looking for models…" : "no model selected · /models", fgStyle(theme_->warning), w - 20);
  }
}

std::vector<Line> App::permissionLines(int w) const {
  std::vector<Line> lines;
  if (permissions_.empty()) return lines;
  const PermissionRequest& req = permissions_.front()->request;
  const int innerW = w - 4;
  Line head("△ ", fgStyle(theme_->warning));
  head.add("Permission required", fgStyle(theme_->text).withBold());
  head.add("  " + req.permission, fgStyle(theme_->textMuted));
  lines.push_back(head);
  lines.emplace_back();
  for (auto& l : wrapText(str::sanitizeForDisplay(req.title), fgStyle(theme_->text), innerW)) lines.push_back(std::move(l));

  if (!req.detail.empty()) {
    lines.emplace_back();
    const auto detail = str::split(str::sanitizeForDisplay(req.detail), '\n');
    const std::size_t limit = static_cast<std::size_t>(std::max(4, screen_.height() / 2 - 8));
    std::size_t shown = 0;
    for (const auto& raw : detail) {
      if (raw.rfind("--- ", 0) == 0 || raw.rfind("+++ ", 0) == 0) continue;
      if (shown++ >= limit) {
        lines.emplace_back("… " + std::to_string(detail.size() - limit) + " more lines", fgStyle(theme_->textMuted));
        break;
      }
      Style s = fgStyle(theme_->text);
      Color bg = theme_->element;
      if (req.permission == "edit") {
        if (raw.rfind("@@", 0) == 0) s = fgStyle(theme_->info);
        else if (!raw.empty() && raw[0] == '+') s = fgStyle(theme_->diffAdded), bg = theme_->diffAddedBg;
        else if (!raw.empty() && raw[0] == '-') s = fgStyle(theme_->diffRemoved), bg = theme_->diffRemovedBg;
        else s = fgStyle(theme_->textMuted);
      }
      for (auto& l : wrapLine(Line((req.permission == "bash" && shown == 1 ? " $ " : " ") + raw, s), innerW, 3)) {
        l.bg = bg;
        lines.push_back(std::move(l));
      }
    }
  }
  return lines;
}

int App::permissionHeight(int w) const { return static_cast<int>(permissionLines(w).size()) + 4; }

void App::drawPermission(int x, int y, int w) {
  const auto lines = permissionLines(w);
  const int h = static_cast<int>(lines.size()) + 4;
  screen_.fill(x, y, w, h, Style{theme_->text, theme_->panel});
  for (int i = 0; i < h; ++i) screen_.put(x, y + i, "┃", fgStyle(theme_->warning));
  for (std::size_t i = 0; i < lines.size(); ++i) screen_.putLine(x + 2, y + 1 + static_cast<int>(i), w - 4, lines[i]);

  const int oy = y + h - 2;
  const char* labels[] = {"Allow once", "Allow always", "Reject"};
  int cx = x + 2;
  for (int i = 0; i < 3; ++i) {
    const bool active = permissions_.front()->selected == i;
    const Style s = active ? Style{theme_->background, theme_->warning}.withBold() : Style{theme_->text, theme_->element};
    cx = screen_.put(cx, oy, std::string(" ") + labels[i] + " ", s) + 2;
  }
  const std::string hint = "←/→ select · enter confirm · esc reject";
  if (cx + utf8::width(hint) + 2 < x + w) screen_.put(x + w - utf8::width(hint) - 2, oy, hint, fgStyle(theme_->textMuted));
}

void App::drawCompletion(int x, int bottom, int w) {
  if (completion_.kind == Completion::Kind::None || completion_.items.empty() || !dialogs_.empty()) return;
  const auto n = completion_.items.size();
  const std::size_t visible = std::min<std::size_t>(n, static_cast<std::size_t>(std::clamp(bottom - 1, 1, 8)));
  const std::size_t sel = std::min(completion_.selected, n - 1);
  const std::size_t first = sel >= visible ? sel - visible + 1 : 0;
  const int top = bottom - static_cast<int>(visible);
  for (std::size_t i = 0; i < visible; ++i) {
    const SelectItem& item = completion_.items[first + i];
    const int y = top + static_cast<int>(i);
    const bool active = first + i == sel;
    const Style rowStyle = active ? Style{theme_->background, theme_->primary} : Style{theme_->text, theme_->element};
    screen_.fill(x, y, w, 1, rowStyle);
    int cx = screen_.put(x + 2, y, utf8::truncate(item.label, w / 2), active ? rowStyle.withBold() : rowStyle, w - 4);
    if (!item.hint.empty())
      screen_.put(std::max(cx + 2, x + 18), y, item.hint, active ? rowStyle : Style{theme_->textMuted, theme_->element}, x + w - 2 - std::max(cx + 2, x + 18));
  }
}

void App::drawFooter() {
  const int W = screen_.width(), y = screen_.height() - 1;
  const Style muted = fgStyle(theme_->textMuted);
  int cx = 2;
  if (busy_) {
    cx = screen_.put(cx, y, spinnerFrame(static_cast<int>(nowMs() / 80)), fgStyle(theme_->primary));
    char elapsed[32];
    std::snprintf(elapsed, sizeof elapsed, "%llds", static_cast<long long>((nowMs() - runStartMs_) / 1000));
    cx = screen_.put(cx + 1, y, status_, fgStyle(theme_->text));
    cx = screen_.put(cx + 1, y, elapsed, muted);
    if (!permissions_.empty()) cx = screen_.put(cx + 2, y, "waiting for your approval", fgStyle(theme_->warning));
    else if (escArmedAt_ != 0) cx = screen_.put(cx + 2, y, "esc again to interrupt", fgStyle(theme_->warning));
    else cx = screen_.put(cx + 2, y, "esc interrupt", muted);
    std::size_t queued = 0;
    bool sendNow = false;
    {
      std::lock_guard lock(queuedMutex_);
      queued = queued_.size();
      sendNow = sendNow_;
    }
    if (queued) cx = screen_.put(cx + 2, y, std::to_string(queued) + (sendNow ? " queued, sending now" : " queued · enter sends now"), muted);
  } else if (leader_) {
    cx = screen_.put(cx, y, "ctrl+x", fgStyle(theme_->primary).withBold());
    cx = screen_.put(cx + 1, y, "n new · l sessions · m models · a agents · t themes · c compact · j jobs · i incognito · h help · q quit", muted, W - cx - 3);
  } else {
    cx = screen_.put(cx, y, utf8::truncate(shortPath(engine_.root()), std::max(10, W / 2)), muted);
  }
  // Also here: the home screen has no header.
  if (!leader_ && incognito_) cx = screen_.put(cx + 2, y, "◌ incognito: not saved", fgStyle(theme_->warning));
  if (!leader_)
    if (const std::size_t jobs = engine_.jobs().runningCount())
      cx = screen_.put(cx + 2, y, std::to_string(jobs) + " in background (/jobs)", fgStyle(theme_->warning));
  std::string right;
  if (!transcript_.following()) right = "↓ pgdn to follow";
  else if (transcript_.empty()) right = std::string("hermit ") + HERMIT_VERSION;
  else right = "tab agents · ctrl+p commands";
  const int rw = utf8::width(right);
  if (cx + rw + 4 < W) {
    if (transcript_.empty() || !transcript_.following()) {
      screen_.put(W - rw - 2, y, right, transcript_.following() ? muted : fgStyle(theme_->warning));
    } else {
      int rx = W - rw - 2;
      rx = screen_.put(rx, y, "tab", fgStyle(theme_->text));
      rx = screen_.put(rx, y, " agents · ", muted);
      rx = screen_.put(rx, y, "ctrl+p", fgStyle(theme_->text));
      screen_.put(rx, y, " commands", muted);
    }
  }
}

void App::drawToast() {
  if (toastUntil_ == 0 || toast_.empty() || !dialogs_.empty()) return;
  const int W = screen_.width();
  const int w = std::min(54, W - 4);
  const auto lines = wrapText(str::sanitizeForDisplay(toast_), fgStyle(theme_->text), w - 4);
  const int h = static_cast<int>(lines.size()) + 2;
  const int x = W - w - 2, y = 2;
  screen_.fill(x, y, w, h, Style{theme_->text, theme_->element});
  for (int i = 0; i < h; ++i) screen_.put(x, y + i, "┃", fgStyle(toastColor_));
  for (std::size_t i = 0; i < lines.size(); ++i) screen_.putLine(x + 2, y + 1 + static_cast<int>(i), w - 4, lines[i]);
}

}  // namespace hermit::tui
