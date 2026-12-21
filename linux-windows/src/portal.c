// What programs ask of the desktop over D-Bus, as the portal of a desktop of Linux's answers it: the host's own file
// dialog, its programs for links, whether its colors are dark, and its fonts.
#include "bridge.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>
#include <time.h>
#include <unistd.h>

#define PORTAL_NAME "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
#define APPEARANCE "org.freedesktop.appearance"
#define GNOME_INTERFACE "org.gnome.desktop.interface"

// How long after the bus is lost it is looked for again.
#define RETRY_MILLISECONDS 2000

// How long the bus has to start and give the portal its name.
#define NAMED_MILLISECONDS 2000

// A dialog a program waits for.
struct request {
	struct wl_list link;
	uint32_t id;
	char *path, *sender;
	sd_bus_slot *slot;
	// Says when the program has gone.
	sd_bus_track *track;
	// The names of the files to save in the folder chosen, each ended by a zero byte, with SaveFiles.
	char *names;
	size_t length;
};

static struct {
	sd_bus *bus;
	struct wl_event_source *source, *timer;
	struct wl_list requests;
	uint32_t next;
} portal;

static void portal_watch(void);

static void request_end(struct request *request) {
	wl_list_remove(&request->link);
	sd_bus_slot_unref(request->slot);
	sd_bus_track_unref(request->track);
	free(request->path);
	free(request->sender);
	free(request->names);
	free(request);
}

static void request_cancel(struct request *request) {
	struct desktop_bridge_chosen cancel = {.request = request->id};
	host_send(DESKTOP_BRIDGE_CANCEL_CHOOSE, &cancel, sizeof(cancel), NULL, 0);
	request_end(request);
}

static int request_close(sd_bus_message *message, void *data, sd_bus_error *error) {
	int result = sd_bus_reply_method_return(message, "");
	request_cancel(data);
	return result;
}

static int request_left(sd_bus_track *track, void *data) {
	request_cancel(data);
	return 0;
}

static const sd_bus_vtable request_methods[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("Close", "", "", request_close, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_SIGNAL("Response", "ua{sv}", 0),
	SD_BUS_VTABLE_END,
};

// The path the portal's protocol has a program listen at before it asks.
static char *request_path(const char *sender, const char *token) {
	char number[32];
	if (!token || !token[0] || strspn(token, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") !=
			strlen(token)) {
		snprintf(number, sizeof(number), "desktop%u", portal.next);
		token = number;
	}
	char *path = NULL;
	char *name = strdup(sender && sender[0] == ':' ? sender + 1 : "");
	if (!name) {
		return NULL;
	}
	for (char *at = name; *at; ++at) {
		*at = *at == '.' ? '_' : *at;
	}
	if (asprintf(&path, PORTAL_PATH "/request/%s/%s", name, token) < 0) {
		path = NULL;
	}
	free(name);
	return path;
}

static struct request *request_create(sd_bus_message *message, const char *token) {
	struct request *request = calloc(1, sizeof(*request));
	if (!request) {
		return NULL;
	}
	wl_list_insert(&portal.requests, &request->link);
	request->id = ++portal.next;
	request->sender = strdup(sd_bus_message_get_sender(message));
	request->path = request_path(request->sender, token);
	if (!request->sender || !request->path ||
			sd_bus_add_object_vtable(portal.bus, &request->slot, request->path, "org.freedesktop.portal.Request",
				request_methods, request) < 0 ||
			sd_bus_track_new(portal.bus, &request->track, request_left, request) < 0 ||
			sd_bus_track_add_sender(request->track, message) < 0) {
		request_end(request);
		return NULL;
	}
	return request;
}

// Adds `length` bytes of a path to a file:// address.
static void add_escaped(FILE *to, const char *path, size_t length) {
	for (size_t i = 0; i < length; ++i) {
		unsigned char byte = path[i];
		if ((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') ||
				strchr("/-_.~!$&'()*+,;=:@", byte)) {
			fputc(byte, to);
		} else {
			fprintf(to, "%%%02X", byte);
		}
	}
}

static int append_uri(sd_bus_message *message, const char *folder, const char *name) {
	char *uri = NULL;
	size_t size = 0;
	FILE *to = open_memstream(&uri, &size);
	if (!to) {
		return -ENOMEM;
	}
	fputs("file://", to);
	add_escaped(to, folder, strlen(folder));
	if (name) {
		fputc('/', to);
		add_escaped(to, name, strlen(name));
	}
	fclose(to);
	int result = sd_bus_message_append(message, "s", uri);
	free(uri);
	return result;
}

// Answers a request: with nothing chosen, a person closed the dialog.
static void respond(struct request *request, const char *paths, size_t length) {
	sd_bus_message *signal = NULL;
	bool chosen = length && paths[length - 1] == 0;
	int result = sd_bus_message_new_signal(portal.bus, &signal, request->path, "org.freedesktop.portal.Request",
		"Response");
	if (result >= 0 && (result = sd_bus_message_set_destination(signal, request->sender)) >= 0 &&
			(result = sd_bus_message_append(signal, "u", chosen ? 0 : 1)) >= 0 &&
			(result = sd_bus_message_open_container(signal, 'a', "{sv}")) >= 0) {
		// GTK reads the files whether or not there are any.
		sd_bus_message_open_container(signal, 'e', "sv");
		sd_bus_message_append(signal, "s", "uris");
		sd_bus_message_open_container(signal, 'v', "as");
		sd_bus_message_open_container(signal, 'a', "s");
		if (chosen && request->names) {
			for (const char *name = request->names; name < request->names + request->length; name += strlen(name) + 1) {
				append_uri(signal, paths, name);
			}
		} else if (chosen) {
			for (const char *path = paths; path < paths + length; path += strlen(path) + 1) {
				append_uri(signal, path, NULL);
			}
		}
		sd_bus_message_close_container(signal);
		sd_bus_message_close_container(signal);
		sd_bus_message_close_container(signal);
		sd_bus_message_close_container(signal);
		result = sd_bus_send(portal.bus, signal, NULL);
	}
	if (result < 0) {
		LOG("answering a file dialog's program: %s", strerror(-result));
	}
	sd_bus_message_unref(signal);
	request_end(request);
	portal_watch();
}

void portal_handle_chosen(const struct desktop_bridge_chosen *chosen, const char *paths, size_t length) {
	struct request *request;
	wl_list_for_each(request, &portal.requests, link) {
		if (request->id == chosen->request) {
			respond(request, paths, length);
			return;
		}
	}
}

void portal_lost(void) {
	struct request *request, *next;
	wl_list_for_each_safe(request, next, &portal.requests, link) {
		respond(request, NULL, 0);
	}
}

static uint32_t parent_window(const char *parent) {
	struct window *window = NULL;
	if (strncmp(parent, "wayland:", 8) == 0) {
		window = xdg_exported(parent + 8);
	} else if (strncmp(parent, "x11:", 4) == 0) {
		window = x11_by_id(strtoul(parent + 4, NULL, 16));
	}
	window = window_root(window ? window : input_focused());
	return window ? window->id : 0;
}

static void add_text(FILE *to, const char *text) {
	fwrite(text ? text : "", 1, strlen(text ? text : "") + 1, to);
}

// What a file dialog's options say that the host's takes.
struct options {
	const char *token, *name, *folder;
	// The folder of the file to begin at.
	char *above;
	int many, directory;
	// Each kind of file offered but every file, which the host's dialog always offers: its name, then its suffixes and
	// types, and nothing, each ended by a zero byte.
	FILE *kinds;
	FILE *files;
};

// Writes a file's suffix, with its dot, from a pattern that names no more: "*.png", or as GTK writes one for either case,
// "*.[pP][nN][gG]".
static bool add_suffix(FILE *to, const char *pattern) {
	char suffix[64];
	size_t length = 0;
	if (pattern[0] != '*' || pattern[1] != '.' || !pattern[2]) {
		return false;
	}
	for (const char *at = pattern + 1; *at; ++at) {
		if (length == sizeof(suffix) - 1) {
			return false;
		}
		if (at[0] == '[' && at[1] && at[2] && at[3] == ']' && tolower(at[1]) == tolower(at[2])) {
			suffix[length++] = tolower(at[1]);
			at += 3;
		} else if (strchr("*?[]", *at)) {
			return false;
		} else {
			suffix[length++] = *at;
		}
	}
	suffix[length] = 0;
	fwrite(suffix, 1, length + 1, to);
	return true;
}

static int read_filter(sd_bus_message *message, struct options *options) {
	const char *name, *pattern;
	uint32_t kind;
	char *patterns = NULL;
	size_t length = 0;
	bool known = true;
	int result = sd_bus_message_enter_container(message, 'r', "sa(us)");
	if (result <= 0) {
		return result;
	}
	if ((result = sd_bus_message_read(message, "s", &name)) < 0 ||
			(result = sd_bus_message_enter_container(message, 'a', "(us)")) < 0) {
		return result;
	}
	FILE *to = open_memstream(&patterns, &length);
	if (!to) {
		return -ENOMEM;
	}
	while ((result = sd_bus_message_read(message, "(us)", &kind, &pattern)) > 0) {
		if (kind == 1 && pattern[0] && strcmp(pattern, "application/octet-stream") != 0) {
			fwrite(pattern, 1, strlen(pattern) + 1, to);
		} else {
			known = kind == 0 && add_suffix(to, pattern) && known;
		}
	}
	fclose(to);
	if (result >= 0 && known && length) {
		add_text(options->kinds, name);
		fwrite(patterns, 1, length, options->kinds);
		add_text(options->kinds, "");
	}
	free(patterns);
	if (result < 0 || (result = sd_bus_message_exit_container(message)) < 0 ||
			(result = sd_bus_message_exit_container(message)) < 0) {
		return result;
	}
	return 1;
}

static int read_bytes(sd_bus_message *message, const char **to) {
	const void *bytes;
	size_t size;
	int result = sd_bus_message_read_array(message, 'y', &bytes, &size);
	if (result >= 0 && size && ((const char *)bytes)[size - 1] == 0) {
		*to = bytes;
	}
	return result;
}

static int read_option(sd_bus_message *message, const char *key, struct options *options) {
	const char *contents;
	char type;
	int result = sd_bus_message_peek_type(message, &type, &contents);
	if (result < 0 || (result = sd_bus_message_enter_container(message, 'v', contents)) < 0) {
		return result;
	}
	bool text = strcmp(contents, "s") == 0, flag = strcmp(contents, "b") == 0;
	if (text && strcmp(key, "handle_token") == 0) {
		result = sd_bus_message_read(message, "s", &options->token);
	} else if (text && strcmp(key, "current_name") == 0) {
		result = sd_bus_message_read(message, "s", &options->name);
	} else if (flag && strcmp(key, "multiple") == 0) {
		result = sd_bus_message_read(message, "b", &options->many);
	} else if (flag && strcmp(key, "directory") == 0) {
		result = sd_bus_message_read(message, "b", &options->directory);
	} else if (strcmp(contents, "ay") == 0 && strcmp(key, "current_folder") == 0) {
		result = read_bytes(message, &options->folder);
	} else if (strcmp(contents, "ay") == 0 && strcmp(key, "current_file") == 0) {
		const char *file = NULL;
		result = read_bytes(message, &file);
		const char *slash = file ? strrchr(file, '/') : NULL;
		if (slash && !options->above) {
			options->name = options->name ? options->name : slash + 1;
			options->above = strndup(file, slash - file);
		}
	} else if (strcmp(contents, "a(sa(us))") == 0 && strcmp(key, "filters") == 0) {
		result = sd_bus_message_enter_container(message, 'a', "(sa(us))");
		while (result >= 0 && (result = read_filter(message, options)) > 0) {
		}
		result = result < 0 ? result : sd_bus_message_exit_container(message);
	} else if (strcmp(contents, "aay") == 0 && strcmp(key, "files") == 0) {
		result = sd_bus_message_enter_container(message, 'a', "ay");
		while (result >= 0 && sd_bus_message_at_end(message, 0) == 0) {
			const char *name = NULL;
			result = read_bytes(message, &name);
			if (name && !strchr(name, '/')) {
				fwrite(name, 1, strlen(name) + 1, options->files);
			}
		}
		result = result < 0 ? result : sd_bus_message_exit_container(message);
	} else {
		result = sd_bus_message_skip(message, contents);
	}
	return result < 0 ? result : sd_bus_message_exit_container(message);
}

static int read_options(sd_bus_message *message, struct options *options) {
	int result = sd_bus_message_enter_container(message, 'a', "{sv}");
	while (result >= 0 && (result = sd_bus_message_enter_container(message, 'e', "sv")) > 0) {
		const char *key;
		if ((result = sd_bus_message_read(message, "s", &key)) < 0 ||
				(result = read_option(message, key, options)) < 0 ||
				(result = sd_bus_message_exit_container(message)) < 0) {
			return result;
		}
	}
	return result < 0 ? result : sd_bus_message_exit_container(message);
}

static int choose(sd_bus_message *message, uint32_t flags, bool several) {
	const char *parent, *title;
	int result = sd_bus_message_read(message, "ss", &parent, &title);
	if (result < 0) {
		return result;
	}
	char *kinds = NULL, *files = NULL, *text = NULL;
	size_t kinds_length = 0, files_length = 0, text_length = 0;
	struct options options = {
		.kinds = open_memstream(&kinds, &kinds_length), .files = open_memstream(&files, &files_length)};
	FILE *to = open_memstream(&text, &text_length);
	if (!options.kinds || !options.files || !to) {
		abort();
	}
	result = read_options(message, &options);
	fclose(options.kinds);
	fclose(options.files);
	struct request *request = result >= 0 ? request_create(message, options.token) : NULL;
	add_text(to, title);
	add_text(to, options.name);
	add_text(to, options.folder ? options.folder : options.above);
	free(options.above);
	fwrite(kinds, 1, kinds_length, to);
	fclose(to);
	if (result >= 0 && !request) {
		result = -ENOMEM;
	}
	if (result >= 0) {
		result = sd_bus_reply_method_return(message, "o", request->path);
	}
	if (result >= 0) {
		if (several) {
			request->names = files;
			request->length = files_length;
			files = NULL;
		}
		struct desktop_bridge_choose choose = {
			.request = request->id,
			.window = parent_window(parent),
			.flags = flags | (options.many ? DESKTOP_BRIDGE_CHOOSE_MANY : 0) |
				(options.directory ? DESKTOP_BRIDGE_CHOOSE_FOLDER : 0),
		};
		const size_t most = DESKTOP_BRIDGE_MOST_PAYLOAD - sizeof(choose);
		if (host_ready() && text_length <= most) {
			host_send(DESKTOP_BRIDGE_CHOOSE, &choose, sizeof(choose), text, text_length);
		} else {
			respond(request, NULL, 0);
		}
	}
	free(kinds);
	free(files);
	free(text);
	return result;
}

static int open_file(sd_bus_message *message, void *data, sd_bus_error *error) {
	return choose(message, 0, false);
}

static int save_file(sd_bus_message *message, void *data, sd_bus_error *error) {
	return choose(message, DESKTOP_BRIDGE_CHOOSE_SAVE, false);
}

static int save_files(sd_bus_message *message, void *data, sd_bus_error *error) {
	return choose(message, DESKTOP_BRIDGE_CHOOSE_FOLDER, true);
}

// The portal's version, which every interface has as a property.
static int version(sd_bus *bus, const char *path, const char *interface, const char *property, sd_bus_message *reply,
		void *data, sd_bus_error *error) {
	return sd_bus_message_append(reply, "u", (uint32_t)(uintptr_t)data);
}

static const sd_bus_vtable chooser_methods[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("OpenFile", "ssa{sv}", "o", open_file, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("SaveFile", "ssa{sv}", "o", save_file, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("SaveFiles", "ssa{sv}", "o", save_files, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_PROPERTY("version", "u", version, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_VTABLE_END,
};

// Answers a request that the host has only to be told of.
static int told(sd_bus_message *message, struct options *options, uint32_t response) {
	struct request *request = request_create(message, options->token);
	if (!request) {
		return -ENOMEM;
	}
	int result = sd_bus_reply_method_return(message, "o", request->path);
	if (result >= 0) {
		// To the program alone: GTK has not asked the bus for the signal.
		result = sd_bus_emit_signal_to(portal.bus, request->sender, request->path, "org.freedesktop.portal.Request",
			"Response", "ua{sv}", response, 0);
	}
	request_end(request);
	return result;
}

static int read_plain_options(sd_bus_message *message, struct options *options) {
	char *ignored[2] = {NULL};
	size_t length[2];
	options->kinds = open_memstream(&ignored[0], &length[0]);
	options->files = open_memstream(&ignored[1], &length[1]);
	if (!options->kinds || !options->files) {
		abort();
	}
	int result = read_options(message, options);
	fclose(options->kinds);
	fclose(options->files);
	free(ignored[0]);
	free(ignored[1]);
	return result;
}

static bool open_link(const char *parent, const char *link) {
	struct desktop_bridge_window message = {.window = parent_window(parent)};
	size_t length = strlen(link);
	if (!host_ready() || length > DESKTOP_BRIDGE_MOST_PAYLOAD - sizeof(message)) {
		return false;
	}
	host_send(DESKTOP_BRIDGE_OPEN_LINK, &message, sizeof(message), link, length);
	return true;
}

static int open_uri(sd_bus_message *message, void *data, sd_bus_error *error) {
	const char *parent, *uri;
	struct options options = {0};
	int result = sd_bus_message_read(message, "ss", &parent, &uri);
	if (result < 0 || (result = read_plain_options(message, &options)) < 0) {
		return result;
	}
	return told(message, &options, open_link(parent, uri) ? 0 : 2);
}

// A file a program has open, by its path as the program's environment has it. An environment is a directory of the
// disk, and what it shares with the host is at the same path in all of them.
static int open_descriptor(sd_bus_message *message, bool folder) {
	const char *parent;
	int descriptor;
	struct options options = {0};
	int result = sd_bus_message_read(message, "sh", &parent, &descriptor);
	if (result < 0 || (result = read_plain_options(message, &options)) < 0) {
		return result;
	}
	char link[64], path[4096];
	snprintf(link, sizeof(link), "/proc/self/fd/%d", descriptor);
	ssize_t length = readlink(link, path, sizeof(path) - 1);
	bool opened = false;
	if (length > 0) {
		path[length] = 0;
		char *inside = strstr(path, "/environments/");
		inside = inside ? strstr(inside, "/root/") : NULL;
		char *file = inside ? inside + strlen("/root") : path;
		char *slash = folder ? strrchr(file, '/') : NULL;
		if (slash && slash != file) {
			*slash = 0;
		}
		opened = file[0] == '/' && open_link(parent, file);
	}
	return told(message, &options, opened ? 0 : 2);
}

static int open_opened(sd_bus_message *message, void *data, sd_bus_error *error) {
	return open_descriptor(message, false);
}

static int open_directory(sd_bus_message *message, void *data, sd_bus_error *error) {
	return open_descriptor(message, true);
}

static const sd_bus_vtable open_methods[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("OpenURI", "ssa{sv}", "o", open_uri, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("OpenFile", "sha{sv}", "o", open_opened, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("OpenDirectory", "sha{sv}", "o", open_directory, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_PROPERTY("version", "u", version, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_VTABLE_END,
};

// 1 for a preference for dark, 2 for light.
static uint32_t color_scheme(void) {
	return bridge.dark ? 1 : 2;
}

static const char *gnome_scheme(void) {
	return bridge.dark ? "prefer-dark" : "default";
}

// The same for GTK's programs, most of which know of no scheme but their theme's.
static const char *gnome_theme(void) {
	return bridge.dark ? "Adwaita-dark" : "Adwaita";
}

// A font as GTK names one: its family and its size in points, of which an inch holds 72 and 96 logical units.
static void gnome_font(char *into, size_t size, const struct font *font) {
	snprintf(into, size, "%s %g", font->family, font->size * 0.75);
}

// GNOME's settings the portal gives, in its namespace. Text is drawn as the host draws its own: in shades of gray,
// with outlines fitted to the pixels only up and down, and at the host's size.
static const char *const gnome_keys[] = {
	"color-scheme", "gtk-theme", "font-name", "monospace-font-name", "font-antialiasing", "font-hinting",
	"font-rgba-order", "text-scaling-factor",
};

// Whether the portal gives a setting of GNOME's: a font only once the host has named it.
static bool gnome_known(const char *key) {
	if (strcmp(key, "font-name") == 0) {
		return bridge.ui_font.family[0];
	}
	if (strcmp(key, "monospace-font-name") == 0) {
		return bridge.monospace_font.family[0];
	}
	for (size_t index = 0; index < sizeof(gnome_keys) / sizeof(gnome_keys[0]); ++index) {
		if (strcmp(key, gnome_keys[index]) == 0) {
			return true;
		}
	}
	return false;
}

// Appends what a setting holds, or returns -ENOENT for one that is not known.
static int append_setting(sd_bus_message *message, const char *space, const char *key) {
	if (strcmp(space, APPEARANCE) == 0 && strcmp(key, "color-scheme") == 0) {
		return sd_bus_message_append(message, "v", "u", color_scheme());
	}
	if (strcmp(space, GNOME_INTERFACE) != 0 || !gnome_known(key)) {
		return -ENOENT;
	}
	char font[sizeof(bridge.ui_font.family) + 16];
	if (strcmp(key, "color-scheme") == 0) {
		return sd_bus_message_append(message, "v", "s", gnome_scheme());
	}
	if (strcmp(key, "gtk-theme") == 0) {
		return sd_bus_message_append(message, "v", "s", gnome_theme());
	}
	if (strcmp(key, "font-name") == 0 || strcmp(key, "monospace-font-name") == 0) {
		gnome_font(font, sizeof(font), strcmp(key, "font-name") == 0 ? &bridge.ui_font : &bridge.monospace_font);
		return sd_bus_message_append(message, "v", "s", font);
	}
	if (strcmp(key, "font-antialiasing") == 0) {
		return sd_bus_message_append(message, "v", "s", "grayscale");
	}
	if (strcmp(key, "font-hinting") == 0) {
		return sd_bus_message_append(message, "v", "s", "slight");
	}
	if (strcmp(key, "font-rgba-order") == 0) {
		return sd_bus_message_append(message, "v", "s", "rgb");
	}
	return sd_bus_message_append(message, "v", "d", 1.0);
}

static int read_setting(sd_bus_message *message, bool twice, sd_bus_error *error) {
	const char *space, *key;
	int result = sd_bus_message_read(message, "ss", &space, &key);
	if (result < 0) {
		return result;
	}
	sd_bus_message *reply = NULL;
	if ((result = sd_bus_message_new_method_return(message, &reply)) >= 0 &&
			(!twice || (result = sd_bus_message_open_container(reply, 'v', "v")) >= 0) &&
			(result = append_setting(reply, space, key)) >= 0 &&
			(!twice || (result = sd_bus_message_close_container(reply)) >= 0)) {
		result = sd_bus_send(portal.bus, reply, NULL);
	} else if (result == -ENOENT) {
		result =
			sd_bus_error_set_const(error, "org.freedesktop.portal.Error.NotFound", "Requested setting not found");
	}
	sd_bus_message_unref(reply);
	return result;
}

// The first version's method, which answers with a value within a value.
static int read_first(sd_bus_message *message, void *data, sd_bus_error *error) {
	return read_setting(message, true, error);
}

static int read_one(sd_bus_message *message, void *data, sd_bus_error *error) {
	return read_setting(message, false, error);
}

// Appends `space` and what its settings hold.
static int append_space(sd_bus_message *reply, const char *space, const char *const *keys, size_t count) {
	int result = sd_bus_message_open_container(reply, 'e', "sa{sv}");
	result = result < 0 ? result : sd_bus_message_append(reply, "s", space);
	result = result < 0 ? result : sd_bus_message_open_container(reply, 'a', "{sv}");
	for (size_t index = 0; result >= 0 && index < count; ++index) {
		if (strcmp(space, GNOME_INTERFACE) == 0 && !gnome_known(keys[index])) {
			continue;
		}
		result = sd_bus_message_open_container(reply, 'e', "sv");
		result = result < 0 ? result : sd_bus_message_append(reply, "s", keys[index]);
		result = result < 0 ? result : append_setting(reply, space, keys[index]);
		result = result < 0 ? result : sd_bus_message_close_container(reply);
	}
	result = result < 0 ? result : sd_bus_message_close_container(reply);
	return result < 0 ? result : sd_bus_message_close_container(reply);
}

static int read_all(sd_bus_message *message, void *data, sd_bus_error *error) {
	static const char *const appearance_keys[] = {"color-scheme"};
	sd_bus_message *reply = NULL;
	int result = sd_bus_message_new_method_return(message, &reply);
	result = result < 0 ? result : sd_bus_message_open_container(reply, 'a', "{sa{sv}}");
	result = result < 0 ? result : append_space(reply, APPEARANCE, appearance_keys, 1);
	result = result < 0 ? result
	                    : append_space(reply, GNOME_INTERFACE, gnome_keys, sizeof(gnome_keys) / sizeof(gnome_keys[0]));
	result = result < 0 ? result : sd_bus_message_close_container(reply);
	result = result < 0 ? result : sd_bus_send(portal.bus, reply, NULL);
	sd_bus_message_unref(reply);
	return result;
}

static const sd_bus_vtable settings_methods[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("Read", "ss", "v", read_first, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("ReadOne", "ss", "v", read_one, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("ReadAll", "as", "a{sa{sv}}", read_all, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_SIGNAL("SettingChanged", "ssv", 0),
	SD_BUS_PROPERTY("version", "u", version, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_VTABLE_END,
};

void portal_appearance(bool fonts) {
	if (portal.bus) {
		sd_bus_emit_signal(portal.bus, PORTAL_PATH, "org.freedesktop.portal.Settings", "SettingChanged", "ssv",
			APPEARANCE, "color-scheme", "u", color_scheme());
		sd_bus_emit_signal(portal.bus, PORTAL_PATH, "org.freedesktop.portal.Settings", "SettingChanged", "ssv",
			GNOME_INTERFACE, "color-scheme", "s", gnome_scheme());
		sd_bus_emit_signal(portal.bus, PORTAL_PATH, "org.freedesktop.portal.Settings", "SettingChanged", "ssv",
			GNOME_INTERFACE, "gtk-theme", "s", gnome_theme());
		char font[sizeof(bridge.ui_font.family) + 16];
		if (fonts && bridge.ui_font.family[0]) {
			gnome_font(font, sizeof(font), &bridge.ui_font);
			sd_bus_emit_signal(portal.bus, PORTAL_PATH, "org.freedesktop.portal.Settings", "SettingChanged", "ssv",
				GNOME_INTERFACE, "font-name", "s", font);
		}
		if (fonts && bridge.monospace_font.family[0]) {
			gnome_font(font, sizeof(font), &bridge.monospace_font);
			sd_bus_emit_signal(portal.bus, PORTAL_PATH, "org.freedesktop.portal.Settings", "SettingChanged", "ssv",
				GNOME_INTERFACE, "monospace-font-name", "s", font);
		}
		portal_watch();
	}
}

bool portal_busy(void) {
	return !wl_list_empty(&portal.requests);
}

static void portal_disconnect(void) {
	struct request *request, *next;
	wl_list_for_each_safe(request, next, &portal.requests, link) {
		request_end(request);
	}
	if (portal.source) {
		wl_event_source_remove(portal.source);
		portal.source = NULL;
	}
	portal.bus = sd_bus_close_unref(portal.bus);
	wl_event_source_timer_update(portal.timer, RETRY_MILLISECONDS);
}

static int portal_event(int fd, uint32_t mask, void *data) {
	int result;
	while ((result = sd_bus_process(portal.bus, NULL)) > 0) {
	}
	if (result < 0) {
		LOG("the message bus ended: %s", strerror(-result));
		portal_disconnect();
		return 0;
	}
	portal_watch();
	return 0;
}

// Waits for what the bus has to write or is yet to read.
static void portal_watch(void) {
	if (!portal.source) {
		return;
	}
	int events = sd_bus_get_events(portal.bus);
	uint32_t mask = (events & 1 /* POLLIN */ ? WL_EVENT_READABLE : 0) | (events & 4 /* POLLOUT */ ? WL_EVENT_WRITABLE : 0);
	wl_event_source_fd_update(portal.source, mask);
	uint64_t until;
	if (sd_bus_get_timeout(portal.bus, &until) >= 0 && until != UINT64_MAX) {
		struct timespec now;
		clock_gettime(CLOCK_MONOTONIC, &now);
		uint64_t microseconds = (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
		wl_event_source_timer_update(portal.timer, until > microseconds ? (until - microseconds) / 1000 + 1 : 1);
	}
}

static int portal_connect(void *data) {
	if (portal.bus) {
		return portal_event(-1, 0, NULL);
	}
	int result = sd_bus_open_user(&portal.bus);
	if (result < 0) {
		portal.bus = NULL;
		wl_event_source_timer_update(portal.timer, RETRY_MILLISECONDS);
		return 0;
	}
	if ((result = sd_bus_add_object_vtable(portal.bus, NULL, PORTAL_PATH, "org.freedesktop.portal.FileChooser",
			 chooser_methods, (void *)4)) < 0 ||
			(result = sd_bus_add_object_vtable(portal.bus, NULL, PORTAL_PATH, "org.freedesktop.portal.OpenURI",
				 open_methods, (void *)3)) < 0 ||
			(result = sd_bus_add_object_vtable(portal.bus, NULL, PORTAL_PATH, "org.freedesktop.portal.Settings",
				 settings_methods, (void *)2)) < 0 ||
			(result = sd_bus_set_method_call_timeout(portal.bus, NAMED_MILLISECONDS * 1000)) < 0 ||
			// Waited for, so that the first program to start finds it.
			(result = sd_bus_request_name(portal.bus, PORTAL_NAME, 0)) < 0) {
		LOG("offering the portal: %s", strerror(-result));
		portal_disconnect();
		return 0;
	}
	portal.source = wl_event_loop_add_fd(bridge.loop, sd_bus_get_fd(portal.bus), WL_EVENT_READABLE, portal_event, NULL);
	portal_event(-1, 0, NULL);
	return 0;
}

void portal_start(void) {
	wl_list_init(&portal.requests);
	portal.timer = wl_event_loop_add_timer(bridge.loop, portal_connect, NULL);
	if (getenv("DBUS_SESSION_BUS_ADDRESS")) {
		portal_connect(NULL);
	}
}
