// The keyboard and the pointer, as the host gives them to its windows, and what programs ask of both: cursors, locked
// pointers and shortcuts of their own.
#include "bridge.h"

#include <linux/input-event-codes.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_cursor_shape_v1.h>
#include <wlr/types/wlr_keyboard_shortcuts_inhibit_v1.h>
#include <wlr/types/wlr_pointer_constraints_v1.h>
#include <wlr/types/wlr_relative_pointer_v1.h>
#include <xkbcommon/xkbcommon.h>

// What a wheel's detent is in Wayland's units.
#define DETENT_AXIS 15.0
// What fingers that scroll as far as a detent are. Wayland calls the units pixels, but programs scale them, each by its
// own factor: 12 in Chromium, 2.5 in GTK 4, and a tenth of a wheel's click in X11 and GTK 3. The host's own programs move
// 40 pixels, and this has Chromium move 60 and GTK 4 move 12.
#define DETENT_FINGERS 5.0

// Programs coast on from a scroll that stops while it is moving, and the host has coasted already. They take one whose
// last movement was this long ago to have been still: Chromium after 200 ms, and GTK after 150.
#define STILL_MILLISECONDS 250
static struct wl_event_source *still;
// The program that has yet to be told that the fingers stopped.
static struct wlr_seat_client *scrolled;

// The largest cursor the host takes, in bytes.
#define MOST_CURSOR (48 << 10)

static struct wlr_keyboard keyboard;
static struct wlr_relative_pointer_manager_v1 *relative;
static struct wlr_pointer_constraints_v1 *constraints;
static struct wlr_keyboard_shortcuts_inhibit_manager_v1 *shortcuts;

// The host window with the keyboard's focus, and the one the pointer is over.
static struct window *focused;
static struct window *active;
static struct window *hovered;

// While buttons are down the surface the first went down in has the pointer, wherever it goes.
static uint32_t buttons;
static double held_x, held_y;

static struct wl_event_source *refreshing;

// Runs out once no window has had the focus for a while.
#define UNFOCUSED_MILLISECONDS 30
static struct wl_event_source *unfocused;

// Keys that came together with the focus, as those of a paste do that a person chose from the host's clipboard history.
// They wait until the program has the focus, which X gives one later than Wayland.
static struct desktop_bridge_input early[16];
static size_t early_count;
static struct wl_event_source *early_over;

// The constraint a program was told is in force.
static struct wlr_pointer_constraint_v1 *constraint;

static struct {
	struct wlr_surface *surface;
	int32_t hotspot_x, hotspot_y;
	struct wl_listener commit, destroy;
} cursor;

// Runs out once the cursor has been shown for a frame, which a program waits for before it gives the next picture.
#define CURSOR_MILLISECONDS 16
static struct wl_event_source *cursor_shown;

uint32_t now_milliseconds(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint32_t)(now.tv_sec * 1000 + now.tv_nsec / 1000000);
}

struct window *input_focused(void) {
	return window_root(focused);
}

static struct wlr_surface *surface_of(struct window *window) {
	return window && window->kind->surface ? window->kind->surface(window) : NULL;
}

// Asks for the captures the focused window's program wants, and gives up those it does not.
static void update_captures(void) {
	struct wlr_surface *surface = bridge.seat->keyboard_state.focused_surface;
	struct window *window = surface ? window_of(surface) : NULL;
	struct wlr_pointer_constraint_v1 *wanted =
		window ? wlr_pointer_constraints_v1_constraint_for_surface(constraints, surface, bridge.seat) : NULL;
	if (!wanted && window && hovered == window && bridge.seat->pointer_state.focused_surface) {
		// It may be of a surface within the window.
		wanted = wlr_pointer_constraints_v1_constraint_for_surface(constraints,
			bridge.seat->pointer_state.focused_surface, bridge.seat);
	}
	struct wlr_keyboard_shortcuts_inhibitor_v1 *inhibitor, *inhibiting = NULL;
	wl_list_for_each(inhibitor, &shortcuts->inhibitors, link) {
		if (window && window_of(inhibitor->surface) == window) {
			inhibiting = inhibitor;
		}
	}

	if (constraint && constraint != wanted) {
		struct wlr_pointer_constraint_v1 *ended = constraint;
		constraint = NULL;
		wlr_pointer_constraint_v1_send_deactivated(ended);
	}
	if (wanted && wanted->type == WLR_POINTER_CONSTRAINT_V1_CONFINED && constraint != wanted) {
		// The host has no such thing, and a program that asks has the pointer as it is.
		constraint = wanted;
		wlr_pointer_constraint_v1_send_activated(wanted);
	}
	struct window *each;
	wl_list_for_each(each, &bridge.windows, link) {
		bool pointer = each == window && wanted && wanted->type == WLR_POINTER_CONSTRAINT_V1_LOCKED;
		bool keys = each == window && inhibiting;
		if (each->id && each->captures_pointer != pointer) {
			each->captures_pointer = pointer;
			struct desktop_bridge_switch message = {.window = each->id, .on = pointer};
			host_send(DESKTOP_BRIDGE_CAPTURE_POINTER, &message, sizeof(message), NULL, 0);
		}
		if (each->id && each->captures_keyboard != keys) {
			each->captures_keyboard = keys;
			struct desktop_bridge_switch message = {.window = each->id, .on = keys};
			host_send(DESKTOP_BRIDGE_CAPTURE_KEYBOARD, &message, sizeof(message), NULL, 0);
		}
	}
}

// Gives the keyboard to the focused window's program. A popup's is its toplevel's: the program gives its keys to the
// popup itself.
static void refresh(void) {
	struct window *root = window_root(focused);
	if (active && active != root) {
		struct window *was = active;
		active = NULL;
		if (was->kind->activate) {
			was->kind->activate(was, false);
		}
	}
	struct wlr_surface *surface = surface_of(root);
	if (surface && active != root) {
		active = root;
		if (root->kind->activate) {
			root->kind->activate(root, true);
		}
	}
	if (surface != bridge.seat->keyboard_state.focused_surface) {
		if (surface) {
			wlr_seat_keyboard_notify_enter(bridge.seat, surface, keyboard.keycodes, keyboard.num_keycodes,
				&keyboard.modifiers);
		} else {
			wlr_seat_keyboard_notify_clear_focus(bridge.seat);
		}
	}
	update_captures();
}

static void refresh_focused(void *data) {
	refreshing = NULL;
	refresh();
}

static void release_keys(void) {
	early_count = 0;
	while (keyboard.num_keycodes) {
		struct wlr_keyboard_key_event event = {
			.time_msec = now_milliseconds(),
			.keycode = keyboard.keycodes[0],
			.update_state = true,
			.state = WL_KEYBOARD_KEY_STATE_RELEASED,
		};
		wlr_keyboard_notify_key(&keyboard, &event);
	}
}

static int refresh_unfocused(void *data) {
	// A key that is down is let go of in the host's window that has the focus now. Left down, it would repeat in the
	// next window here to have it, as Enter does that ended a shell and closed its terminal.
	if (!focused) {
		release_keys();
	}
	refresh();
	return 0;
}

void input_refresh(void) {
	// Later, since focus leaves one window before it comes to the next, which the host may say a moment after. Told
	// in between that its window has no focus, a program closes the menu that is taking it.
	wl_event_source_timer_update(unfocused, focused ? 0 : UNFOCUSED_MILLISECONDS);
	if (focused && !refreshing) {
		refreshing = wl_event_loop_add_idle(bridge.loop, refresh_focused, NULL);
	}
}

void input_settle(void) {
	if (refreshing) {
		wl_event_source_remove(refreshing);
		refresh_focused(NULL);
	}
}

static void release_all(void) {
	release_keys();
	struct wlr_seat_pointer_state *pointer = &bridge.seat->pointer_state;
	while (pointer->button_count) {
		size_t count = pointer->button_count;
		wlr_seat_pointer_notify_button(bridge.seat, now_milliseconds(), pointer->buttons[0].button,
			WL_POINTER_BUTTON_STATE_RELEASED);
		if (pointer->button_count == count) {
			break;
		}
	}
	wlr_seat_pointer_notify_frame(bridge.seat);
	buttons = 0;
}

void input_window_gone(struct window *window) {
	if (hovered == window) {
		hovered = NULL;
		wlr_seat_pointer_notify_clear_focus(bridge.seat);
	}
	if (active == window) {
		active = NULL;
	}
	if (focused == window) {
		focused = NULL;
	}
	input_refresh();
}

void input_reset(void) {
	release_all();
	focused = hovered = NULL;
	wlr_seat_pointer_notify_clear_focus(bridge.seat);
	input_refresh();
}

// Where the pointer is, in the window, and so which surface it is over.
static void point(struct window *window, double x, double y) {
	if (hovered != window) {
		hovered = window;
		if (window->kind->pointed) {
			window->kind->pointed(window);
		}
	}
	struct wlr_surface *over = bridge.seat->pointer_state.focused_surface;
	double surface_x, surface_y;
	if (buttons && over && !bridge.seat->drag) {
		surface_x = x - held_x;
		surface_y = y - held_y;
	} else {
		struct wlr_scene_node *node = wlr_scene_node_at(&window->scene->tree.node, x, y, &surface_x, &surface_y);
		struct wlr_scene_surface *scene = node && node->type == WLR_SCENE_NODE_BUFFER
			? wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(node))
			: NULL;
		if (!scene) {
			wlr_seat_pointer_notify_clear_focus(bridge.seat);
			return;
		}
		held_x = x - surface_x;
		held_y = y - surface_y;
		over = scene->surface;
		wlr_seat_pointer_notify_enter(bridge.seat, over, surface_x, surface_y);
	}
	wlr_seat_pointer_notify_motion(bridge.seat, now_milliseconds(), surface_x, surface_y);
}

// Tells the program that was scrolled that the fingers stopped, if it still has the pointer.
static void stop_scroll(void) {
	if (scrolled && scrolled == bridge.seat->pointer_state.focused_client) {
		static const enum wl_pointer_axis axes[] = {WL_POINTER_AXIS_VERTICAL_SCROLL, WL_POINTER_AXIS_HORIZONTAL_SCROLL};
		for (int i = 0; i < 2; ++i) {
			wlr_seat_pointer_notify_axis(bridge.seat, now_milliseconds(), axes[i], 0, 0, WL_POINTER_AXIS_SOURCE_FINGER,
				WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL);
		}
		wlr_seat_pointer_notify_frame(bridge.seat);
	}
	scrolled = NULL;
	wl_event_source_timer_update(still, 0);
}

static int has_been_still(void *data) {
	stop_scroll();
	return 0;
}

static void scroll(const struct desktop_bridge_input *input) {
	if (input->code == DESKTOP_BRIDGE_SCROLL_ENDED) {
		wl_event_source_timer_update(still, scrolled ? STILL_MILLISECONDS : 0);
		return;
	}
	bool wheel = input->code == DESKTOP_BRIDGE_WHEEL;
	if (wheel) {
		stop_scroll();
	} else {
		// Fingers that are back before the program was told they stopped go on with the same scroll.
		scrolled = bridge.seat->pointer_state.focused_client;
		wl_event_source_timer_update(still, 0);
	}
	const struct {
		enum wl_pointer_axis axis;
		int32_t amount;
	} axes[] = {
		// Up is what the host has as positive, and down what Wayland does.
		{WL_POINTER_AXIS_VERTICAL_SCROLL, -input->y},
		{WL_POINTER_AXIS_HORIZONTAL_SCROLL, input->x},
	};
	for (int i = 0; i < 2; ++i) {
		if (axes[i].amount) {
			wlr_seat_pointer_notify_axis(bridge.seat, now_milliseconds(), axes[i].axis,
				axes[i].amount / 120.0 * (wheel ? DETENT_AXIS : DETENT_FINGERS), wheel ? axes[i].amount : 0,
				wheel ? WL_POINTER_AXIS_SOURCE_WHEEL : WL_POINTER_AXIS_SOURCE_FINGER,
				WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL);
		}
	}
	wlr_seat_pointer_notify_frame(bridge.seat);
}

static void set_caps_lock(bool on) {
	xkb_mod_mask_t mask = 1u << keyboard.mod_indexes[1];
	xkb_mod_mask_t locked = on ? keyboard.modifiers.locked | mask : keyboard.modifiers.locked & ~mask;
	if (locked != keyboard.modifiers.locked) {
		wlr_keyboard_notify_modifiers(&keyboard, keyboard.modifiers.depressed, keyboard.modifiers.latched, locked,
			keyboard.modifiers.group);
	}
}

static void press(const struct desktop_bridge_input *input) {
	set_caps_lock(input->flags & DESKTOP_BRIDGE_CAPS_LOCK);
	bool down = false;
	for (size_t i = 0; i < keyboard.num_keycodes; ++i) {
		down = down || keyboard.keycodes[i] == input->code;
	}
	// Programs repeat keys themselves, and the host says whether Caps Lock is on.
	if (down == (input->on != 0) || input->code == KEY_CAPSLOCK) {
		return;
	}
	struct wlr_keyboard_key_event event = {
		.time_msec = now_milliseconds(),
		.keycode = input->code,
		.update_state = true,
		.state = input->on ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED,
	};
	wlr_keyboard_notify_key(&keyboard, &event);
}

static void key(const struct desktop_bridge_input *input) {
	if (!refreshing && !early_count) {
		press(input);
	} else if (early_count < sizeof(early) / sizeof(early[0])) {
		if (!early_count) {
			wl_event_source_timer_update(early_over, SETTLE_MILLISECONDS);
		}
		early[early_count++] = *input;
	}
}

static int press_early(void *data) {
	size_t count = early_count;
	early_count = 0;
	for (size_t i = 0; focused && i < count; ++i) {
		press(&early[i]);
	}
	return 0;
}

void input_paste(void) {
	const struct wlr_keyboard_key_event presses[] = {
		{.keycode = KEY_LEFTSHIFT, .state = WL_KEYBOARD_KEY_STATE_PRESSED},
		{.keycode = KEY_INSERT, .state = WL_KEYBOARD_KEY_STATE_PRESSED},
		{.keycode = KEY_INSERT, .state = WL_KEYBOARD_KEY_STATE_RELEASED},
		{.keycode = KEY_LEFTSHIFT, .state = WL_KEYBOARD_KEY_STATE_RELEASED},
	};
	for (size_t i = 0; i < sizeof(presses) / sizeof(presses[0]); ++i) {
		struct wlr_keyboard_key_event event = presses[i];
		event.time_msec = now_milliseconds();
		event.update_state = true;
		wlr_keyboard_notify_key(&keyboard, &event);
	}
}

static void pointer_captured(struct window *window, bool on) {
	struct wlr_surface *surface = surface_of(window);
	if (!on) {
		window->captures_pointer = false;
		if (constraint && window_of(constraint->surface) == window) {
			struct wlr_pointer_constraint_v1 *ended = constraint;
			constraint = NULL;
			wlr_pointer_constraint_v1_send_deactivated(ended);
		}
		return;
	}
	struct wlr_pointer_constraint_v1 *each;
	wl_list_for_each(each, &constraints->constraints, link) {
		if (window->captures_pointer && surface && window_of(each->surface) == window && constraint != each) {
			constraint = each;
			wlr_pointer_constraint_v1_send_activated(each);
			return;
		}
	}
}

static void keyboard_captured(struct window *window, bool on) {
	window->captures_keyboard = on && window->captures_keyboard;
	struct wlr_keyboard_shortcuts_inhibitor_v1 *inhibitor;
	wl_list_for_each(inhibitor, &shortcuts->inhibitors, link) {
		if (window_of(inhibitor->surface) == window && inhibitor->active != on) {
			if (on) {
				wlr_keyboard_shortcuts_inhibitor_v1_activate(inhibitor);
			} else {
				wlr_keyboard_shortcuts_inhibitor_v1_deactivate(inhibitor);
			}
		}
	}
}

void input_position(const struct window *window, const struct desktop_bridge_input *input, double *x, double *y) {
	double scale = window->configured ? window->configuration.scale : 120;
	*x = input->pixel_x * window->units / scale;
	*y = input->pixel_y * window->units / scale;
}

void input_handle(const struct desktop_bridge_input *input) {
	struct window *window = window_find(input->window);
	if (!window || transfer_handle_input(window, input)) {
		return;
	}
	uint32_t time = now_milliseconds();
	double x, y;
	input_position(window, input, &x, &y);
	switch (input->kind) {
	case DESKTOP_BRIDGE_KEY:
		key(input);
		break;
	case DESKTOP_BRIDGE_MOTION:
		point(window, x, y);
		wlr_seat_pointer_notify_frame(bridge.seat);
		break;
	case DESKTOP_BRIDGE_LEAVE:
		if (hovered == window) {
			hovered = NULL;
			buttons = 0;
			wlr_seat_pointer_notify_clear_focus(bridge.seat);
			wlr_seat_pointer_notify_frame(bridge.seat);
		}
		break;
	case DESKTOP_BRIDGE_BUTTON:
		if (!window->captures_pointer) {
			point(window, x, y);
		}
		buttons += input->on ? 1 : buttons ? -1 : 0;
		wlr_seat_pointer_notify_button(bridge.seat, time, input->code,
			input->on ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
		wlr_seat_pointer_notify_frame(bridge.seat);
		if (!buttons && !window->captures_pointer && window_is_open(window)) {
			// It may be over another surface than the one that had it.
			point(window, x, y);
			wlr_seat_pointer_notify_frame(bridge.seat);
		}
		break;
	case DESKTOP_BRIDGE_SCROLL:
		scroll(input);
		break;
	case DESKTOP_BRIDGE_RELATIVE: {
		struct timespec now;
		clock_gettime(CLOCK_MONOTONIC, &now);
		wlr_relative_pointer_manager_v1_send_relative_motion(relative, bridge.seat,
			(uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000, input->x, input->y, input->x, input->y);
		wlr_seat_pointer_notify_frame(bridge.seat);
		break;
	}
	case DESKTOP_BRIDGE_FOCUS:
		if (input->on) {
			focused = window;
			window_use(window);
			set_caps_lock(input->flags & DESKTOP_BRIDGE_CAPS_LOCK);
		} else if (focused == window) {
			focused = NULL;
		}
		input_refresh();
		break;
	case DESKTOP_BRIDGE_SHOWN:
		window->shown = input->on;
		if (window->kind->shown) {
			window->kind->shown(window, input->on);
		}
		break;
	case DESKTOP_BRIDGE_ASKED_TO_CLOSE:
		if (window->kind->close) {
			window->kind->close(window);
		}
		break;
	case DESKTOP_BRIDGE_RESET:
		release_all();
		break;
	case DESKTOP_BRIDGE_POINTER_CAPTURED:
		pointer_captured(window, input->on);
		break;
	case DESKTOP_BRIDGE_KEYBOARD_CAPTURED:
		keyboard_captured(window, input->on);
		break;
	}
}

static void keyboard_key(struct wl_listener *listener, void *data) {
	struct wlr_keyboard_key_event *event = data;
	wlr_seat_keyboard_notify_key(bridge.seat, event->time_msec, event->keycode, event->state);
}

static void keyboard_modifiers(struct wl_listener *listener, void *data) {
	wlr_seat_keyboard_notify_modifiers(bridge.seat, &keyboard.modifiers);
}

static void send_cursor_name(const char *name) {
	if (hovered) {
		struct desktop_bridge_window message = {.window = hovered->id};
		host_send(DESKTOP_BRIDGE_CURSOR_NAME, &message, sizeof(message), name, strlen(name));
	}
}

static void send_cursor(void) {
	if (!hovered) {
		return;
	}
	struct desktop_bridge_cursor message = {.window = hovered->id};
	struct wlr_texture *texture = cursor.surface ? wlr_surface_get_texture(cursor.surface) : NULL;
	if (!texture || !cursor.surface->current.width) {
		// A program hides the cursor with no surface, and gives one's picture a moment after it.
		if (!cursor.surface) {
			host_send(DESKTOP_BRIDGE_CURSOR_PICTURE, &message, sizeof(message), NULL, 0);
		}
		return;
	}
	size_t size = (size_t)texture->width * texture->height * 4;
	if (size > MOST_CURSOR) {
		send_cursor_name("arrow");
		return;
	}
	message.width = texture->width;
	message.height = texture->height;
	uint32_t scale = texture->width * 120 / cursor.surface->current.width;
	scale = scale ? scale : 120;
	int32_t x = cursor.hotspot_x < 0 ? 0 : cursor.hotspot_x * (int32_t)scale / 120;
	int32_t y = cursor.hotspot_y < 0 ? 0 : cursor.hotspot_y * (int32_t)scale / 120;
	message.scale = scale * hovered->units / 120;
	message.hotspot_x = x < (int32_t)message.width ? x : (int32_t)message.width - 1;
	message.hotspot_y = y < (int32_t)message.height ? y : (int32_t)message.height - 1;
	_Alignas(uint32_t) uint8_t pixels[MOST_CURSOR];
	if (wlr_texture_read_pixels(texture, &(struct wlr_texture_read_pixels_options){
			.data = pixels,
			.format = 0x34325241 /* DRM_FORMAT_ARGB8888 */,
			.stride = texture->width * 4,
		})) {
		if (size == sizeof(uint32_t) && *(uint32_t *)pixels == X11_ARROW) {
			send_cursor_name("arrow");
			return;
		}
		host_send(DESKTOP_BRIDGE_CURSOR_PICTURE, &message, sizeof(message), pixels, size);
	}
}

static void cursor_commit(struct wl_listener *listener, void *data) {
	cursor.hotspot_x -= cursor.surface->current.dx;
	cursor.hotspot_y -= cursor.surface->current.dy;
	send_cursor();
	wl_event_source_timer_update(cursor_shown, CURSOR_MILLISECONDS);
}

static int cursor_was_shown(void *data) {
	if (cursor.surface) {
		struct timespec now;
		clock_gettime(CLOCK_MONOTONIC, &now);
		wlr_surface_send_frame_done(cursor.surface, &now);
	}
	return 0;
}

static void cursor_forget(void) {
	if (cursor.surface) {
		wl_list_remove(&cursor.commit.link);
		wl_list_remove(&cursor.destroy.link);
		cursor.surface = NULL;
	}
}

static void cursor_destroyed(struct wl_listener *listener, void *data) {
	cursor_forget();
}

static void set_cursor(struct wl_listener *listener, void *data) {
	struct wlr_seat_pointer_request_set_cursor_event *event = data;
	if (event->seat_client != bridge.seat->pointer_state.focused_client) {
		return;
	}
	cursor_forget();
	cursor.surface = event->surface;
	cursor.hotspot_x = event->hotspot_x;
	cursor.hotspot_y = event->hotspot_y;
	if (cursor.surface) {
		if (hovered && hovered->configured) {
			// So that the program's next is of the size it is shown at.
			wlr_surface_set_preferred_buffer_scale(cursor.surface, (hovered->configuration.scale + 119) / 120);
		}
		cursor.commit.notify = cursor_commit;
		wl_signal_add(&cursor.surface->events.commit, &cursor.commit);
		cursor.destroy.notify = cursor_destroyed;
		wl_signal_add(&cursor.surface->events.destroy, &cursor.destroy);
		wl_event_source_timer_update(cursor_shown, CURSOR_MILLISECONDS);
	}
	send_cursor();
}

// The host's cursor for each shape, by the shape's name in CSS.
static const char *const shapes[][2] = {
	{"help", "help"},
	{"pointer", "hand"},
	{"progress", "progress"},
	{"wait", "busy"},
	{"cell", "crosshair"},
	{"crosshair", "crosshair"},
	{"text", "text"},
	{"vertical-text", "text"},
	{"alias", "drag-link"},
	{"copy", "drag-copy"},
	{"move", "move"},
	{"all-scroll", "move"},
	{"no-drop", "not-allowed"},
	{"not-allowed", "not-allowed"},
	{"grab", "grab"},
	{"grabbing", "grabbing"},
	{"e-resize", "resize-ew"},
	{"w-resize", "resize-ew"},
	{"ew-resize", "resize-ew"},
	{"col-resize", "resize-ew"},
	{"n-resize", "resize-ns"},
	{"s-resize", "resize-ns"},
	{"ns-resize", "resize-ns"},
	{"row-resize", "resize-ns"},
	{"ne-resize", "resize-nesw"},
	{"sw-resize", "resize-nesw"},
	{"nesw-resize", "resize-nesw"},
	{"nw-resize", "resize-nwse"},
	{"se-resize", "resize-nwse"},
	{"nwse-resize", "resize-nwse"},
	{"zoom-in", "zoom-in"},
	{"zoom-out", "zoom-out"},
};

static void set_shape(struct wl_listener *listener, void *data) {
	struct wlr_cursor_shape_manager_v1_request_set_shape_event *event = data;
	if (event->seat_client != bridge.seat->pointer_state.focused_client) {
		return;
	}
	cursor_forget();
	const char *name = wlr_cursor_shape_v1_name(event->shape);
	const char *host = "arrow";
	for (size_t i = 0; i < sizeof(shapes) / sizeof(shapes[0]); ++i) {
		if (strcmp(shapes[i][0], name) == 0) {
			host = shapes[i][1];
		}
	}
	send_cursor_name(host);
}

struct watched {
	struct wl_listener destroy;
	struct wlr_pointer_constraint_v1 *constraint;
};

static void watched_destroy(struct wl_listener *listener, void *data) {
	struct watched *watched = wl_container_of(listener, watched, destroy);
	if (watched->constraint && constraint == watched->constraint) {
		constraint = NULL;
	}
	wl_list_remove(&watched->destroy.link);
	free(watched);
	input_refresh();
}

static void watch(struct wl_signal *destroy, struct wlr_pointer_constraint_v1 *of) {
	struct watched *watched = calloc(1, sizeof(*watched));
	if (watched) {
		watched->constraint = of;
		watched->destroy.notify = watched_destroy;
		wl_signal_add(destroy, &watched->destroy);
	}
	input_refresh();
}

static void new_constraint(struct wl_listener *listener, void *data) {
	struct wlr_pointer_constraint_v1 *made = data;
	watch(&made->events.destroy, made);
}

static void new_shortcuts(struct wl_listener *listener, void *data) {
	struct wlr_keyboard_shortcuts_inhibitor_v1 *made = data;
	watch(&made->events.destroy, NULL);
}

void input_start(void) {
	static const struct wlr_keyboard_impl implementation = {.name = "host"};
	static struct wl_listener on_key = {.notify = keyboard_key}, on_modifiers = {.notify = keyboard_modifiers},
							  on_cursor = {.notify = set_cursor}, on_shape = {.notify = set_shape},
							  on_constraint = {.notify = new_constraint}, on_shortcuts = {.notify = new_shortcuts};

	unfocused = wl_event_loop_add_timer(bridge.loop, refresh_unfocused, NULL);
	cursor_shown = wl_event_loop_add_timer(bridge.loop, cursor_was_shown, NULL);
	still = wl_event_loop_add_timer(bridge.loop, has_been_still, NULL);
	early_over = wl_event_loop_add_timer(bridge.loop, press_early, NULL);
	bridge.seat = wlr_seat_create(bridge.display, "seat0");
	wlr_seat_set_capabilities(bridge.seat, WL_SEAT_CAPABILITY_KEYBOARD | WL_SEAT_CAPABILITY_POINTER);

	// The host's layout is this one, and its keypad types as with Num Lock on.
	struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct xkb_rule_names names = {.rules = "evdev", .model = "pc105", .layout = "us"};
	struct xkb_keymap *keymap = context ? xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS) : NULL;
	if (!keymap) {
		LOG("the keyboard's layout could not be read");
		abort();
	}
	wlr_keyboard_init(&keyboard, &implementation, "host");
	wlr_keyboard_set_keymap(&keyboard, keymap);
	wlr_keyboard_set_repeat_info(&keyboard, 30, 500);
	xkb_keymap_unref(keymap);
	xkb_context_unref(context);
	wlr_seat_set_keyboard(bridge.seat, &keyboard);
	wl_signal_add(&keyboard.events.key, &on_key);
	wl_signal_add(&keyboard.events.modifiers, &on_modifiers);
	wlr_keyboard_notify_modifiers(&keyboard, 0, 0, 1u << keyboard.mod_indexes[4], 0);

	wl_signal_add(&bridge.seat->events.request_set_cursor, &on_cursor);
	wl_signal_add(&wlr_cursor_shape_manager_v1_create(bridge.display, 1)->events.request_set_shape, &on_shape);

	relative = wlr_relative_pointer_manager_v1_create(bridge.display);
	constraints = wlr_pointer_constraints_v1_create(bridge.display);
	wl_signal_add(&constraints->events.new_constraint, &on_constraint);
	shortcuts = wlr_keyboard_shortcuts_inhibit_v1_create(bridge.display);
	wl_signal_add(&shortcuts->events.new_inhibitor, &on_shortcuts);
}
