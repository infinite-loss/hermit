#include "agent/compact.hpp"

#include <algorithm>

#include "core/util.hpp"

namespace hermit {

namespace {

constexpr const char* kCompactedDisplay = "Conversation compacted";
constexpr std::size_t kImageChars = 8000;  // what an image counts for when sizing messages

class Quiet : public StreamListener {
 public:
  void onTextDelta(std::string_view) override {}
  void onReasoningDelta(std::string_view) override {}
};

std::size_t sizeOf(const Message& m) {
  std::size_t n = m.content.size() + m.reasoning.size() + m.images.size() * kImageChars;
  for (const auto& c : m.toolCalls) n += c.name.size() + c.arguments.size();
  return n;
}

// Head and tail of a text that is too long, with a note in between.
std::string clipMiddle(const std::string& text, std::size_t head, std::size_t tail, const char* note) {
  if (text.size() <= head + tail) return text;
  return utf8::sanitize(text.substr(0, head)) + note + utf8::sanitize(text.substr(text.size() - tail));
}

// The messages as plain text, so that summarising needs no tool schema.
std::string flatten(const std::vector<Message>& messages, std::size_t end, std::size_t maxChars) {
  std::string transcript;
  for (std::size_t i = 0; i < end; ++i) {
    const Message& m = messages[i];
    transcript += "[" + std::string(roleName(m.role)) + "]\n";
    if (!m.content.empty()) transcript += utf8::sanitize(m.content.substr(0, 6000)) + "\n";
    for (const auto& c : m.toolCalls) transcript += "(called tool " + c.name + " with " + utf8::sanitize(c.arguments.substr(0, 500)) + ")\n";
    transcript += "\n";
  }
  // The request has to fit the window it is meant to relieve: keep the start
  // (the goal) and the larger, recent part.
  return clipMiddle(transcript, maxChars / 4, maxChars - maxChars / 4, "\n\n[... the middle of the conversation is left out here ...]\n\n");
}

// Index of the first message that stays as it is. Messages are kept in whole
// groups (an assistant message with the results of its tool calls, or a user
// message), newest first, while they fit `budget`; the newest group always stays.
std::size_t recentStart(const std::vector<Message>& messages, std::size_t budget) {
  std::size_t start = messages.size(), used = 0;
  std::size_t groupEnd = messages.size();
  while (groupEnd > 0) {
    std::size_t groupStart = groupEnd - 1;
    while (groupStart > 0 && messages[groupStart].role == Role::Tool) --groupStart;
    std::size_t size = 0;
    for (std::size_t i = groupStart; i < groupEnd; ++i) size += sizeOf(messages[i]);
    if (start != messages.size() && used + size > budget) break;
    used += size;
    start = groupStart;
    groupEnd = groupStart;
  }
  return start;
}

// What the user last asked for, as they typed it. Survives earlier compactions
// in the note that those left behind.
std::string lastRequest(const std::vector<Message>& messages, std::size_t end) {
  for (std::size_t i = end; i-- > 0;) {
    const Message& m = messages[i];
    if (m.role != Role::User) continue;
    if (m.meta["request"].isString()) return m.meta["request"].asString();
    if (m.meta["notice"].isString()) continue;  // written by hermit
    if (m.meta["display"].isString()) {
      if (m.meta["display"].asString() == kCompactedDisplay) continue;
      return m.meta["display"].asString();
    }
    return m.content;
  }
  return {};
}

}  // namespace

bool looksLikeContextOverflow(std::string_view error) {
  const std::string e = str::toLower(error);
  for (const char* needle : {"context length", "context size", "context window", "context_length", "too many tokens",
                             "prompt is too long", "prompt too long", "input is too long", "max_model_len"})
    if (e.find(needle) != std::string::npos) return true;
  return false;
}

std::size_t compactSession(LlmClient& client, Session& session, const CompactOptions& options, const CancelToken& cancel) {
  std::vector<Message>& messages = session.messages;
  if (messages.empty()) return 0;

  // About three characters per token: a tenth of the window stays as it is, and
  // the text to summarise takes at most two thirds of it.
  const std::size_t window = options.contextWindow > 0 ? static_cast<std::size_t>(options.contextWindow) : 0;
  const std::size_t recentBudget = window ? std::clamp<std::size_t>(window * 3 / 10, 8000, 60000) : 24000;
  const std::size_t transcriptBudget = window ? window * 2 : 600000;

  const std::size_t keepFrom = options.keepRecent ? recentStart(messages, recentBudget) : messages.size();
  if (keepFrom == 0) return 0;  // everything is recent: a summary would save nothing

  ChatRequest request;
  request.model = options.model;
  request.messages.push_back(Message{Role::System, "You summarise coding sessions so that work can continue in a fresh context.", {}, {}, {}, {}});
  request.messages.push_back(Message{Role::User,
                                     "Here is the conversation so far:\n\n" + flatten(messages, keepFrom, transcriptBudget) +
                                         "\nWrite a detailed summary for continuing this work: the goal, what was done, "
                                         "which files were touched and how, decisions made, and what remains to do.",
                                     {}, {}, {}, {}});
  Quiet quiet;
  ChatResult result = client.chat(request, quiet, cancel);
  if (str::trim(result.message.content).empty()) throw LlmError("the model returned an empty summary");

  std::vector<Message> compacted;
  Message question;
  question.role = Role::User;
  question.content = "Summarise our session so far so we can continue with a fresh context.";
  question.meta = Json::object().set("display", kCompactedDisplay);
  compacted.push_back(std::move(question));
  Message summary;
  summary.role = Role::Assistant;
  summary.content = result.message.content;
  compacted.push_back(std::move(summary));

  if (options.keepRecent) {
    std::vector<Message> recent(std::make_move_iterator(messages.begin() + static_cast<std::ptrdiff_t>(keepFrom)),
                                std::make_move_iterator(messages.end()));
    // A single group can be larger than the whole budget (a long build log):
    // it stays, with the middle of its tool results cut out.
    std::size_t size = 0;
    for (const auto& m : recent) size += sizeOf(m);
    if (size > recentBudget)
      for (auto& m : recent)
        if (m.role == Role::Tool) m.content = clipMiddle(m.content, 4000, 8000, "\n\n[... cut by hermit when the conversation was compacted ...]\n\n");

    // The model must not take the summary for the end of the work. A note says
    // so wherever the next message is not the user's own: it also keeps the
    // roles alternating, which some chat templates insist on.
    if (recent.empty() || recent.front().role != Role::User) {
      const bool requestKept = std::any_of(recent.begin(), recent.end(), [](const Message& m) { return m.role == Role::User && !m.meta["notice"].isString(); });
      const std::string asked = requestKept ? std::string() : utf8::sanitize(lastRequest(messages, keepFrom).substr(0, 4000));
      Message note;
      note.role = Role::User;
      note.content = "[hermit] The conversation up to here was replaced by the summary above to free up context.";
      if (!asked.empty()) note.content += " The user's most recent message was:\n<user_message>\n" + asked + "\n</user_message>\n";
      note.content += recent.empty() ? " Continue the task from where the summary ends; do not start over."
                                     : " Your most recent steps follow. Continue the task from there; do not start over.";
      note.meta = Json::object().set("notice", "Earlier messages were replaced by the summary above");
      if (!asked.empty()) note.meta.set("request", asked);
      compacted.push_back(std::move(note));
    }
    for (auto& m : recent) compacted.push_back(std::move(m));
  }

  messages = std::move(compacted);
  if (result.hasUsage) session.lastUsage = result.usage;
  session.lastUsage.promptTokens = 0;
  session.lastUsage.totalTokens = session.lastUsage.completionTokens;
  session.updatedMs = nowMs();
  return keepFrom;
}

}  // namespace hermit
