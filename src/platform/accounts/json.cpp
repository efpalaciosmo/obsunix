#include "json.hpp"

#include <json-glib/json-glib.h>

#include <cstdio>

namespace obsunix::accounts {

Json Json::parse(const std::string& text) {
  JsonParser* parser = json_parser_new();
  std::shared_ptr<void> document(parser, [](void* p) { g_object_unref(p); });
  if (!json_parser_load_from_data(parser, text.data(), static_cast<gssize>(text.size()), nullptr)) {
    return {};
  }
  JsonNode* root = json_parser_get_root(parser);
  if (!root) return {};
  return Json(std::move(document), root);
}

Json Json::at(const char* member) const {
  auto* node = static_cast<JsonNode*>(node_);
  if (!node || !JSON_NODE_HOLDS_OBJECT(node)) return {};
  JsonObject* object = json_node_get_object(node);
  if (!json_object_has_member(object, member)) return {};
  return Json(document_, json_object_get_member(object, member));
}

std::vector<Json> Json::items() const {
  std::vector<Json> out;
  auto* node = static_cast<JsonNode*>(node_);
  if (!node || !JSON_NODE_HOLDS_ARRAY(node)) return out;
  JsonArray* array = json_node_get_array(node);
  for (guint i = 0; i < json_array_get_length(array); ++i) {
    out.push_back(Json(document_, json_array_get_element(array, i)));
  }
  return out;
}

std::string Json::string() const {
  auto* node = static_cast<JsonNode*>(node_);
  if (!node || !JSON_NODE_HOLDS_VALUE(node) || json_node_get_value_type(node) != G_TYPE_STRING) {
    return {};
  }
  return json_node_get_string(node);
}

std::int64_t Json::number() const {
  auto* node = static_cast<JsonNode*>(node_);
  if (!node || !JSON_NODE_HOLDS_VALUE(node)) return 0;
  const GType type = json_node_get_value_type(node);
  if (type != G_TYPE_INT64 && type != G_TYPE_DOUBLE) return 0;
  return json_node_get_int(node);
}

bool Json::boolean() const {
  auto* node = static_cast<JsonNode*>(node_);
  return node && JSON_NODE_HOLDS_VALUE(node) &&
         json_node_get_value_type(node) == G_TYPE_BOOLEAN && json_node_get_boolean(node);
}

std::string json_string(const std::string& text) {
  std::string out = "\"";
  for (const char c : text) {
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (static_cast<unsigned char>(c) < 0x20) {
      char escaped[8];
      std::snprintf(escaped, sizeof escaped, "\\u%04x", static_cast<unsigned>(c));
      out += escaped;
    } else {
      out += c;
    }
  }
  return out + '"';
}

}  // namespace obsunix::accounts
