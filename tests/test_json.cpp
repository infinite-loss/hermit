#include "core/json.hpp"
#include "test.hpp"

using namespace hermit;

TEST(json_parses_scalars_and_containers) {
  Json j = Json::parse(R"({"a": 1, "b": -2.5e1, "c": "x", "d": [true, false, null], "e": {"f": {}}})");
  CHECK_EQ(j["a"].asInt(), 1);
  CHECK_EQ(j["b"].asDouble(), -25.0);
  CHECK_EQ(j["c"].asString(), std::string("x"));
  CHECK_EQ(j["d"].size(), std::size_t(3));
  CHECK(j["d"].at(0).asBool());
  CHECK(j["d"].at(2).isNull());
  CHECK(j["e"]["f"].isObject());
  CHECK(j["missing"]["deeper"].isNull());
  CHECK(j["d"].at(99).isNull());
}

TEST(json_string_escapes_and_unicode) {
  Json j = Json::parse(R"(["a\n\t\"\\\/", "é", "😀", "\ud83d"])");
  CHECK_EQ(j.at(0).asString(), std::string("a\n\t\"\\/"));
  CHECK_EQ(j.at(1).asString(), std::string("\xC3\xA9"));
  CHECK_EQ(j.at(2).asString(), std::string("\xF0\x9F\x98\x80"));
  CHECK_EQ(j.at(3).asString(), std::string("\xEF\xBF\xBD"));  // lone surrogate -> U+FFFD
}

TEST(json_rejects_malformed_input) {
  for (const char* bad : {"", "{", "[1,]", "{\"a\":}", "tru", "01", "1.", "\"abc", "{\"a\" 1}", "[1] x", "\"\x01\"", "nul", "-", "{'a':1}"})
    CHECK_THROWS(Json::parse(bad));
}

TEST(json_error_reports_position) {
  try {
    Json::parse("{\n  \"a\": ?\n}");
    CHECK(false);
  } catch (const JsonError& e) {
    CHECK(std::string(e.what()).find("line 2") != std::string::npos);
  }
}

TEST(json_depth_limit_prevents_stack_overflow) {
  std::string deep(100000, '[');
  CHECK_THROWS(Json::parse(deep));
}

TEST(json_comments_and_trailing_commas_only_when_enabled) {
  const char* text = "{ // comment\n \"a\": [1, 2,], /* block */ \"b\": 1, }";
  CHECK_THROWS(Json::parse(text));
  Json j = Json::parse(text, Json::ParseOptions{true, true, 50});
  CHECK_EQ(j["a"].size(), std::size_t(2));
  CHECK_EQ(j["b"].asInt(), 1);
  // A slash inside a string is not a comment.
  CHECK_EQ(Json::parse(R"({"u": "http://x"})", Json::ParseOptions{true, true, 50})["u"].asString(), std::string("http://x"));
}

TEST(json_numbers_keep_integer_precision) {
  Json j = Json::parse("[9007199254740993, 1e400, 12345678901234567890]");
  CHECK_EQ(j.at(0).asInt(), std::int64_t(9007199254740993));
  CHECK(j.at(1).isNumber());
  CHECK(j.at(2).type() == Json::Type::Double);
  CHECK_EQ(Json(std::int64_t(9007199254740993)).dump(), std::string("9007199254740993"));
}

TEST(json_dump_round_trips) {
  Json j = Json::object();
  j.set("text", "line\nbreak \"quoted\" \x01").set("n", 42).set("f", 1.5).set("whole", 2.0).set("list", Json::array().push(1).push("two").push(nullptr));
  Json back = Json::parse(j.dump());
  CHECK(back == j);
  CHECK(Json::parse(j.dump(2)) == j);
  CHECK_EQ(Json(2.0).dump(), std::string("2.0"));
}

TEST(json_dump_replaces_invalid_utf8) {
  std::string out = Json(std::string("ok\xff\xfe")).dump();
  CHECK_EQ(Json::parse(out).asString(), std::string("ok\xEF\xBF\xBD\xEF\xBF\xBD"));
}

TEST(json_set_replaces_and_preserves_order) {
  Json j;
  j.set("b", 1).set("a", 2).set("b", 3);
  CHECK_EQ(j.dump(), std::string(R"({"b":3,"a":2})"));
  CHECK(j.erase("b"));
  CHECK(!j.erase("b"));
  CHECK(!j.contains("b"));
}

TEST(json_duplicate_keys_last_wins) { CHECK_EQ(Json::parse(R"({"a":1,"a":2})")["a"].asInt(), 2); }
