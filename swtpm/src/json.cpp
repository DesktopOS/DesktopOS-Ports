#include "json-glib/json-glib.h"
#include <settings/json.h>
#include <settings/value.h>
#include <string>
#include <string_view>
#include <vector>

using desktop::settings::Diagnostic;
using desktop::settings::Value;

namespace {

// What g_object_unref frees.
struct Object {
  virtual ~Object() = default;
};

Value *valueOf(void *node) {
  return static_cast<Value *>(node);
}

} // namespace

struct JsonParser : Object {
  Value root;
};

struct JsonReader : Object {
  // Where the reader is, from the root down.
  std::vector<const Value *> path;
};

struct JsonGenerator : Object {
  const Value *root = nullptr;
};

JsonParser *json_parser_new() {
  return new JsonParser;
}

gboolean json_parser_load_from_data(JsonParser *parser, const gchar *text, gssize length,
                                    GError **error) {
  auto view = length < 0 ? std::string_view(text) : std::string_view(text, length);
  Diagnostic diagnostic;
  if (desktop::settings::parseJson(view, parser->root, diagnostic)) {
    return TRUE;
  }
  g_set_error_literal(error, g_quark_from_static_string("json"), 0, diagnostic.message.c_str());
  return FALSE;
}

JsonNode *json_parser_get_root(JsonParser *parser) {
  return reinterpret_cast<JsonNode *>(&parser->root);
}

JsonObject *json_node_get_object(JsonNode *node) {
  return valueOf(node)->isObject() ? reinterpret_cast<JsonObject *>(node) : nullptr;
}

void json_object_set_string_member(JsonObject *object, const gchar *name, const gchar *value) {
  valueOf(object)->set(name, Value(std::string_view(value)));
}

JsonReader *json_reader_new(JsonNode *root) {
  auto *reader = new JsonReader;
  reader->path.push_back(valueOf(root));
  return reader;
}

gboolean json_reader_read_member(JsonReader *reader, const gchar *name) {
  const auto *here = reader->path.back();
  const auto *member = here->isObject() ? here->find(name) : nullptr;
  if (!member) {
    return FALSE;
  }
  reader->path.push_back(member);
  return TRUE;
}

void json_reader_end_member(JsonReader *reader) {
  if (reader->path.size() > 1) {
    reader->path.pop_back();
  }
}

gint json_reader_count_elements(JsonReader *reader) {
  const auto *here = reader->path.back();
  return here->isArray() ? static_cast<gint>(here->asArray().size()) : -1;
}

gboolean json_reader_read_element(JsonReader *reader, guint index) {
  const auto *here = reader->path.back();
  if (!here->isArray() || (index >= here->asArray().size())) {
    return FALSE;
  }
  reader->path.push_back(&here->asArray()[index]);
  return TRUE;
}

void json_reader_end_element(JsonReader *reader) {
  json_reader_end_member(reader);
}

const gchar *json_reader_get_string_value(JsonReader *reader) {
  const auto *here = reader->path.back();
  return here->isString() ? here->asString().c_str() : nullptr;
}

JsonGenerator *json_generator_new() {
  return new JsonGenerator;
}

void json_generator_set_root(JsonGenerator *generator, JsonNode *root) {
  generator->root = valueOf(root);
}

gchar *json_generator_to_data(JsonGenerator *generator, gsize *length) {
  std::string text;
  Diagnostic diagnostic;
  if (!generator->root ||
      !desktop::settings::formatJson(*generator->root, text, diagnostic, false)) {
    text.clear();
  }
  if (length) {
    *length = text.size();
  }
  return g_strndup(text.data(), text.size());
}

void g_object_unref(gpointer object) {
  delete static_cast<Object *>(object);
}
