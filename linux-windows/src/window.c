// The host's windows: one for each window, dialog and popup a program shows.
#include "bridge.h"

#include <stdlib.h>
#include <string.h>

// How long a program has to draw at the size it was given before the window is drawn at it without the program.
#define LATE_MILLISECONDS 200

// Behind what a program draws, where it draws less than the window or leaves it see-through.
static const float backdrop_colors[2][4] = {{0.83f, 0.82f, 0.78f, 1}, {0.15f, 0.15f, 0.17f, 1}};

static uint32_t next_window = 1;

static int window_is_late(void *data) {
	window_apply(data);
	return 0;
}

struct window *window_create(const struct window_kind *kind, void *owner) {
	struct window *window = calloc(1, sizeof(*window));
	if (!window) {
		return NULL;
	}
	window->kind = kind;
	window->owner = owner;
	window->shown = true;
	window->units = window->drawn_units = 120;
	window->scene = wlr_scene_create();
	window->content = wlr_scene_tree_create(&window->scene->tree);
	window->late = wl_event_loop_add_timer(bridge.loop, window_is_late, window);
	if (bridge.dmabuf) {
		wlr_scene_set_linux_dmabuf_v1(window->scene, bridge.dmabuf);
	}
	wl_list_init(&window->attached);
	wl_list_insert(bridge.windows.prev, &window->link);
	return window;
}

void window_destroy(struct window *window) {
	window_close(window);
	struct window *other;
	wl_list_for_each(other, &bridge.windows, link) {
		if (other->parent == window) {
			other->parent = NULL;
		}
	}
	wl_event_source_remove(window->late);
	wl_list_remove(&window->link);
	wlr_scene_node_destroy(&window->scene->tree.node);
	free(window->title);
	free(window->application);
	free(window);
}

bool window_is_open(const struct window *window) {
	return window->id != 0;
}

void window_use(struct window *window) {
	static uint64_t uses;
	++uses;
	for (; window; window = window->parent) {
		window->used = uses;
	}
}

struct window *window_find(uint32_t id) {
	struct window *window;
	wl_list_for_each(window, &bridge.windows, link) {
		if (id && window->id == id) {
			return window;
		}
	}
	return NULL;
}

struct window *window_of(struct wlr_surface *surface) {
	struct window *window;
	struct wlr_surface *root = surface ? wlr_surface_get_root_surface(surface) : NULL;
	wl_list_for_each(window, &bridge.windows, link) {
		if (root && window->kind->surface && window->kind->surface(window) == root) {
			return window;
		}
	}
	return NULL;
}

struct window *window_root(struct window *window) {
	while (window && window->parent && window->request.kind >= DESKTOP_BRIDGE_POPUP) {
		window = window->parent;
	}
	return window;
}

static char *copy(const char *text) {
	return strdup(text ? text : "");
}

// What a title or an identifier may be sent as: no more bytes than the host takes, of whole characters.
static size_t clipped(const char *text) {
	size_t length = strlen(text);
	if (length > 1024) {
		length = 1024;
		while (length && ((uint8_t)text[length] & 0xc0) == 0x80) {
			--length;
		}
	}
	return length;
}

static void window_ask(struct window *window) {
	const char *title = window->title ? window->title : "";
	const char *application = window->application ? window->application : "";
	struct desktop_bridge_open open = window->request;
	open.window = window->id;
	open.parent = window->parent ? window->parent->id : 0;
	open.title_length = clipped(title);
	open.application_length = clipped(application);
	char text[2048];
	memcpy(text, title, open.title_length);
	memcpy(text + open.title_length, application, open.application_length);
	host_send(DESKTOP_BRIDGE_OPEN, &open, sizeof(open), text, open.title_length + open.application_length);
}

void window_anchor(const struct wlr_box *box, const struct wlr_box *rectangle, struct desktop_bridge_anchor *anchor) {
	*anchor = (struct desktop_bridge_anchor){.x = box->x, .y = box->y, .width = 1, .side = DESKTOP_BRIDGE_BELOW};
	if (box->y >= rectangle->y + rectangle->height) {
		anchor->y = rectangle->y;
		anchor->height = box->y - rectangle->y;
	} else if (box->x >= rectangle->x + rectangle->width) {
		anchor->x = rectangle->x;
		anchor->width = box->x - rectangle->x;
		anchor->side = DESKTOP_BRIDGE_RIGHT;
	} else if (box->x + box->width <= rectangle->x) {
		anchor->x = box->x + box->width;
		anchor->width = rectangle->x + rectangle->width - anchor->x;
		anchor->side = DESKTOP_BRIDGE_LEFT;
	}
}

uint32_t window_adopt(struct window *window) {
	window->request.kind = DESKTOP_BRIDGE_TOOLTIP;
	window->request.flags = DESKTOP_BRIDGE_TRANSLUCENT;
	return window->id = next_window++;
}

void window_open(struct window *window) {
	if (window->id) {
		return;
	}
	window->id = next_window++;
	window_use(window);
	// Without a worker, windows_welcomed asks.
	window_ask(window);
	notices_window_opened(window);
}

void window_close(struct window *window) {
	if (!window->id) {
		return;
	}
	input_window_gone(window);
	transfer_window_gone(window);
	insert_window_gone(window);
	struct desktop_bridge_window close = {.window = window->id};
	host_send(DESKTOP_BRIDGE_CLOSE, &close, sizeof(close), NULL, 0);
	window->id = 0;
	window->configured = window->changed = false;
	window->captures_pointer = window->captures_keyboard = false;
	window->shown = true;
	wl_event_source_timer_update(window->late, 0);
	output_put_out(window);
	notices_window_gone(window);
}

void window_retitle(struct window *window, const char *title) {
	char *changed = copy(title);
	free(window->title);
	window->title = changed;
	if (window->id) {
		desktop_bridge_title message = {.window = window->id};
		host_send(DESKTOP_BRIDGE_TITLE, &message, sizeof(message), window->title, clipped(window->title));
	}
}

void window_resize(struct window *window, uint32_t width, uint32_t height) {
	if (window->request.width == width && window->request.height == height) {
		return;
	}
	window->request.width = width;
	window->request.height = height;
	if (window->id) {
		struct desktop_bridge_resize resize = {.window = window->id, .width = width, .height = height};
		host_send(DESKTOP_BRIDGE_RESIZE, &resize, sizeof(resize), NULL, 0);
	}
}

void window_place(struct window *window, const struct desktop_bridge_anchor *anchor, uint32_t width, uint32_t height) {
	window->request.anchor = *anchor;
	window->request.width = width;
	window->request.height = height;
	if (window->id) {
		struct desktop_bridge_place place = {
			.window = window->id, .width = width, .height = height, .anchor = *anchor};
		host_send(DESKTOP_BRIDGE_PLACE, &place, sizeof(place), NULL, 0);
	}
}

void window_set_fullscreen(struct window *window, bool fullscreen) {
	if (fullscreen) {
		window->request.flags |= DESKTOP_BRIDGE_FULLSCREEN;
	} else {
		window->request.flags &= ~DESKTOP_BRIDGE_FULLSCREEN;
	}
	if (window->id) {
		struct desktop_bridge_switch message = {.window = window->id, .on = fullscreen};
		host_send(DESKTOP_BRIDGE_SET_FULLSCREEN, &message, sizeof(message), NULL, 0);
	}
}

void window_handle_configure(const struct desktop_bridge_configure *configure) {
	struct window *window = window_find(configure->window);
	if (!window || !configure->width || !configure->height || !configure->scale) {
		return;
	}
	window->configuration = *configure;
	window->configured = true;
	if (configure->flags & DESKTOP_BRIDGE_FULLSCREEN) {
		window->request.flags |= DESKTOP_BRIDGE_FULLSCREEN;
	} else {
		window->request.flags &= ~DESKTOP_BRIDGE_FULLSCREEN;
	}
	window->kind->configured(window);
}

void window_apply_late(struct window *window) {
	wl_event_source_timer_update(window->late, LATE_MILLISECONDS);
}

void window_apply(struct window *window) {
	wl_event_source_timer_update(window->late, 0);
	const struct desktop_bridge_configure *next = &window->configuration;
	if (!window->configured || (window->lit && window->drawn.generation == next->generation &&
			window->drawn_units == window->units)) {
		return;
	}
	window->drawn = *next;
	window->drawn_units = window->units;
	window->changed = true;
	if (!(window->request.flags & DESKTOP_BRIDGE_TRANSLUCENT)) {
		int width = pixels_for(next->width, window->units), height = pixels_for(next->height, window->units);
		if (!window->backdrop) {
			window->backdrop = wlr_scene_rect_create(&window->scene->tree, width, height, backdrop_colors[bridge.dark]);
			wlr_scene_node_lower_to_bottom(&window->backdrop->node);
		}
		wlr_scene_rect_set_size(window->backdrop, width, height);
		wlr_scene_rect_set_color(window->backdrop, backdrop_colors[bridge.dark]);
	}
	output_light(window);
}

void window_handle_closed(uint32_t id) {
	struct window *window = window_find(id);
	if (!window) {
		return;
	}
	window_close(window);
	window->kind->lost(window);
}

void windows_welcomed(void) {
	struct window *window;
	// Parents come before their dialogs and popups, as they were made.
	wl_list_for_each(window, &bridge.windows, link) {
		if (window->id) {
			window_ask(window);
		}
	}
}

void windows_lost(void) {
	struct window *window, *next;
	// A popup goes: what it was for has passed. Any other window is asked for again of the next worker.
	wl_list_for_each_safe(window, next, &bridge.windows, link) {
		window->captures_pointer = window->captures_keyboard = false;
		output_forget(window);
	}
again:
	wl_list_for_each(window, &bridge.windows, link) {
		if (window->id && window->request.kind >= DESKTOP_BRIDGE_POPUP) {
			window_close(window);
			window->kind->lost(window);
			goto again;
		}
	}
}
