// The connection to the worker: a vsock stream of messages, made again whenever it ends, as it does when the guest is
// saved and resumed.
#include "bridge.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/vm_sockets.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <unistd.h>

// How long after a connection ends another is tried.
#define RETRY_MILLISECONDS 200

// How long host_start waits for the worker, which answers at once unless the guest is only now being set going.
#define WELCOME_MILLISECONDS 3000

static struct {
	int socket;
	struct wl_event_source *source;
	struct wl_event_source *retry;
	bool connecting;
	// Whether WELCOME and the APPEARANCE after it have come, since the connection was made.
	bool welcomed, appeared, serving;
	struct desktop_bridge_welcome welcome;

	// What is still to be written, from `sent` of `queued` bytes.
	uint8_t *queue;
	size_t sent, queued, capacity;
	bool watching;

	uint8_t *input;
	size_t received;

	// This run of the bridge, to each worker it connects to.
	uint64_t instance;
} host = {.socket = -1};

bool host_ready(void) {
	return host.welcomed;
}

static int host_connect(void *data);

static void host_lost(void) {
	if (host.socket < 0) {
		return;
	}
	wl_event_source_remove(host.source);
	host.source = NULL;
	close(host.socket);
	host.socket = -1;
	host.sent = host.queued = host.received = 0;
	host.watching = false;
	host.appeared = false;
	if (host.welcomed) {
		host.welcomed = false;
		bridge.holding = false;
		if (host.serving) {
			windows_lost();
			transfer_reset();
			insert_reset();
			input_reset();
			portal_lost();
		}
	}
	wl_event_source_timer_update(host.retry, RETRY_MILLISECONDS);
}

static void host_watch(bool writable) {
	if (host.watching == writable) {
		return;
	}
	host.watching = writable;
	wl_event_source_fd_update(host.source, WL_EVENT_READABLE | (writable ? WL_EVENT_WRITABLE : 0));
}

static void host_flush(void) {
	while (host.sent < host.queued) {
		ssize_t count = send(host.socket, host.queue + host.sent, host.queued - host.sent, MSG_NOSIGNAL);
		if (count < 0) {
			if (errno == EINTR) {
				continue;
			}
			// Any other error is the connection's end, which reading reports.
			host_watch(errno == EAGAIN);
			return;
		}
		host.sent += count;
	}
	host.sent = host.queued = 0;
	host_watch(false);
}

void *host_reserve(uint32_t type, const void *structure, size_t structure_size, size_t size) {
	size_t payload = structure_size + size;
	assert(payload <= DESKTOP_BRIDGE_MOST_PAYLOAD);
	if (host.sent == host.queued) {
		host.sent = host.queued = 0;
	}
	size_t needed = host.queued + sizeof(struct desktop_bridge_header) + payload;
	if (needed > host.capacity) {
		size_t capacity = host.capacity ? host.capacity : 64 << 10;
		while (capacity < needed) {
			capacity *= 2;
		}
		host.queue = realloc(host.queue, capacity);
		if (!host.queue) {
			abort();
		}
		host.capacity = capacity;
	}
	struct desktop_bridge_header header = {.type = type, .length = payload};
	uint8_t *at = host.queue + host.queued;
	memcpy(at, &header, sizeof(header));
	memcpy(at + sizeof(header), structure, structure_size);
	host.queued = needed;
	// Written once the events at hand are handled, with whatever else they queue.
	if (host.socket >= 0) {
		host_watch(true);
	} else {
		host.queued = 0;
	}
	return at + sizeof(header) + structure_size;
}

void host_send(uint32_t type, const void *structure, size_t size, const void *rest, size_t length) {
	if (host.socket < 0 || (!host.welcomed && type != DESKTOP_BRIDGE_HELLO)) {
		return;
	}
	void *to = host_reserve(type, structure, size, length);
	if (length) {
		memcpy(to, rest, length);
	}
}

// The structures' sizes, which a message has at least.
static size_t least(uint32_t type) {
	switch (type) {
	case DESKTOP_BRIDGE_WELCOME: return sizeof(struct desktop_bridge_welcome);
	case DESKTOP_BRIDGE_CONFIGURE: return sizeof(struct desktop_bridge_configure);
	case DESKTOP_BRIDGE_PLACED: return sizeof(struct desktop_bridge_placed);
	case DESKTOP_BRIDGE_CLOSED: return sizeof(struct desktop_bridge_window);
	case DESKTOP_BRIDGE_DONE: return sizeof(struct desktop_bridge_done);
	case DESKTOP_BRIDGE_ATTACHED: return sizeof(struct desktop_bridge_attached);
	case DESKTOP_BRIDGE_INPUT: return sizeof(struct desktop_bridge_input);
	case DESKTOP_BRIDGE_FORMATS: return sizeof(struct desktop_bridge_formats);
	case DESKTOP_BRIDGE_DATA: return sizeof(struct desktop_bridge_data);
	case DESKTOP_BRIDGE_APPEARANCE: return sizeof(struct desktop_bridge_appearance);
	case DESKTOP_BRIDGE_CHOSEN: return sizeof(struct desktop_bridge_chosen);
	case DESKTOP_BRIDGE_ANSWERED: return sizeof(struct desktop_bridge_answered);
	case DESKTOP_BRIDGE_TRAY_USED: return sizeof(struct desktop_bridge_tray_used);
	case DESKTOP_BRIDGE_INSERT: return sizeof(struct desktop_bridge_window);
	default: return SIZE_MAX;
	}
}

static void host_greet(void) {
	screen_set(host.welcome.width, host.welcome.height, host.welcome.scale);
	portal_appearance(true);
	windows_welcomed();
	host_send(DESKTOP_BRIDGE_ASKED, NULL, 0, NULL, 0);
	tray_welcomed();
	notices_welcomed();
}

// Takes a font APPEARANCE names, `length` bytes of its family at `family`, and says whether it changed. A family too
// long to keep is none.
static bool host_font(struct font *font, const char *family, uint32_t length, uint32_t size) {
	struct font taken = {.size = size};
	if (length < sizeof(taken.family) && !memchr(family, 0, length)) {
		memcpy(taken.family, family, length);
	}
	bool changed = strcmp(taken.family, font->family) != 0 || taken.size != font->size;
	*font = taken;
	return changed;
}

static void host_handle(uint32_t type, const uint8_t *payload, size_t length) {
	size_t size = least(type);
	if (length < size) {
		LOG("the worker sent a message %u of %zu bytes", type, length);
		return;
	}
	// A copy, so that the structure is aligned.
	union {
		struct desktop_bridge_welcome welcome;
		struct desktop_bridge_configure configure;
		struct desktop_bridge_placed placed;
		struct desktop_bridge_window window;
		struct desktop_bridge_done done;
		struct desktop_bridge_attached attached;
		struct desktop_bridge_input input;
		struct desktop_bridge_formats formats;
		struct desktop_bridge_data data;
		struct desktop_bridge_appearance appearance;
		struct desktop_bridge_chosen chosen;
		struct desktop_bridge_answered answered;
		struct desktop_bridge_tray_used used;
	} message;
	memcpy(&message, payload, size);
	const void *rest = payload + size;
	size_t more = length - size;
	struct window *window;
	switch (type) {
	case DESKTOP_BRIDGE_WELCOME:
		if (message.welcome.version != DESKTOP_BRIDGE_VERSION) {
			LOG("the worker speaks version %u, not %u", message.welcome.version, DESKTOP_BRIDGE_VERSION);
			return;
		}
		host.welcomed = true;
		host.welcome = message.welcome;
		uint64_t modifiers[64];
		size_t count = more / sizeof(modifiers[0]);
		count = count < message.welcome.modifiers ? count : message.welcome.modifiers;
		count = count < 64 ? count : 64;
		memcpy(modifiers, rest, count * sizeof(modifiers[0]));
		output_set_modifiers(modifiers, count);
		if (host.serving) {
			host_greet();
		}
		break;
	case DESKTOP_BRIDGE_CONFIGURE:
		window_handle_configure(&message.configure);
		break;
	case DESKTOP_BRIDGE_PLACED:
		window = window_find(message.placed.window);
		if (window && window->kind->placed) {
			window->kind->placed(window, &message.placed);
		}
		break;
	case DESKTOP_BRIDGE_CLOSED:
		window_handle_closed(message.window.window);
		break;
	case DESKTOP_BRIDGE_DONE:
		window = window_find(message.done.window);
		if (window && message.done.released <= more / sizeof(uint32_t)) {
			uint32_t released[16] = {0};
			message.done.released = message.done.released < 16 ? message.done.released : 16;
			memcpy(released, rest, message.done.released * sizeof(uint32_t));
			output_done(window, &message.done, released);
		}
		break;
	case DESKTOP_BRIDGE_ATTACHED:
		window = window_find(message.attached.window);
		if (window) {
			output_attached(window, &message.attached);
		}
		break;
	case DESKTOP_BRIDGE_INPUT:
		input_handle(&message.input);
		break;
	case DESKTOP_BRIDGE_FORMATS:
		transfer_handle_formats(&message.formats, rest, more);
		break;
	case DESKTOP_BRIDGE_DATA:
		transfer_handle_data(&message.data, rest, more);
		break;
	case DESKTOP_BRIDGE_APPEARANCE: {
		if ((uint64_t)message.appearance.ui_length + message.appearance.monospace_length > more) {
			LOG("the worker sent an appearance of %zu bytes", length);
			return;
		}
		bridge.dark = message.appearance.dark;
		bool fonts = host_font(&bridge.ui_font, rest, message.appearance.ui_length, message.appearance.ui_size);
		fonts |= host_font(&bridge.monospace_font, (const char *)rest + message.appearance.ui_length,
			message.appearance.monospace_length, message.appearance.monospace_size);
		host.appeared = true;
		if (host.serving) {
			portal_appearance(fonts);
		}
		break;
	}
	case DESKTOP_BRIDGE_CHOSEN:
		portal_handle_chosen(&message.chosen, rest, more);
		break;
	case DESKTOP_BRIDGE_ANSWERED:
		notices_handle_answered(&message.answered, rest, more);
		break;
	case DESKTOP_BRIDGE_TRAY_USED:
		tray_handle_used(&message.used);
		break;
	case DESKTOP_BRIDGE_INSERT:
		insert_handle(message.window.window, rest, more);
		break;
	}
}

static void host_read(void) {
	const size_t capacity = sizeof(struct desktop_bridge_header) + DESKTOP_BRIDGE_MOST_PAYLOAD;
	for (;;) {
		ssize_t count = recv(host.socket, host.input + host.received, capacity - host.received, 0);
		if (count < 0 && errno == EINTR) {
			continue;
		}
		if (count < 0 && errno == EAGAIN) {
			return;
		}
		if (count <= 0) {
			host_lost();
			return;
		}
		host.received += count;
		size_t start = 0;
		struct desktop_bridge_header header;
		while (host.received - start >= sizeof(header)) {
			memcpy(&header, host.input + start, sizeof(header));
			if (header.length > DESKTOP_BRIDGE_MOST_PAYLOAD) {
				LOG("the worker sent a malformed message");
				host_lost();
				return;
			}
			if (host.received - start - sizeof(header) < header.length) {
				break;
			}
			host_handle(header.type, host.input + start + sizeof(header), header.length);
			if (host.socket < 0) {
				return;
			}
			start += sizeof(header) + header.length;
		}
		memmove(host.input, host.input + start, host.received - start);
		host.received -= start;
	}
}

static int host_event(int fd, uint32_t mask, void *data) {
	if (host.connecting) {
		int error = 0;
		socklen_t size = sizeof(error);
		if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) < 0 || error) {
			host.connecting = false;
			host_lost();
			return 0;
		}
		if (!(mask & WL_EVENT_WRITABLE)) {
			return 0;
		}
		host.connecting = false;
		struct desktop_bridge_hello hello = {.version = DESKTOP_BRIDGE_VERSION, .instance = host.instance};
		host_send(DESKTOP_BRIDGE_HELLO, &hello, sizeof(hello), NULL, 0);
	}
	if (mask & WL_EVENT_WRITABLE) {
		host_flush();
	}
	if (mask & (WL_EVENT_READABLE | WL_EVENT_HANGUP | WL_EVENT_ERROR)) {
		host_read();
	}
	return 0;
}

static int host_connect(void *data) {
	if (host.socket >= 0) {
		return 0;
	}
	host.socket = socket(AF_VSOCK, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (host.socket < 0) {
		LOG("making a socket to the worker: %s", strerror(errno));
		wl_event_source_timer_update(host.retry, RETRY_MILLISECONDS);
		return 0;
	}
	struct sockaddr_vm address = {
		.svm_family = AF_VSOCK,
		.svm_port = DESKTOP_BRIDGE_PORT,
		.svm_cid = VMADDR_CID_HOST,
	};
	host.connecting = true;
	host.watching = true;
	host.source = wl_event_loop_add_fd(bridge.loop, host.socket, WL_EVENT_READABLE | WL_EVENT_WRITABLE, host_event, NULL);
	if (connect(host.socket, (struct sockaddr *)&address, sizeof(address)) < 0 && errno != EINPROGRESS) {
		host.connecting = false;
		host_lost();
	}
	return 0;
}

void host_start(void) {
	host.input = malloc(sizeof(struct desktop_bridge_header) + DESKTOP_BRIDGE_MOST_PAYLOAD);
	host.retry = wl_event_loop_add_timer(bridge.loop, host_connect, NULL);
	if (!host.input || !host.retry) {
		abort();
	}
	// Zero, if the kernel has none to give, has no window come back to its place.
	if (getrandom(&host.instance, sizeof(host.instance), 0) != sizeof(host.instance)) {
		host.instance = 0;
	}
	host_connect(NULL);
	uint32_t start = now_milliseconds();
	// APPEARANCE follows WELCOME, and what the portal says of the host's fonts waits for it.
	while (!host.welcomed || !host.appeared) {
		uint32_t waited = now_milliseconds() - start;
		if (waited >= WELCOME_MILLISECONDS) {
			LOG("the worker does not answer, so windows are drawn on the processor");
			break;
		}
		wl_event_loop_dispatch(bridge.loop, WELCOME_MILLISECONDS - waited);
	}
}

void host_serve(void) {
	host.serving = true;
	if (host.welcomed) {
		host_greet();
	}
}
