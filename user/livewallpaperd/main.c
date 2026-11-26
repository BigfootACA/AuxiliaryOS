/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <gui/live-wallpaper-protocol.h>
#include <errno.h>
#include <ipcbus.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

typedef struct live_slot { int fd; void *map; size_t size; uint64_t sequence; bool busy; } live_slot;
static volatile sig_atomic_t stopping;
static void stop(int signal_number) { (void)signal_number; stopping = 1; }

static int request_int(ipcbus_view request, const char *key, int64_t *value) {
	if (!ipcbus_view_int(ipcbus_view_get(request, key), value) || *value < 0) return EINVAL;
	return 0;
}
static int32_t reply_error(ipcbus_call *call, int error) {
	(void)ipcbus_reply_error(call, -error, "org.auxiliaryos.livewallpaper.Error.Failed", strerror(error));
	return -error;
}
static void draw(live_slot *slot, uint32_t width, uint32_t height, uint64_t frame) {
	uint8_t *pixels = slot->map;
	for (uint32_t y = 0; y < height; y++) for (uint32_t x = 0; x < width; x++) {
		uint8_t *p = pixels + ((size_t)y * width + x) * 4U;
		uint32_t wave = (x * 3U + y * 2U + (uint32_t)frame * 5U) & 255U;
		p[0] = (uint8_t)(18U + (wave >> 2)); p[1] = (uint8_t)(24U + ((x + frame) & 63U));
		p[2] = (uint8_t)(33U + ((y + frame * 2U) & 95U)); p[3] = UINT8_MAX;
	}
}
static int32_t render_call(int bus, ipcbus_call *call, const ipcbus_message *message, void *private) {
	live_slot *slots = private, *slot = NULL; int64_t width, height, frame, sequence; size_t size;
	ipcbus_writer writer; (void)bus;
	if (request_int(message->value, "width", &width) || request_int(message->value, "height", &height) ||
		request_int(message->value, "frame", &frame) || request_int(message->value, "sequence", &sequence) ||
		width < 1 || width > LIVE_WALLPAPER_MAX_WIDTH || height < 1 || height > LIVE_WALLPAPER_MAX_HEIGHT)
		return reply_error(call, EINVAL);
	if ((size_t)width > SIZE_MAX / (size_t)height / 4U ||
		(size = (size_t)width * (size_t)height * 4U) > SIZE_MAX)
		return reply_error(call, EOVERFLOW);
	for (unsigned i = 0; i < LIVE_WALLPAPER_QUEUE_DEPTH; i++) if (!slots[i].busy) { slot = &slots[i]; break; }
	if (!slot) return reply_error(call, EAGAIN);
	if (slot->size != size) {
		if (slot->map)
			(void)munmap(slot->map, slot->size);
		if (slot->fd >= 0)
			(void)close(slot->fd);
		slot->map = NULL; slot->fd = -1; slot->size = 0;
		if ((slot->fd = ipcbus_shm_create("live-wallpaper", size, &slot->map)) < 0) return reply_error(call, errno);
		slot->size = size;
	}
	draw(slot, (uint32_t)width, (uint32_t)height, (uint64_t)frame); slot->sequence = (uint64_t)sequence; slot->busy = true;
	ipcbus_writer_init(&writer, NULL, 0); ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "sequence"); ipcbus_write_int(&writer, sequence);
	ipcbus_write_key(&writer, "width"); ipcbus_write_int(&writer, width);
	ipcbus_write_key(&writer, "height"); ipcbus_write_int(&writer, height);
	ipcbus_write_key(&writer, "stride"); ipcbus_write_int(&writer, width * 4);
	ipcbus_write_key(&writer, "bytes"); ipcbus_write_int(&writer, (int64_t)size);
	ipcbus_write_key(&writer, "pixels"); ipcbus_write_shm(&writer, slot->fd, 0, size, false);
	ipcbus_write_map_end(&writer);
	if (writer.error || ipcbus_reply_writer(call, 0, &writer) < 0) { slot->busy = false; ipcbus_writer_fini(&writer); return -errno; }
	ipcbus_writer_fini(&writer); return 0;
}
static int32_t release_call(int bus, ipcbus_call *call, const ipcbus_message *message, void *private) {
	live_slot *slots = private; int64_t sequence; (void)bus;
	if (request_int(message->value, "sequence", &sequence)) return reply_error(call, EINVAL);
	for (unsigned i = 0; i < LIVE_WALLPAPER_QUEUE_DEPTH; i++) if (slots[i].busy && slots[i].sequence == (uint64_t)sequence) { slots[i].busy = false; return 0; }
	return reply_error(call, ENOENT);
}
int live_wallpaperd_main(int argc, char **argv) {
	(void)argc; (void)argv;
	live_slot slots[LIVE_WALLPAPER_QUEUE_DEPTH] = { { .fd = -1 }, { .fd = -1 }, { .fd = -1 } }; int bus, result = 0;
	if (signal(SIGTERM, stop) == SIG_ERR || signal(SIGINT, stop) == SIG_ERR || (bus = ipcbus_create()) < 0) return 1;
	if (ipcbus_create_method(bus, LIVE_WALLPAPER_BUS_PATH, "Render", render_call, slots) < 0 || ipcbus_create_method(bus, LIVE_WALLPAPER_BUS_PATH, "Release", release_call, slots) < 0) result = 1;
	while (!result && !stopping) { struct pollfd ready = { .fd = bus, .events = POLLIN }; if (poll(&ready, 1, -1) < 0) { if (errno == EINTR) continue; result = 1; break; } if (ipcbus_poll(bus, 0) < 0 && errno != EINTR) { result = 1; break; } }
	(void)ipcbus_destroy(bus);
	for (unsigned i = 0; i < LIVE_WALLPAPER_QUEUE_DEPTH; i++) { if (slots[i].map) (void)munmap(slots[i].map, slots[i].size); if (slots[i].fd >= 0) (void)close(slots[i].fd); }
	return result;
}
