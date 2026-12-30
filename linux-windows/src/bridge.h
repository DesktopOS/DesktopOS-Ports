// The window bridge: a Wayland compositor without a screen, whose every window is a window of the DesktopOS the
// guest runs on. See README.md, and services/vms/bridge.md in DesktopOS for what it says to the host.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <vms/bridge.h>
#include <wayland-server-core.h>
#include <wlr/backend/interface.h>
#include <wlr/interfaces/wlr_keyboard.h>
#include <wlr/interfaces/wlr_output.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_linux_dmabuf_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/util/log.h>

#define LOG(...) _wlr_log(WLR_ERROR, __VA_ARGS__)

// What a host window is for: a Wayland toplevel or popup (xdg.c), an X11 window (x11.c) or a drag's icon
// (transfer.c), which each fill in what they do when the host says something of it.
struct window;
struct window_kind {
	// The host gave the window a size, in window->configuration: have the program take it, then call window_apply.
	void (*configured)(struct window *window);
	// The host placed a popup in its parent.
	void (*placed)(struct window *window, const struct desktop_bridge_placed *place);
	// A person asked for the window to close.
	void (*close)(struct window *window);
	// The host has no window for it any more.
	void (*lost)(struct window *window);
	// The window has the keyboard, or no longer.
	void (*activate)(struct window *window, bool active);
	// The window is on the screen, or went off it.
	void (*shown)(struct window *window, bool shown);
	// The pointer came over it.
	void (*pointed)(struct window *window);
	// The surface that takes the keyboard.
	struct wlr_surface *(*surface)(struct window *window);
	// The process of the program it is of, or 0 where that is not known.
	pid_t (*process)(const struct window *window);
};

// GPU memory attached to a host window.
struct attached {
	struct wl_list link;
	uint32_t id;
	struct window *window;
	struct wlr_buffer *buffer;
	// Whether the host took it, once it has said.
	bool answered, taken;
	// Whether the host may be reading it, which holds a lock on the buffer.
	bool held;
	struct wl_listener destroyed;
};

struct window {
	struct wl_list link;
	const struct window_kind *kind;
	void *owner;
	uint32_t id;

	// What the host was asked for, so that it can be asked again of another worker.
	struct desktop_bridge_open request;
	struct window *parent;
	char *title, *application;

	// What the host last gave, and whether it has given anything.
	struct desktop_bridge_configure configuration;
	bool configured;
	bool shown;
	// How many of its content's units make one of the host's, in 120ths: 120, or the scale of the display for what an X11
	// program draws in the display's pixels.
	uint32_t units;

	// What is drawn, and the output that draws it, once the window is configured.
	struct wlr_scene *scene;
	struct wlr_scene_rect *backdrop;
	struct wlr_scene_tree *content;
	struct wlr_output output;
	struct wlr_scene_output *view;
	struct wl_listener frame;
	bool lit;
	// The size, scale, generation and units it is drawn at, and whether the output is yet to take them.
	struct desktop_bridge_configure drawn;
	uint32_t drawn_units;
	bool changed;
	struct wl_event_source *late;

	// The commit the host has not answered, and the frame it was.
	uint32_t sequence;
	uint32_t commit_sequence;
	bool waiting;
	// Whether the host has the whole picture, so that damage alone can be sent.
	bool whole;
	struct wl_list attached;
	// A frame whose GPU memory is still being drawn.
	struct pending_frame *pending;

	bool captures_pointer, captures_keyboard;

	// When a person last used it, a dialog or a popup of it, or it was opened: the greater is the later.
	uint64_t used;
};

// A font of the host's: its family, and its size in logical units.
struct font {
	char family[257];
	uint32_t size;
};

struct bridge {
	struct wl_display *display;
	struct wl_event_loop *loop;
	struct wlr_backend backend;
	struct wlr_renderer *renderer;
	struct wlr_allocator *allocator;
	struct wlr_compositor *compositor;
	struct wlr_linux_dmabuf_v1 *dmabuf;
	// The GPU's render node, or -1 where windows are drawn on the processor.
	int gpu;
	// The screen programs are told of, and where it is.
	struct wlr_output screen;
	struct wlr_output_layout *layout;
	struct wlr_xdg_output_manager_v1 *xdg_outputs;
	struct wl_list windows;
	struct wlr_seat *seat;
	// How the host's programs look: whether its colors are dark, and the fonts of its window text and terminal
	// text, each without a family until the host names one.
	bool dark;
	struct font ui_font, monospace_font;
	// Whether the host has been asked to keep the screen on.
	bool holding;
	// The connection to the message bus, or null while there is none.
	struct sd_bus *bus;
};
extern struct bridge bridge;

// host.c: the connection to the worker.
// Connects, and waits a moment for the worker's answer, which says how windows are drawn.
void host_start(void);
// Everything the worker's messages are for has started: hears them from now on.
void host_serve(void);
bool host_ready(void);
void host_send(uint32_t type, const void *structure, size_t size, const void *rest, size_t length);
// A message's payload of `size` bytes after `structure_size` of structure, to be filled in before anything else
// is sent.
void *host_reserve(uint32_t type, const void *structure, size_t structure_size, size_t size);

// output.c: windows' outputs, and the backend they are of.
bool output_start(void);
void output_light(struct window *window);
void output_put_out(struct window *window);
void output_done(struct window *window, const struct desktop_bridge_done *done, const uint32_t *released);
void output_attached(struct window *window, const struct desktop_bridge_attached *attached);
void output_forget(struct window *window);
void screen_set(uint32_t width, uint32_t height, uint32_t scale);
// The layouts of GPU memory the host takes, from WELCOME, before any window is configured. With none as output_start
// is called, windows are drawn on the processor, and programs are not offered the GPU to draw theirs with.
void output_set_modifiers(const uint64_t *modifiers, size_t count);
// What a length or a position of the host's comes to at `scale`, in 120ths, and one at `scale` in the host's units. Each
// rounds a length up.
uint32_t pixels_for(uint32_t logical, uint32_t scale);
int32_t pixels_at(int32_t logical, uint32_t scale);
uint32_t logical_for(uint32_t pixels, uint32_t scale);
int32_t logical_at(int32_t pixels, uint32_t scale);

// window.c: host windows.
struct window *window_create(const struct window_kind *kind, void *owner);
void window_destroy(struct window *window);
// Asks the host for the window, with window->request, parent, title and application as they are.
void window_open(struct window *window);
// Gives the window a number without asking the host for it, as DRAG does for an icon.
uint32_t window_adopt(struct window *window);
// Gives up the host's window, keeping this one for the program to show again.
void window_close(struct window *window);
void window_retitle(struct window *window, const char *title);
void window_resize(struct window *window, uint32_t width, uint32_t height);
void window_place(struct window *window, const struct desktop_bridge_anchor *anchor, uint32_t width, uint32_t height);
void window_set_fullscreen(struct window *window, bool fullscreen);
// The program has taken the size the host gave, or is not going to: draw at it from now on.
void window_apply(struct window *window);
// The same, if it has not been called within a moment.
void window_apply_late(struct window *window);
struct window *window_find(uint32_t id);
struct window *window_of(struct wlr_surface *surface);
struct window *window_root(struct window *window);
bool window_is_open(const struct window *window);
// A person is using the window.
void window_use(struct window *window);
// What has the host open a popup at `box`, beside `rectangle`, both of the parent's content.
void window_anchor(const struct wlr_box *box, const struct wlr_box *rectangle, struct desktop_bridge_anchor *anchor);
// For host.c: a worker answered, and what it says of windows.
void windows_welcomed(void);
void windows_lost(void);
void window_handle_configure(const struct desktop_bridge_configure *configure);
void window_handle_closed(uint32_t id);

// xdg.c, x11.c: programs' windows.
void xdg_start(void);
void x11_start(int display, int abstract, int named);
// The token every program has in its environment (linux/agent/windows.go), which stays good as it is used: whether a
// window comes forward is for the host to decide.
#define STANDING_TOKEN "desktop"
// The one pixel, as ARGB8888, of the cursor X has where no program gave one, which stands for the host's arrow.
#define X11_ARROW 0x01000001u

// How long a program whose window has just got the focus has to have it, which X gives it by another way than its keys,
// and to say that the field a person is in takes text.
#define SETTLE_MILLISECONDS 100

// input.c: the keyboard and the pointer.
void input_start(void);
void input_handle(const struct desktop_bridge_input *input);
// Where the pointer is, in the units of the window's content.
void input_position(const struct window *window, const struct desktop_bridge_input *input, double *x, double *y);
void input_window_gone(struct window *window);
void input_reset(void);
// The focused window has a surface to give the keyboard to that it did not.
void input_refresh(void);
// Gives the program of the window that has just got the focus the keyboard now, not a moment later.
void input_settle(void);
// Types the chord that has a program paste what is copied, and in a terminal what is selected.
void input_paste(void);
uint32_t now_milliseconds(void);
struct window *input_focused(void);

// transfer.c: the clipboard, and drags.
void transfer_start(void);
void transfer_reset(void);
void transfer_handle_formats(const struct desktop_bridge_formats *formats, const char *names, size_t length);
void transfer_handle_data(const struct desktop_bridge_data *data, const void *bytes, size_t length);
// Takes INPUT's kinds that are about a drag, and the pointer's while the host drags a program's data. False for
// any other.
bool transfer_handle_input(struct window *window, const struct desktop_bridge_input *input);
void transfer_window_gone(struct window *window);
// Has programs paste `text` until one has read it, or none has for a while, and then again what was copied and selected
// before. The host is not told. False where it cannot.
bool transfer_lend(const char *text, size_t length);

// insert.c: text the host has the focused window take, without a key, and where its caret is.
void insert_start(void);
// Another worker knows nothing of the caret.
void insert_reset(void);
void insert_handle(uint32_t window, const char *text, size_t length);
void insert_window_gone(struct window *window);

// bus.c: the connection to the message bus, for portal.c, notices.c and tray.c.
void bus_start(void);
// Writes what has been queued outside of what the bus called, and waits for what comes next.
void bus_watch(void);

// program.c: which window is a program's that asks for something on the bus.
struct sd_bus_message;
// The process that sent a message, or 0 where the bus does not know.
pid_t program_process(struct sd_bus_message *message);
// Whether one of two processes started the other, or they are one.
bool program_is_part(pid_t process, pid_t of);
// The window a program used last, or null: by its process, then by the nearest that started that one, as a program that
// runs notify-send does, or a terminal of Linux's, then by one it started, and last by the names the program gives, its
// desktop entry's and its own.
struct window *program_window(pid_t process, const char *entry, const char *application);

// notices.c: the notifications programs send, which are the status of their windows, or of their tray icons.
struct item;
void notices_start(void);
// Answers programs on the bus. Less than 0 where it cannot, as sd-bus has it.
int notices_offer(void);
void notices_disconnected(void);
// The window has closed. Its notifications are its program's other window's, or its tray icon's, or end.
void notices_window_gone(struct window *window);
// The host was asked for the window, which its program's notifications go to from its tray icon.
void notices_window_opened(struct window *window);
// The icon has gone, or changed whether it is shown or would have a person look at it.
void notices_item_gone(struct item *item);
void notices_item_changed(struct item *item);
// A worker answered, which knows of no status.
void notices_welcomed(void);
void notices_handle_answered(const struct desktop_bridge_answered *answered, const char *name, size_t length);

// tray.c: programs' tray icons, which are items on the host's bar.
void tray_start(void);
int tray_offer(void);
void tray_disconnected(void);
// A worker answered, which knows of no icon.
void tray_welcomed(void);
// Whether there is an icon, which its program may have without a window.
bool tray_busy(void);
void tray_handle_used(const struct desktop_bridge_tray_used *used);
struct item *tray_find(uint32_t id);
uint32_t tray_id(const struct item *item);
// The icon of a program that sent a notification, or null, of those shown: by its process, or by the names it gives.
struct item *tray_of(pid_t process, const char *entry, const char *application);
bool tray_is_shown(const struct item *item);
// Whether the program would have a person look at the icon, who has not yet, and has no window to show it on.
bool tray_attention(const struct item *item);
void tray_looked(struct item *item);
void tray_each(void (*visit)(struct item *item));

// portal.c: what programs ask of the desktop over D-Bus.
void portal_start(void);
int portal_offer(void);
void portal_disconnected(void);
// Whether a program waits for a dialog's answer.
bool portal_busy(void);
// Tells programs how the host's programs look, as it changes, with its fonts where `fonts` says they changed.
void portal_appearance(bool fonts);
// The worker is gone, and with it every dialog.
void portal_lost(void);
void portal_handle_chosen(const struct desktop_bridge_chosen *chosen, const char *paths, size_t length);
// The window an xdg-foreign handle names, or a program's X11 window, as a portal's parent_window gives it.
struct window *xdg_exported(const char *handle);
struct window *x11_by_id(uint32_t id);
