// The connection to the message bus, on which programs ask of a desktop what Wayland and X have no way to: portal.c,
// notices.c and tray.c answer them.
#include "bridge.h"

#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>
#include <time.h>

// How long after the bus is lost it is looked for again.
#define RETRY_MILLISECONDS 2000

// How long the bus has to start and give the bridge its names, and to answer what is asked of it.
#define NAMED_MILLISECONDS 2000

static struct wl_event_source *source, *timer;

static void bus_disconnect(void) {
	portal_disconnected();
	notices_disconnected();
	tray_disconnected();
	if (source) {
		wl_event_source_remove(source);
		source = NULL;
	}
	bridge.bus = sd_bus_close_unref(bridge.bus);
	wl_event_source_timer_update(timer, RETRY_MILLISECONDS);
}

static int bus_event(int fd, uint32_t mask, void *data) {
	int result;
	while ((result = sd_bus_process(bridge.bus, NULL)) > 0) {
	}
	if (result < 0) {
		LOG("the message bus ended: %s", strerror(-result));
		bus_disconnect();
		return 0;
	}
	bus_watch();
	return 0;
}

void bus_watch(void) {
	if (!source) {
		return;
	}
	int events = sd_bus_get_events(bridge.bus);
	uint32_t mask = (events & 1 /* POLLIN */ ? WL_EVENT_READABLE : 0) | (events & 4 /* POLLOUT */ ? WL_EVENT_WRITABLE : 0);
	wl_event_source_fd_update(source, mask);
	uint64_t until;
	if (sd_bus_get_timeout(bridge.bus, &until) >= 0 && until != UINT64_MAX) {
		struct timespec now;
		clock_gettime(CLOCK_MONOTONIC, &now);
		uint64_t microseconds = (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
		wl_event_source_timer_update(timer, until > microseconds ? (until - microseconds) / 1000 + 1 : 1);
	}
}

static int bus_connect(void *data) {
	if (bridge.bus) {
		return bus_event(-1, 0, NULL);
	}
	int result = sd_bus_open_user(&bridge.bus);
	if (result < 0) {
		bridge.bus = NULL;
		wl_event_source_timer_update(timer, RETRY_MILLISECONDS);
		return 0;
	}
	if ((result = sd_bus_set_method_call_timeout(bridge.bus, NAMED_MILLISECONDS * 1000)) < 0 ||
			(result = portal_offer()) < 0 || (result = notices_offer()) < 0 || (result = tray_offer()) < 0) {
		LOG("offering programs a desktop: %s", strerror(-result));
		bus_disconnect();
		return 0;
	}
	source = wl_event_loop_add_fd(bridge.loop, sd_bus_get_fd(bridge.bus), WL_EVENT_READABLE, bus_event, NULL);
	bus_event(-1, 0, NULL);
	return 0;
}

void bus_start(void) {
	timer = wl_event_loop_add_timer(bridge.loop, bus_connect, NULL);
	if (getenv("DBUS_SESSION_BUS_ADDRESS")) {
		bus_connect(NULL);
	}
}
