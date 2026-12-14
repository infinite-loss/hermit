#include "core/json.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>

#include "core/util.hpp"

namespace hermit {

namespace {

const Json kNull;
const std::string kEmptyString;
const Json::Array kEmptyArray;
const Json::Object kEmptyObject;

class Parser {
 public:
  Parser(std::string_view text, Json::ParseOptions options) : s_(text), opt_(options) {}

  Json parseDocument() {
    skipWs();
    Json value = parseValue(0);
    skipWs();
    if (i_ != s_.size()) fail("unexpected trailing characters");
    return value;
  }

 private:
  [[noreturn]] void fail(const std::string& what) const {
    std::size_t line = 1, col = 1;
    for (std::size_t k = 0; k < i_ && k < s_.size(); ++k) {
      if (s_[k] == '\n') {
        ++line;
        col = 1;
      } else {
        ++col;
      }
    }
    throw JsonError("JSON parse error at line " + std::to_string(line) + ", column " +
                    std::to_string(col) + ": " + what);
  }

  void skipWs() {
    for (;;) {
      while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r')) ++i_;
      if (!opt_.allowComments || i_ + 1 >= s_.size() || s_[i_] != '/') return;
      if (s_[i_ + 1] == '/') {
        while (i_ < s_.size() && s_[i_] != '\n') ++i_;
      } else if (s_[i_ + 1] == '*') {
        std::size_t end = s_.find("*/", i_ + 2);
        if (end == std::string_view::npos) fail("unterminated comment");
        i_ = end + 2;
      } else {
        return;
      }
    }
  }

  Json parseValue(std::size_t depth) {
    if (depth > opt_.maxDepth) fail("nesting too deep");
    if (i_ >= s_.size()) fail("unexpected end of input");
    switch (s_[i_]) {
      case '{': return parseObject(depth);
      case '[': return parseArray(depth);
      case '"': return Json(parseString());
      case 't': expect("true"); return Json(true);
      case 'f': expect("false"); return Json(false);
      case 'n': expect("null"); return Json(nullptr);
      default: return parseNumber();
    }
  }

  void expect(std::string_view word) {
    if (s_.substr(i_, word.size()) != word) fail("invalid literal");
    i_ += word.size();
  }

  Json parseObject(std::size_t depth) {
    ++i_;
    Json::Object obj;
    skipWs();
    if (i_ < s_.size() && s_[i_] == '}') {
      ++i_;
      return Json(std::move(obj));
    }
    for (;;) {
      skipWs();
      if (i_ >= s_.size() || s_[i_] != '"') fail("expected string key");
      std::string key = parseString();
      skipWs();
      if (i_ >= s_.size() || s_[i_] != ':') fail("expected ':'");
      ++i_;
      skipWs();
      Json value = parseValue(depth + 1);
      bool replaced = false;
      for (auto& m : obj) {
        if (m.first == key) {
          m.second = std::move(value);
          replaced = true;
          break;
        }
      }
      if (!replaced) obj.emplace_back(std::move(key), std::move(value));
      skipWs();
      if (i_ >= s_.size()) fail("unterminated object");
      if (s_[i_] == ',') {
        ++i_;
        skipWs();
        if (opt_.allowTrailingCommas && i_ < s_.size() && s_[i_] == '}') {
          ++i_;
          break;
        }
        continue;
      }
      if (s_[i_] == '}') {
        ++i_;
        break;
      }
      fail("expected ',' or '}'");
    }
    return Json(std::move(obj));
  }

  Json parseArray(std::size_t depth) {
    ++i_;
    Json::Array arr;
    skipWs();
    if (i_ < s_.size() && s_[i_] == ']') {
      ++i_;
      return Json(std::move(arr));
    }
    for (;;) {
      skipWs();
      arr.push_back(parseValue(depth + 1));
      skipWs();
      if (i_ >= s_.size()) fail("unterminated array");
      if (s_[i_] == ',') {
        ++i_;
        skipWs();
        if (opt_.allowTrailingCommas && i_ < s_.size() && s_[i_] == ']') {
          ++i_;
          break;
        }
        continue;
      }
      if (s_[i_] == ']') {
        ++i_;
        break;
      }
      fail("expected ',' or ']'");
    }
    return Json(std::move(arr));
  }

  unsigned parseHex4() {
    if (i_ + 4 > s_.size()) fail("truncated \\u escape");
    unsigned v = 0;
    for (int k = 0; k < 4; ++k) {
      char c = s_[i_++];
      v <<= 4;
      if (c >= '0' && c <= '9') v |= static_cast<unsigned>(c - '0');
      else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') v |= static_cast<unsigned>(c - 'A' + 10);
      else fail("invalid \\u escape");
    }
    return v;
  }

  std::string parseString() {
    ++i_;  // opening quote
    std::string out;
    for (;;) {
      if (i_ >= s_.size()) fail("unterminated string");
      char c = s_[i_++];
      if (c == '"') break;
      if (static_cast<unsigned char>(c) < 0x20) fail("control character in string");
      if (c != '\\') {
        out.push_back(c);
        continue;
      }
      if (i_ >= s_.size()) fail("unterminated escape");
      char e = s_[i_++];
      switch (e) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': {
          char32_t cp = parseHex4();
          if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (i_ + 1 < s_.size() && s_[i_] == '\\' && s_[i_ + 1] == 'u') {
              i_ += 2;
              char32_t lo = parseHex4();
              if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
              } else {
                cp = 0xFFFD;
              }
            } else {
              cp = 0xFFFD;
            }
          } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            cp = 0xFFFD;
          }
          utf8::append(out, cp);
          break;
        }
        default: fail("invalid escape sequence");
      }
    }
    return out;
  }

  Json parseNumber() {
    std::size_t start = i_;
    bool isFloat = false;
    if (i_ < s_.size() && s_[i_] == '-') ++i_;
    if (i_ >= s_.size() || s_[i_] < '0' || s_[i_] > '9') fail("invalid value");
    if (s_[i_] == '0') {
      ++i_;
    } else {
      while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') ++i_;
    }
    if (i_ < s_.size() && s_[i_] == '.') {
      isFloat = true;
      ++i_;
      if (i_ >= s_.size() || s_[i_] < '0' || s_[i_] > '9') fail("invalid number");
      while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') ++i_;
    }
    if (i_ < s_.size() && (s_[i_] == 'e' || s_[i_] == 'E')) {
      isFloat = true;
      ++i_;
      if (i_ < s_.size() && (s_[i_] == '+' || s_[i_] == '-')) ++i_;
      if (i_ >= s_.size() || s_[i_] < '0' || s_[i_] > '9') fail("invalid number");
      while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') ++i_;
    }
    const char* b = s_.data() + start;
    const char* e = s_.data() + i_;
    if (!isFloat) {
      std::int64_t iv = 0;
      auto r = std::from_chars(b, e, iv);
      if (r.ec == std::errc() && r.ptr == e) return Json(iv);
    }
    double dv = 0;
    auto r = std::from_chars(b, e, dv);
    if (r.ec == std::errc::result_out_of_range) return Json(dv);
    if (r.ec != std::errc() || r.ptr != e) fail("invalid number");
    return Json(dv);
  }

  std::string_view s_;
  Json::ParseOptions opt_;
  std::size_t i_ = 0;
};

void dumpString(std::string& out, std::string_view raw) {
  const std::string s = utf8::sanitize(raw);
  out.push_back('"');
  for (char ch : s) {
    auto c = static_cast<unsigned char>(ch);
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      default:
        if (c < 0x20 || c == 0x7f) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\u%04x", c);
          out += buf;
        } else {
          out.push_back(ch);
        }
    }
  }
  out.push_back('"');
}

void newline(std::string& out, int indent, int depth) {
  if (indent < 0) return;
  out.push_back('\n');
  out.append(static_cast<std::size_t>(indent) * static_cast<std::size_t>(depth), ' ');
}

}  // namespace

Json Json::parse(std::string_view text, ParseOptions options) {
  if (text.size() >= 3 && text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);
  return Parser(text, options).parseDocument();
}

bool Json::asBool(bool fallback) const {
  if (auto p = std::get_if<bool>(&v_)) return *p;
  return fallback;
}

std::int64_t Json::asInt(std::int64_t fallback) const {
  if (auto p = std::get_if<std::int64_t>(&v_)) return *p;
  if (auto p = std::get_if<double>(&v_)) {
    if (std::isfinite(*p) && std::fabs(*p) < 9.0e18) return static_cast<std::int64_t>(*p);
  }
  return fallback;
}

double Json::asDouble(double fallback) const {
  if (auto p = std::get_if<double>(&v_)) return *p;
  if (auto p = std::get_if<std::int64_t>(&v_)) return static_cast<double>(*p);
  return fallback;
}

const std::string& Json::asString() const {
  if (auto p = std::get_if<std::string>(&v_)) return *p;
  return kEmptyString;
}

std::string Json::stringOr(std::string_view fallback) const {
  if (auto p = std::get_if<std::string>(&v_)) return *p;
  return std::string(fallback);
}

const Json::Array& Json::items() const {
  if (auto p = std::get_if<Array>(&v_)) return *p;
  return kEmptyArray;
}

const Json::Object& Json::members() const {
  if (auto p = std::get_if<Object>(&v_)) return *p;
  return kEmptyObject;
}

std::size_t Json::size() const {
  if (auto p = std::get_if<Array>(&v_)) return p->size();
  if (auto p = std::get_if<Object>(&v_)) return p->size();
  return 0;
}

bool Json::contains(std::string_view key) const {
  for (const auto& m : members())
    if (m.first == key) return true;
  return false;
}

const Json& Json::operator[](std::string_view key) const {
  for (const auto& m : members())
    if (m.first == key) return m.second;
  return kNull;
}

const Json& Json::at(std::size_t index) const {
  const auto& a = items();
  return index < a.size() ? a[index] : kNull;
}

Json& Json::set(std::string_view key, Json value) {
  if (!isObject()) v_ = Object{};
  auto& obj = std::get<Object>(v_);
  for (auto& m : obj) {
    if (m.first == key) {
      m.second = std::move(value);
      return *this;
    }
  }
  obj.emplace_back(std::string(key), std::move(value));
  return *this;
}

Json& Json::push(Json value) {
  if (!isArray()) v_ = Array{};
  std::get<Array>(v_).push_back(std::move(value));
  return *this;
}

bool Json::erase(std::string_view key) {
  auto p = std::get_if<Object>(&v_);
  if (!p) return false;
  for (auto it = p->begin(); it != p->end(); ++it) {
    if (it->first == key) {
      p->erase(it);
      return true;
    }
  }
  return false;
}

std::string Json::dump(int indent) const {
  std::string out;
  dumpTo(out, indent, 0);
  return out;
}

void Json::dumpTo(std::string& out, int indent, int depth) const {
  switch (type()) {
    case Type::Null: out += "null"; break;
    case Type::Bool: out += std::get<bool>(v_) ? "true" : "false"; break;
    case Type::Int: out += std::to_string(std::get<std::int64_t>(v_)); break;
    case Type::Double: {
      double d = std::get<double>(v_);
      if (!std::isfinite(d)) {
        out += "null";
        break;
      }
      char buf[40];
      auto r = std::to_chars(buf, buf + sizeof buf, d);
      std::string_view sv(buf, static_cast<std::size_t>(r.ptr - buf));
      out += sv;
      if (sv.find_first_of(".eE") == std::string_view::npos) out += ".0";
      break;
    }
    case Type::String: dumpString(out, std::get<std::string>(v_)); break;
    case Type::Array: {
      const auto& a = std::get<Array>(v_);
      if (a.empty()) {
        out += "[]";
        break;
      }
      out.push_back('[');
      for (std::size_t k = 0; k < a.size(); ++k) {
        if (k) out.push_back(',');
        newline(out, indent, depth + 1);
        a[k].dumpTo(out, indent, depth + 1);
      }
      newline(out, indent, depth);
      out.push_back(']');
      break;
    }
    case Type::Object: {
      const auto& o = std::get<Object>(v_);
      if (o.empty()) {
        out += "{}";
        break;
      }
      out.push_back('{');
      for (std::size_t k = 0; k < o.size(); ++k) {
        if (k) out.push_back(',');
        newline(out, indent, depth + 1);
        dumpString(out, o[k].first);
        out += indent < 0 ? ":" : ": ";
        o[k].second.dumpTo(out, indent, depth + 1);
      }
      newline(out, indent, depth);
      out.push_back('}');
      break;
    }
  }
}

}  // namespace hermit
