#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace hermit {

class UrlError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// An http:// or https:// URL. Nothing else is supported on purpose.
struct Url {
  std::string scheme;  // "http" or "https"
  std::string host;    // without brackets for IPv6 literals
  std::uint16_t port = 0;
  std::string target = "/";  // path + query

  bool tls() const { return scheme == "https"; }
  bool defaultPort() const { return port == (tls() ? 443 : 80); }
  std::string hostHeader() const;
  std::string str() const;

  static Url parse(std::string_view text);
  // Appends a path suffix to a base URL ("http://h/v1" + "/models").
  static std::string join(std::string_view base, std::string_view suffix);
};

}  // namespace hermit
