// X11 programs' windows. Xwayland runs without a root window of its own, and this is its window manager: every
// toplevel is at the top left of X's screen, as wide and as high as the host's tile, and what X calls an
// override-redirect window, a menu or a tooltip, is a popup of the window it is over.
//
// X11 has no scale, and its screen is measured in the display's pixels. A window that covers the display as its program
// asked, as a game's does, is drawn in them. Any other is the size the host gives it, and enlarged.
#include "bridge.h"

#include <linux/input-event-codes.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/xwayland.h>
#include <wlr/xwayland/shell.h>

// How long X runs without a program, so that one after another do not each wait for it to start.
#define LINGER_SECONDS 30

static struct wlr_xwayland *xwayland;
// The property in which X names the resolution a window's program has set, where that is not the screen's own.
static xcb_atom_t emulated_modes;

struct x11_window {
	struct window *window;
	struct wlr_xwayland_surface *x;
	struct wlr_scene_tree *tree;
	struct wl_list link;
	bool mapped;
	// Whether its program has asked for it to cover the display.
	bool covers;

	struct wl_listener associate, dissociate, destroy, configure, geometry, title, class, fullscreen, maximize, minimize,
		activate, redirect;
	struct wl_listener map, unmap, commit;
};
static struct wl_list windows;

static void listen(struct wl_listener *listener, struct wl_signal *signal, wl_notify_func_t notify) {
	listener->notify = notify;
	wl_signal_add(signal, listener);
}

static struct wlr_surface *x11_surface(struct window *window) {
	struct x11_window *of = window->owner;
	return of->mapped ? of->x->surface : NULL;
}

static pid_t x11_process(const struct window *window) {
	const struct x11_window *of = window->owner;
	return of->x->pid;
}

// Whether the program has drawn at the size the host gave.
static bool is_drawn(const struct window *window) {
	const struct x11_window *of = window->owner;
	const struct wlr_surface *surface = of->x->surface;
	return surface && surface->current.width == (int)pixels_for(window->configuration.width, window->units) &&
		surface->current.height == (int)pixels_for(window->configuration.height, window->units);
}

// The resolution the window's program has set, if it has set one. X itself enlarges a window of that size to the screen.
static bool read_mode(const struct x11_window *of, uint32_t *width, uint32_t *height) {
	xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(xwayland);
	if (!connection || !emulated_modes) {
		return false;
	}
	// For each screen a program has set one of: where the screen is, and the resolution. There is one screen.
	uint32_t mode[4];
	xcb_get_property_cookie_t cookie =
		xcb_get_property(connection, false, of->x->window_id, emulated_modes, XCB_ATOM_CARDINAL, 0, 4);
	xcb_get_property_reply_t *reply = xcb_get_property_reply(connection, cookie, NULL);
	bool set = reply && reply->format == 32 && xcb_get_property_value_length(reply) == sizeof(mode);
	if (set) {
		memcpy(mode, xcb_get_property_value(reply), sizeof(mode));
		*width = mode[2];
		*height = mode[3];
	}
	free(reply);
	return set;
}

// Has the program's window be the size the host gave.
static void fit(struct window *window) {
	struct x11_window *of = window->owner;
	const struct desktop_bridge_configure *to = &window->configuration;
	uint32_t width = pixels_for(to->width, window->units), height = pixels_for(to->height, window->units);
	if ((to->flags & DESKTOP_BRIDGE_FULLSCREEN) && window->units == to->scale) {
		read_mode(of, &width, &height);
	}
	wlr_xwayland_surface_configure(of->x, 0, 0, width, height);
}

static void toplevel_configured(struct window *window) {
	struct x11_window *of = window->owner;
	const struct desktop_bridge_configure *to = &window->configuration;
	bool fullscreen = to->flags & DESKTOP_BRIDGE_FULLSCREEN;
	window->units = fullscreen && of->covers ? to->scale : 120;
	if (fullscreen && of->covers) {
		// It may be on another display than the one X knows of.
		screen_set(to->width, to->height, to->scale);
	}
	wlr_xwayland_surface_set_fullscreen(of->x, fullscreen);
	fit(window);
	if (is_drawn(window)) {
		window_apply(window);
	} else {
		window_apply_late(window);
	}
}

static void toplevel_close(struct window *window) {
	struct x11_window *of = window->owner;
	wlr_xwayland_surface_close(of->x);
}

static void raise_window(struct window *window) {
	struct x11_window *of = window->owner;
	// X finds the window under the pointer by its own stacking, in which they all overlap.
	wlr_xwayland_surface_restack(of->x, NULL, XCB_STACK_MODE_ABOVE);
}

static void toplevel_activate(struct window *window, bool active) {
	struct x11_window *of = window->owner;
	wlr_xwayland_surface_activate(of->x, active);
	if (active) {
		raise_window(window);
	}
}

static const struct window_kind toplevel_kind = {
	.configured = toplevel_configured,
	.close = toplevel_close,
	.lost = toplevel_close,
	.activate = toplevel_activate,
	.pointed = raise_window,
	.surface = x11_surface,
	.process = x11_process,
};

static void popup_configured(struct window *window) {
	window_apply(window);
}

// Where a window is for X, in the host's units: toplevels are all at the origin, and popups where they opened from it.
static struct wlr_box bounds(const struct window *window) {
	const struct x11_window *of = window->owner;
	return (struct wlr_box){
		.x = logical_at(of->x->x, window->units),
		.y = logical_at(of->x->y, window->units),
		.width = logical_for(of->x->width, window->units),
		.height = logical_for(of->x->height, window->units),
	};
}

static void popup_placed(struct window *window, const struct desktop_bridge_placed *place) {
	struct x11_window *of = window->owner;
	struct wlr_box parent = window->parent ? bounds(window->parent) : (struct wlr_box){0}, at = bounds(window);
	int x = parent.x + place->x, y = parent.y + place->y;
	if (at.x != x || at.y != y) {
		wlr_xwayland_surface_configure(of->x, pixels_at(x, window->units), pixels_at(y, window->units), of->x->width,
			of->x->height);
	}
}

static bool is_menu(const struct wlr_xwayland_surface *x) {
	return wlr_xwayland_surface_has_window_type(x, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_MENU) ||
		wlr_xwayland_surface_has_window_type(x, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DROPDOWN_MENU) ||
		wlr_xwayland_surface_has_window_type(x, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_POPUP_MENU) ||
		wlr_xwayland_surface_has_window_type(x, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_COMBO);
}

static void popup_lost(struct window *window) {
	struct x11_window *of = window->owner;
	xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(xwayland);
	if (!of->mapped || !connection) {
		return;
	}
	if (is_menu(of->x)) {
		// X has no way to say that a menu is dismissed. A person does with Escape, which leaves the program with no
		// grab of the pointer.
		wlr_seat_keyboard_notify_key(bridge.seat, now_milliseconds(), KEY_ESC, WL_KEYBOARD_KEY_STATE_PRESSED);
		wlr_seat_keyboard_notify_key(bridge.seat, now_milliseconds(), KEY_ESC, WL_KEYBOARD_KEY_STATE_RELEASED);
	} else {
		xcb_unmap_window(connection, of->x->window_id);
		xcb_flush(connection);
	}
}

static const struct window_kind popup_kind = {
	.configured = popup_configured,
	.placed = popup_placed,
	.lost = popup_lost,
	.surface = x11_surface,
};

static struct x11_window *find(struct wlr_xwayland_surface *x) {
	struct x11_window *each;
	wl_list_for_each(each, &windows, link) {
		if (each->x == x) {
			return each;
		}
	}
	return NULL;
}

struct window *x11_by_id(uint32_t id) {
	struct x11_window *each;
	wl_list_for_each(each, &windows, link) {
		if (id && each->x->window_id == id) {
			return each->window;
		}
	}
	return NULL;
}

// How far over its menu's edge, or from it, a submenu may open.
#define SUBMENU_EDGE 16

// Whether `box` is beside `menu`, as a submenu opens.
static bool is_beside(const struct wlr_box *box, const struct wlr_box *menu) {
	return (box->x + SUBMENU_EDGE >= menu->x + menu->width || box->x + box->width <= menu->x + SUBMENU_EDGE) &&
		box->x <= menu->x + menu->width + SUBMENU_EDGE && box->x + box->width + SUBMENU_EDGE >= menu->x &&
		box->y + SUBMENU_EDGE >= menu->y && box->y <= menu->y + menu->height;
}

// The open menu that `of` is a submenu of, where its program names the window of them both: the one beside it that
// opened last. The host shows one menu of a window at a time, and one of each of those.
static struct window *menu_beside(struct x11_window *of, struct window *root) {
	struct wlr_box box = bounds(of->window);
	struct window *last = NULL;
	struct x11_window *each;
	wl_list_for_each(each, &windows, link) {
		struct window *menu = each->window;
		if (each == of || menu->kind != &popup_kind || menu->request.kind != DESKTOP_BRIDGE_POPUP ||
				!window_is_open(menu) || window_root(menu) != root) {
			continue;
		}
		struct wlr_box at = bounds(menu);
		if (is_beside(&box, &at) && (!last || menu->id > last->id)) {
			last = menu;
		}
	}
	return last;
}

// The window an override-redirect window is over: the one it names, or the one with the keyboard. It is measured as that
// one is from then on.
static struct window *under(struct x11_window *of) {
	struct x11_window *parent = of->x->parent ? find(of->x->parent) : NULL;
	struct window *found = parent && window_is_open(parent->window) ? parent->window : NULL;
	struct window *focused = input_focused();
	if (!found && focused && focused->kind == &toplevel_kind) {
		found = focused;
	}
	struct x11_window *each;
	wl_list_for_each(each, &windows, link) {
		if (!found && each != of && each->window->kind == &toplevel_kind && window_is_open(each->window)) {
			found = each->window;
		}
	}
	if (!found) {
		return NULL;
	}
	of->window->units = found->units;
	struct window *menu = found->kind == &toplevel_kind ? menu_beside(of, found) : NULL;
	return menu ? menu : found;
}

// Anchors a popup where its program put it. The host takes an anchor that is at least partly on the popup's parent, and
// puts the popup beside it.
static void anchor_popup(struct x11_window *of, struct desktop_bridge_anchor *anchor) {
	const struct window *parent = of->window->parent;
	struct wlr_box box = bounds(of->window), on = bounds(parent);
	int x = box.x - on.x, y = box.y - on.y;
	bool after = x + SUBMENU_EDGE >= on.width;
	if (parent->kind == &popup_kind && is_beside(&box, &on)) {
		// On either side of the menu, whichever has room, and as far over its edge.
		int over = after ? on.width - x : x + box.width;
		*anchor = (struct desktop_bridge_anchor){.x = over, .y = y, .width = on.width > 2 * over ? on.width - 2 * over : 1,
			.height = 1, .side = after ? DESKTOP_BRIDGE_RIGHT : DESKTOP_BRIDGE_LEFT};
	} else if (x >= on.width || y < 0) {
		// Right of the parent, or above it, which only an anchor beside the popup can say.
		int end = x > 0 ? x : 0, start = end < on.width ? end : on.width - 1;
		*anchor = (struct desktop_bridge_anchor){
			.x = start, .y = y, .width = end - start, .height = 1, .side = DESKTOP_BRIDGE_RIGHT};
	} else {
		int top = y < on.height ? y : on.height - 1;
		*anchor = (struct desktop_bridge_anchor){
			.x = x, .y = top, .width = x < 0 ? 1 - x : 1, .height = y - top, .side = DESKTOP_BRIDGE_BELOW};
	}
	if (anchor->y < 0) {
		anchor->height = 1 - anchor->y;
	} else if (anchor->y >= on.height) {
		anchor->y = on.height - 1;
	}
}

static bool one_size(const struct wlr_xwayland_surface *x) {
	const xcb_size_hints_t *hints = x->size_hints;
	return hints && (hints->flags & XCB_ICCCM_SIZE_HINT_P_MIN_SIZE) && (hints->flags & XCB_ICCCM_SIZE_HINT_P_MAX_SIZE) &&
		hints->min_width > 0 && hints->min_width == hints->max_width && hints->min_height == hints->max_height;
}

static void x11_map(struct wl_listener *listener, void *data) {
	struct x11_window *of = wl_container_of(listener, of, map);
	struct window *window = of->window;
	struct wlr_xwayland_surface *x = of->x;
	of->mapped = true;
	of->tree = wlr_scene_subsurface_tree_create(window->content, x->surface);
	listen(&of->commit, &x->surface->events.commit, of->commit.notify);
	of->covers = of->covers || x->fullscreen;
	window->request.width = x->width;
	window->request.height = x->height;
	window->request.flags = 0;
	window->parent = NULL;
	window->units = 120;
	if (x->override_redirect) {
		window->kind = &popup_kind;
		window->parent = under(of);
		if (!window->parent) {
			return;
		}
		bool takes = is_menu(x) ||
			(wlr_xwayland_surface_override_redirect_wants_focus(x) &&
				!wlr_xwayland_surface_has_window_type(x, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_TOOLTIP));
		window->request.kind = takes ? DESKTOP_BRIDGE_POPUP : DESKTOP_BRIDGE_TOOLTIP;
		window->request.flags = DESKTOP_BRIDGE_TRANSLUCENT;
		struct wlr_box box = bounds(window);
		window->request.width = box.width;
		window->request.height = box.height;
		anchor_popup(of, &window->request.anchor);
	} else {
		window->kind = &toplevel_kind;
		struct x11_window *parent = x->parent ? find(x->parent) : NULL;
		if (parent && window_is_open(parent->window)) {
			window->parent = window_root(parent->window);
			window->request.kind = DESKTOP_BRIDGE_DIALOG;
		} else {
			window->request.kind = DESKTOP_BRIDGE_WINDOW;
			window->request.flags = (x->fullscreen ? DESKTOP_BRIDGE_FULLSCREEN : 0) |
				(one_size(x) || wlr_xwayland_surface_has_window_type(x, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DIALOG) ||
							wlr_xwayland_surface_has_window_type(x, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_SPLASH)
						? DESKTOP_BRIDGE_FLOATING
						: 0);
		}
	}
	window_open(window);
	input_refresh();
}

static void x11_unmap(struct wl_listener *listener, void *data) {
	struct x11_window *of = wl_container_of(listener, of, unmap);
	if (!of->mapped) {
		return;
	}
	of->mapped = false;
	wl_list_remove(&of->commit.link);
	wlr_scene_node_destroy(&of->tree->node);
	of->tree = NULL;
	window_close(of->window);
}

static void x11_commit(struct wl_listener *listener, void *data) {
	struct x11_window *of = wl_container_of(listener, of, commit);
	struct window *window = of->window;
	if (window->configured && window->kind == &toplevel_kind && is_drawn(window)) {
		window_apply(window);
	}
}

static void x11_associate(struct wl_listener *listener, void *data) {
	struct x11_window *of = wl_container_of(listener, of, associate);
	of->commit.notify = x11_commit;
	listen(&of->map, &of->x->surface->events.map, x11_map);
	listen(&of->unmap, &of->x->surface->events.unmap, x11_unmap);
}

static void x11_dissociate(struct wl_listener *listener, void *data) {
	struct x11_window *of = wl_container_of(listener, of, dissociate);
	x11_unmap(&of->unmap, NULL);
	wl_list_remove(&of->map.link);
	wl_list_remove(&of->unmap.link);
}

static void x11_configure(struct wl_listener *listener, void *data) {
	struct x11_window *of = wl_container_of(listener, of, configure);
	struct wlr_xwayland_surface_configure_event *event = data;
	struct window *window = of->window;
	if (!window_is_open(window) || window->kind == &popup_kind) {
		bool top = !of->x->override_redirect;
		wlr_xwayland_surface_configure(of->x, top ? 0 : event->x, top ? 0 : event->y, event->width, event->height);
		return;
	}
	if (window->request.kind == DESKTOP_BRIDGE_DIALOG || (window->request.flags & DESKTOP_BRIDGE_FLOATING)) {
		// One that is to cover the display no more asks for the size it has then.
		uint32_t units = of->x->fullscreen ? window->units : 120;
		window_resize(window, logical_for(event->width, units), logical_for(event->height, units));
	}
	// It has the size the host gave, until the host gives another.
	if (window->configured) {
		fit(window);
	} else {
		wlr_xwayland_surface_configure(of->x, 0, 0, event->width, event->height);
	}
}

static void x11_geometry(struct wl_listener *listener, void *data) {
	struct x11_window *of = wl_container_of(listener, of, geometry);
	struct window *window = of->window;
	if (window->kind != &popup_kind || !window_is_open(window)) {
		return;
	}
	struct desktop_bridge_anchor anchor;
	anchor_popup(of, &anchor);
	struct wlr_box box = bounds(window);
	uint32_t width = box.width, height = box.height;
	if (memcmp(&anchor, &window->request.anchor, sizeof(anchor)) != 0 || window->request.width != width ||
			window->request.height != height) {
		window_place(window, &anchor, width, height);
	}
}

static void x11_title(struct wl_listener *listener, void *data) {
	struct x11_window *of = wl_container_of(listener, of, title);
	window_retitle(of->window, of->x->title);
}

static void x11_class(struct wl_listener *listener, void *data) {
	struct x11_window *of = wl_container_of(listener, of, class);
	free(of->window->application);
	of->window->application = strdup(of->x->class ? of->x->class : "");
}

static void x11_fullscreen(struct wl_listener *listener, void *data) {
	struct x11_window *of = wl_container_of(listener, of, fullscreen);
	of->covers = of->covers || of->x->fullscreen;
	window_set_fullscreen(of->window, of->x->fullscreen);
}

static void x11_maximize(struct wl_listener *listener, void *data) {
	struct x11_window *of = wl_container_of(listener, of, maximize);
	wlr_xwayland_surface_set_maximized(of->x, false, false);
}

static void x11_minimize(struct wl_listener *listener, void *data) {
	struct x11_window *of = wl_container_of(listener, of, minimize);
	wlr_xwayland_surface_set_minimized(of->x, false);
}

static void x11_activate(struct wl_listener *listener, void *data) {
	struct x11_window *of = wl_container_of(listener, of, activate);
	if (window_is_open(of->window) && of->window->kind == &toplevel_kind) {
		struct desktop_bridge_window message = {.window = of->window->id};
		host_send(DESKTOP_BRIDGE_ACTIVATE, &message, sizeof(message), NULL, 0);
	}
}

static void x11_destroy(struct wl_listener *listener, void *data) {
	struct x11_window *of = wl_container_of(listener, of, destroy);
	window_destroy(of->window);
	wl_list_remove(&of->link);
	struct wl_listener *listeners[] = {&of->associate, &of->dissociate, &of->destroy, &of->configure, &of->geometry,
		&of->title, &of->class, &of->fullscreen, &of->maximize, &of->minimize, &of->activate};
	for (size_t i = 0; i < sizeof(listeners) / sizeof(listeners[0]); ++i) {
		wl_list_remove(&listeners[i]->link);
	}
	free(of);
}

static void new_surface(struct wl_listener *listener, void *data) {
	struct wlr_xwayland_surface *x = data;
	struct x11_window *of = calloc(1, sizeof(*of));
	if (!of) {
		return;
	}
	of->x = x;
	of->window = window_create(x->override_redirect ? &popup_kind : &toplevel_kind, of);
	if (!of->window) {
		free(of);
		return;
	}
	wl_list_insert(&windows, &of->link);
	listen(&of->associate, &x->events.associate, x11_associate);
	listen(&of->dissociate, &x->events.dissociate, x11_dissociate);
	listen(&of->destroy, &x->events.destroy, x11_destroy);
	listen(&of->configure, &x->events.request_configure, x11_configure);
	listen(&of->geometry, &x->events.set_geometry, x11_geometry);
	listen(&of->title, &x->events.set_title, x11_title);
	listen(&of->class, &x->events.set_class, x11_class);
	listen(&of->fullscreen, &x->events.request_fullscreen, x11_fullscreen);
	listen(&of->maximize, &x->events.request_maximize, x11_maximize);
	listen(&of->minimize, &x->events.request_minimize, x11_minimize);
	listen(&of->activate, &x->events.request_activate, x11_activate);
}

static void x11_ready(struct wl_listener *listener, void *data) {
	static const char name[] = "_XWAYLAND_RANDR_EMU_MONITOR_RECTS";
	xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(xwayland);
	xcb_intern_atom_reply_t *reply =
		xcb_intern_atom_reply(connection, xcb_intern_atom(connection, false, sizeof(name) - 1, name), NULL);
	emulated_modes = reply ? reply->atom : XCB_ATOM_NONE;
	free(reply);
	// wlroots takes the seat away as X ends, and X then has no part in the clipboard once it starts again.
	if (!xwayland->seat) {
		wlr_xwayland_set_seat(xwayland, bridge.seat);
	}
}

// A program set a resolution, or the screen's own again, after it covered the display.
static bool x11_event(struct wlr_xwayland *of, xcb_generic_event_t *event) {
	const xcb_property_notify_event_t *changed = (const xcb_property_notify_event_t *)event;
	if ((event->response_type & 0x7f) == XCB_PROPERTY_NOTIFY && changed->atom == emulated_modes) {
		struct window *window = x11_by_id(changed->window);
		if (window && window->kind == &toplevel_kind && window->configured &&
				(window->configuration.flags & DESKTOP_BRIDGE_FULLSCREEN)) {
			fit(window);
		}
	}
	return false;
}

// X takes the screen's logical size for its own where it is told of one, and the pixels of its mode where not.
static bool is_visible(const struct wl_client *client, const struct wl_global *global, void *data) {
	return global != bridge.xdg_outputs->global || !xwayland || client != xwayland->server->client;
}

void x11_start(int display, int abstract, int named) {
	static struct wl_listener surfaces, ready;
	wl_list_init(&windows);
	struct wlr_xwayland_server_options options = {
		.lazy = true,
		.enable_wm = true,
		.terminate_delay = LINGER_SECONDS,
		.listening = true,
		.display = display,
		.listen_fd = {abstract, named},
	};
	struct wlr_xwayland_server *server = wlr_xwayland_server_create(bridge.display, &options);
	xwayland = server ? wlr_xwayland_create_with_server(bridge.display, bridge.compositor, server) : NULL;
	struct wlr_xwayland_shell_v1 *shell = xwayland ? wlr_xwayland_shell_v1_create(bridge.display, 1) : NULL;
	if (!shell) {
		LOG("X11 programs cannot be shown");
		return;
	}
	// Which wlroots leaves to who makes the server.
	xwayland->shell_v1 = shell;
	xwayland->user_event_handler = x11_event;
	wl_display_set_global_filter(bridge.display, is_visible, NULL);
	listen(&ready, &xwayland->events.ready, x11_ready);
	listen(&surfaces, &xwayland->events.new_surface, new_surface);
	wlr_xwayland_set_seat(xwayland, bridge.seat);
	// Read when X starts.
	static uint32_t arrow = X11_ARROW;
	wlr_xwayland_set_cursor(xwayland, (uint8_t *)&arrow, sizeof(arrow), 1, 1, 0, 0);
}
