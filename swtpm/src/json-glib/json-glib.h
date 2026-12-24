// The part of json-glib that swtpm calls, over DesktopOS's own JSON (../json.cpp). json-glib itself
// needs GObject and GIO, which the glib port leaves out.
#pragma once

#include <glib.h>

G_BEGIN_DECLS

typedef struct JsonNode JsonNode;
typedef struct JsonObject JsonObject;
typedef struct JsonParser JsonParser;
typedef struct JsonReader JsonReader;
typedef struct JsonGenerator JsonGenerator;

JsonParser *json_parser_new(void);
gboolean json_parser_load_from_data(JsonParser *parser, const gchar *text, gssize length,
                                    GError **error);
// Belongs to the parser, as what is found from it does.
JsonNode *json_parser_get_root(JsonParser *parser);

// Null for a node that is no object.
JsonObject *json_node_get_object(JsonNode *node);
void json_object_set_string_member(JsonObject *object, const gchar *name, const gchar *value);

// A reader goes into a member or an element and out again. One that is not there leaves it where it
// was.
JsonReader *json_reader_new(JsonNode *root);
gboolean json_reader_read_member(JsonReader *reader, const gchar *name);
void json_reader_end_member(JsonReader *reader);
gint json_reader_count_elements(JsonReader *reader);
gboolean json_reader_read_element(JsonReader *reader, guint index);
void json_reader_end_element(JsonReader *reader);
// Null where the reader is at anything but a string.
const gchar *json_reader_get_string_value(JsonReader *reader);

JsonGenerator *json_generator_new(void);
void json_generator_set_root(JsonGenerator *generator, JsonNode *root);
// The caller frees the text with g_free.
gchar *json_generator_to_data(JsonGenerator *generator, gsize *length);

// Frees a parser, a reader or a generator.
void g_object_unref(gpointer object);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(JsonParser, g_object_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(JsonReader, g_object_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(JsonGenerator, g_object_unref)

G_END_DECLS
