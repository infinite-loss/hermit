// Minimal unit test framework: TEST(name) { CHECK(...); CHECK_EQ(a, b); }
#pragma once

#include <unistd.h>

#include <filesystem>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace hermit::test {

struct Case {
  const char* name;
  std::function<void()> fn;
};
inline std::vector<Case>& registry() {
  static std::vector<Case> cases;
  return cases;
}
inline int& failures() {
  static int count = 0;
  return count;
}
struct Registrar {
  Registrar(const char* name, std::function<void()> fn) { registry().push_back({name, std::move(fn)}); }
};

template <class T>
std::string show(const T& value) {
  if constexpr (requires(std::ostream& os) { os << value; }) {
    std::ostringstream os;
    os << value;
    return os.str();
  } else {
    return "<value>";
  }
}

inline void fail(const char* file, int line, const std::string& message) {
  ++failures();
  std::cerr << "    " << file << ":" << line << ": " << message << "\n";
}

inline int runAll(const std::string& filter) {
  int ran = 0, failedCases = 0;
  for (const auto& c : registry()) {
    if (!filter.empty() && std::string(c.name).find(filter) == std::string::npos) continue;
    const int before = failures();
    try {
      c.fn();
    } catch (const std::exception& e) {
      fail(c.name, 0, std::string("unexpected exception: ") + e.what());
    } catch (...) {
      fail(c.name, 0, "unexpected unknown exception");
    }
    ++ran;
    if (failures() != before) {
      ++failedCases;
      std::cerr << "[FAIL] " << c.name << "\n";
    }
  }
  std::cout << ran - failedCases << "/" << ran << " tests passed\n";
  return failedCases == 0 ? 0 : 1;
}

// Temporary directory removed on scope exit.
class TempDir {
 public:
  TempDir() {
    std::string tmpl = (std::filesystem::temp_directory_path() / "hermit-test-XXXXXX").string();
    if (!::mkdtemp(tmpl.data())) throw std::runtime_error("mkdtemp failed");
    path_ = std::filesystem::canonical(tmpl);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

}  // namespace hermit::test

#define TEST(name)                                                              \
  static void test_##name();                                                    \
  static ::hermit::test::Registrar registrar_##name(#name, test_##name);        \
  static void test_##name()

#define CHECK(cond)                                                             \
  do {                                                                          \
    if (!(cond)) ::hermit::test::fail(__FILE__, __LINE__, "CHECK failed: " #cond); \
  } while (0)

#define CHECK_EQ(a, b)                                                          \
  do {                                                                          \
    const auto va_ = (a);                                                       \
    const auto vb_ = (b);                                                       \
    if (!(va_ == vb_))                                                          \
      ::hermit::test::fail(__FILE__, __LINE__, std::string("CHECK_EQ failed: " #a " == " #b "\n      left:  ") + ::hermit::test::show(va_) + "\n      right: " + ::hermit::test::show(vb_)); \
  } while (0)

#define CHECK_THROWS(expr)                                                      \
  do {                                                                          \
    bool threw_ = false;                                                        \
    try {                                                                       \
      (void)(expr);                                                             \
    } catch (...) {                                                             \
      threw_ = true;                                                            \
    }                                                                           \
    if (!threw_) ::hermit::test::fail(__FILE__, __LINE__, "expected exception: " #expr); \
  } while (0)
