// Minimal, dependency-free JSON value type with a strict parser (optionally
// accepting comments / trailing commas for config files) and serializer.
#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace hermit {

class JsonError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

class Json {
 public:
  using Array = std::vector<Json>;
  using Member = std::pair<std::string, Json>;
  using Object = std::vector<Member>;  // insertion ordered

  enum class Type { Null, Bool, Int, Double, String, Array, Object };

  struct ParseOptions {
    bool allowComments = false;
    bool allowTrailingCommas = false;
    std::size_t maxDepth = 200;
  };

  Json() : v_(nullptr) {}
  Json(std::nullptr_t) : v_(nullptr) {}
  Json(bool b) : v_(b) {}
  template <class T, std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T, bool>, int> = 0>
  Json(T i) : v_(static_cast<std::int64_t>(i)) {}
  Json(double d) : v_(d) {}
  Json(const char* s) : v_(std::string(s)) {}
  Json(std::string s) : v_(std::move(s)) {}
  Json(std::string_view s) : v_(std::string(s)) {}
  Json(Array a) : v_(std::move(a)) {}
  Json(Object o) : v_(std::move(o)) {}

  static Json object() { return Json(Object{}); }
  static Json array() { return Json(Array{}); }
  static Json parse(std::string_view text, ParseOptions options);
  static Json parse(std::string_view text) { return parse(text, ParseOptions{}); }

  Type type() const { return static_cast<Type>(v_.index()); }
  bool isNull() const { return type() == Type::Null; }
  bool isBool() const { return type() == Type::Bool; }
  bool isNumber() const { return type() == Type::Int || type() == Type::Double; }
  bool isString() const { return type() == Type::String; }
  bool isArray() const { return type() == Type::Array; }
  bool isObject() const { return type() == Type::Object; }

  // Lenient accessors: return the fallback when the type does not match.
  bool asBool(bool fallback = false) const;
  std::int64_t asInt(std::int64_t fallback = 0) const;
  double asDouble(double fallback = 0) const;
  const std::string& asString() const;  // empty string when not a string
  std::string stringOr(std::string_view fallback) const;

  const Array& items() const;      // empty when not an array
  const Object& members() const;   // empty when not an object
  std::size_t size() const;

  bool contains(std::string_view key) const;
  const Json& operator[](std::string_view key) const;  // null when missing
  const Json& at(std::size_t index) const;             // null when out of range

  // Mutators. `set` turns a null value into an object, `push` into an array.
  Json& set(std::string_view key, Json value);
  Json& push(Json value);
  bool erase(std::string_view key);

  std::string dump(int indent = -1) const;

  bool operator==(const Json& other) const { return v_ == other.v_; }
  bool operator!=(const Json& other) const { return !(*this == other); }

 private:
  void dumpTo(std::string& out, int indent, int depth) const;
  std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, Array, Object> v_;
};

}  // namespace hermit
