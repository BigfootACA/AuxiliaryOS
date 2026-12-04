/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <gui/live-wallpaper-protocol.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <ipcbus.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>

typedef struct live_slot {
	int fd;
	void *map;
	size_t size;
	uint64_t sequence;
	uint64_t owner_bus;
	uint64_t lease_deadline_ms;
	bool busy;
} live_slot;
typedef struct live_renderer {
	live_slot slots[LIVE_WALLPAPER_QUEUE_DEPTH];
	bool watchdog_expired;
	int render_method;
	int release_method;
	int client_events;
	int watchdog_fd;
	pid_t watchdog_pid;
} live_renderer;
static volatile sig_atomic_t stopping;
static void stop(int signal_number) { (void)signal_number; stopping = 1; }

static uint64_t now_ms(void) {
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) return UINT64_MAX;
	return (uint64_t)ts.tv_sec * 1000U + (uint64_t)ts.tv_nsec / 1000000U;
}

static int request_int(ipcbus_view request, const char *key, int64_t *value) {
	if (!ipcbus_view_int(ipcbus_view_get(request, key), value) || *value < 0) return EINVAL;
	return 0;
}
static int32_t reply_error(ipcbus_call *call, int error) {
	(void)ipcbus_reply_error(call, -error, "org.auxiliaryos.livewallpaper.Error.Failed", strerror(error));
	return -error;
}
static int draw(live_slot *slot, uint32_t width, uint32_t height, uint64_t frame,
	uint64_t deadline) {
	uint8_t *pixels = slot->map;
	for (uint32_t y = 0; y < height; y++) {
		if (stopping || now_ms() > deadline) return ETIMEDOUT;
		for (uint32_t x = 0; x < width; x++) {
			uint8_t *p = pixels + ((size_t)y * width + x) * 4U;
			uint32_t wave = (x * 3U + y * 2U + (uint32_t)frame * 5U) & 255U;
			p[0] = (uint8_t)(18U + (wave >> 2)); p[1] = (uint8_t)(24U + ((x + frame) & 63U));
			p[2] = (uint8_t)(33U + ((y + frame * 2U) & 95U)); p[3] = UINT8_MAX;
		}
	}
	return 0;
}
static int authorize(live_renderer *renderer, const ipcbus_message *message) {
	if (!renderer || !message || !message->bus ||
		(message->uid != 0 && message->uid != LIVE_WALLPAPER_UID)) return EACCES;
	return 0;
}
static void reap_slots(live_renderer *renderer, uint64_t now) {
	for (unsigned i = 0; i < LIVE_WALLPAPER_QUEUE_DEPTH; i++)
		if (renderer->slots[i].busy && renderer->slots[i].lease_deadline_ms <= now)
			renderer->slots[i].busy = false;
}
static void client_event(int bus, int subscription, const ipcbus_message *message, void *private) {
	live_renderer *renderer = private;
	const char *prefix = LIVE_WALLPAPER_CLIENT_CHANNEL_PREFIX;
	uint64_t owner = 0;
	char *end;
	(void)bus;
	(void)subscription;
	if (!message || !message->name || strncmp(message->name, prefix, strlen(prefix))) return;
	if (message->type == IPCBUS_MSG_EVENT) owner = message->bus;
	else if (message->type == IPCBUS_MSG_HANGUP) {
		errno = 0;
		owner = strtoull(message->name + strlen(prefix), &end, 16);
		if (errno || !owner || !end || *end) owner = 0;
	}
	if (!owner) return;
	for (unsigned i = 0; i < LIVE_WALLPAPER_QUEUE_DEPTH; i++)
		if (renderer->slots[i].busy && renderer->slots[i].owner_bus == owner)
			renderer->slots[i].busy = false;
}
static int restrict_method(int method) {
	struct {
		struct posix_acl_xattr_header header;
		struct posix_acl_xattr_entry entries[5];
	} acl = {
		.header = { .a_version = POSIX_ACL_XATTR_VERSION },
		.entries = {
			{ ACL_USER_OBJ, ACL_EXECUTE, ACL_UNDEFINED_ID },
			{ ACL_USER, ACL_EXECUTE, 0 },
			{ ACL_GROUP_OBJ, 0, ACL_UNDEFINED_ID },
			{ ACL_MASK, ACL_EXECUTE, ACL_UNDEFINED_ID },
			{ ACL_OTHER, 0, ACL_UNDEFINED_ID },
		},
	};
	return ipcbus_set_acl(method, &acl, sizeof(acl));
}
typedef struct watchdog_message {
	uint64_t deadline;
	bool stop;
} watchdog_message;

static void watchdog_loop(int fd, pid_t parent)
{
	watchdog_message command = {0};
	struct pollfd ready = {.fd = fd, .events = POLLIN};

	for (;;) {
		int timeout = -1;
		if (command.deadline) {
			uint64_t now = now_ms();
			if (now >= command.deadline) {
				(void)kill(parent, SIGKILL);
				_exit(0);
			}
			timeout = (int)((command.deadline - now) > INT_MAX ?
			INT_MAX : command.deadline - now);
		}
		if (poll(&ready, 1, timeout) < 0) {
			if (errno == EINTR)
				continue;
			_exit(0);
		}
		if (!(ready.revents & POLLIN))
			continue;
		if (read(fd, &command, sizeof(command)) != sizeof(command) ||
			command.stop)
			_exit(0);
	}
}

static int watchdog_send(int fd, uint64_t deadline, bool stop)
{
	watchdog_message command = {.deadline = deadline, .stop = stop};

	return write(fd, &command, sizeof(command)) == sizeof(command) ? 0 : -1;
}

static int32_t render_call(int bus, ipcbus_call *call, const ipcbus_message *message, void *private) {
	live_renderer *renderer = private;
	live_slot *slot = NULL;
	int64_t width, height, frame, sequence;
	size_t size;
	ipcbus_writer writer; (void)bus;
	if (authorize(renderer, message)) return reply_error(call, EACCES);
	reap_slots(renderer, now_ms());
	if (request_int(message->value, "width", &width) || request_int(message->value, "height", &height) ||
		request_int(message->value, "frame", &frame) || request_int(message->value, "sequence", &sequence) ||
		width < 1 || width > LIVE_WALLPAPER_MAX_WIDTH || height < 1 || height > LIVE_WALLPAPER_MAX_HEIGHT)
		return reply_error(call, EINVAL);
	if ((size_t)width > SIZE_MAX / (size_t)height / 4U ||
		(size = (size_t)width * (size_t)height * 4U) > SIZE_MAX)
		return reply_error(call, EOVERFLOW);
	for (unsigned i = 0; i < LIVE_WALLPAPER_QUEUE_DEPTH; i++) if (!renderer->slots[i].busy) { slot = &renderer->slots[i]; break; }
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
	slot->sequence = (uint64_t)sequence;
	slot->owner_bus = message->bus;
	slot->lease_deadline_ms = now_ms() + LIVE_WALLPAPER_SLOT_LEASE_MS;
	slot->busy = true;
	if (watchdog_send(renderer->watchdog_fd,
		now_ms() + LIVE_WALLPAPER_RENDER_WATCHDOG_MS, false) < 0)
		{ slot->busy = false; return reply_error(call, EPIPE); }
#ifdef CONFIG_SELFTEST
	if (frame == INT64_MAX)
		for (;;) (void)pause();
	if (frame == INT64_MAX - 1U)
		(void)usleep((LIVE_WALLPAPER_RENDER_WATCHDOG_MS - 50U) * 1000U);
#endif
	{
		int error = draw(slot, (uint32_t)width, (uint32_t)height, (uint64_t)frame,
			now_ms() + LIVE_WALLPAPER_RENDER_WATCHDOG_MS);
		(void)watchdog_send(renderer->watchdog_fd, 0, false);
		if (error) {
			slot->busy = false;
			renderer->watchdog_expired = true;
			return reply_error(call, error);
		}
	}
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
	live_renderer *renderer = private; int64_t sequence; (void)bus;
	if (authorize(renderer, message)) return reply_error(call, EACCES);
	if (request_int(message->value, "sequence", &sequence)) return reply_error(call, EINVAL);
	for (unsigned i = 0; i < LIVE_WALLPAPER_QUEUE_DEPTH; i++)
		if (renderer->slots[i].busy && renderer->slots[i].owner_bus == message->bus &&
			renderer->slots[i].sequence == (uint64_t)sequence) {
			renderer->slots[i].busy = false;
			return 0;
		}
	return reply_error(call, ENOENT);
}
int live_wallpaperd_main(int argc, char **argv) {
	const char *bus_text, *ready_text;
	char *end;
	long source_fd, ready_fd;
	live_renderer renderer = {
		.slots = { { .fd = -1 }, { .fd = -1 }, { .fd = -1 } },
		.render_method = -1, .release_method = -1,
		.client_events = -1,
		.watchdog_fd = -1, .watchdog_pid = -1,
	};
	int source, bus, result = 0, watchdog_pipe[2] = {-1, -1};
	(void)argc; (void)argv;
	if (signal(SIGTERM, stop) == SIG_ERR || signal(SIGINT, stop) == SIG_ERR ||
		signal(SIGPIPE, SIG_IGN) == SIG_ERR) return 1;
	if (pipe2(watchdog_pipe, O_CLOEXEC) < 0) {
		perror("live-wallpaperd: watchdog pipe");
		return 1;
	}
	renderer.watchdog_pid = fork();
	if (renderer.watchdog_pid < 0) {
		perror("live-wallpaperd: watchdog fork");
		return 1;
	}
	if (!renderer.watchdog_pid) {
		close(watchdog_pipe[1]);
		if (prctl(PR_SET_PDEATHSIG, SIGKILL) < 0 || getppid() == 1)
			_exit(1);
		watchdog_loop(watchdog_pipe[0], getppid());
	}
	close(watchdog_pipe[0]);
	renderer.watchdog_fd = watchdog_pipe[1];
	bus_text = getenv("ESYSMGR_BUS_FD");
	if (!bus_text || !*bus_text) {
		fprintf(stderr, "live-wallpaperd: missing publication bus\n");
		return 1;
	}
	errno = 0; source_fd = strtol(bus_text, &end, 10);
	if (errno || *end || source_fd < 0 || source_fd > INT_MAX) return 1;
	if ((bus = ipcbus_import((source = (int)source_fd))) < 0) {
		perror("live-wallpaperd: import publication bus");
		return 1;
	}
	(void)close(source);
	if (ipcbus_set_mode(bus, 0500) < 0) {
		fprintf(stderr, "live-wallpaperd: set mode: %s\n", strerror(errno));
		result = 1;
	} else if ((renderer.render_method = ipcbus_create_method(
		bus, LIVE_WALLPAPER_BUS_PATH, "Render", render_call, &renderer)) < 0) {
		fprintf(stderr, "live-wallpaperd: publish Render: %s\n", strerror(errno));
		result = 1;
	} else if ((renderer.release_method = ipcbus_create_method(
		bus, LIVE_WALLPAPER_BUS_PATH, "Release", release_call, &renderer)) < 0) {
		fprintf(stderr, "live-wallpaperd: publish Release: %s\n", strerror(errno));
		result = 1;
	} else if (restrict_method(renderer.render_method) < 0 ||
		restrict_method(renderer.release_method) < 0) {
		fprintf(stderr, "live-wallpaperd: restrict methods: %s\n", strerror(errno));
		result = 1;
	} else if ((renderer.client_events = ipcbus_watch_names(
		bus, LIVE_WALLPAPER_CLIENT_PATH, client_event, &renderer)) < 0) {
		fprintf(stderr, "live-wallpaperd: watch client events: %s\n", strerror(errno));
		result = 1;
	} else {
		ready_text = getenv("ESYSMGR_STARTUP_FD");
		if (ready_text && *ready_text) {
			errno = 0; ready_fd = strtol(ready_text, &end, 10);
			if (errno || *end || ready_fd < 0 || ready_fd > INT_MAX) result = 1;
			else if (write((int)ready_fd, "OK\n", 3) != 3) result = 1;
			else (void)close((int)ready_fd);
		}
	}
	while (!result && !stopping) {
		struct pollfd ready = { .fd = bus, .events = POLLIN };
		reap_slots(&renderer, now_ms());
		if (poll(&ready, 1, 100) < 0) { if (errno == EINTR) continue; result = 1; break; }
		if (ready.revents & (POLLERR | POLLHUP | POLLNVAL)) { result = 1; break; }
		if ((ready.revents & POLLIN) && ipcbus_poll(bus, 0) < 0 && errno != EINTR) { result = 1; break; }
		if (renderer.watchdog_expired) result = 1;
	}
	if (renderer.client_events >= 0) (void)ipcbus_close(renderer.client_events);
	if (renderer.watchdog_fd >= 0) {
		(void)watchdog_send(renderer.watchdog_fd, 0, true);
		(void)close(renderer.watchdog_fd);
	}
	if (renderer.watchdog_pid > 0)
		(void)waitpid(renderer.watchdog_pid, NULL, 0);
	(void)ipcbus_destroy(bus);
	for (unsigned i = 0; i < LIVE_WALLPAPER_QUEUE_DEPTH; i++) { if (renderer.slots[i].map) (void)munmap(renderer.slots[i].map, renderer.slots[i].size); if (renderer.slots[i].fd >= 0) (void)close(renderer.slots[i].fd); }
	return result;
}
