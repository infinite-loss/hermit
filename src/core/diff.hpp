// Line-based unified diff used to show file edits.
#pragma once

#include <string>
#include <string_view>

namespace hermit {

// Returns an empty string when both texts are identical.
std::string unifiedDiff(std::string_view before, std::string_view after, std::string_view label, int context = 3);

}  // namespace hermit
