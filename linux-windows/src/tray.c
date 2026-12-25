// The tray icons of programs, as a desktop of Linux's takes them: each is a StatusNotifierItem
// (https://www.freedesktop.org/wiki/Specifications/StatusNotifierItem) that its program tells the watcher of, with a menu
// it serves as com.canonical.dbusmenu. The host shows each as an item on its bar. See services/vms/bridge.md in DesktopOS.
#include "bridge.h"

#include <errno.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

#define WATCHER_NAME "org.kde.StatusNotifierWatcher"
#define WATCHER_PATH "/StatusNotifierWatcher"
#define ITEM_INTERFACE "org.kde.StatusNotifierItem"
#define ITEM_PATH "/StatusNotifierItem"
#define MENU_INTERFACE "com.canonical.dbusmenu"

// The most icons of all programs, which is more than anybody has.
#define MOST_ITEMS 32

// The most rows of an item's menus together, which the host takes, and how deep they go.
#define MOST_ROWS 256
#define MOST_DEPTH 8

// The widest picture the host takes, which is wide enough for its bar on a dense display.
#define MOST_SIDE DESKTOP_BRIDGE_MOST_TRAY_SIDE

struct item {
	struct wl_list link;
	uint32_t id;
	// The program's connection to the bus, its process, and where on the connection the item is.
	char *owner, *path;
	pid_t process;
	// Says when the program has gone.
	sd_bus_track *track;
	// What the item says as it changes, and what its menu does.
	sd_bus_slot *changes, *menu_changes;

	// The questions the program has not answered, and whether there is something newer to ask.
	sd_bus_slot *asking, *asking_menu;
	bool stale, menu_stale;

	// What it says of itself. `attention` is its asking to be looked at, and `looked` that a person has since.
	bool known, shown, attention, looked;
	char *name, *title, *text, *menu;
	uint32_t *pixels;
	uint32_t side;

	// The rows of its menus, as TRAY_MENU has them.
	char *rows;
	size_t rows_length;
	bool has_menu;
};

static struct {
	struct wl_list all;
	uint32_t next;
} tray;

static void item_free(struct item *item) {
	wl_list_remove(&item->link);
	sd_bus_track_unref(item->track);
	sd_bus_slot_unref(item->changes);
	sd_bus_slot_unref(item->menu_changes);
	sd_bus_slot_unref(item->asking);
	sd_bus_slot_unref(item->asking_menu);
	free(item->owner);
	free(item->path);
	free(item->name);
	free(item->title);
	free(item->text);
	free(item->menu);
	free(item->pixels);
	free(item->rows);
	free(item);
}

struct item *tray_find(uint32_t id) {
	struct item *item;
	wl_list_for_each(item, &tray.all, link) {
		if (item->id == id) {
			return item;
		}
	}
	return NULL;
}

uint32_t tray_id(const struct item *item) {
	return item->id;
}

// Telling the host.

static void add_text(FILE *to, const char *text) {
	fwrite(text ? text : "", 1, strlen(text ? text : "") + 1, to);
}

static FILE *open_text(char **text, size_t *length) {
	FILE *to = open_memstream(text, length);
	if (!to) {
		abort();
	}
	return to;
}

// Adds what the program may be known by to the host's list of applications: its windows' name, what it calls its icon,
// its program's name, and that of the script the program runs.
static void add_names(FILE *to, const struct item *item) {
	struct window *window = program_window(item->process, "", "");
	if (window && window->application && window->application[0]) {
		add_text(to, window->application);
	}
	if (item->name && item->name[0]) {
		add_text(to, item->name);
	}
	char path[32], line[4096];
	snprintf(path, sizeof(path), "/proc/%d/exe", item->process);
	ssize_t length = readlink(path, line, sizeof(line) - 1);
	if (length > 0) {
		line[length] = 0;
		add_text(to, basename(line));
	}
	snprintf(path, sizeof(path), "/proc/%d/cmdline", item->process);
	FILE *file = fopen(path, "re");
	size_t taken = file ? fread(line, 1, sizeof(line) - 1, file) : 0;
	if (file) {
		fclose(file);
	}
	line[taken] = 0;
	char *script = line + strlen(line) + 1;
	if (script < line + taken && script[0] && script[0] != '-') {
		add_text(to, basename(script));
	}
}

// Forgets the item's picture, as one it no longer has.
static void clear_picture(struct item *item) {
	free(item->pixels);
	item->pixels = NULL;
	item->side = 0;
}

static void send_item(const struct item *item) {
	struct desktop_bridge_tray message = {
		.item = item->id,
		.flags = (item->shown ? DESKTOP_BRIDGE_TRAY_SHOWN : 0) | (item->has_menu ? DESKTOP_BRIDGE_TRAY_HAS_MENU : 0),
		.side = item->side,
	};
	char *text = NULL;
	size_t length = 0;
	FILE *to = open_text(&text, &length);
	if (item->pixels) {
		fwrite(item->pixels, sizeof(uint32_t), (size_t)item->side * item->side, to);
	}
	add_text(to, item->title && item->title[0] ? item->title : item->name);
	add_text(to, item->text);
	add_names(to, item);
	fclose(to);
	if (length <= DESKTOP_BRIDGE_MOST_PAYLOAD - sizeof(message)) {
		host_send(DESKTOP_BRIDGE_TRAY, &message, sizeof(message), text, length);
	}
	free(text);
}

static void send_menu(const struct item *item) {
	struct desktop_bridge_tray_item message = {.item = item->id};
	if (item->has_menu) {
		host_send(DESKTOP_BRIDGE_TRAY_MENU, &message, sizeof(message), item->rows, item->rows_length);
	}
}

static void item_end(struct item *item) {
	struct desktop_bridge_tray_item gone = {.item = item->id};
	host_send(DESKTOP_BRIDGE_TRAY_GONE, &gone, sizeof(gone), NULL, 0);
	wl_list_remove(&item->link);
	wl_list_init(&item->link);
	notices_item_gone(item);
	if (bridge.bus) {
		char name[512];
		snprintf(name, sizeof(name), "%s%s", item->owner, item->path);
		sd_bus_emit_signal(bridge.bus, WATCHER_PATH, WATCHER_NAME, "StatusNotifierItemUnregistered", "s", name);
	}
	item_free(item);
}

// What an item says of itself.

static void ask(struct item *item);
static void ask_menu(struct item *item);

static void replace(char **text, const char *with) {
	free(*text);
	*text = strdup(with);
	if (!*text) {
		abort();
	}
}

// Whether a picture of `side` is a better one to draw the bar's from than one of `than`: wide enough, and no wider than
// that takes.
static bool better(uint32_t side, uint32_t than) {
	return than < MOST_SIDE ? side > than : side >= MOST_SIDE && side < than;
}

// Makes the item's picture from one of `width` by `height` pixels, each alpha, red, green and blue in that order and the
// colors not premultiplied: square, premultiplied, and no wider than the host takes. Each pixel is the mean of those it
// covers.
static void take_picture(struct item *item, uint32_t width, uint32_t height, const uint8_t *from) {
	uint32_t extent = width > height ? width : height;
	uint32_t side = extent < MOST_SIDE ? extent : MOST_SIDE;
	uint32_t left = (extent - width) / 2, top = (extent - height) / 2;
	uint32_t *pixels = calloc((size_t)side * side, sizeof(uint32_t));
	if (!pixels) {
		return;
	}
	for (uint32_t y = 0; y < side; ++y) {
		for (uint32_t x = 0; x < side; ++x) {
			uint32_t sums[4] = {0}, count = 0;
			for (uint32_t row = y * extent / side; row < (y + 1) * extent / side; ++row) {
				for (uint32_t column = x * extent / side; column < (x + 1) * extent / side; ++column, ++count) {
					if (row < top || row >= top + height || column < left || column >= left + width) {
						continue;
					}
					const uint8_t *pixel = from + ((size_t)(row - top) * width + (column - left)) * 4;
					sums[0] += pixel[0];
					for (int color = 1; color < 4; ++color) {
						sums[color] += pixel[color] * pixel[0] / 255;
					}
				}
			}
			if (count) {
				pixels[y * side + x] = sums[0] / count << 24 | sums[1] / count << 16 | sums[2] / count << 8 | sums[3] / count;
			}
		}
	}
	free(item->pixels);
	item->pixels = pixels;
	item->side = side;
}

// Reads the pictures an item has, a(iiay), and takes the best for the bar.
static int read_pictures(sd_bus_message *message, struct item *item, bool wanted) {
	uint32_t best[2] = {0};
	const uint8_t *picture = NULL;
	int result = sd_bus_message_enter_container(message, 'a', "(iiay)");
	while (result >= 0 && (result = sd_bus_message_enter_container(message, 'r', "iiay")) > 0) {
		int32_t width, height;
		const void *bytes;
		size_t length;
		if ((result = sd_bus_message_read(message, "ii", &width, &height)) < 0 ||
				(result = sd_bus_message_read_array(message, 'y', &bytes, &length)) < 0 ||
				(result = sd_bus_message_exit_container(message)) < 0) {
			return result;
		}
		if (width <= 0 || height <= 0 || width > 1024 || height > 1024 || length < (size_t)width * height * 4) {
			continue;
		}
		uint32_t extent = width > height ? width : height, than = best[0] > best[1] ? best[0] : best[1];
		if (better(extent, than)) {
			best[0] = width;
			best[1] = height;
			picture = bytes;
		}
	}
	if (result < 0 || (result = sd_bus_message_exit_container(message)) < 0) {
		return result;
	}
	if (picture && wanted) {
		take_picture(item, best[0], best[1], picture);
	}
	return 0;
}

// Reads the tooltip, (sa(iiay)ss): a picture's name, pictures, a title and a text. Many programs give the title alone.
static int read_tooltip(sd_bus_message *message, struct item *item) {
	const char *icon, *title, *text;
	int result = sd_bus_message_enter_container(message, 'r', "sa(iiay)ss");
	if (result < 0 || (result = sd_bus_message_read(message, "s", &icon)) < 0 ||
			(result = read_pictures(message, item, false)) < 0 ||
			(result = sd_bus_message_read(message, "ss", &title, &text)) < 0) {
		return result;
	}
	char *both = NULL;
	if (asprintf(&both, "%s%s%s", title, title[0] && text[0] ? "\n" : "", text) >= 0) {
		free(item->text);
		item->text = both;
	}
	return sd_bus_message_exit_container(message);
}

static int read_property(sd_bus_message *message, const char *key, struct item *item, bool attention) {
	const char *contents, *text;
	char type;
	int result = sd_bus_message_peek_type(message, &type, &contents);
	if (result < 0 || (result = sd_bus_message_enter_container(message, 'v', contents)) < 0) {
		return result;
	}
	if (strcmp(contents, "s") == 0 || strcmp(contents, "o") == 0) {
		result = sd_bus_message_read_basic(message, contents[0], &text);
		if (result < 0) {
			return result;
		} else if (strcmp(key, "Id") == 0) {
			replace(&item->name, text);
		} else if (strcmp(key, "Title") == 0) {
			replace(&item->title, text);
		} else if (strcmp(key, "Menu") == 0 && contents[0] == 'o') {
			replace(&item->menu, text);
		} else if (strcmp(key, "Status") == 0) {
			item->shown = strcmp(text, "Passive") != 0;
			item->attention = strcmp(text, "NeedsAttention") == 0;
		}
	} else if (strcmp(contents, "a(iiay)") == 0 && strcmp(key, "IconPixmap") == 0) {
		result = read_pictures(message, item, !attention || !item->pixels);
	} else if (strcmp(contents, "a(iiay)") == 0 && strcmp(key, "AttentionIconPixmap") == 0) {
		result = read_pictures(message, item, attention);
	} else if (strcmp(contents, "(sa(iiay)ss)") == 0 && strcmp(key, "ToolTip") == 0) {
		result = read_tooltip(message, item);
	} else {
		result = sd_bus_message_skip(message, contents);
	}
	return result < 0 ? result : sd_bus_message_exit_container(message);
}

static int read_properties(sd_bus_message *message, struct item *item) {
	int result = sd_bus_message_enter_container(message, 'a', "{sv}");
	while (result >= 0 && (result = sd_bus_message_enter_container(message, 'e', "sv")) > 0) {
		const char *key;
		if ((result = sd_bus_message_read(message, "s", &key)) < 0 ||
				(result = read_property(message, key, item, item->attention)) < 0 ||
				(result = sd_bus_message_exit_container(message)) < 0) {
			return result;
		}
	}
	return result < 0 ? result : sd_bus_message_exit_container(message);
}

static int menu_changed(sd_bus_message *message, void *data, sd_bus_error *error) {
	ask_menu(data);
	return 0;
}

static int item_said(sd_bus_message *message, void *data, sd_bus_error *error) {
	struct item *item = data;
	item->asking = sd_bus_slot_unref(item->asking);
	if (sd_bus_message_is_method_error(message, NULL)) {
		// One that says nothing of itself cannot be shown, but may yet.
		return 0;
	}
	bool had = item->menu && item->menu[0], attended = item->attention, shown = item->shown;
	char *before = had ? strdup(item->menu) : NULL;
	// Twice, since which picture to take is its status's to say, wherever among the rest that is.
	clear_picture(item);
	if (read_properties(message, item) >= 0 && item->attention != attended) {
		clear_picture(item);
		sd_bus_message_rewind(message, true);
		read_properties(message, item);
	}
	item->looked = item->looked && item->attention;
	item->known = true;
	// A program without a menu may name an object that is not there.
	bool has = item->menu && item->menu[0] && strcmp(item->menu, "/") != 0 && strcmp(item->menu, "/NO_DBUSMENU") != 0;
	if (has && (!before || strcmp(before, item->menu) != 0)) {
		item->menu_changes = sd_bus_slot_unref(item->menu_changes);
		sd_bus_match_signal_async(bridge.bus, &item->menu_changes, item->owner, item->menu, MENU_INTERFACE, NULL,
			menu_changed, NULL, item);
		ask_menu(item);
	}
	free(before);
	send_item(item);
	if (item->shown != shown || item->attention != attended) {
		notices_item_changed(item);
	}
	if (item->stale) {
		ask(item);
	}
	return 0;
}

static void ask(struct item *item) {
	item->stale = item->asking != NULL;
	if (!item->asking) {
		sd_bus_call_method_async(bridge.bus, &item->asking, item->owner, item->path, "org.freedesktop.DBus.Properties",
			"GetAll", item_said, item, "s", ITEM_INTERFACE);
	}
}

static int item_changed(sd_bus_message *message, void *data, sd_bus_error *error) {
	ask(data);
	return 0;
}

// Its menus.

// A row as the program has it, before it is known whether it opens a menu.
struct row {
	struct desktop_bridge_tray_row row;
	bool visible;
	const char *label;
};

static int read_row_property(sd_bus_message *message, const char *key, struct row *into) {
	const char *contents, *text;
	char type;
	int number;
	int result = sd_bus_message_peek_type(message, &type, &contents);
	if (result < 0 || (result = sd_bus_message_enter_container(message, 'v', contents)) < 0) {
		return result;
	}
	if (strcmp(contents, "s") == 0) {
		if ((result = sd_bus_message_read(message, "s", &text)) < 0) {
			return result;
		} else if (strcmp(key, "label") == 0) {
			into->label = text;
		} else if (strcmp(key, "type") == 0 && strcmp(text, "separator") == 0) {
			into->row.flags |= DESKTOP_BRIDGE_ROW_SEPARATOR;
		} else if (strcmp(key, "children-display") == 0 && strcmp(text, "submenu") == 0) {
			into->row.flags |= DESKTOP_BRIDGE_ROW_MENU;
		} else if (strcmp(key, "toggle-type") == 0 && strcmp(text, "radio") == 0) {
			into->row.flags |= DESKTOP_BRIDGE_ROW_RADIO;
		}
	} else if (strcmp(contents, "b") == 0 || strcmp(contents, "i") == 0) {
		if ((result = sd_bus_message_read_basic(message, contents[0], &number)) < 0) {
			return result;
		} else if (strcmp(key, "enabled") == 0 && !number) {
			into->row.flags |= DESKTOP_BRIDGE_ROW_DISABLED;
		} else if (strcmp(key, "visible") == 0) {
			into->visible = number;
		} else if (strcmp(key, "toggle-state") == 0 && number == 1) {
			into->row.flags |= DESKTOP_BRIDGE_ROW_ON;
		}
	} else {
		result = sd_bus_message_skip(message, contents);
	}
	return result < 0 ? result : sd_bus_message_exit_container(message);
}

// Adds a row, with its label as it is drawn: an underscore marks the letter after it as its key, and two are one.
static void add_row(FILE *to, struct row *row) {
	char label[256];
	size_t length = 0;
	for (const char *at = row->label; *at && length < sizeof(label) - 1; ++at) {
		if (*at == '_' && *++at == 0) {
			break;
		}
		label[length++] = *at;
	}
	row->row.length = length;
	fwrite(&row->row, sizeof(row->row), 1, to);
	fwrite(label, 1, length, to);
}

// Reads a menu's entry, (ia{sv}av), and the entries of the menu it opens, if it opens one.
static int read_entry(sd_bus_message *message, int32_t menu, FILE *to, size_t *count, int depth) {
	struct row row = {.row.menu = menu, .visible = true, .label = ""};
	int result = sd_bus_message_enter_container(message, 'r', "ia{sv}av");
	if (result < 0 || (result = sd_bus_message_read(message, "i", &row.row.row)) < 0 ||
			(result = sd_bus_message_enter_container(message, 'a', "{sv}")) < 0) {
		return result;
	}
	while ((result = sd_bus_message_enter_container(message, 'e', "sv")) > 0) {
		const char *key;
		if ((result = sd_bus_message_read(message, "s", &key)) < 0 || (result = read_row_property(message, key, &row)) < 0 ||
				(result = sd_bus_message_exit_container(message)) < 0) {
			return result;
		}
	}
	if (result < 0 || (result = sd_bus_message_exit_container(message)) < 0) {
		return result;
	}
	// The first is the menu itself.
	if (depth && row.visible && *count < MOST_ROWS) {
		add_row(to, &row);
		++*count;
	}
	if (depth == MOST_DEPTH || !row.visible) {
		return (result = sd_bus_message_skip(message, "av")) < 0 ? result : sd_bus_message_exit_container(message);
	}
	if ((result = sd_bus_message_enter_container(message, 'a', "v")) < 0) {
		return result;
	}
	while ((result = sd_bus_message_enter_container(message, 'v', "(ia{sv}av)")) > 0) {
		if ((result = read_entry(message, row.row.row, to, count, depth + 1)) < 0 ||
				(result = sd_bus_message_exit_container(message)) < 0) {
			return result;
		}
	}
	return result < 0 || (result = sd_bus_message_exit_container(message)) < 0 ? result
																			   : sd_bus_message_exit_container(message);
}

static int menu_said(sd_bus_message *message, void *data, sd_bus_error *error) {
	struct item *item = data;
	item->asking_menu = sd_bus_slot_unref(item->asking_menu);
	uint32_t revision;
	char *rows = NULL;
	size_t length = 0, count = 0;
	FILE *to = open_text(&rows, &length);
	int result = sd_bus_message_is_method_error(message, NULL) ? -ENOENT : sd_bus_message_read(message, "u", &revision);
	result = result < 0 ? result : read_entry(message, 0, to, &count, 0);
	fclose(to);
	if (result >= 0 && length <= DESKTOP_BRIDGE_MOST_PAYLOAD - sizeof(struct desktop_bridge_tray_item)) {
		free(item->rows);
		item->rows = rows;
		item->rows_length = length;
		bool had = item->has_menu;
		item->has_menu = count > 0;
		if (had != item->has_menu && item->known) {
			send_item(item);
		}
		send_menu(item);
	} else {
		free(rows);
	}
	if (item->menu_stale) {
		ask_menu(item);
	}
	return 0;
}

static void ask_menu(struct item *item) {
	item->menu_stale = item->asking_menu != NULL;
	if (!item->asking_menu) {
		sd_bus_call_method_async(bridge.bus, &item->asking_menu, item->owner, item->menu, MENU_INTERFACE, "GetLayout",
			menu_said, item, "iias", 0, -1, 0);
	}
}

// What programs ask of the watcher.

static int item_left(sd_bus_track *track, void *data) {
	item_end(data);
	return 0;
}

// Takes an item: by the path of its object, or by a name of the program's, whose object then has the usual path.
static int register_item(sd_bus_message *message, void *data, sd_bus_error *error) {
	const char *service;
	int result = sd_bus_message_read(message, "s", &service);
	if (result < 0) {
		return result;
	}
	const char *owner = sd_bus_message_get_sender(message), *path = service[0] == '/' ? service : ITEM_PATH;
	struct item *item;
	wl_list_for_each(item, &tray.all, link) {
		if (strcmp(item->owner, owner) == 0 && strcmp(item->path, path) == 0) {
			ask(item);
			return sd_bus_reply_method_return(message, "");
		}
	}
	if (!sd_bus_object_path_is_valid(path) || wl_list_length(&tray.all) >= MOST_ITEMS) {
		return -EINVAL;
	}
	item = calloc(1, sizeof(*item));
	if (!item) {
		return -ENOMEM;
	}
	wl_list_insert(&tray.all, &item->link);
	item->id = ++tray.next;
	item->owner = strdup(owner);
	item->path = strdup(path);
	item->process = program_process(message);
	if (!item->owner || !item->path || sd_bus_track_new(bridge.bus, &item->track, item_left, item) < 0 ||
			sd_bus_track_add_sender(item->track, message) < 0 ||
			sd_bus_match_signal_async(bridge.bus, &item->changes, owner, path, ITEM_INTERFACE, NULL, item_changed, NULL,
				item) < 0) {
		item_free(item);
		return -ENOMEM;
	}
	ask(item);
	char name[512];
	snprintf(name, sizeof(name), "%s%s", owner, path);
	sd_bus_emit_signal(bridge.bus, WATCHER_PATH, WATCHER_NAME, "StatusNotifierItemRegistered", "s", name);
	return sd_bus_reply_method_return(message, "");
}

// Another host, as a panel of a program's own would be. There is one already.
static int register_host(sd_bus_message *message, void *data, sd_bus_error *error) {
	return sd_bus_reply_method_return(message, "");
}

static int registered(sd_bus *bus, const char *path, const char *interface, const char *property, sd_bus_message *reply,
		void *data, sd_bus_error *error) {
	int result = sd_bus_message_open_container(reply, 'a', "s");
	struct item *item;
	wl_list_for_each(item, &tray.all, link) {
		char name[512];
		snprintf(name, sizeof(name), "%s%s", item->owner, item->path);
		result = result < 0 ? result : sd_bus_message_append(reply, "s", name);
	}
	return result < 0 ? result : sd_bus_message_close_container(reply);
}

static int has_host(sd_bus *bus, const char *path, const char *interface, const char *property, sd_bus_message *reply,
		void *data, sd_bus_error *error) {
	return sd_bus_message_append(reply, "b", true);
}

static int protocol(sd_bus *bus, const char *path, const char *interface, const char *property, sd_bus_message *reply,
		void *data, sd_bus_error *error) {
	return sd_bus_message_append(reply, "i", 0);
}

static const sd_bus_vtable watcher_methods[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("RegisterStatusNotifierItem", "s", "", register_item, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("RegisterStatusNotifierHost", "s", "", register_host, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_PROPERTY("RegisteredStatusNotifierItems", "as", registered, 0, 0),
	SD_BUS_PROPERTY("IsStatusNotifierHostRegistered", "b", has_host, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_PROPERTY("ProtocolVersion", "i", protocol, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_SIGNAL("StatusNotifierItemRegistered", "s", 0),
	SD_BUS_SIGNAL("StatusNotifierItemUnregistered", "s", 0),
	SD_BUS_SIGNAL("StatusNotifierHostRegistered", "", 0),
	SD_BUS_VTABLE_END,
};

// What the host says a person did.

static void menu_event(struct item *item, int32_t id, const char *event) {
	sd_bus_call_method_async(bridge.bus, NULL, item->owner, item->menu, MENU_INTERFACE, "Event", NULL, NULL, "isvu", id,
		event, "i", 0, 0);
}

void tray_handle_used(const struct desktop_bridge_tray_used *used) {
	struct item *item = tray_find(used->item);
	if (!item || !bridge.bus) {
		return;
	}
	// With this a window of the program's can come forward, which the host allows for what a person chose. A program that
	// does not know the call goes on without.
	if (used->use != DESKTOP_BRIDGE_TRAY_OPENED) {
		sd_bus_call_method_async(bridge.bus, NULL, item->owner, item->path, ITEM_INTERFACE, "ProvideXdgActivationToken",
			NULL, NULL, "s", STANDING_TOKEN);
	}
	switch (used->use) {
	case DESKTOP_BRIDGE_TRAY_PRESSED:
		sd_bus_call_method_async(bridge.bus, NULL, item->owner, item->path, ITEM_INTERFACE, "Activate", NULL, NULL, "ii", 0,
			0);
		break;
	case DESKTOP_BRIDGE_TRAY_OPENED:
		if (item->has_menu) {
			// Some fill a menu only as it opens.
			sd_bus_call_method_async(bridge.bus, NULL, item->owner, item->menu, MENU_INTERFACE, "AboutToShow", NULL, NULL,
				"i", used->row);
			menu_event(item, used->row, "opened");
			ask_menu(item);
		}
		break;
	case DESKTOP_BRIDGE_TRAY_CHOSEN:
		if (item->has_menu) {
			menu_event(item, used->row, "clicked");
		}
		break;
	}
	bus_watch();
}

bool tray_busy(void) {
	return !wl_list_empty(&tray.all);
}

bool tray_is_shown(const struct item *item) {
	return item->shown;
}

bool tray_attention(const struct item *item) {
	return item->shown && item->attention && !item->looked && !program_window(item->process, "", item->name ? item->name : "");
}

void tray_looked(struct item *item) {
	item->looked = item->attention;
}

struct item *tray_of(pid_t process, const char *entry, const char *application) {
	struct item *item;
	wl_list_for_each(item, &tray.all, link) {
		if (item->shown && program_is_part(process, item->process)) {
			return item;
		}
	}
	wl_list_for_each(item, &tray.all, link) {
		if (item->shown && item->name && item->name[0] &&
				(strcasecmp(item->name, entry) == 0 || strcasecmp(item->name, application) == 0)) {
			return item;
		}
	}
	return NULL;
}

void tray_each(void (*visit)(struct item *item)) {
	struct item *item, *next;
	wl_list_for_each_safe(item, next, &tray.all, link) {
		visit(item);
	}
}

void tray_welcomed(void) {
	struct item *item;
	wl_list_for_each_reverse(item, &tray.all, link) {
		if (item->known) {
			send_item(item);
			send_menu(item);
		}
	}
}

int tray_offer(void) {
	int result = sd_bus_add_object_vtable(bridge.bus, NULL, WATCHER_PATH, WATCHER_NAME, watcher_methods, NULL);
	return result < 0 ? result : sd_bus_request_name(bridge.bus, WATCHER_NAME, 0);
}

void tray_disconnected(void) {
	struct item *item, *next;
	wl_list_for_each_safe(item, next, &tray.all, link) {
		struct desktop_bridge_tray_item gone = {.item = item->id};
		host_send(DESKTOP_BRIDGE_TRAY_GONE, &gone, sizeof(gone), NULL, 0);
		item_free(item);
	}
}

void tray_start(void) {
	wl_list_init(&tray.all);
}
