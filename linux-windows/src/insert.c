// Text the host puts into the focused window without a key, such as an emoji a person chose, and where the caret it goes
// to is. A program that takes text from an input method, by text-input-v3, says where its caret is and is given the text
// as one gives it. Any other pastes it: it is copied and selected for as long as the program takes to read it
// (transfer_lend), and the host's clipboard knows nothing of it.
#include "bridge.h"

#include <stdlib.h>
#include <string.h>
#include <wlr/types/wlr_text_input_v3.h>
#include <wlr/types/wlr_xdg_shell.h>

// A program's text input, which is enabled while a field that takes text has the focus.
struct field {
	struct wl_list link;
	struct wlr_text_input_v3 *input;
	// Whether the program has enabled it since its window got the focus.
	bool ready;
	struct wl_listener enable, commit, disable, destroy;
};
static struct wl_list fields;

// The text on its way to a window, or no window.
static struct {
	struct window *window;
	struct wl_event_source *settled;
	// Whether it is lent already.
	bool lent;
	size_t length;
	char text[DESKTOP_BRIDGE_MOST_INSERTION + 1];
} pending;

static void pending_end(void) {
	pending.window = NULL;
	wl_event_source_timer_update(pending.settled, 0);
}

// Gives the text to the field, where that is the focused one and ready for it.
static void field_give(struct field *field) {
	struct wlr_surface *focused = bridge.seat->keyboard_state.focused_surface;
	if (pending.window && field->ready && focused && field->input->focused_surface == focused) {
		wlr_text_input_v3_send_commit_string(field->input, pending.text);
		wlr_text_input_v3_send_done(field->input);
		pending_end();
	}
}

// What the host was last told of the caret.
static struct desktop_bridge_caret told;

// Tells the host where the caret is in the window with the keyboard, as its field says, or that it has none.
static void caret_changed(void) {
	struct wlr_surface *focused = bridge.seat->keyboard_state.focused_surface;
	struct window *window = focused ? window_of(focused) : NULL;
	if (!window || !window->id) {
		return;
	}
	struct desktop_bridge_caret caret = {.window = window->id};
	struct field *field;
	wl_list_for_each(field, &fields, link) {
		const struct wlr_box *box = &field->input->current.cursor_rectangle;
		if (field->ready && field->input->focused_surface == focused && box->width >= 0 && box->height > 0) {
			// It is on the surface, whose window's content may start within it, inside a shadow.
			const struct wlr_xdg_surface *xdg = wlr_xdg_surface_try_from_wlr_surface(focused);
			caret.x = box->x - (xdg ? xdg->geometry.x : 0);
			caret.y = box->y - (xdg ? xdg->geometry.y : 0);
			caret.width = box->width ? box->width : 1;
			caret.height = box->height;
		}
	}
	if (memcmp(&caret, &told, sizeof(caret)) != 0) {
		told = caret;
		host_send(DESKTOP_BRIDGE_CARET, &caret, sizeof(caret), NULL, 0);
	}
}

static void field_changed(struct field *field) {
	field->ready = field->input->focused_surface && field->input->current_enabled;
	field_give(field);
	caret_changed();
}

static void field_enable(struct wl_listener *listener, void *data) {
	struct field *field = wl_container_of(listener, field, enable);
	field_changed(field);
}

static void field_commit(struct wl_listener *listener, void *data) {
	struct field *field = wl_container_of(listener, field, commit);
	field_changed(field);
}

static void field_disable(struct wl_listener *listener, void *data) {
	struct field *field = wl_container_of(listener, field, disable);
	field_changed(field);
}

static void field_destroy(struct wl_listener *listener, void *data) {
	struct field *field = wl_container_of(listener, field, destroy);
	wl_list_remove(&field->enable.link);
	wl_list_remove(&field->commit.link);
	wl_list_remove(&field->disable.link);
	wl_list_remove(&field->destroy.link);
	wl_list_remove(&field->link);
	free(field);
}

static bool is_of(const struct field *field, const struct wlr_surface *surface) {
	return surface && wl_resource_get_client(field->input->resource) == wl_resource_get_client(surface->resource);
}

// Tells the program where its text input is: on the surface with the keyboard, or none.
static void field_focus(struct field *field, struct wlr_surface *surface) {
	surface = is_of(field, surface) ? surface : NULL;
	if (field->input->focused_surface == surface) {
		return;
	}
	field->ready = false;
	if (field->input->focused_surface) {
		wlr_text_input_v3_send_leave(field->input);
	}
	if (surface) {
		wlr_text_input_v3_send_enter(field->input, surface);
	}
}

static void focus_changed(struct wl_listener *listener, void *data) {
	struct wlr_seat_keyboard_focus_change_event *event = data;
	struct field *field;
	wl_list_for_each(field, &fields, link) {
		field_focus(field, event->new_surface);
	}
}

static void new_field(struct wl_listener *listener, void *data) {
	struct wlr_text_input_v3 *input = data;
	struct field *field = calloc(1, sizeof(*field));
	if (!field) {
		return;
	}
	field->input = input;
	field->enable.notify = field_enable;
	field->commit.notify = field_commit;
	field->disable.notify = field_disable;
	field->destroy.notify = field_destroy;
	wl_signal_add(&input->events.enable, &field->enable);
	wl_signal_add(&input->events.commit, &field->commit);
	wl_signal_add(&input->events.disable, &field->disable);
	wl_signal_add(&input->events.destroy, &field->destroy);
	wl_list_insert(&fields, &field->link);
	field_focus(field, bridge.seat->keyboard_state.focused_surface);
}

// Has the window paste the text, which no field of its took in time.
static int has_settled(void *data) {
	if (pending.window && window_root(pending.window) == input_focused() &&
			(pending.lent || transfer_lend(pending.text, pending.length))) {
		input_paste();
	}
	pending_end();
	return 0;
}

void insert_handle(uint32_t id, const char *text, size_t length) {
	struct window *window = window_find(id);
	if (!window || window_root(window) != input_focused() || !length || length > DESKTOP_BRIDGE_MOST_INSERTION ||
			memchr(text, 0, length)) {
		return;
	}
	// What comes while the last is still on its way goes in with it.
	size_t before = pending.window == window ? pending.length : 0;
	if (before + length > DESKTOP_BRIDGE_MOST_INSERTION) {
		return;
	}
	pending.window = window;
	pending.length = before + length;
	memcpy(pending.text + before, text, length);
	pending.text[pending.length] = 0;
	input_settle();

	bool takes = false;
	struct field *field, *next;
	wl_list_for_each_safe(field, next, &fields, link) {
		takes = takes || is_of(field, bridge.seat->keyboard_state.focused_surface);
		field_give(field);
	}
	if (pending.window) {
		// X hears of the copy by another way than of the key that pastes it, so it is copied well before.
		pending.lent = !takes && transfer_lend(pending.text, pending.length);
		wl_event_source_timer_update(pending.settled, SETTLE_MILLISECONDS);
	}
}

void insert_window_gone(struct window *window) {
	if (pending.window == window) {
		pending_end();
	}
}

void insert_reset(void) {
	memset(&told, 0, sizeof(told));
}

void insert_start(void) {
	static struct wl_listener made = {.notify = new_field}, focus = {.notify = focus_changed};
	wl_list_init(&fields);
	pending.settled = wl_event_loop_add_timer(bridge.loop, has_settled, NULL);
	wl_signal_add(&wlr_text_input_manager_v3_create(bridge.display)->events.text_input, &made);
	wl_signal_add(&bridge.seat->keyboard_state.events.focus_change, &focus);
}
