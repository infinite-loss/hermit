#pragma once

#include <string>
#include <string_view>

namespace jsonstr {

// Body of a JSON string literal (no surrounding quotes).
std::string json_escape(std::string_view s);
// Inverse of json_escape for any valid JSON string body; throws std::invalid_argument.
std::string json_unescape(std::string_view s);

}  // namespace jsonstr
