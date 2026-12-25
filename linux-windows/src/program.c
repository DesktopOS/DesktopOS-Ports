// Which window belongs to a program that asks for something on the message bus, where it says no more than who it is.
#include "bridge.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <systemd/sd-bus.h>

// How many processes up from one the program it is part of is looked for.
#define MOST_ANCESTORS 32

pid_t program_process(struct sd_bus_message *message) {
	sd_bus_creds *credentials = NULL;
	pid_t process = 0;
	if (sd_bus_query_sender_creds(message, SD_BUS_CREDS_PID, &credentials) < 0 ||
			sd_bus_creds_get_pid(credentials, &process) < 0) {
		process = 0;
	}
	sd_bus_creds_unref(credentials);
	return process;
}

static pid_t parent_of(pid_t process) {
	char path[32], line[512];
	snprintf(path, sizeof(path), "/proc/%d/stat", process);
	FILE *file = fopen(path, "re");
	size_t length = file ? fread(line, 1, sizeof(line) - 1, file) : 0;
	if (file) {
		fclose(file);
	}
	line[length] = 0;
	// The program's name, in parentheses, may have anything in it.
	const char *end = strrchr(line, ')');
	int parent = 0;
	return end && sscanf(end + 1, " %*c %d", &parent) == 1 ? parent : 0;
}

static bool descends(pid_t process, pid_t from) {
	for (int count = 0; process > 1 && count < MOST_ANCESTORS; ++count) {
		if (process == from) {
			return true;
		}
		process = parent_of(process);
	}
	return false;
}

bool program_is_part(pid_t process, pid_t of) {
	return descends(process, of) || descends(of, process);
}

static bool of_process(const struct window *window, const void *data) {
	return window->kind->process && window->kind->process(window) == *(const pid_t *)data;
}

static bool of_child(const struct window *window, const void *data) {
	return window->kind->process && descends(window->kind->process(window), *(const pid_t *)data);
}

static bool of_name(const struct window *window, const void *name) {
	return window->application && window->application[0] && strcasecmp(window->application, name) == 0;
}

// The window used last of those `is` says. A dialog or a popup has no status of its own.
static struct window *latest(bool (*is)(const struct window *window, const void *data), const void *data) {
	struct window *window, *found = NULL;
	wl_list_for_each(window, &bridge.windows, link) {
		if (window_is_open(window) && window->request.kind == DESKTOP_BRIDGE_WINDOW &&
				(!found || window->used > found->used) && is(window, data)) {
			found = window;
		}
	}
	return found;
}

struct window *program_window(pid_t process, const char *entry, const char *application) {
	struct window *found = NULL;
	pid_t each = process;
	for (int count = 0; !found && each > 1 && count < MOST_ANCESTORS; ++count) {
		found = latest(of_process, &each);
		each = parent_of(each);
	}
	if (!found && process > 1) {
		found = latest(of_child, &process);
	}
	if (!found && entry[0]) {
		found = latest(of_name, entry);
	}
	if (!found && application[0]) {
		found = latest(of_name, application);
	}
	return found;
}
