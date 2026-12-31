// Compaction: replaces the history of a session by a summary the model writes,
// so that work can go on when the context window fills up.
#pragma once

#include <string>
#include <string_view>

#include "llm/types.hpp"
#include "session/session.hpp"

namespace hermit {

struct CompactOptions {
  std::string model;
  std::int64_t contextWindow = 0;  // tokens; 0: unknown
  // Keep the most recent messages as they are and summarise what came before
  // them. For compaction in the middle of a run: the model goes on from its
  // last steps instead of from a description of them.
  bool keepRecent = false;
};

// Returns how many messages the summary replaced; 0 when there is nothing to
// summarise. The session is only changed on success. Throws what the client
// throws (LlmError, CancelledError).
std::size_t compactSession(LlmClient& client, Session& session, const CompactOptions& options, const CancelToken& cancel);

// Whether an endpoint's error says that the request did not fit the context window.
bool looksLikeContextOverflow(std::string_view error);

}  // namespace hermit
