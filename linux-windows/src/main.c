// Starts the bridge on the sockets the agent listens on for it: LISTEN_FDNAMES says which is which, as systemd's socket
// activation does, "wayland", "x11" and "x11-abstract". DESKTOP_GPU is the GPU's render node, where the guest has one
// it has drivers for.
#include "bridge.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <wlr/types/wlr_linux_drm_syncobj_v1.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_single_pixel_buffer_v1.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_viewporter.h>

// How often the bridge looks whether anything uses it, which it ends after the second look to find nothing.
#define IDLE_MILLISECONDS 15000

struct bridge bridge = {.gpu = -1};

static struct wl_event_source *idle_timer;
static bool idle, debug;

static void print(enum wlr_log_importance importance, const char *format, va_list arguments) {
	// X reports each thing said to a window that has just gone.
	bool expected = strstr(format, "xcb error");
	if (debug || (importance <= WLR_ERROR && !expected)) {
		char line[512];
		vsnprintf(line, sizeof(line), format, arguments);
		fprintf(stderr, "windows: %s\n", line);
	}
}

// Ends the bridge once no program has used it for a while, which lets go of the GPU. The agent starts it again for the
// next to connect, and one that connects meanwhile waits in the socket's queue for that.
static int look_idle(void *data) {
	bool unused = wl_list_empty(wl_display_get_client_list(bridge.display)) && !portal_busy() && !tray_busy();
	if (unused && idle) {
		wl_display_terminate(bridge.display);
	}
	idle = unused;
	wl_event_source_timer_update(idle_timer, IDLE_MILLISECONDS);
	return 0;
}

// Has the agent start the bridge, by connecting to it, for a program that asks for one of the bridge's names on the
// message bus before it opens a window: the bus runs this, and waits for the name to be taken.
static int wake(void) {
	struct sockaddr_un address = {.sun_family = AF_UNIX};
	snprintf(address.sun_path, sizeof(address.sun_path), "%s/wayland-0", getenv("XDG_RUNTIME_DIR"));
	int waking = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	return waking < 0 || connect(waking, (struct sockaddr *)&address, sizeof(address)) < 0;
}

static int stop(int signal, void *data) {
	wl_display_terminate(bridge.display);
	return 0;
}

int main(int count, char **arguments) {
	if (count > 1 && strcmp(arguments[1], "--wake") == 0) {
		return wake();
	}
	debug = getenv("DESKTOP_BRIDGE_DEBUG");
	// Silent, wlroots has Xwayland print nothing, which warns of each key X has no number for.
	wlr_log_init(debug ? WLR_DEBUG : WLR_SILENT, print);
	signal(SIGPIPE, SIG_IGN);

	int wayland = -1, named = -1, abstract = -1;
	const char *names = getenv("LISTEN_FDNAMES");
	char *copy = strdup(names ? names : "");
	int descriptor = 3;
	for (char *next, *name = strtok_r(copy, ":", &next); name; name = strtok_r(NULL, ":", &next), ++descriptor) {
		fcntl(descriptor, F_SETFD, FD_CLOEXEC);
		if (strcmp(name, "wayland") == 0) {
			wayland = descriptor;
		} else if (strcmp(name, "x11") == 0) {
			named = descriptor;
		} else if (strcmp(name, "x11-abstract") == 0) {
			abstract = descriptor;
		}
	}
	free(copy);
	unsetenv("LISTEN_FDS");
	unsetenv("LISTEN_FDNAMES");
	unsetenv("LISTEN_PID");
	if (wayland < 0) {
		LOG("no socket to listen on");
		return 1;
	}

	bridge.display = wl_display_create();
	bridge.loop = wl_display_get_event_loop(bridge.display);
	wl_list_init(&bridge.windows);
	wl_display_set_default_max_buffer_size(bridge.display, 1 << 20);
	host_start();
	if (!output_start()) {
		LOG("nothing can be drawn with");
		return 1;
	}

	wlr_renderer_init_wl_shm(bridge.renderer, bridge.display);
	if (bridge.gpu >= 0 && wlr_renderer_get_texture_formats(bridge.renderer, WLR_BUFFER_CAP_DMABUF)) {
		bridge.dmabuf = wlr_linux_dmabuf_v1_create_with_renderer(bridge.display, 5, bridge.renderer);
		if (bridge.backend.features.timeline) {
			wlr_linux_drm_syncobj_manager_v1_create(bridge.display, 1, bridge.gpu);
		}
	}
	bridge.compositor = wlr_compositor_create(bridge.display, 6, bridge.renderer);
	wlr_subcompositor_create(bridge.display);
	wlr_viewporter_create(bridge.display);
	wlr_single_pixel_buffer_manager_v1_create(bridge.display);
	wlr_presentation_create(bridge.display, &bridge.backend, 2);
	bridge.layout = wlr_output_layout_create(bridge.display);
	bridge.xdg_outputs = wlr_xdg_output_manager_v1_create(bridge.display, bridge.layout);
	// Until the host says.
	screen_set(1920, 1080, 120);

	input_start();
	transfer_start();
	insert_start();
	xdg_start();
	portal_start();
	notices_start();
	tray_start();
	bus_start();
	if (named >= 0 && abstract >= 0) {
		x11_start(0, abstract, named);
	}
	host_serve();

	if (wl_display_add_socket_fd(bridge.display, wayland) < 0) {
		LOG("the socket could not be listened on");
		return 1;
	}
	wl_event_loop_add_signal(bridge.loop, SIGTERM, stop, NULL);
	idle_timer = wl_event_loop_add_timer(bridge.loop, look_idle, NULL);
	wl_event_source_timer_update(idle_timer, IDLE_MILLISECONDS);
	wl_display_run(bridge.display);
	return 0;
}
