// Wayland programs' windows and popups, and the protocols that say something of them.
#include "bridge.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_idle_inhibit_v1.h>
#include <wlr/types/wlr_server_decoration.h>
#include <wlr/types/wlr_xdg_activation_v1.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_foreign_registry.h>
#include <wlr/types/wlr_xdg_foreign_v1.h>
#include <wlr/types/wlr_xdg_foreign_v2.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/edges.h>

static struct wlr_xdg_decoration_manager_v1 *decorations;
static struct wlr_xdg_foreign_registry *exported;
static struct wlr_idle_inhibit_manager_v1 *inhibitors;

// Either of the two kinds of xdg surface.
struct xdg_window {
	struct window *window;
	struct wlr_xdg_surface *surface;
	// One of them.
	struct wlr_xdg_toplevel *toplevel;
	struct wlr_xdg_popup *popup;
	struct wlr_scene_tree *tree;

	// The configure the host's size was last sent with, and whether the program is yet to draw at it.
	uint32_t serial;
	bool awaited;
	// A popup the host could not give the keyboard, opened as one that takes no input.
	bool demoted;

	struct wl_listener commit, map, unmap, destroy;
	struct wl_listener title, application, fullscreen, maximize, minimize;
	struct wl_listener reposition;
};

static void listen(struct wl_listener *listener, struct wl_signal *signal, wl_notify_func_t notify) {
	listener->notify = notify;
	wl_signal_add(signal, listener);
}

// The scale a surface should draw at, before it is in a window whose output says.
static void hint_scale(struct wlr_surface *surface, uint32_t scale) {
	wlr_fractional_scale_v1_notify_scale(surface, scale / 120.0);
	wlr_surface_set_preferred_buffer_scale(surface, (scale + 119) / 120);
}

static struct wlr_surface *xdg_surface(struct window *window) {
	struct xdg_window *xdg = window->owner;
	return xdg->surface->surface->mapped ? xdg->surface->surface : NULL;
}

static pid_t xdg_process(const struct window *window) {
	const struct xdg_window *xdg = window->owner;
	pid_t process = 0;
	wl_client_get_credentials(wl_resource_get_client(xdg->surface->resource), &process, NULL, NULL);
	return process;
}

static void await_commit(struct xdg_window *xdg, uint32_t serial) {
	xdg->serial = serial;
	xdg->awaited = true;
	if (xdg->surface->surface->mapped) {
		window_apply_late(xdg->window);
	}
}

static void toplevel_configured(struct window *window) {
	struct xdg_window *xdg = window->owner;
	const struct desktop_bridge_configure *to = &window->configuration;
	if (!xdg->surface->initialized) {
		return;
	}
	hint_scale(xdg->surface->surface, to->scale);
	wlr_xdg_toplevel_set_fullscreen(xdg->toplevel, to->flags & DESKTOP_BRIDGE_FULLSCREEN);
	await_commit(xdg, wlr_xdg_toplevel_set_size(xdg->toplevel, to->width, to->height));
}

static void toplevel_close(struct window *window) {
	struct xdg_window *xdg = window->owner;
	wlr_xdg_toplevel_send_close(xdg->toplevel);
}

static void toplevel_activate(struct window *window, bool active) {
	struct xdg_window *xdg = window->owner;
	if (xdg->surface->initialized) {
		wlr_xdg_toplevel_set_activated(xdg->toplevel, active);
	}
}

static void update_hold(void);

static void toplevel_shown(struct window *window, bool shown) {
	struct xdg_window *xdg = window->owner;
	if (xdg->surface->initialized) {
		wlr_xdg_toplevel_set_suspended(xdg->toplevel, !shown);
	}
	update_hold();
}

static const struct window_kind toplevel_kind = {
	.configured = toplevel_configured,
	.close = toplevel_close,
	.lost = toplevel_close,
	.activate = toplevel_activate,
	.shown = toplevel_shown,
	.surface = xdg_surface,
	.process = xdg_process,
};

static void popup_configured(struct window *window) {
	struct xdg_window *xdg = window->owner;
	hint_scale(xdg->surface->surface, window->configuration.scale);
	if (xdg->surface->surface->mapped) {
		if (xdg->awaited) {
			window_apply_late(window);
		} else {
			window_apply(window);
		}
	}
}

static void popup_placed(struct window *window, const struct desktop_bridge_placed *place) {
	struct xdg_window *xdg = window->owner;
	struct wlr_xdg_popup *popup = xdg->popup;
	struct wlr_box to = {.x = place->x, .y = place->y, .width = place->width, .height = place->height};
	bool asked = popup->scheduled.fields & WLR_XDG_POPUP_CONFIGURE_REPOSITION_TOKEN;
	// Once it has drawn, a popup is told of another place only where it asked to move, or to follow its anchor.
	if (xdg->surface->configured && !asked &&
			(!popup->current.reactive || wlr_box_equal(&to, &popup->current.geometry))) {
		return;
	}
	popup->scheduled.geometry = to;
	await_commit(xdg, wlr_xdg_surface_schedule_configure(xdg->surface));
}

static void popup_close(struct window *window) {
	struct xdg_window *xdg = window->owner;
	wlr_xdg_popup_destroy(xdg->popup);
}

// Where a popup's positioner says it goes, as the host takes it: on the side of its anchor that it is on.
static void popup_anchor(struct xdg_window *xdg, struct desktop_bridge_anchor *anchor, struct wlr_box *box) {
	const struct wlr_xdg_positioner_rules *rules = &xdg->popup->scheduled.rules;
	wlr_xdg_positioner_rules_get_geometry(rules, box);
	window_anchor(box, &rules->anchor_rect, anchor);
}

static void popup_open(struct xdg_window *xdg, uint32_t kind, uint32_t width, uint32_t height) {
	struct window *window = xdg->window;
	struct wlr_surface *parent = xdg->popup->parent;
	window->parent = parent ? window_of(parent) : NULL;
	if (!window->parent || !window_is_open(window->parent)) {
		wlr_xdg_popup_destroy(xdg->popup);
		return;
	}
	struct wlr_box box;
	popup_anchor(xdg, &window->request.anchor, &box);
	window->request.kind = kind;
	window->request.flags = DESKTOP_BRIDGE_TRANSLUCENT;
	window->request.width = width;
	window->request.height = height;
	window_open(window);
}

static void popup_lost(struct window *window) {
	struct xdg_window *xdg = window->owner;
	if (!xdg->popup->seat && window->request.kind == DESKTOP_BRIDGE_POPUP && !xdg->demoted && !window->configured) {
		xdg->demoted = true;
		popup_open(xdg, DESKTOP_BRIDGE_TOOLTIP, window->request.width, window->request.height);
		return;
	}
	wlr_xdg_popup_destroy(xdg->popup);
}

static const struct window_kind popup_kind = {
	.configured = popup_configured,
	.placed = popup_placed,
	.close = popup_close,
	.lost = popup_lost,
	.surface = xdg_surface,
};

static void popup_reposition(struct wl_listener *listener, void *data) {
	struct xdg_window *xdg = wl_container_of(listener, xdg, reposition);
	struct desktop_bridge_anchor anchor;
	struct wlr_box box;
	popup_anchor(xdg, &anchor, &box);
	if (window_is_open(xdg->window)) {
		// PLACED answers, and the popup is configured then.
		window_place(xdg->window, &anchor, box.width, box.height);
	} else if (xdg->surface->initialized) {
		xdg->popup->scheduled.geometry = box;
		wlr_xdg_surface_schedule_configure(xdg->surface);
	}
}

static void decorate(struct wlr_xdg_toplevel_decoration_v1 *decoration) {
	if (decoration->toplevel->base->initialized) {
		wlr_xdg_toplevel_decoration_v1_set_mode(decoration, WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
	}
}

static bool one_size(const struct wlr_xdg_toplevel_state *state) {
	return state->min_width > 0 && state->min_height > 0 && state->min_width == state->max_width &&
		state->min_height == state->max_height;
}

static void initial_commit(struct xdg_window *xdg) {
	struct window *window = xdg->window;
	hint_scale(xdg->surface->surface, (uint32_t)lroundf(bridge.screen.scale * 120));
	if (xdg->popup) {
		if (xdg->popup->seat) {
			// It takes the keyboard, so the host places it before the program draws it.
			struct wlr_box box;
			wlr_xdg_positioner_rules_get_geometry(&xdg->popup->scheduled.rules, &box);
			popup_open(xdg, DESKTOP_BRIDGE_POPUP, box.width, box.height);
		} else {
			wlr_xdg_surface_schedule_configure(xdg->surface);
		}
		return;
	}

	struct wlr_xdg_toplevel *toplevel = xdg->toplevel;
	if (wl_resource_get_version(toplevel->resource) >= XDG_TOPLEVEL_WM_CAPABILITIES_SINCE_VERSION) {
		wlr_xdg_toplevel_set_wm_capabilities(toplevel, WLR_XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN);
	}
	// The host frames every window and resizes it, so a program is to draw no shadow or round corners, whether or not the
	// window floats.
	wlr_xdg_toplevel_set_tiled(toplevel, WLR_EDGE_TOP | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT | WLR_EDGE_RIGHT);
	struct wlr_xdg_toplevel_decoration_v1 *decoration;
	wl_list_for_each(decoration, &decorations->decorations, link) {
		if (decoration->toplevel == toplevel) {
			decorate(decoration);
		}
	}
	window->request.flags = toplevel->requested.fullscreen ? DESKTOP_BRIDGE_FULLSCREEN : 0;
	// It draws at the size it likes, and by then has said whether it takes another: until it has, the host is not
	// asked for a window, which is a tile or floats.
	wlr_xdg_toplevel_set_size(toplevel, 0, 0);
}

static void xdg_commit(struct wl_listener *listener, void *data) {
	struct xdg_window *xdg = wl_container_of(listener, xdg, commit);
	struct window *window = xdg->window;
	if (xdg->surface->initial_commit) {
		initial_commit(xdg);
		return;
	}
	const struct wlr_box *geometry = &xdg->surface->geometry;
	wlr_scene_node_set_position(&xdg->tree->node, -geometry->x, -geometry->y);
	if (!xdg->surface->surface->mapped || !window->configured) {
		return;
	}
	if (xdg->awaited && (int32_t)(xdg->surface->current.configure_serial - xdg->serial) < 0) {
		return;
	}
	xdg->awaited = false;
	window_apply(window);

	// A program that draws a window of its own size at another wants that size.
	if (geometry->width <= 0 || geometry->height <= 0 ||
			(geometry->width == (int)window->drawn.width && geometry->height == (int)window->drawn.height)) {
		return;
	}
	if (xdg->popup) {
		if ((uint32_t)geometry->width != window->request.width || (uint32_t)geometry->height != window->request.height) {
			window_place(window, &window->request.anchor, geometry->width, geometry->height);
		}
	} else if (window->request.kind == DESKTOP_BRIDGE_DIALOG || (window->request.flags & DESKTOP_BRIDGE_FLOATING)) {
		window_resize(window, geometry->width, geometry->height);
	}
}

static void xdg_map(struct wl_listener *listener, void *data) {
	struct xdg_window *xdg = wl_container_of(listener, xdg, map);
	struct window *window = xdg->window;
	struct wlr_surface *surface = xdg->surface->surface;
	const struct wlr_box *geometry = &xdg->surface->geometry;
	wlr_scene_node_set_position(&xdg->tree->node, -geometry->x, -geometry->y);
	wlr_surface_send_enter(surface, &bridge.screen);
	if (window_is_open(window)) {
		if (window->configured) {
			xdg->awaited = false;
			window_apply(window);
		}
	} else if (xdg->popup) {
		// What takes no input shows something, as a tooltip does.
		bool input = pixman_region32_not_empty(&surface->input_region);
		popup_open(xdg, input ? DESKTOP_BRIDGE_POPUP : DESKTOP_BRIDGE_TOOLTIP, geometry->width, geometry->height);
	} else {
		struct wlr_xdg_toplevel *parent = xdg->toplevel->parent;
		window->parent = parent ? window_of(parent->base->surface) : NULL;
		window->request.kind = window->parent && window_is_open(window->parent) ? DESKTOP_BRIDGE_DIALOG
																			   : DESKTOP_BRIDGE_WINDOW;
		window->request.width = geometry->width;
		window->request.height = geometry->height;
		if (window->request.kind == DESKTOP_BRIDGE_WINDOW && one_size(&xdg->toplevel->current)) {
			window->request.flags |= DESKTOP_BRIDGE_FLOATING;
		}
		window_open(window);
	}
	input_refresh();
	update_hold();
}

static void xdg_unmap(struct wl_listener *listener, void *data) {
	struct xdg_window *xdg = wl_container_of(listener, xdg, unmap);
	xdg->awaited = false;
	window_close(xdg->window);
	update_hold();
}

static void xdg_destroy(struct wl_listener *listener, void *data) {
	struct xdg_window *xdg = wl_container_of(listener, xdg, destroy);
	window_destroy(xdg->window);
	wl_list_remove(&xdg->commit.link);
	wl_list_remove(&xdg->map.link);
	wl_list_remove(&xdg->unmap.link);
	wl_list_remove(&xdg->destroy.link);
	if (xdg->popup) {
		wl_list_remove(&xdg->reposition.link);
	} else {
		wl_list_remove(&xdg->title.link);
		wl_list_remove(&xdg->application.link);
		wl_list_remove(&xdg->fullscreen.link);
		wl_list_remove(&xdg->maximize.link);
		wl_list_remove(&xdg->minimize.link);
	}
	free(xdg);
	update_hold();
}

static struct xdg_window *xdg_create(struct wlr_xdg_surface *surface, const struct window_kind *kind) {
	struct xdg_window *xdg = calloc(1, sizeof(*xdg));
	xdg->window = xdg ? window_create(kind, xdg) : NULL;
	if (!xdg || !xdg->window) {
		free(xdg);
		return NULL;
	}
	xdg->surface = surface;
	xdg->tree = wlr_scene_subsurface_tree_create(xdg->window->content, surface->surface);
	listen(&xdg->commit, &surface->surface->events.commit, xdg_commit);
	listen(&xdg->map, &surface->surface->events.map, xdg_map);
	listen(&xdg->unmap, &surface->surface->events.unmap, xdg_unmap);
	return xdg;
}

static void toplevel_title(struct wl_listener *listener, void *data) {
	struct xdg_window *xdg = wl_container_of(listener, xdg, title);
	window_retitle(xdg->window, xdg->toplevel->title);
}

static void toplevel_application(struct wl_listener *listener, void *data) {
	struct xdg_window *xdg = wl_container_of(listener, xdg, application);
	free(xdg->window->application);
	xdg->window->application = strdup(xdg->toplevel->app_id ? xdg->toplevel->app_id : "");
}

static void toplevel_fullscreen(struct wl_listener *listener, void *data) {
	struct xdg_window *xdg = wl_container_of(listener, xdg, fullscreen);
	window_set_fullscreen(xdg->window, xdg->toplevel->requested.fullscreen);
	if (xdg->surface->initialized) {
		wlr_xdg_surface_schedule_configure(xdg->surface);
	}
}

// The host has nothing like either, but a program that asks has to be answered.
static void toplevel_maximize(struct wl_listener *listener, void *data) {
	struct xdg_window *xdg = wl_container_of(listener, xdg, maximize);
	if (xdg->surface->initialized) {
		wlr_xdg_surface_schedule_configure(xdg->surface);
	}
}

static void toplevel_minimize(struct wl_listener *listener, void *data) {
	struct xdg_window *xdg = wl_container_of(listener, xdg, minimize);
	if (xdg->surface->initialized) {
		wlr_xdg_surface_schedule_configure(xdg->surface);
	}
}

static void new_toplevel(struct wl_listener *listener, void *data) {
	struct wlr_xdg_toplevel *toplevel = data;
	struct xdg_window *xdg = xdg_create(toplevel->base, &toplevel_kind);
	if (!xdg) {
		wl_resource_post_no_memory(toplevel->resource);
		return;
	}
	xdg->toplevel = toplevel;
	listen(&xdg->destroy, &toplevel->events.destroy, xdg_destroy);
	listen(&xdg->title, &toplevel->events.set_title, toplevel_title);
	listen(&xdg->application, &toplevel->events.set_app_id, toplevel_application);
	listen(&xdg->fullscreen, &toplevel->events.request_fullscreen, toplevel_fullscreen);
	listen(&xdg->maximize, &toplevel->events.request_maximize, toplevel_maximize);
	listen(&xdg->minimize, &toplevel->events.request_minimize, toplevel_minimize);
}

static void new_popup(struct wl_listener *listener, void *data) {
	struct wlr_xdg_popup *popup = data;
	struct xdg_window *xdg = xdg_create(popup->base, &popup_kind);
	if (!xdg) {
		wl_resource_post_no_memory(popup->resource);
		return;
	}
	xdg->popup = popup;
	listen(&xdg->destroy, &popup->events.destroy, xdg_destroy);
	listen(&xdg->reposition, &popup->events.reposition, popup_reposition);
}

// Programs are told that their windows have frames, which the host's do not need: a tile is a window with none.
struct decoration {
	struct wl_listener request, destroy;
};

static void decoration_request(struct wl_listener *listener, void *data) {
	decorate(data);
}

static void decoration_destroy(struct wl_listener *listener, void *data) {
	struct decoration *decoration = wl_container_of(listener, decoration, destroy);
	wl_list_remove(&decoration->request.link);
	wl_list_remove(&decoration->destroy.link);
	free(decoration);
}

static void new_decoration(struct wl_listener *listener, void *data) {
	struct wlr_xdg_toplevel_decoration_v1 *made = data;
	struct decoration *decoration = calloc(1, sizeof(*decoration));
	if (!decoration) {
		return;
	}
	listen(&decoration->request, &made->events.request_mode, decoration_request);
	listen(&decoration->destroy, &made->events.destroy, decoration_destroy);
	decorate(made);
}

static void request_activate(struct wl_listener *listener, void *data) {
	struct wlr_xdg_activation_v1_request_activate_event *event = data;
	if (strcmp(wlr_xdg_activation_token_v1_get_name(event->token), STANDING_TOKEN) == 0) {
		// The one used is destroyed after this.
		wlr_xdg_activation_v1_add_token(event->activation, STANDING_TOKEN);
	}
	struct window *window = window_root(window_of(event->surface));
	if (window && window_is_open(window)) {
		struct desktop_bridge_window message = {.window = window->id};
		host_send(DESKTOP_BRIDGE_ACTIVATE, &message, sizeof(message), NULL, 0);
	}
}

// Whether a program that asks for the screen to stay on has a window on it.
static void update_hold(void) {
	bool hold = false;
	struct wlr_idle_inhibitor_v1 *inhibitor;
	wl_list_for_each(inhibitor, &inhibitors->inhibitors, link) {
		struct window *window = window_root(window_of(inhibitor->surface));
		hold = hold || (window && window_is_open(window) && window->shown);
	}
	if (hold != bridge.holding) {
		bridge.holding = hold;
		struct desktop_bridge_hold message = {.on = hold};
		host_send(DESKTOP_BRIDGE_HOLD, &message, sizeof(message), NULL, 0);
	}
}

struct inhibitor {
	struct wl_listener destroy;
};

static void update_hold_later(void *data) {
	update_hold();
}

static void inhibitor_destroy(struct wl_listener *listener, void *data) {
	struct inhibitor *inhibitor = wl_container_of(listener, inhibitor, destroy);
	wl_list_remove(&inhibitor->destroy.link);
	free(inhibitor);
	// It is in the list until this returns.
	wl_event_loop_add_idle(bridge.loop, update_hold_later, NULL);
}

static void new_inhibitor(struct wl_listener *listener, void *data) {
	struct wlr_idle_inhibitor_v1 *made = data;
	struct inhibitor *inhibitor = calloc(1, sizeof(*inhibitor));
	if (inhibitor) {
		listen(&inhibitor->destroy, &made->events.destroy, inhibitor_destroy);
	}
	update_hold();
}

struct window *xdg_exported(const char *handle) {
	struct wlr_xdg_foreign_exported *found = wlr_xdg_foreign_registry_find_by_handle(exported, handle);
	return found ? window_of(found->toplevel->base->surface) : NULL;
}

void xdg_start(void) {
	static struct wl_listener toplevels, popups, decorating, activation, inhibiting;
	struct wlr_xdg_shell *shell = wlr_xdg_shell_create(bridge.display, 6);
	listen(&toplevels, &shell->events.new_toplevel, new_toplevel);
	listen(&popups, &shell->events.new_popup, new_popup);

	decorations = wlr_xdg_decoration_manager_v1_create(bridge.display);
	listen(&decorating, &decorations->events.new_toplevel_decoration, new_decoration);
	wlr_server_decoration_manager_set_default_mode(wlr_server_decoration_manager_create(bridge.display),
		WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);

	struct wlr_xdg_activation_v1 *activations = wlr_xdg_activation_v1_create(bridge.display);
	wlr_xdg_activation_v1_add_token(activations, STANDING_TOKEN);
	listen(&activation, &activations->events.request_activate, request_activate);

	inhibitors = wlr_idle_inhibit_v1_create(bridge.display);
	listen(&inhibiting, &inhibitors->events.new_inhibitor, new_inhibitor);

	exported = wlr_xdg_foreign_registry_create(bridge.display);
	wlr_xdg_foreign_v1_create(bridge.display, exported);
	wlr_xdg_foreign_v2_create(bridge.display, exported);
	wlr_fractional_scale_manager_v1_create(bridge.display, 1);
}
