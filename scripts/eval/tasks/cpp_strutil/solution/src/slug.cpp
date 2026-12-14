#include "slug.hpp"
namespace strutil {
std::string slugify(std::string_view s) {
  std::string out;
  bool dash = false;
  for (char c : s) {
    const auto u = static_cast<unsigned char>(c);
    if ((u >= 'a' && u <= 'z') || (u >= '0' && u <= '9')) { if (dash && !out.empty()) out += '-'; dash = false; out += c; }
    else if (u >= 'A' && u <= 'Z') { if (dash && !out.empty()) out += '-'; dash = false; out += static_cast<char>(u - 'A' + 'a'); }
    else dash = true;
  }
  return out;
}
}
