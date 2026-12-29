// The clipboard and drags, between programs here and the host's. What a program copies or drags is read from it at once
// and given to the host, which has no way to ask for it later; what the host has is read when a program asks.
#include "bridge.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>

// wlroots's own, in its xwayland/selection.h: whether an X11 program copied or selected it.
bool data_source_is_xwayland(struct wlr_data_source *source);
bool primary_selection_source_is_xwayland(struct wlr_primary_selection_source *source);

// The most the host's clipboard holds, and how long a program has to give what it copied.
#define MOST_BYTES (64u << 20)
#define PATIENCE_MILLISECONDS 5000

// What the host is given of a program's, in the order of the host's clipboard. Each names the same form in another way.
static const struct {
	const char *type;
	const char *host;
} exported[] = {
	{"text/uri-list", "text/uri-list"},
	{"text/plain;charset=utf-8", "text/plain"},
	{"UTF8_STRING", "text/plain"},
	{"text/plain", "text/plain"},
	{"STRING", "text/plain"},
	{"text/html", "text/html"},
	{"text/rtf", "text/rtf"},
	{"image/png", "image/png"},
	{"image/svg+xml", "image/svg+xml"},
};
#define FORMS (sizeof(exported) / sizeof(exported[0]))

// What a password manager offers beside a password.
static const char secret_type[] = "x-kde-passwordManagerHint";

// What a drag of something only its own program understands is called on the host.
static const char opaque_type[] = "application/x-desktop-linux-drag";

// One form being read from a program.
struct form {
	const char *host;
	int fd;
	struct wl_event_source *source;
	uint8_t *bytes;
	size_t size, capacity;
	bool failed;
};

// What is being read from a program, to give the host once all of it has come.
struct gathering {
	struct form forms[FORMS];
	size_t count, waiting;
	struct wl_event_source *patience;
	bool secret;
	// For a drag, what is said once it is read.
	bool drags;
	struct desktop_bridge_drag drag;
};
static struct gathering *copying, *dragging;

// The forms a program here last copied, while the host's clipboard has them.
static char copied_names[256];
static size_t copied_length;

static void offer_copied(void);
static void show_icon(struct desktop_bridge_drag *message);

static void gathering_end(struct gathering **at) {
	struct gathering *gathering = *at;
	if (!gathering) {
		return;
	}
	*at = NULL;
	for (size_t i = 0; i < gathering->count; ++i) {
		struct form *form = &gathering->forms[i];
		if (form->source) {
			wl_event_source_remove(form->source);
			close(form->fd);
		}
		free(form->bytes);
	}
	wl_event_source_remove(gathering->patience);
	free(gathering);
}

static void send_bytes(uint32_t type, const void *bytes, size_t size) {
	const uint8_t *at = bytes;
	while (size) {
		size_t part = size < DESKTOP_BRIDGE_MOST_PAYLOAD ? size : DESKTOP_BRIDGE_MOST_PAYLOAD;
		host_send(type, at, part, NULL, 0);
		at += part;
		size -= part;
	}
}

static void gathering_give(struct gathering **at) {
	struct gathering *gathering = *at;
	bool copies = !gathering->drags;
	copied_length = copies ? 0 : copied_length;
	for (size_t i = 0; i < gathering->count; ++i) {
		struct form *form = &gathering->forms[i];
		if (!form->failed && !form->source) {
			size_t length = strlen(form->host);
			host_send(DESKTOP_BRIDGE_ITEM, form->host, length, NULL, 0);
			send_bytes(DESKTOP_BRIDGE_ITEM_DATA, form->bytes, form->size);
			if (copies && copied_length + length < sizeof(copied_names)) {
				memcpy(copied_names + copied_length, form->host, length + 1);
				copied_length += length + 1;
			}
		}
	}
	if (gathering->drags) {
		show_icon(&gathering->drag);
		host_send(DESKTOP_BRIDGE_DRAG, &gathering->drag, sizeof(gathering->drag), NULL, 0);
	} else {
		struct window *window = input_focused();
		struct desktop_bridge_copy copy = {.window = window ? window->id : 0, .secret = gathering->secret};
		host_send(DESKTOP_BRIDGE_COPY, &copy, sizeof(copy), NULL, 0);
	}
	gathering_end(at);
	if (copies) {
		offer_copied();
	}
}

static struct gathering **gathering_of(struct form *form) {
	return copying && form >= copying->forms && form < copying->forms + FORMS ? &copying : &dragging;
}

static int form_readable(int fd, uint32_t mask, void *data) {
	struct form *form = data;
	struct gathering **at = gathering_of(form);
	for (;;) {
		if (form->size == form->capacity) {
			size_t capacity = form->capacity ? form->capacity * 2 : 16 << 10;
			uint8_t *bytes = form->size < MOST_BYTES ? realloc(form->bytes, capacity) : NULL;
			if (!bytes) {
				form->failed = true;
				break;
			}
			form->bytes = bytes;
			form->capacity = capacity;
		}
		ssize_t count = read(fd, form->bytes + form->size, form->capacity - form->size);
		if (count < 0 && errno == EINTR) {
			continue;
		}
		if (count < 0 && errno == EAGAIN) {
			return 0;
		}
		if (count <= 0) {
			form->failed = count < 0;
			break;
		}
		form->size += count;
	}
	wl_event_source_remove(form->source);
	form->source = NULL;
	close(form->fd);
	if (--(*at)->waiting == 0) {
		gathering_give(at);
	}
	return 0;
}

static int gathering_late(void *data) {
	struct gathering **at = data;
	if (*at) {
		gathering_give(at);
	}
	return 0;
}

static bool offers(struct wlr_data_source *source, const char *type) {
	char **each;
	wl_array_for_each(each, &source->mime_types) {
		if (strcmp(*each, type) == 0) {
			return true;
		}
	}
	return false;
}

static void gather(struct gathering **at, struct wlr_data_source *source, const struct desktop_bridge_drag *drag) {
	gathering_end(at);
	struct gathering *gathering = calloc(1, sizeof(*gathering));
	if (!gathering) {
		return;
	}
	*at = gathering;
	gathering->patience = wl_event_loop_add_timer(bridge.loop, gathering_late, at);
	wl_event_source_timer_update(gathering->patience, PATIENCE_MILLISECONDS);
	if (drag) {
		gathering->drags = true;
		gathering->drag = *drag;
	}
	gathering->secret = source && offers(source, secret_type);
	for (size_t i = 0; source && i < FORMS; ++i) {
		bool had = false;
		for (size_t j = 0; j < gathering->count; ++j) {
			had = had || strcmp(gathering->forms[j].host, exported[i].host) == 0;
		}
		int ends[2];
		if (had || !offers(source, exported[i].type) || pipe2(ends, O_CLOEXEC) < 0) {
			continue;
		}
		struct form *form = &gathering->forms[gathering->count++];
		form->host = exported[i].host;
		form->fd = ends[0];
		// The program's end stays as it expects it, and ours does not wait.
		fcntl(ends[0], F_SETFL, O_NONBLOCK);
		form->source = wl_event_loop_add_fd(bridge.loop, ends[0], WL_EVENT_READABLE, form_readable, form);
		++gathering->waiting;
		wlr_data_source_send(source, exported[i].type, ends[1]);
	}
	if (!gathering->count && drag) {
		gathering->forms[gathering->count++].host = opaque_type;
	}
	if (!gathering->waiting) {
		gathering_give(at);
	}
}

// What the host has, offered to programs here.
struct offer {
	struct wlr_data_source base;
	uint32_t source;
	struct wl_event_source *finished;
};
static struct offer *clipboard, *over;
// The window the host's drag was last over, whose program may read it after it is dropped.
static struct window *dragged_to;

// What a program asked the host for, which is written to it as it comes.
struct reading {
	struct wl_list link;
	uint32_t request;
	int fd;
	struct wl_event_source *writing;
	uint8_t *bytes;
	size_t sent, size;
	bool last;
};
static struct wl_list readings;
static uint32_t next_request = 1;

static void reading_end(struct reading *reading) {
	wl_list_remove(&reading->link);
	if (reading->writing) {
		wl_event_source_remove(reading->writing);
	}
	close(reading->fd);
	free(reading->bytes);
	free(reading);
}

static int reading_write(int fd, uint32_t mask, void *data) {
	struct reading *reading = data;
	while (reading->sent < reading->size) {
		ssize_t count = write(reading->fd, reading->bytes + reading->sent, reading->size - reading->sent);
		if (count < 0 && errno == EINTR) {
			continue;
		}
		if (count < 0 && errno == EAGAIN) {
			if (!reading->writing) {
				reading->writing =
					wl_event_loop_add_fd(bridge.loop, reading->fd, WL_EVENT_WRITABLE, reading_write, reading);
			}
			return 0;
		}
		if (count < 0) {
			// The program closed its end.
			reading_end(reading);
			return 0;
		}
		reading->sent += count;
	}
	reading->sent = reading->size = 0;
	if (reading->writing) {
		wl_event_source_remove(reading->writing);
		reading->writing = NULL;
	}
	if (reading->last) {
		reading_end(reading);
	}
	return 0;
}

static void offer_send(struct wlr_data_source *source, const char *type, int32_t fd) {
	struct offer *offer = wl_container_of(source, offer, base);
	struct window *window = offer->source == DESKTOP_BRIDGE_DRAGGED ? dragged_to : input_focused();
	struct reading *reading = calloc(1, sizeof(*reading));
	if (!reading || !host_ready()) {
		free(reading);
		close(fd);
		return;
	}
	const char *host = type;
	for (size_t i = 0; i < FORMS; ++i) {
		if (strcmp(exported[i].type, type) == 0) {
			host = exported[i].host;
		}
	}
	fcntl(fd, F_SETFL, O_NONBLOCK);
	reading->fd = fd;
	reading->request = next_request++;
	wl_list_insert(&readings, &reading->link);
	struct desktop_bridge_read message = {
		.request = reading->request, .source = offer->source, .window = window ? window->id : 0};
	host_send(DESKTOP_BRIDGE_READ, &message, sizeof(message), host, strlen(host));
}

static void offer_destroy(struct wlr_data_source *source) {
	struct offer *offer = wl_container_of(source, offer, base);
	if (clipboard == offer) {
		clipboard = NULL;
	}
	if (over == offer) {
		over = NULL;
	}
	if (offer->finished) {
		wl_event_source_remove(offer->finished);
	}
	free(offer);
}

static void accept_drag(struct window *window, uint32_t wayland) {
	if (!window || !window->id) {
		return;
	}
	struct desktop_bridge_accept accept = {
		.window = window->id,
		.action = wayland & WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE ? DESKTOP_BRIDGE_MOVING
			: wayland ? DESKTOP_BRIDGE_COPYING
					  : 0,
	};
	host_send(DESKTOP_BRIDGE_ACCEPT_DRAG, &accept, sizeof(accept), NULL, 0);
}

// The window the host's drag is over, and the action it was told the window takes.
static struct window *target;
static uint32_t accepted;

static void update_accepted(void) {
	struct wlr_data_source *source = bridge.seat->drag ? bridge.seat->drag->source : NULL;
	uint32_t action = source && source->accepted ? source->current_dnd_action : 0;
	if (target && action != accepted) {
		accepted = action;
		accept_drag(target, action);
	}
}

static void offer_accept(struct wlr_data_source *source, uint32_t serial, const char *type) {
	source->accepted = type != NULL;
	update_accepted();
}

static void offer_action(struct wlr_data_source *source, enum wl_data_device_manager_dnd_action action) {
	update_accepted();
}

static void offer_drop(struct wlr_data_source *source) {}

static void offer_over(void *data) {
	struct offer *offer = data;
	offer->finished = NULL;
	wlr_data_source_destroy(&offer->base);
}

static void offer_finish(struct wlr_data_source *source) {
	struct offer *offer = wl_container_of(source, offer, base);
	// Later, since who says so may still use it, and may end it.
	if (!offer->finished) {
		offer->finished = wl_event_loop_add_idle(bridge.loop, offer_over, offer);
	}
}

static const struct wlr_data_source_impl clipboard_offer = {.send = offer_send, .destroy = offer_destroy};
static const struct wlr_data_source_impl dragged_offer = {
	.send = offer_send,
	.destroy = offer_destroy,
	.accept = offer_accept,
	.dnd_drop = offer_drop,
	.dnd_finish = offer_finish,
	.dnd_action = offer_action,
};

static void add_type(struct wl_array *types, const char *type) {
	char **at = wl_array_add(types, sizeof(*at));
	if (at && !(*at = strdup(type))) {
		types->size -= sizeof(*at);
	}
}

static struct offer *offer_create(uint32_t from, const struct wlr_data_source_impl *impl, const char *names,
		size_t length) {
	struct offer *offer = calloc(1, sizeof(*offer));
	if (!offer) {
		return NULL;
	}
	offer->source = from;
	wlr_data_source_init(&offer->base, impl);
	for (const char *at = names, *end = names + length; at < end;) {
		size_t size = strnlen(at, end - at);
		if (at + size == end) {
			break;
		}
		bool known = false;
		for (size_t i = 0; i < FORMS; ++i) {
			if (strcmp(exported[i].host, at) == 0) {
				add_type(&offer->base.mime_types, exported[i].type);
				known = true;
			}
		}
		if (!known) {
			add_type(&offer->base.mime_types, at);
		}
		at += size + 1;
	}
	return offer;
}

// What the host last said of the drag over a window, for the drag that starts when it comes.
static char *dragged_names;
static size_t dragged_length;

static void offer_clipboard(const char *names, size_t length) {
	struct offer *offer = length ? offer_create(DESKTOP_BRIDGE_CLIPBOARD, &clipboard_offer, names, length) : NULL;
	wlr_seat_set_selection(bridge.seat, offer ? &offer->base : NULL, wl_display_next_serial(bridge.display));
	clipboard = offer;
}

void transfer_handle_formats(const struct desktop_bridge_formats *formats, const char *names, size_t length) {
	if (formats->source == DESKTOP_BRIDGE_DRAGGED) {
		free(dragged_names);
		dragged_names = malloc(length ? length : 1);
		dragged_length = dragged_names ? length : 0;
		memcpy(dragged_names, names, dragged_length);
		return;
	}
	gathering_end(&copying);
	copied_length = 0;
	offer_clipboard(names, length);
}

// Offers what a program here copied from the host once the program has ended, as a desktop's clipboard has it still.
static void offer_copied(void) {
	if (copied_length && !copying && !bridge.seat->selection_source) {
		offer_clipboard(copied_names, copied_length);
	}
}

static void selection_set(struct wl_listener *listener, void *data) {
	offer_copied();
}

void transfer_handle_data(const struct desktop_bridge_data *data, const void *bytes, size_t length) {
	struct reading *reading;
	wl_list_for_each(reading, &readings, link) {
		if (reading->request != data->request) {
			continue;
		}
		if (length) {
			uint8_t *grown = realloc(reading->bytes, reading->size + length);
			if (!grown) {
				reading_end(reading);
				return;
			}
			memcpy(grown + reading->size, bytes, length);
			reading->bytes = grown;
			reading->size += length;
		}
		reading->last = data->last;
		reading_write(reading->fd, 0, reading);
		return;
	}
}

// How long a program has to read text it is to paste, and after it has, to read it again.
#define UNREAD_MILLISECONDS 2000
#define READ_MILLISECONDS 500

// Text programs are to paste, copied and selected in the place of what a program here had, or the host. That is kept
// from being told that it is no longer copied, to be put back.
static struct {
	struct wlr_data_source *copied, *copied_before;
	struct wlr_primary_selection_source *selected, *selected_before;
	struct wl_listener copied_gone, selected_gone;
	struct wl_event_source *over;
	size_t length;
	char text[DESKTOP_BRIDGE_MOST_INSERTION];
} lent;

static void lent_read(int fd) {
	// A pipe has the room, and one that does not is of a program that will not read it.
	fcntl(fd, F_SETFL, O_NONBLOCK);
	if (write(fd, lent.text, lent.length) < 0) {
		LOG("a program did not take the text it is to paste");
	}
	close(fd);
	wl_event_source_timer_update(lent.over, READ_MILLISECONDS);
}

static void lent_copied_send(struct wlr_data_source *source, const char *type, int32_t fd) {
	lent_read(fd);
}

static void lent_selected_send(struct wlr_primary_selection_source *source, const char *type, int fd) {
	lent_read(fd);
}

static struct wlr_data_source *take_copied_before(void) {
	struct wlr_data_source *before = lent.copied_before;
	if (before) {
		wl_list_remove(&lent.copied_gone.link);
		lent.copied_before = NULL;
	}
	return before;
}

static struct wlr_primary_selection_source *take_selected_before(void) {
	struct wlr_primary_selection_source *before = lent.selected_before;
	if (before) {
		wl_list_remove(&lent.selected_gone.link);
		lent.selected_before = NULL;
	}
	return before;
}

static void copied_before_gone(struct wl_listener *listener, void *data) {
	take_copied_before();
}

static void selected_before_gone(struct wl_listener *listener, void *data) {
	take_selected_before();
}

// Something else is copied, or selected, so what was before the text is no longer.
static void lent_copied_destroy(struct wlr_data_source *source) {
	lent.copied = NULL;
	free(source);
	wlr_data_source_destroy(take_copied_before());
}

static void lent_selected_destroy(struct wlr_primary_selection_source *source) {
	lent.selected = NULL;
	free(source);
	wlr_primary_selection_source_destroy(take_selected_before());
}

// Puts back what was copied and selected. What an X11 program copied is the host's to give, as X told the program that
// something else is copied.
static void lent_end(void) {
	struct wlr_seat *seat = bridge.seat;
	wl_event_source_timer_update(lent.over, 0);
	if (lent.copied) {
		wlr_seat_set_selection(seat, take_copied_before(), seat->selection_serial);
	}
	if (lent.selected) {
		wlr_seat_set_primary_selection(seat, take_selected_before(), seat->primary_selection_serial);
	}
}

static int lent_over(void *data) {
	lent_end();
	return 0;
}

bool transfer_lend(const char *text, size_t length) {
	static const struct wlr_data_source_impl copied_impl = {.send = lent_copied_send, .destroy = lent_copied_destroy};
	static const struct wlr_primary_selection_source_impl selected_impl = {
		.send = lent_selected_send, .destroy = lent_selected_destroy};
	struct wlr_seat *seat = bridge.seat;
	lent_end();
	struct wlr_data_source *copied = length <= sizeof(lent.text) ? calloc(1, sizeof(*copied)) : NULL;
	struct wlr_primary_selection_source *selected = copied ? calloc(1, sizeof(*selected)) : NULL;
	if (!selected) {
		free(copied);
		return false;
	}
	memcpy(lent.text, text, length);
	lent.length = length;
	wlr_data_source_init(copied, &copied_impl);
	wlr_primary_selection_source_init(selected, &selected_impl);
	for (size_t i = 0; i < FORMS; ++i) {
		if (strcmp(exported[i].host, "text/plain") == 0) {
			add_type(&copied->mime_types, exported[i].type);
			add_type(&selected->mime_types, exported[i].type);
		}
	}

	// wlroots ends the source it replaces, which its program is told of, unless the seat has none.
	struct wlr_data_source *copied_before = seat->selection_source;
	if (copied_before && !data_source_is_xwayland(copied_before)) {
		wl_list_remove(&seat->WLR_PRIVATE.selection_source_destroy.link);
		seat->selection_source = NULL;
		lent.copied_before = copied_before;
		lent.copied_gone.notify = copied_before_gone;
		wl_signal_add(&copied_before->events.destroy, &lent.copied_gone);
	}
	struct wlr_primary_selection_source *selected_before = seat->primary_selection_source;
	if (selected_before && !primary_selection_source_is_xwayland(selected_before)) {
		wl_list_remove(&seat->WLR_PRIVATE.primary_selection_source_destroy.link);
		seat->primary_selection_source = NULL;
		lent.selected_before = selected_before;
		lent.selected_gone.notify = selected_before_gone;
		wl_signal_add(&selected_before->events.destroy, &lent.selected_gone);
	}
	lent.copied = copied;
	lent.selected = selected;
	wlr_seat_set_selection(seat, copied, seat->selection_serial);
	wlr_seat_set_primary_selection(seat, selected, seat->primary_selection_serial);
	wl_event_source_timer_update(lent.over, UNREAD_MILLISECONDS);
	return true;
}

void transfer_reset(void) {
	lent_end();
	gathering_end(&copying);
	gathering_end(&dragging);
	struct reading *reading, *next;
	wl_list_for_each_safe(reading, next, &readings, link) {
		reading_end(reading);
	}
	target = NULL;
	if (bridge.seat->drag) {
		wlr_seat_pointer_end_grab(bridge.seat);
	}
	// The next worker says what the clipboard holds.
	copied_length = 0;
	if (clipboard) {
		wlr_seat_set_selection(bridge.seat, NULL, wl_display_next_serial(bridge.display));
	}
}

// The drag out of a program here, and the window it came from.
static struct window *origin;
static struct window *icon;
static struct wl_listener drag_destroyed, icon_destroyed;
// The surface a drag began in, while it starts.
static struct wlr_surface *drag_origin;

// Ends the drag over our windows as a person lets go of it, which has the program drop it if it takes it.
static void release_drag(void) {
	struct wlr_seat *seat = bridge.seat;
	if (seat->drag) {
		// wlroots ends a drag by the release of the button that began it, and takes a release only of one it has
		// pressed, which a drag of the host's was not. The drag keeps both from the program.
		seat->pointer_state.button_count = 0;
		wlr_seat_pointer_notify_button(seat, now_milliseconds(), BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
		wlr_seat_pointer_notify_button(seat, now_milliseconds(), BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
	}
}

static void cancel_drag(void) {
	struct wlr_drag *drag = bridge.seat->drag;
	if (drag && drag->source) {
		wlr_data_source_destroy(drag->source);
	} else if (drag) {
		wlr_seat_pointer_end_grab(bridge.seat);
	}
	// The host does not tell of the release of the button that began a program's.
	bridge.seat->pointer_state.button_count = 0;
}

static void drag_over(struct window *window, const struct desktop_bridge_input *input) {
	struct wlr_seat *seat = bridge.seat;
	double x, y;
	input_position(window, input, &x, &y);
	struct wlr_scene_node *node = wlr_scene_node_at(&window->scene->tree.node, x, y, &x, &y);
	struct wlr_scene_surface *scene = node && node->type == WLR_SCENE_NODE_BUFFER
		? wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(node))
		: NULL;
	if (!scene) {
		if (seat->drag) {
			wlr_seat_pointer_notify_clear_focus(seat);
		}
		return;
	}
	if (!seat->drag) {
		struct wlr_seat_client *client =
			wlr_seat_client_for_wl_client(seat, wl_resource_get_client(scene->surface->resource));
		struct offer *offer =
			client ? offer_create(DESKTOP_BRIDGE_DRAGGED, &dragged_offer, dragged_names, dragged_length) : NULL;
		if (!offer) {
			return;
		}
		offer->base.actions = (input->code & DESKTOP_BRIDGE_COPYING ? WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY : 0) |
			(input->code & DESKTOP_BRIDGE_MOVING ? WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE : 0);
		struct wlr_drag *drag = wlr_drag_create(client, &offer->base, NULL);
		if (!drag) {
			wlr_data_source_destroy(&offer->base);
			return;
		}
		over = offer;
		accepted = 0;
		wlr_seat_start_pointer_drag(seat, drag, wl_display_next_serial(bridge.display));
	}
	if (target != window) {
		target = window;
		accepted = 0;
	}
	dragged_to = window;
	wlr_seat_pointer_notify_enter(seat, scene->surface, x, y);
	wlr_seat_pointer_notify_motion(seat, now_milliseconds(), x, y);
	update_accepted();
}

bool transfer_handle_input(struct window *window, const struct desktop_bridge_input *input) {
	switch (input->kind) {
	case DESKTOP_BRIDGE_DRAG_MOTION:
		drag_over(window, input);
		return true;
	case DESKTOP_BRIDGE_DRAG_LEAVE:
		if (bridge.seat->drag) {
			wlr_seat_pointer_notify_clear_focus(bridge.seat);
			if (over) {
				// It may come back as another.
				cancel_drag();
			}
		}
		target = NULL;
		return true;
	case DESKTOP_BRIDGE_DROP:
		release_drag();
		target = NULL;
		return true;
	case DESKTOP_BRIDGE_DRAG_ENDED:
		if (origin == window && bridge.seat->drag) {
			struct wlr_data_source *source = bridge.seat->drag->source;
			if (input->code && source && source->impl->dnd_finish) {
				// Dropped on the host's, which read it when the drag began.
				wlr_data_source_dnd_action(source,
					input->code & DESKTOP_BRIDGE_MOVING ? WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE
														: WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
				wlr_data_source_dnd_drop(source);
				wlr_data_source_dnd_finish(source);
			}
			if (bridge.seat->drag) {
				cancel_drag();
			}
		}
		return true;
	case DESKTOP_BRIDGE_MOTION:
	case DESKTOP_BRIDGE_BUTTON:
		// While the host drags a program's data it says where it is as a drag, and its button is not the program's.
		return bridge.seat->drag != NULL;
	default:
		return false;
	}
}

void transfer_window_gone(struct window *window) {
	if (target == window) {
		target = NULL;
	}
	if (dragged_to == window) {
		dragged_to = NULL;
	}
	if (origin == window) {
		origin = NULL;
	}
}

// A drag's icon is a window of the host's, which follows the pointer.
static void icon_configured(struct window *window) {
	window_apply(window);
}

static void icon_lost(struct window *window) {}

static const struct window_kind icon_kind = {.configured = icon_configured, .lost = icon_lost};

static void icon_forget(void) {
	if (icon) {
		wl_list_remove(&icon_destroyed.link);
		window_destroy(icon);
		icon = NULL;
	}
}

static void icon_gone(struct wl_listener *listener, void *data) {
	icon_forget();
}

// Gives the drag's icon a window, where it has drawn one: a program does so once the drag has started.
static void show_icon(struct desktop_bridge_drag *message) {
	struct wlr_drag *drag = bridge.seat->drag;
	struct wlr_surface *surface = drag && drag->icon ? drag->icon->surface : NULL;
	if (surface && surface->mapped && surface->current.width > 0 && surface->current.height > 0) {
		icon = window_create(&icon_kind, NULL);
	}
	if (!icon) {
		return;
	}
	icon_destroyed.notify = icon_gone;
	wl_signal_add(&drag->icon->events.destroy, &icon_destroyed);
	wlr_scene_drag_icon_create(icon->content, drag->icon);
	message->icon = window_adopt(icon);
	message->width = surface->current.width;
	message->height = surface->current.height;
	message->hotspot_x = surface->current.dx < 0 ? -surface->current.dx : 0;
	message->hotspot_y = surface->current.dy < 0 ? -surface->current.dy : 0;
	// The scene has it where its offset puts it, which the hotspot says instead.
	wlr_scene_node_set_position(&icon->content->node, message->hotspot_x, message->hotspot_y);
}

static void drag_ended(struct wl_listener *listener, void *data) {
	wl_list_remove(&drag_destroyed.link);
	gathering_end(&dragging);
	icon_forget();
	if (origin && origin->id) {
		// Nothing, where the host has ended it already.
		struct desktop_bridge_accept cancel = {.window = origin->id};
		host_send(DESKTOP_BRIDGE_CANCEL_DRAG, &cancel, sizeof(cancel), NULL, 0);
	}
	origin = NULL;
	input_refresh();
}

static void drag_started(struct wl_listener *listener, void *data) {
	struct wlr_drag *drag = data;
	if (over && drag->source == &over->base) {
		return;
	}
	origin = window_of(drag_origin);
	drag_destroyed.notify = drag_ended;
	wl_signal_add(&drag->events.destroy, &drag_destroyed);
	if (!origin || !drag->source) {
		// One without data is only the program's own business, and the host has nothing to show for it.
		return;
	}

	struct desktop_bridge_drag message = {.window = origin->id};
	uint32_t actions = drag->source->actions < 0 ? WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY : drag->source->actions;
	message.actions = (actions & WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE ? DESKTOP_BRIDGE_MOVING : 0) |
		(actions & ~WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE ? DESKTOP_BRIDGE_COPYING : 0);
	message.actions = message.actions ? message.actions : DESKTOP_BRIDGE_COPYING;
	gather(&dragging, drag->source, &message);
}

static void request_drag(struct wl_listener *listener, void *data) {
	struct wlr_seat_request_start_drag_event *event = data;
	if (wlr_seat_validate_pointer_grab_serial(bridge.seat, event->origin, event->serial)) {
		drag_origin = event->origin;
		wlr_seat_start_pointer_drag(bridge.seat, event->drag, event->serial);
		drag_origin = NULL;
	} else if (event->drag->source) {
		wlr_data_source_destroy(event->drag->source);
	}
}

static void request_selection(struct wl_listener *listener, void *data) {
	struct wlr_seat_request_set_selection_event *event = data;
	copied_length = 0;
	wlr_seat_set_selection(bridge.seat, event->source, event->serial);
	if (!clipboard || event->source != &clipboard->base) {
		gather(&copying, event->source, NULL);
	}
}

// What is selected, for a middle click, which only programs here know of.
static void request_primary(struct wl_listener *listener, void *data) {
	struct wlr_seat_request_set_primary_selection_event *event = data;
	wlr_seat_set_primary_selection(bridge.seat, event->source, event->serial);
}

void transfer_start(void) {
	static struct wl_listener selection = {.notify = request_selection}, primary = {.notify = request_primary},
							  set = {.notify = selection_set}, drag = {.notify = request_drag}, started = {.notify = drag_started};
	wl_list_init(&readings);
	lent.over = wl_event_loop_add_timer(bridge.loop, lent_over, NULL);
	wlr_data_device_manager_create(bridge.display);
	wlr_primary_selection_v1_device_manager_create(bridge.display);
	wl_signal_add(&bridge.seat->events.request_set_selection, &selection);
	wl_signal_add(&bridge.seat->events.set_selection, &set);
	wl_signal_add(&bridge.seat->events.request_set_primary_selection, &primary);
	wl_signal_add(&bridge.seat->events.request_start_drag, &drag);
	wl_signal_add(&bridge.seat->events.start_drag, &started);
}
