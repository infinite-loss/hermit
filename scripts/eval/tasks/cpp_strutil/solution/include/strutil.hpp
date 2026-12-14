#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace strutil {

std::string trim(std::string_view s);
std::vector<std::string> split(std::string_view s, char sep);

}  // namespace strutil
