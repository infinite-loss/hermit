// Tiny builder for JSON-schema tool parameters.
#pragma once

#include <initializer_list>
#include <string>
#include <utility>

#include "core/json.hpp"

namespace hermit::schema {

inline Json prop(const char* type, const char* description) {
  return Json::object().set("type", type).set("description", description);
}

inline Json object(std::initializer_list<std::pair<const char*, Json>> properties,
                   std::initializer_list<const char*> required) {
  Json props = Json::object();
  for (const auto& [name, value] : properties) props.set(name, value);
  Json req = Json::array();
  for (const char* r : required) req.push(r);
  return Json::object().set("type", "object").set("properties", props).set("required", req);
}

}  // namespace hermit::schema
