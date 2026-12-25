// The notifications programs send, as the notification server of a desktop of Linux's takes them
// (https://specifications.freedesktop.org/notification-spec). The host keeps no list of notifications: what a program's
// are about is the status of the window it used last, or of its tray icon while it has none, until a person looks there.
// A critical one, or an incoming call, interrupts. See services/vms/bridge.md in DesktopOS.
#include "bridge.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>

#define NOTICES_NAME "org.freedesktop.Notifications"
#define NOTICES_PATH "/org/freedesktop/Notifications"

// The most notifications kept, of all programs. The oldest goes for one more.
#define MOST_NOTICES 256

// How long one that asks not to be kept lasts, where it does not say.
#define TRANSIENT_MILLISECONDS 5000

// The most buttons a toast of the host's has.
#define MOST_BUTTONS 3

// The notification specification's reasons for one to close.
enum { EXPIRED = 1, DISMISSED = 2, WITHDRAWN = 3 };

struct button {
	// What the program knows it by, and what it says.
	char *key, *title;
};

// Where a notification shows: a window, or a tray icon, or nowhere.
struct place {
	struct window *window;
	struct item *item;
};

struct notice {
	struct wl_list link;
	uint32_t id;
	// The program that sent it: its connection to the bus, its process, and what it calls itself.
	char *sender;
	pid_t process;
	char *entry, *application;
	// What it is part of the status of.
	struct place place;

	char *title, *text;
	// Whether it interrupts, and what as: desktop_bridge_status_kind.
	bool critical;
	uint32_t kind;
	// Whether it is there after a person has answered it, and whether choosing it means something to the program.
	bool resident, opens;
	struct button buttons[MOST_BUTTONS];
	size_t button_count;
	// Ends one that asks not to be kept.
	struct wl_event_source *timer;
};

static struct {
	// The newest first.
	struct wl_list all;
	uint32_t next;
} notices;

static void notice_clear(struct notice *notice) {
	for (size_t index = 0; index < notice->button_count; ++index) {
		free(notice->buttons[index].key);
		free(notice->buttons[index].title);
	}
	notice->button_count = 0;
	free(notice->sender);
	free(notice->entry);
	free(notice->application);
	free(notice->title);
	free(notice->text);
	if (notice->timer) {
		wl_event_source_remove(notice->timer);
		notice->timer = NULL;
	}
}

static void notice_free(struct notice *notice) {
	wl_list_remove(&notice->link);
	notice_clear(notice);
	free(notice);
}

static struct notice *notice_find(uint32_t id) {
	struct notice *notice;
	wl_list_for_each(notice, &notices.all, link) {
		if (notice->id == id) {
			return notice;
		}
	}
	return NULL;
}

static bool nowhere(struct place place) {
	return !place.window && !place.item;
}

static bool same(struct place left, struct place right) {
	return left.window == right.window && left.item == right.item;
}

// The program's window, or its tray icon.
static struct place place_of(pid_t process, const char *entry, const char *application) {
	struct place place = {.window = program_window(process, entry, application)};
	if (!place.window) {
		place.item = tray_of(process, entry, application);
	}
	return place;
}

static void add_text(FILE *to, const char *text) {
	fwrite(text, 1, strlen(text) + 1, to);
}

// Tells the host what the notifications there come to: the newest that interrupts, or the newest and how many others
// there are, or nothing. An icon whose program would have a person look at it is something new too.
static void tell(struct place place) {
	if (nowhere(place) || (place.window && !window_is_open(place.window))) {
		return;
	}
	struct notice *notice, *shown = NULL;
	uint32_t count = 0;
	wl_list_for_each(notice, &notices.all, link) {
		if (!same(notice->place, place)) {
			continue;
		}
		++count;
		if (!shown || (notice->critical && !shown->critical)) {
			shown = notice;
		}
	}
	struct desktop_bridge_status status = {
		.window = place.window ? place.window->id : 0,
		.item = place.item ? tray_id(place.item) : 0,
		.state = DESKTOP_BRIDGE_STATUS_NONE,
	};
	char *text = NULL;
	size_t length = 0;
	FILE *to = open_memstream(&text, &length);
	if (!to) {
		abort();
	}
	if (shown) {
		status.state = shown->critical ? DESKTOP_BRIDGE_STATUS_CRITICAL : DESKTOP_BRIDGE_STATUS_NEW;
		status.kind = shown->kind;
		status.others = shown->critical ? 0 : count - 1;
		// Some have only a text, and the name of the program is all that is left to say of one with neither.
		const char *title = shown->title[0] ? shown->title : shown->text[0] ? shown->text : shown->application;
		add_text(to, title);
		add_text(to, title == shown->title ? shown->text : "");
		for (size_t index = 0; index < shown->button_count; ++index) {
			char name[32];
			snprintf(name, sizeof(name), "%u-%zu", shown->id, index);
			add_text(to, name);
			add_text(to, shown->buttons[index].title);
		}
	} else if (place.item && tray_attention(place.item)) {
		status.state = DESKTOP_BRIDGE_STATUS_NEW;
		add_text(to, "");
		add_text(to, "");
	}
	fclose(to);
	if (length <= DESKTOP_BRIDGE_MOST_PAYLOAD - sizeof(status)) {
		host_send(DESKTOP_BRIDGE_STATUS, &status, sizeof(status), text, length);
	}
	free(text);
}

static void signal_closed(const char *sender, uint32_t id, uint32_t reason) {
	if (bridge.bus) {
		sd_bus_emit_signal_to(bridge.bus, sender, NOTICES_PATH, NOTICES_NAME, "NotificationClosed", "uu", id, reason);
		bus_watch();
	}
}

// Ends a notification, and tells its program why. The host is told by whoever calls.
static void notice_end(struct notice *notice, uint32_t reason) {
	signal_closed(notice->sender, notice->id, reason);
	notice_free(notice);
}

static int notice_expired(void *data) {
	struct notice *notice = data;
	struct place place = notice->place;
	notice_end(notice, EXPIRED);
	tell(place);
	return 0;
}

// Tells the program that a person chose what it knows by `key`, with a token with which its window can come forward, and
// ends the notification, which the specification has a program expect.
static void notice_choose(struct notice *notice, const char *key) {
	if (bridge.bus) {
		sd_bus_emit_signal_to(bridge.bus, notice->sender, NOTICES_PATH, NOTICES_NAME, "ActivationToken", "us",
			notice->id, STANDING_TOKEN);
		sd_bus_emit_signal_to(bridge.bus, notice->sender, NOTICES_PATH, NOTICES_NAME, "ActionInvoked", "us", notice->id,
			key);
		bus_watch();
	}
	if (!notice->resident) {
		notice_end(notice, DISMISSED);
	}
}

// Finds another place for the notifications of one that is gone, or ends them.
static void leave(struct place place) {
	struct notice *notice, *next;
	wl_list_for_each_safe(notice, next, &notices.all, link) {
		if (!same(notice->place, place)) {
			continue;
		}
		notice->place = place_of(notice->process, notice->entry, notice->application);
		if (nowhere(notice->place)) {
			notice_end(notice, EXPIRED);
		} else {
			tell(notice->place);
		}
	}
}

static void tell_item(struct item *item) {
	tell((struct place){.item = item});
}

void notices_window_gone(struct window *window) {
	leave((struct place){.window = window});
	// An icon of its program's may now be all there is of it.
	tray_each(tell_item);
}

void notices_window_opened(struct window *window) {
	struct notice *notice;
	bool moved = false;
	wl_list_for_each(notice, &notices.all, link) {
		if (notice->place.item && program_window(notice->process, notice->entry, notice->application) == window) {
			notice->place = (struct place){.window = window};
			moved = true;
		}
	}
	if (moved) {
		tell((struct place){.window = window});
	}
	tray_each(tell_item);
}

void notices_item_gone(struct item *item) {
	leave((struct place){.item = item});
}

void notices_item_changed(struct item *item) {
	if (tray_is_shown(item)) {
		tell_item(item);
	} else {
		leave((struct place){.item = item});
	}
}

// What programs call.

// What a notification's hints say that the host shows.
struct hints {
	uint32_t urgency;
	int transient, resident;
	const char *category, *entry;
};

// Reads a hint that is a number or a switch, whichever type a program gives it.
static int read_number(sd_bus_message *message, const char *type, uint32_t *into) {
	union {
		uint8_t byte;
		int number;
		uint32_t natural;
	} value = {0};
	int result = sd_bus_message_read_basic(message, type[0], &value);
	*into = type[0] == 'y' ? value.byte : value.natural;
	return result;
}

static int read_hint(sd_bus_message *message, const char *key, struct hints *hints) {
	const char *contents;
	char type;
	int result = sd_bus_message_peek_type(message, &type, &contents);
	if (result < 0 || (result = sd_bus_message_enter_container(message, 'v', contents)) < 0) {
		return result;
	}
	bool text = strcmp(contents, "s") == 0;
	bool number = strlen(contents) == 1 && strchr("ybiu", contents[0]);
	uint32_t value = 0;
	if (number) {
		result = read_number(message, contents, &value);
		if (strcmp(key, "urgency") == 0) {
			hints->urgency = value;
		} else if (strcmp(key, "transient") == 0) {
			hints->transient = value != 0;
		} else if (strcmp(key, "resident") == 0) {
			hints->resident = value != 0;
		}
	} else if (text && strcmp(key, "category") == 0) {
		result = sd_bus_message_read(message, "s", &hints->category);
	} else if (text && strcmp(key, "desktop-entry") == 0) {
		result = sd_bus_message_read(message, "s", &hints->entry);
	} else {
		result = sd_bus_message_skip(message, contents);
	}
	return result < 0 ? result : sd_bus_message_exit_container(message);
}

static int read_hints(sd_bus_message *message, struct hints *hints) {
	int result = sd_bus_message_enter_container(message, 'a', "{sv}");
	while (result >= 0 && (result = sd_bus_message_enter_container(message, 'e', "sv")) > 0) {
		const char *key;
		if ((result = sd_bus_message_read(message, "s", &key)) < 0 || (result = read_hint(message, key, hints)) < 0 ||
				(result = sd_bus_message_exit_container(message)) < 0) {
			return result;
		}
	}
	return result < 0 ? result : sd_bus_message_exit_container(message);
}

// Reads the actions, in pairs of a key and a title. "default" is choosing the notification itself, and has no button.
static int read_actions(sd_bus_message *message, struct notice *notice) {
	int result = sd_bus_message_enter_container(message, 'a', "s");
	const char *key, *title;
	while (result >= 0 && (result = sd_bus_message_read(message, "s", &key)) > 0) {
		if ((result = sd_bus_message_read(message, "s", &title)) <= 0) {
			break;
		}
		if (strcmp(key, "default") == 0) {
			notice->opens = true;
		} else if (title[0] && notice->button_count < MOST_BUTTONS) {
			struct button *button = &notice->buttons[notice->button_count++];
			button->key = strdup(key);
			button->title = strdup(title);
			if (!button->key || !button->title) {
				abort();
			}
		}
	}
	return result < 0 ? result : sd_bus_message_exit_container(message);
}

static bool begins(const char *text, const char *with) {
	return strncmp(text, with, strlen(with)) == 0;
}

static char *kept(const char *text) {
	char *copy = strdup(text ? text : "");
	if (!copy) {
		abort();
	}
	return copy;
}

static int notify(sd_bus_message *message, void *data, sd_bus_error *error) {
	const char *application, *icon, *title, *text;
	uint32_t replaces;
	int32_t timeout;
	struct hints hints = {.urgency = 1};
	struct notice read = {0};
	int result;
	if ((result = sd_bus_message_read(message, "susss", &application, &replaces, &icon, &title, &text)) < 0 ||
			(result = read_actions(message, &read)) < 0 || (result = read_hints(message, &hints)) < 0 ||
			(result = sd_bus_message_read(message, "i", &timeout)) < 0) {
		notice_clear(&read);
		return result;
	}

	// One that replaces another is newer than those since, and may be another program's: a script's notify-send is a
	// program of its own each time.
	struct notice *notice = replaces ? notice_find(replaces) : NULL;
	struct place before = {0};
	if (notice) {
		before = notice->place;
		read.id = notice->id;
		notice_free(notice);
	} else {
		read.id = replaces ? replaces : ++notices.next;
	}
	read.sender = kept(sd_bus_message_get_sender(message));
	read.process = program_process(message);
	read.entry = kept(hints.entry);
	read.application = kept(application);
	read.title = kept(title);
	read.text = kept(text);
	bool call = hints.category && strcmp(hints.category, "call.incoming") == 0;
	bool alarm = hints.category && begins(hints.category, "alarm");
	read.critical = call || hints.urgency >= 2;
	read.kind = !read.critical ? DESKTOP_BRIDGE_STATUS_OTHER
		: call                 ? DESKTOP_BRIDGE_STATUS_CALL
		: alarm                ? DESKTOP_BRIDGE_STATUS_ALARM
							   : DESKTOP_BRIDGE_STATUS_OTHER;
	read.resident = hints.resident;
	read.place = place_of(read.process, read.entry, read.application);
	if (nowhere(read.place)) {
		read.place = before;
	}

	uint32_t id = read.id;
	result = sd_bus_reply_method_return(message, "u", id);
	if (nowhere(read.place)) {
		// There is nowhere for it to show.
		signal_closed(read.sender, id, EXPIRED);
		notice_clear(&read);
	} else {
		notice = calloc(1, sizeof(*notice));
		if (!notice) {
			abort();
		}
		*notice = read;
		wl_list_insert(&notices.all, &notice->link);
		if (hints.transient) {
			notice->timer = wl_event_loop_add_timer(bridge.loop, notice_expired, notice);
			wl_event_source_timer_update(notice->timer, timeout > 0 ? timeout : TRANSIENT_MILLISECONDS);
		}
		if (wl_list_length(&notices.all) > MOST_NOTICES) {
			struct notice *oldest = wl_container_of(notices.all.prev, oldest, link);
			struct place of = oldest->place;
			notice_end(oldest, EXPIRED);
			tell(of);
		}
		tell(notice->place);
	}
	if (!same(before, read.place)) {
		tell(before);
	}
	return result;
}

static int close_notification(sd_bus_message *message, void *data, sd_bus_error *error) {
	uint32_t id;
	int result = sd_bus_message_read(message, "u", &id);
	if (result < 0) {
		return result;
	}
	result = sd_bus_reply_method_return(message, "");
	struct notice *notice = notice_find(id);
	if (notice) {
		struct place place = notice->place;
		notice_end(notice, WITHDRAWN);
		tell(place);
	}
	return result;
}

static int get_capabilities(sd_bus_message *message, void *data, sd_bus_error *error) {
	return sd_bus_reply_method_return(message, "as", 3, "actions", "body", "persistence");
}

static int get_server_information(sd_bus_message *message, void *data, sd_bus_error *error) {
	return sd_bus_reply_method_return(message, "ssss", "DesktopOS", "DesktopOS", "1", "1.2");
}

static const sd_bus_vtable notices_methods[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("Notify", "susssasa{sv}i", "u", notify, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("CloseNotification", "u", "", close_notification, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("GetCapabilities", "", "as", get_capabilities, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("GetServerInformation", "", "ssss", get_server_information, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_SIGNAL("NotificationClosed", "uu", 0),
	SD_BUS_SIGNAL("ActionInvoked", "us", 0),
	SD_BUS_SIGNAL("ActivationToken", "us", 0),
	SD_BUS_VTABLE_END,
};

// What the host says.

// The notification the status there shows: the newest that interrupts, or the newest.
static struct notice *shown_on(struct place place) {
	struct notice *notice, *shown = NULL;
	wl_list_for_each(notice, &notices.all, link) {
		if (same(notice->place, place) && (!shown || (notice->critical && !shown->critical))) {
			shown = notice;
		}
	}
	return shown;
}

void notices_handle_answered(const struct desktop_bridge_answered *answered, const char *name, size_t length) {
	struct place place = {
		.window = answered->window ? window_find(answered->window) : NULL,
		.item = answered->item ? tray_find(answered->item) : NULL,
	};
	struct notice *notice, *next;
	if (nowhere(place)) {
		return;
	}
	// A critical one that means nothing to its program goes on as it is.
	bool changed = true;
	switch (answered->answer) {
	case DESKTOP_BRIDGE_ANSWER_SEEN:
		wl_list_for_each_safe(notice, next, &notices.all, link) {
			if (same(notice->place, place) && !notice->critical) {
				notice_end(notice, DISMISSED);
			}
		}
		if (place.item) {
			tray_looked(place.item);
		}
		break;
	case DESKTOP_BRIDGE_ANSWER_CHOSEN:
		// One that means nothing to its program has done all it can by the window's coming forward.
		notice = shown_on(place);
		changed = notice && notice->opens;
		if (changed) {
			notice_choose(notice, "default");
		}
		break;
	case DESKTOP_BRIDGE_ANSWER_PRESSED: {
		char copy[32];
		unsigned id;
		size_t index;
		snprintf(copy, sizeof(copy), "%.*s", (int)(length < sizeof(copy) ? length : 0), name);
		notice = sscanf(copy, "%u-%zu", &id, &index) == 2 ? notice_find(id) : NULL;
		if (notice && same(notice->place, place) && index < notice->button_count) {
			notice_choose(notice, notice->buttons[index].key);
		}
		break;
	}
	case DESKTOP_BRIDGE_ANSWER_DISMISSED:
		notice = shown_on(place);
		if (notice && notice->critical) {
			notice_end(notice, DISMISSED);
		}
		break;
	}
	if (changed) {
		tell(place);
	}
}

void notices_welcomed(void) {
	struct window *window;
	wl_list_for_each(window, &bridge.windows, link) {
		struct place place = {.window = window};
		if (shown_on(place)) {
			tell(place);
		}
	}
	tray_each(tell_item);
}

int notices_offer(void) {
	int result = sd_bus_add_object_vtable(bridge.bus, NULL, NOTICES_PATH, NOTICES_NAME, notices_methods, NULL);
	return result < 0 ? result : sd_bus_request_name(bridge.bus, NOTICES_NAME, 0);
}

// The programs that sent them can no longer be told of anything, nor say anything of them.
void notices_disconnected(void) {
	struct notice *notice, *next;
	wl_list_for_each_safe(notice, next, &notices.all, link) {
		struct place place = notice->place;
		notice_free(notice);
		tell(place);
	}
}

void notices_start(void) {
	wl_list_init(&notices.all);
}
