#include "net/url.hpp"

#include <charconv>

#include "core/util.hpp"

namespace hermit {

Url Url::parse(std::string_view text) {
  std::string trimmed = str::trim(text);
  std::string_view s = trimmed;
  Url url;
  auto schemeEnd = s.find("://");
  if (schemeEnd == std::string_view::npos) throw UrlError("URL must start with http:// or https://: " + trimmed);
  url.scheme = str::toLower(s.substr(0, schemeEnd));
  if (url.scheme != "http" && url.scheme != "https") throw UrlError("unsupported URL scheme: " + url.scheme);
  s.remove_prefix(schemeEnd + 3);

  auto pathStart = s.find_first_of("/?#");
  std::string_view authority = s.substr(0, pathStart);
  std::string_view rest = pathStart == std::string_view::npos ? std::string_view{} : s.substr(pathStart);
  if (authority.find('@') != std::string_view::npos) throw UrlError("credentials in URLs are not supported");

  std::string_view portText;
  if (!authority.empty() && authority[0] == '[') {
    auto close = authority.find(']');
    if (close == std::string_view::npos) throw UrlError("invalid IPv6 host in URL");
    url.host = std::string(authority.substr(1, close - 1));
    std::string_view after = authority.substr(close + 1);
    if (!after.empty()) {
      if (after[0] != ':') throw UrlError("invalid port in URL");
      portText = after.substr(1);
    }
  } else {
    auto colon = authority.rfind(':');
    if (colon != std::string_view::npos) {
      url.host = std::string(authority.substr(0, colon));
      portText = authority.substr(colon + 1);
    } else {
      url.host = std::string(authority);
    }
  }
  if (url.host.empty()) throw UrlError("URL has no host: " + trimmed);
  for (char c : url.host)
    if (static_cast<unsigned char>(c) <= 0x20 || c == 0x7f) throw UrlError("invalid character in host");

  url.port = url.tls() ? 443 : 80;
  if (!portText.empty()) {
    unsigned value = 0;
    auto r = std::from_chars(portText.data(), portText.data() + portText.size(), value);
    if (r.ec != std::errc() || r.ptr != portText.data() + portText.size() || value == 0 || value > 65535)
      throw UrlError("invalid port in URL: " + std::string(portText));
    url.port = static_cast<std::uint16_t>(value);
  }

  if (auto hash = rest.find('#'); hash != std::string_view::npos) rest = rest.substr(0, hash);
  if (rest.empty()) url.target = "/";
  else if (rest[0] == '?') url.target = "/" + std::string(rest);
  else url.target = std::string(rest);
  for (char c : url.target)
    if (static_cast<unsigned char>(c) <= 0x20 || c == 0x7f) throw UrlError("invalid character in URL path");
  return url;
}

std::string Url::hostHeader() const {
  std::string h = host.find(':') != std::string::npos ? "[" + host + "]" : host;
  if (!defaultPort()) h += ":" + std::to_string(port);
  return h;
}

std::string Url::str() const { return scheme + "://" + hostHeader() + target; }

std::string Url::join(std::string_view base, std::string_view suffix) {
  std::string b = str::trim(base);
  while (!b.empty() && b.back() == '/') b.pop_back();
  std::string out = b;
  if (!suffix.empty() && suffix[0] != '/') out.push_back('/');
  out.append(suffix);
  return out;
}

}  // namespace hermit
