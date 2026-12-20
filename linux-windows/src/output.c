// Windows' outputs: each host window is an output of its own to wlroots, which draws the window's scene when the host
// has shown the last frame. A frame is sent as what changed of it, or where a program drew all of it on the GPU, as
// the buffer itself.
#include "bridge.h"

#include <drm_fourcc.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <virtgpu_drm.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/render/swapchain.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_output_layer.h>
#include <xf86drm.h>

// The formats the host takes GPU memory in.
static const uint32_t formats[] = {DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888, DRM_FORMAT_XRGB2101010};

// Those in the layouts it takes, from WELCOME: none where it composes on the CPU.
static struct wlr_drm_format_set attachable;

static uint32_t next_buffer = 1;

static struct wl_listener renderer_lost;

// Whether windows are drawn in GPU memory the host shows as it is.
static bool shows_memory(void) {
	return bridge.gpu >= 0 && attachable.len;
}

// A frame whose GPU memory is being drawn: it is sent to the host once it is finished.
struct pending_frame {
	struct window *window;
	struct attached *attached;
	struct wlr_drm_syncobj_timeline_waiter waiter;
	bool waits_timeline;
	struct wl_event_source *source;
	int fence;
	struct desktop_bridge_commit commit;
	struct desktop_bridge_rectangle rectangles[DESKTOP_BRIDGE_MOST_RECTANGLES];
};

uint32_t pixels_for(uint32_t logical, uint32_t scale) {
	// The host's rule (window/geometry.h), which its buffers' sizes follow.
	return (uint32_t)(((uint64_t)logical * scale + 119) / 120);
}

int32_t pixels_at(int32_t logical, uint32_t scale) {
	int64_t product = (int64_t)logical * scale;
	return (int32_t)(product >= 0 ? (product + 119) / 120 : product / 120);
}

uint32_t logical_for(uint32_t pixels, uint32_t scale) {
	return (uint32_t)(((uint64_t)pixels * 120 + scale - 1) / scale);
}

int32_t logical_at(int32_t pixels, uint32_t scale) {
	int64_t product = (int64_t)pixels * 120;
	return (int32_t)((product >= 0 ? product : product - scale + 1) / scale);
}

// The size and scale of the window's output. A content unit is a logical one to wlroots.
static void set_mode(const struct window *window, struct wlr_output_state *state) {
	const struct desktop_bridge_configure *drawn = &window->drawn;
	uint32_t width = pixels_for(drawn->width, drawn->scale), height = pixels_for(drawn->height, drawn->scale);
	wlr_output_state_set_custom_mode(state, width, height, drawn->refresh);
	wlr_output_state_set_scale(state, (float)drawn->scale / window->drawn_units);
}

static void attached_release(struct attached *attached) {
	if (attached->held) {
		attached->held = false;
		wlr_buffer_unlock(attached->buffer);
	}
}

static void attached_destroy(struct attached *attached) {
	struct wlr_buffer *buffer = attached->buffer;
	bool held = attached->held;
	wl_list_remove(&attached->link);
	wl_list_remove(&attached->destroyed.link);
	free(attached);
	if (held) {
		wlr_buffer_unlock(buffer);
	}
}

static void attached_buffer_gone(struct wl_listener *listener, void *data) {
	struct attached *attached = wl_container_of(listener, attached, destroyed);
	struct desktop_bridge_buffer detach = {.window = attached->window->id, .buffer = attached->id};
	host_send(DESKTOP_BRIDGE_DETACH, &detach, sizeof(detach), NULL, 0);
	// Nothing held it, or it would not have gone.
	attached->held = false;
	attached_destroy(attached);
}

static struct attached *attached_find(struct window *window, struct wlr_buffer *buffer) {
	struct attached *attached;
	wl_list_for_each(attached, &window->attached, link) {
		if (attached->buffer == buffer) {
			return attached;
		}
	}
	return NULL;
}

// The virtio GPU's number for the memory behind a dma-buf, or zero where it is not the GPU's.
static uint32_t resource_of(int descriptor) {
	uint32_t handle = 0;
	if (drmPrimeFDToHandle(bridge.gpu, descriptor, &handle)) {
		return 0;
	}
	struct drm_virtgpu_resource_info information = {.bo_handle = handle};
	int failed = drmIoctl(bridge.gpu, DRM_IOCTL_VIRTGPU_RESOURCE_INFO, &information);
	drmCloseBufferHandle(bridge.gpu, handle);
	return failed ? 0 : information.res_handle;
}

static struct attached *attach(struct window *window, struct wlr_buffer *buffer) {
	struct attached *attached = attached_find(window, buffer);
	if (attached) {
		return attached->answered && !attached->taken ? NULL : attached;
	}
	struct wlr_dmabuf_attributes memory;
	if (bridge.gpu < 0 || !wlr_buffer_get_dmabuf(buffer, &memory) ||
			!wlr_drm_format_set_has(&attachable, memory.format, memory.modifier) ||
			memory.n_planes > (int)DESKTOP_BRIDGE_MOST_PLANES) {
		return NULL;
	}
	uint32_t resource = resource_of(memory.fd[0]);
	if (!resource) {
		return NULL;
	}
	// Every plane is in the one resource, which the host takes one of.
	for (int plane = 1; plane < memory.n_planes; ++plane) {
		if (resource_of(memory.fd[plane]) != resource) {
			return NULL;
		}
	}
	attached = calloc(1, sizeof(*attached));
	if (!attached) {
		return NULL;
	}
	attached->id = next_buffer++;
	attached->window = window;
	attached->buffer = buffer;
	attached->destroyed.notify = attached_buffer_gone;
	wl_signal_add(&buffer->events.destroy, &attached->destroyed);
	wl_list_insert(&window->attached, &attached->link);

	struct desktop_bridge_attach message = {
		.window = window->id,
		.buffer = attached->id,
		.resource = resource,
		.format = memory.format,
		.width = memory.width,
		.height = memory.height,
		.planes = memory.n_planes,
		.modifier = memory.modifier,
	};
	// What is under an opaque window's pixels is black, whatever alpha a program leaves in them.
	if (message.format == DRM_FORMAT_ARGB8888 && !(window->request.flags & DESKTOP_BRIDGE_TRANSLUCENT)) {
		message.format = DRM_FORMAT_XRGB8888;
	}
	for (int plane = 0; plane < memory.n_planes; ++plane) {
		message.offsets[plane] = memory.offset[plane];
		message.strides[plane] = memory.stride[plane];
	}
	host_send(DESKTOP_BRIDGE_ATTACH, &message, sizeof(message), NULL, 0);
	return attached;
}

static void damage_all(struct window *window) {
	pixman_region32_t whole;
	pixman_region32_init_rect(&whole, 0, 0, window->output.width, window->output.height);
	struct wlr_output_event_damage event = {.output = &window->output, .damage = &whole};
	wl_signal_emit_mutable(&window->output.events.damage, &event);
	pixman_region32_fini(&whole);
}

void output_attached(struct window *window, const struct desktop_bridge_attached *answer) {
	struct attached *attached;
	wl_list_for_each(attached, &window->attached, link) {
		if (attached->id == answer->buffer) {
			attached->answered = true;
			attached->taken = answer->taken;
			if (!answer->taken) {
				attached_release(attached);
				if (window->lit) {
					damage_all(window);
				}
			}
			return;
		}
	}
}

static void pending_finish(struct window *window) {
	struct pending_frame *pending = window->pending;
	if (!pending) {
		return;
	}
	window->pending = NULL;
	if (pending->waits_timeline) {
		wlr_drm_syncobj_timeline_waiter_finish(&pending->waiter);
	}
	if (pending->source) {
		wl_event_source_remove(pending->source);
	}
	if (pending->fence >= 0) {
		close(pending->fence);
	}
	free(pending);
}

static void pending_send(struct pending_frame *pending) {
	struct window *window = pending->window;
	host_send(DESKTOP_BRIDGE_COMMIT, &pending->commit, sizeof(pending->commit), pending->rectangles,
		pending->commit.rectangles * sizeof(pending->rectangles[0]));
	pending_finish(window);
}

static void pending_timeline_ready(struct wlr_drm_syncobj_timeline_waiter *waiter) {
	struct pending_frame *pending = wl_container_of(waiter, pending, waiter);
	pending_send(pending);
}

static int pending_fence_ready(int fd, uint32_t mask, void *data) {
	pending_send(data);
	return 0;
}

// Sends the commit once the buffer's drawing is finished, which `state` gives a point of a timeline for, or the
// buffer itself says.
static bool commit_attached(struct window *window, struct attached *attached, const struct wlr_output_state *state,
		const struct desktop_bridge_commit *commit, const struct desktop_bridge_rectangle *rectangles) {
	struct pending_frame *pending = calloc(1, sizeof(*pending));
	if (!pending) {
		return false;
	}
	pending->window = window;
	pending->attached = attached;
	pending->fence = -1;
	pending->commit = *commit;
	pending->commit.buffer = attached->id;
	memcpy(pending->rectangles, rectangles, commit->rectangles * sizeof(rectangles[0]));
	window->pending = pending;
	// Until the host has replaced it, or says this commit is not shown.
	bool was_held = attached->held;
	if (!was_held) {
		attached->held = true;
		wlr_buffer_lock(attached->buffer);
	}

	if (state->committed & WLR_OUTPUT_STATE_WAIT_TIMELINE) {
		bool finished = false;
		if (wlr_drm_syncobj_timeline_check(state->wait_timeline, state->wait_point, 0, &finished) && finished) {
			pending_send(pending);
		} else if (wlr_drm_syncobj_timeline_waiter_init(&pending->waiter, state->wait_timeline, state->wait_point, 0,
				bridge.loop, pending_timeline_ready)) {
			pending->waits_timeline = true;
		} else {
			pending_finish(window);
			if (!was_held) {
				attached_release(attached);
			}
			return false;
		}
		return true;
	}

	struct wlr_dmabuf_attributes memory;
	if (wlr_buffer_get_dmabuf(attached->buffer, &memory)) {
		pending->fence = fcntl(memory.fd[0], F_DUPFD_CLOEXEC, 0);
	}
	if (pending->fence >= 0) {
		pending->source = wl_event_loop_add_fd(bridge.loop, pending->fence, WL_EVENT_READABLE, pending_fence_ready,
			pending);
	}
	if (!pending->source) {
		pending_send(pending);
	}
	return true;
}

// Copies a rectangle of the frame into PIXELS messages. Pixels that are `opaque` have no alpha, and are given one.
static void send_pixels(struct window *window, struct wlr_buffer *buffer, const uint8_t *pixels, size_t stride,
		bool opaque, const pixman_box32_t *box) {
	uint32_t width = box->x2 - box->x1;
	size_t row = (size_t)width * 4;
	const size_t room = DESKTOP_BRIDGE_MOST_PAYLOAD - sizeof(struct desktop_bridge_pixels);
	uint32_t most = room / row;
	for (int32_t y = box->y1; y < box->y2;) {
		uint32_t rows = box->y2 - y;
		rows = rows < most ? rows : most;
		struct desktop_bridge_pixels message = {
			.window = window->id,
			.width = buffer->width,
			.height = buffer->height,
			.area = {.x = box->x1, .y = y, .width = width, .height = rows},
		};
		uint8_t *to = host_reserve(DESKTOP_BRIDGE_PIXELS, &message, sizeof(message), rows * row);
		for (uint32_t line = 0; line < rows; ++line) {
			uint8_t *into = to + line * row;
			memcpy(into, pixels + (y + line) * stride + (size_t)box->x1 * 4, row);
			for (size_t alpha = 3; opaque && alpha < row; alpha += 4) {
				into[alpha] = 0xff;
			}
		}
		y += rows;
	}
}

static bool commit_pixels(struct window *window, struct wlr_buffer *buffer, const pixman_region32_t *damage) {
	void *pixels;
	uint32_t format = DRM_FORMAT_ARGB8888;
	size_t stride;
	uint8_t *copied = NULL;
	bool accessed = wlr_buffer_begin_data_ptr_access(buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ, &pixels, &format, &stride);
	if (accessed && format != DRM_FORMAT_XRGB8888 && format != DRM_FORMAT_ARGB8888) {
		wlr_buffer_end_data_ptr_access(buffer);
		return false;
	}
	if (!accessed) {
		// GPU memory the host did not take is read back.
		struct wlr_texture *texture = wlr_texture_from_buffer(bridge.renderer, buffer);
		stride = (size_t)buffer->width * 4;
		copied = malloc(stride * buffer->height);
		bool read = texture && copied && wlr_texture_read_pixels(texture, &(struct wlr_texture_read_pixels_options){
			.data = copied,
			.format = DRM_FORMAT_ARGB8888,
			.stride = stride,
		});
		if (texture) {
			wlr_texture_destroy(texture);
		}
		if (!read) {
			free(copied);
			return false;
		}
		pixels = copied;
	}
	// The host has no use for the alpha of a window that shows nothing through.
	bool opaque = format == DRM_FORMAT_XRGB8888 && (window->request.flags & DESKTOP_BRIDGE_TRANSLUCENT);
	int count;
	const pixman_box32_t *boxes = pixman_region32_rectangles(damage, &count);
	if (count > (int)DESKTOP_BRIDGE_MOST_RECTANGLES) {
		boxes = pixman_region32_extents(damage);
		count = 1;
	}
	for (int i = 0; i < count; ++i) {
		send_pixels(window, buffer, pixels, stride, opaque, &boxes[i]);
	}
	if (accessed) {
		wlr_buffer_end_data_ptr_access(buffer);
	}
	free(copied);
	return true;
}

static bool output_test(struct wlr_output *output, const struct wlr_output_state *state) {
	if (state->committed & ~(WLR_OUTPUT_STATE_BACKEND_OPTIONAL | WLR_OUTPUT_STATE_BUFFER | WLR_OUTPUT_STATE_ENABLED |
			WLR_OUTPUT_STATE_MODE | WLR_OUTPUT_STATE_WAIT_TIMELINE)) {
		return false;
	}
	if (state->committed & WLR_OUTPUT_STATE_LAYERS) {
		for (size_t i = 0; i < state->layers_len; ++i) {
			state->layers[i].accepted = false;
		}
	}
	if (!(state->committed & WLR_OUTPUT_STATE_BUFFER) ||
			(output->swapchain && wlr_swapchain_has_buffer(output->swapchain, state->buffer))) {
		return true;
	}
	// A program's buffer can be shown as it is when it is the whole window, in a layout the host takes. wlroots asks
	// the same of a buffer of its own before it draws any.
	struct window *window = wl_container_of(output, window, output);
	struct wlr_box whole = {.width = output->width, .height = output->height};
	if (state->committed & WLR_OUTPUT_STATE_MODE) {
		whole.width = state->custom_mode.width;
		whole.height = state->custom_mode.height;
	}
	struct wlr_dmabuf_attributes memory;
	struct attached *attached = attached_find(window, state->buffer);
	return wlr_fbox_empty(&state->buffer_src_box) &&
		(wlr_box_empty(&state->buffer_dst_box) || wlr_box_equal(&state->buffer_dst_box, &whole)) &&
		state->buffer->width == whole.width && state->buffer->height == whole.height &&
		(!shows_memory() || !wlr_buffer_get_dmabuf(state->buffer, &memory) ||
			wlr_drm_format_set_has(&attachable, memory.format, memory.modifier)) &&
		(!attached || !attached->answered || attached->taken);
}

static bool output_commit(struct wlr_output *output, const struct wlr_output_state *state) {
	struct window *window = wl_container_of(output, window, output);
	if (!output_test(output, state)) {
		return false;
	}
	if (!(state->committed & WLR_OUTPUT_STATE_BUFFER) || !window->id) {
		return true;
	}

	struct wlr_buffer *buffer = state->buffer;
	struct desktop_bridge_commit commit = {
		.window = window->id,
		.sequence = ++window->sequence,
		.generation = window->drawn.generation,
		.width = buffer->width,
		.height = buffer->height,
		.scale = window->drawn.scale,
	};
	struct attached *attached = attach(window, buffer);
	pixman_region32_t damage;
	pixman_region32_init_rect(&damage, 0, 0, buffer->width, buffer->height);
	// Pixels are changes to the last ones sent, which a frame shown from GPU memory was not of.
	if ((attached || window->whole) && (state->committed & WLR_OUTPUT_STATE_DAMAGE) && !(state->committed & WLR_OUTPUT_STATE_MODE)) {
		pixman_region32_intersect(&damage, &damage, &state->damage);
	}
	struct desktop_bridge_rectangle rectangles[DESKTOP_BRIDGE_MOST_RECTANGLES] = {0};
	int count;
	const pixman_box32_t *boxes = pixman_region32_rectangles(&damage, &count);
	if (count > (int)DESKTOP_BRIDGE_MOST_RECTANGLES) {
		boxes = pixman_region32_extents(&damage);
		count = 1;
	}
	for (int i = 0; i < count; ++i) {
		rectangles[i] = (struct desktop_bridge_rectangle){
			.x = boxes[i].x1,
			.y = boxes[i].y1,
			.width = boxes[i].x2 - boxes[i].x1,
			.height = boxes[i].y2 - boxes[i].y1,
		};
	}
	// None is all of it, so nothing changed is a rectangle without a size.
	commit.rectangles = count ? count : 1;

	bool sent = true;
	if (attached) {
		sent = commit_attached(window, attached, state, &commit, rectangles);
		window->whole = false;
	} else if ((sent = commit_pixels(window, buffer, &damage))) {
		host_send(DESKTOP_BRIDGE_COMMIT, &commit, sizeof(commit), rectangles, commit.rectangles * sizeof(rectangles[0]));
		window->whole = true;
	}
	pixman_region32_fini(&damage);
	if (sent) {
		window->waiting = true;
		window->commit_sequence = output->commit_seq + 1;
	}
	return sent;
}

static const struct wlr_drm_format_set *output_formats(struct wlr_output *output, uint32_t capabilities) {
	return (capabilities & WLR_BUFFER_CAP_DMABUF) && shows_memory() ? &attachable : NULL;
}

static void output_destroy(struct wlr_output *output) {
	wlr_output_finish(output);
}

static const struct wlr_output_impl pixel_output = {
	.destroy = output_destroy,
	.test = output_test,
	.commit = output_commit,
};
static const struct wlr_output_impl memory_output = {
	.destroy = output_destroy,
	.test = output_test,
	.commit = output_commit,
	.get_primary_formats = output_formats,
};

static void output_frame(struct wl_listener *listener, void *data) {
	struct window *window = wl_container_of(listener, window, frame);
	// Without a worker there is no one to draw for: the next one's CONFIGURE has it drawn.
	if (window->waiting || !window->configured) {
		return;
	}
	// A picture of the size the window had would be refused: the program's next is of the size it has.
	bool current = window->drawn.generation == window->configuration.generation && window->drawn_units == window->units;
	if (current && (window->changed || wlr_scene_output_needs_frame(window->view))) {
		struct wlr_output_state state;
		wlr_output_state_init(&state);
		if (window->changed) {
			set_mode(window, &state);
		}
		if (wlr_scene_output_build_state(window->view, &state, NULL) &&
				wlr_output_commit_state(&window->output, &state)) {
			window->changed = false;
		}
		wlr_output_state_finish(&state);
	}
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	wlr_scene_output_send_frame_done(window->view, &now);
}

void output_light(struct window *window) {
	if (!window->lit) {
		struct wlr_output_state state;
		wlr_output_state_init(&state);
		wlr_output_state_set_enabled(&state, true);
		set_mode(window, &state);
		if (window->request.flags & DESKTOP_BRIDGE_TRANSLUCENT) {
			wlr_output_state_set_render_format(&state, DRM_FORMAT_ARGB8888);
		}
		memset(&window->output, 0, sizeof(window->output));
		wlr_output_init(&window->output, &bridge.backend, shows_memory() ? &memory_output : &pixel_output, bridge.loop,
			&state);
		wlr_output_state_finish(&state);
		char name[32];
		snprintf(name, sizeof(name), "window-%u", window->id);
		wlr_output_set_name(&window->output, name);
		wlr_output_init_render(&window->output, bridge.allocator, bridge.renderer);
		window->frame.notify = output_frame;
		wl_signal_add(&window->output.events.frame, &window->frame);
		window->view = wlr_scene_output_create(window->scene, &window->output);
		window->lit = true;
		window->whole = false;
		window->changed = false;
	}
	damage_all(window);
	wlr_output_schedule_frame(&window->output);
}

void output_forget(struct window *window) {
	pending_finish(window);
	struct attached *attached, *next;
	wl_list_for_each_safe(attached, next, &window->attached, link) {
		attached_destroy(attached);
	}
	window->waiting = window->whole = window->configured = false;
	window->drawn.generation = UINT32_MAX;
	if (window->lit) {
		window->output.frame_pending = false;
	}
}

void output_put_out(struct window *window) {
	output_forget(window);
	if (!window->lit) {
		return;
	}
	window->lit = false;
	wlr_scene_output_destroy(window->view);
	window->view = NULL;
	wl_list_remove(&window->frame.link);
	wlr_output_destroy(&window->output);
}

void output_done(struct window *window, const struct desktop_bridge_done *done, const uint32_t *released) {
	struct attached *attached, *next;
	for (uint32_t i = 0; i < done->released; ++i) {
		wl_list_for_each_safe(attached, next, &window->attached, link) {
			if (attached->id == released[i]) {
				attached_release(attached);
				break;
			}
		}
	}
	if (!window->waiting || done->sequence != window->sequence || !window->lit) {
		return;
	}
	window->waiting = false;
	struct wlr_output_event_present present = {
		.commit_seq = window->commit_sequence,
		.presented = done->shown,
		.refresh = window->drawn.refresh ? (int)(1000000000000ull / window->drawn.refresh) : 0,
	};
	clock_gettime(CLOCK_MONOTONIC, &present.when);
	wlr_output_send_present(&window->output, &present);
	if (!done->shown) {
		window->whole = false;
		damage_all(window);
	}
	wlr_output_send_frame(&window->output);
}

// The screen programs are told of. Nothing is drawn on it.
static bool screen_commit(struct wlr_output *output, const struct wlr_output_state *state) {
	return true;
}

static const struct wlr_output_impl screen_output = {.commit = screen_commit, .destroy = output_destroy};

void screen_set(uint32_t width, uint32_t height, uint32_t scale) {
	if (bridge.screen.impl && bridge.screen.width == (int)pixels_for(width, scale) &&
			bridge.screen.height == (int)pixels_for(height, scale) && bridge.screen.scale == scale / 120.0f) {
		return;
	}
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, true);
	wlr_output_state_set_custom_mode(&state, pixels_for(width, scale), pixels_for(height, scale), 60000);
	wlr_output_state_set_scale(&state, scale / 120.0f);
	if (!bridge.screen.impl) {
		wlr_output_init(&bridge.screen, &bridge.backend, &screen_output, bridge.loop, &state);
		wlr_output_set_name(&bridge.screen, "screen");
		wlr_output_layout_add(bridge.layout, &bridge.screen, 0, 0);
		wlr_output_create_global(&bridge.screen, bridge.display);
	} else {
		wlr_output_commit_state(&bridge.screen, &state);
	}
	wlr_output_state_finish(&state);
}

void output_set_modifiers(const uint64_t *modifiers, size_t count) {
	wlr_drm_format_set_finish(&attachable);
	attachable = (struct wlr_drm_format_set){0};
	for (size_t i = 0; i < count; ++i) {
		for (size_t format = 0; format < sizeof(formats) / sizeof(formats[0]); ++format) {
			wlr_drm_format_set_add(&attachable, formats[format], modifiers[i]);
		}
	}
}

static bool backend_start(struct wlr_backend *backend) {
	return true;
}

static void backend_destroy(struct wlr_backend *backend) {
	wlr_backend_finish(backend);
}

static int backend_drm(struct wlr_backend *backend) {
	return bridge.gpu;
}

static const struct wlr_backend_impl backend = {
	.start = backend_start,
	.destroy = backend_destroy,
	.get_drm_fd = backend_drm,
};

// The GPU, where Linux has one the image has drivers for, which the agent says.
static int open_gpu(void) {
	const char *node = getenv("DESKTOP_GPU");
	return node && node[0] ? open(node, O_RDWR | O_CLOEXEC) : -1;
}

// The GPU was reset, as it is for the programs of a guest that was saved with them and resumed: everything is drawn
// again with another renderer. It is told from within one's call, which goes on to use it.
static void renew(void *data) {
	struct wlr_renderer *renderer = wlr_renderer_autocreate(&bridge.backend);
	struct wlr_allocator *allocator = renderer ? wlr_allocator_autocreate(&bridge.backend, renderer) : NULL;
	if (!allocator) {
		LOG("the GPU was reset and cannot be used again");
		wl_display_terminate(bridge.display);
		return;
	}
	struct wlr_renderer *old_renderer = bridge.renderer;
	struct wlr_allocator *old_allocator = bridge.allocator;
	bridge.renderer = renderer;
	bridge.allocator = allocator;
	wl_signal_add(&renderer->events.lost, &renderer_lost);
	wlr_compositor_set_renderer(bridge.compositor, renderer);
	struct window *window;
	wl_list_for_each(window, &bridge.windows, link) {
		if (window->lit) {
			wlr_output_init_render(&window->output, allocator, renderer);
			damage_all(window);
			wlr_output_schedule_frame(&window->output);
		}
	}
	wlr_allocator_destroy(old_allocator);
	wlr_renderer_destroy(old_renderer);
}

static void renderer_is_lost(struct wl_listener *listener, void *data) {
	LOG("the GPU was reset");
	wl_list_remove(&renderer_lost.link);
	wl_event_loop_add_idle(bridge.loop, renew, NULL);
}

bool output_start(void) {
	bridge.gpu = attachable.len ? open_gpu() : -1;
	wlr_backend_init(&bridge.backend, &backend);
	bridge.backend.buffer_caps = WLR_BUFFER_CAP_DATA_PTR | (bridge.gpu >= 0 ? WLR_BUFFER_CAP_DMABUF : 0);
	if (bridge.gpu >= 0) {
		setenv("WLR_RENDERER", "gles2", true);
		bridge.renderer = wlr_renderer_autocreate(&bridge.backend);
		if (!bridge.renderer) {
			LOG("the GPU could not be used, so windows are drawn on the processor");
			close(bridge.gpu);
			bridge.gpu = -1;
			bridge.backend.buffer_caps = WLR_BUFFER_CAP_DATA_PTR;
		}
	}
	if (!bridge.renderer) {
		setenv("WLR_RENDERER", "pixman", true);
		bridge.renderer = wlr_renderer_autocreate(&bridge.backend);
	}
	if (!bridge.renderer) {
		return false;
	}
	bridge.backend.features.timeline = bridge.gpu >= 0 && bridge.renderer->features.timeline;
	bridge.allocator = wlr_allocator_autocreate(&bridge.backend, bridge.renderer);
	renderer_lost.notify = renderer_is_lost;
	wl_signal_add(&bridge.renderer->events.lost, &renderer_lost);
	return bridge.allocator != NULL;
}
