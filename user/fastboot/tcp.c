/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ipcbus.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <aux-log.h>
#include "install.h"

#define FASTBOOT_LOOPBACK_DATA_MAX (64U * 1024U)
#define FASTBOOT_LOOPBACK_PATH "/test/usb/fastboot"
#define FASTBOOT_LOOPBACK_QUEUE 260U
#define FASTBOOT_TCP_IDLE_TIMEOUT 10
#define FASTBOOT_TCP_BODY_TIMEOUT_MS 60000U
#define FASTBOOT_TCP_SESSION_TIMEOUT_MS 300000U
#define FASTBOOT_TCP_DOWNLOAD_TIMEOUT_MS 120000U
#define FASTBOOT_TCP_STAGED_TIMEOUT_MS 30000U
#define FASTBOOT_TCP_TRACE_CMDLINE "fastboot_tcp_trace"

typedef struct fastboot_tcp_limits {
	uint64_t session_ms, download_ms, staged_ms;
} fastboot_tcp_limits;

typedef struct fastboot_loopback_client {
	int bus, subscription;
	char replies[FASTBOOT_LOOPBACK_QUEUE][FASTBOOT_REPLY_MAX];
	unsigned head, count;
	int error;
} fastboot_loopback_client;

static int write_all(int fd, const void *data, size_t length)
{
	const uint8_t *cursor = data;
	while (length) {
		ssize_t used = send(fd, cursor, length, MSG_NOSIGNAL);
		if (used < 0 && errno == EINTR)
			continue;
		if (used <= 0)
			return used < 0 ? errno : EIO;
		cursor += used;
		length -= (size_t)used;
	}
	return 0;
}

static uint64_t monotonic_us(void)
{
	struct timespec now;
	if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
		return 0;
	return (uint64_t)now.tv_sec * 1000000U + now.tv_nsec / 1000U;
}

static uint64_t monotonic_ms(void)
{
	return monotonic_us() / 1000U;
}

static bool tcp_trace_enabled(void)
{
	static int enabled = -1;
	char line[1024], *save = NULL, *token;
	ssize_t used;
	int fd;

	if (enabled >= 0)
		return enabled;
	fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return (enabled = 0);
	used = read(fd, line, sizeof(line) - 1);
	close(fd);
	if (used <= 0)
		return (enabled = 0);
	line[used] = 0;
	for (token = strtok_r(line, " \t\r\n", &save); token;
	     token = strtok_r(NULL, " \t\r\n", &save)) {
		if (!strcmp(token, FASTBOOT_TCP_TRACE_CMDLINE) ||
		    !strcmp(token, FASTBOOT_TCP_TRACE_CMDLINE "=1"))
			return (enabled = 1);
	}
	return (enabled = 0);
}

static void tcp_trace(uint64_t connection, const char *event,
			      const char *format, ...)
{
	char detail[256];
	uint64_t timestamp;
	va_list ap;

	if (!tcp_trace_enabled())
		return;
	timestamp = monotonic_us();
	detail[0] = 0;
	if (format && format[0]) {
		va_start(ap, format);
		vsnprintf(detail, sizeof(detail), format, ap);
		va_end(ap);
	}
	(void)aux_log(AUX_LOG_DEBUG, "fastboot-tcp",
		      "mono_us=%llu conn=%llu %s%s%s",
		      (unsigned long long)timestamp,
		      (unsigned long long)connection, event,
		      detail[0] ? " " : "", detail);
	fprintf(stderr, "fastboot-tcp DEBUG mono_us=%llu conn=%llu %s%s%s",
		(unsigned long long)timestamp,
		(unsigned long long)connection, event,
		detail[0] ? " " : "", detail);
	fputc('\n', stderr);
	fflush(stderr);
}

static uint64_t cmdline_u64(const char *key, uint64_t fallback)
{
	char line[1024], needle[64], *save = NULL, *token;
	ssize_t used;
	int fd;
	if (snprintf(needle, sizeof(needle), "%s=", key) < 0 ||
	    (fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC)) < 0)
		return fallback;
	used = read(fd, line, sizeof(line) - 1);
	close(fd);
	if (used <= 0)
		return fallback;
	line[used] = 0;
	for (token = strtok_r(line, " \t\r\n", &save); token;
	     token = strtok_r(NULL, " \t\r\n", &save)) {
		char *end;
		unsigned long long value;
		if (strncmp(token, needle, strlen(needle)))
			continue;
		value = strtoull(token + strlen(needle), &end, 10);
		if (*end || value < 100 || value > 3600000)
			return fallback;
		return value;
	}
	return fallback;
}

static fastboot_tcp_limits tcp_limits(void)
{
	return (fastboot_tcp_limits) {
		.session_ms = cmdline_u64("fastboot_tcp_session_timeout_ms",
					  FASTBOOT_TCP_SESSION_TIMEOUT_MS),
		.download_ms = cmdline_u64("fastboot_tcp_download_timeout_ms",
					   FASTBOOT_TCP_DOWNLOAD_TIMEOUT_MS),
		.staged_ms = cmdline_u64("fastboot_tcp_staged_timeout_ms",
					 FASTBOOT_TCP_STAGED_TIMEOUT_MS),
	};
}

static uint64_t tcp_read_deadline(uint64_t session, uint64_t download)
{
	uint64_t deadline = monotonic_ms() + FASTBOOT_TCP_BODY_TIMEOUT_MS;
	if (session && session < deadline)
		deadline = session;
	if (download && download < deadline)
		deadline = download;
	return deadline;
}

static int tcp_wait_until(uint64_t first, uint64_t second)
{
	uint64_t now = monotonic_ms();
	uint64_t deadline = first;
	if (!deadline || (second && second < deadline))
		deadline = second;
	if (!deadline || deadline <= now)
		return 0;
	return (int)(deadline - now);
}

static int tcp_wait_limited(uint64_t deadline, int limit)
{
	int left = tcp_wait_until(deadline, 0);
	return left < limit ? left : limit;
}

static uint64_t tcp_earliest(uint64_t first, uint64_t second)
{
	if (!first)
		return second;
	if (!second)
		return first;
	return first < second ? first : second;
}

static uint64_t tcp_deadline_within(uint64_t deadline, uint64_t limit)
{
	uint64_t now = monotonic_ms();
	uint64_t bounded = now > UINT64_MAX - limit ? UINT64_MAX : now + limit;
	return tcp_earliest(deadline, bounded);
}

static int read_all_until(int fd, void *data, size_t length, uint64_t deadline)
{
	uint8_t *cursor = data;
	while (length) {
		uint64_t now = monotonic_ms();
		struct pollfd pollfd = { .fd = fd, .events = POLLIN };
		int ready;
		if (now >= deadline)
			return ETIMEDOUT;
		ready = poll(&pollfd, 1, (int)(deadline - now));
		if (ready < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (!ready)
			return ETIMEDOUT;
		ssize_t used = recv(fd, cursor, length, 0);
		if (used < 0 && errno == EINTR)
			continue;
		if (used <= 0)
			return used < 0 ? errno : EPIPE;
		cursor += used;
		length -= (size_t)used;
	}
	return 0;
}

static int write_packet(int fd, const char *data, size_t length)
{
	uint8_t header[8];
	uint64_t size = length;
	for (int i = 7; i >= 0; i--) {
		header[i] = (uint8_t)size;
		size >>= 8;
	}
	int error = write_all(fd, header, sizeof(header));
	return error ?: write_all(fd, data, length);
}

static int read_packet_header(int fd, uint64_t *size, uint64_t deadline)
{
	uint8_t header[8];
	int error;
	if ((error = read_all_until(fd, header, sizeof(header),
				    deadline)))
		return error;
	*size = 0;
	for (size_t i = 0; i < sizeof(header); i++)
		*size = (*size << 8) | header[i];
	if (!*size)
		return EPIPE;
	return 0;
}

static bool connection_closed(int error)
{
	return error == EPIPE || error == ECONNRESET || error == ECONNABORTED ||
		error == EAGAIN || error == EWOULDBLOCK || error == ETIMEDOUT;
}

static void loopback_event(int bus, int subscription,
			   const ipcbus_message *message, void *private)
{
	fastboot_loopback_client *client = private;
	const char *reply;
	(void)bus;
	(void)subscription;
	if (message->type != IPCBUS_MSG_EVENT)
		return;
	reply = ipcbus_view_string(ipcbus_view_get(message->value, "reply"), NULL);
	if (!reply)
		return;
	if (client->count >= FASTBOOT_LOOPBACK_QUEUE) {
		client->error = EOVERFLOW;
		return;
	}
	unsigned slot = (client->head + client->count) %
		FASTBOOT_LOOPBACK_QUEUE;
	snprintf(client->replies[slot], sizeof(client->replies[slot]), "%s",
		 reply);
	client->count++;
}

static int loopback_start(int bus)
{
	ipcbus_result result = {0};
	int error;
	if ((error = ipcbus_call_method(bus, FASTBOOT_LOOPBACK_PATH, "Start",
					NULL, &result)) < 0)
		return errno;
	error = result.status < 0 ? -result.status : 0;
	ipcbus_result_release(bus, &result);
	if (error)
		return error;
	return 0;
}

static int loopback_subscribe(fastboot_loopback_client *client, int bus)
{
	memset(client, 0, sizeof(*client));
	client->bus = bus;
	client->subscription = ipcbus_subscribe(bus, FASTBOOT_LOOPBACK_PATH,
						"Replies", loopback_event, client);
	return client->subscription < 0 ? errno : 0;
}

static int loopback_inject(fastboot_loopback_client *client,
			   const void *data, size_t length)
{
	ipcbus_writer writer;
	ipcbus_result result = {0};
	int error;
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "data");
	ipcbus_write_blob(&writer, data, length);
	ipcbus_write_map_end(&writer);
	error = ipcbus_call_method_writer(client->bus, FASTBOOT_LOOPBACK_PATH,
					 "Inject", &writer, &result);
	ipcbus_writer_fini(&writer);
	if (error < 0)
		return errno;
	error = result.status < 0 ? -result.status : 0;
	ipcbus_result_release(client->bus, &result);
	return error;
}

static int loopback_inject_data(fastboot_loopback_client *client,
				const void *data, size_t length)
{
	const uint8_t *cursor = data;
	size_t done;
	int error = 0;
	for (done = 0; done < length && !error; ) {
		size_t part = length - done < FASTBOOT_LOOPBACK_DATA_MAX ?
			length - done : FASTBOOT_LOOPBACK_DATA_MAX;
		error = loopback_inject(client, cursor + done, part);
		done += part;
	}
	return error;
}

static int loopback_abort(fastboot_loopback_client *client)
{
	ipcbus_result result = {0};
	int error;
	error = ipcbus_call_method(client->bus, FASTBOOT_LOOPBACK_PATH, "Abort",
				   NULL, &result);
	if (error < 0)
		return errno;
	error = result.status < 0 ? -result.status : 0;
	ipcbus_result_release(client->bus, &result);
	return error;
}

static int loopback_discard_bus(int bus)
{
	ipcbus_result result = {0};
	int error;
	error = ipcbus_call_method(bus, FASTBOOT_LOOPBACK_PATH, "Discard",
				   NULL, &result);
	if (error < 0)
		return errno;
	error = result.status < 0 ? -result.status : 0;
	ipcbus_result_release(bus, &result);
	return error;
}

static int loopback_stop_bus(int bus)
{
	ipcbus_result result = {0};
	int error;
	error = ipcbus_call_method(bus, FASTBOOT_LOOPBACK_PATH, "Stop",
				   NULL, &result);
	if (error < 0)
		return errno;
	error = result.status < 0 ? -result.status : 0;
	ipcbus_result_release(bus, &result);
	return error;
}

static bool terminal_reply(const char *reply)
{
	return !strncmp(reply, "OKAY", 4) || !strncmp(reply, "FAIL", 4) ||
		!strncmp(reply, "DATA", 4);
}

static int loopback_reply(fastboot_loopback_client *client, int fd,
			  char *reply, size_t capacity, uint64_t deadline)
{
	for (;;) {
		uint64_t now = monotonic_ms();
		if (now >= deadline)
			return ETIMEDOUT;
		if (client->count) {
			char *message = client->replies[client->head];
			client->head = (client->head + 1) % FASTBOOT_LOOPBACK_QUEUE;
			client->count--;
			int error = write_packet(fd, message, strlen(message));
			if (error)
				return error;
			if (terminal_reply(message)) {
				if (reply && capacity)
					snprintf(reply, capacity, "%s", message);
				return 0;
			}
			continue;
		}
		if (client->error)
			return client->error;
		unsigned wait = (unsigned)tcp_wait_limited(deadline, 10);
		if (!wait)
			return ETIMEDOUT;
		if (ipcbus_poll(client->bus, (int)wait) < 0 && errno != EINTR)
			return errno;
	}
}

static int tcp_cleanup(fastboot_loopback_client *client, bool abort_transfer)
{
	int error = abort_transfer ? loopback_abort(client) :
		loopback_discard_bus(client->bus);
	if (error)
		client->error = error;
	return error;
}

static int serve_connection(int fd, fastboot_loopback_client *client,
			    const fastboot_tcp_limits *limits,
			    uint64_t connection)
{
	uint8_t init[4];
	uint8_t *buffer;
	char command[FASTBOOT_COMMAND_MAX], reply[FASTBOOT_REPLY_MAX];
	uint64_t expected = 0, received = 0;
	uint64_t session_deadline = monotonic_ms() + limits->session_ms;
	uint64_t download_deadline = 0;
	uint64_t staged_deadline = 0;
	bool staged = false;
	bool owns_transfer = false;
	bool downloading = false;
	int error;
	error = read_all_until(fd, init, sizeof(init),
			       tcp_read_deadline(session_deadline, 0));
	if (error) {
		tcp_trace(connection, "recv-error", "bytes=4 error=%d", error);
		return connection_closed(error) ? 0 : error;
	}
	tcp_trace(connection, "recv", "bytes=4 magic=%s",
		  !memcmp(init, "FB01", sizeof(init)) ? "FB01" : "other");
	if (memcmp(init, "FB01", sizeof(init)))
		return 0;
	error = write_all(fd, init, sizeof(init));
	if (error) {
		tcp_trace(connection, "send-error", "bytes=4 error=%d", error);
		return connection_closed(error) ? 0 : error;
	}
	tcp_trace(connection, "send", "bytes=4 magic=FB01");
	if (!(buffer = malloc(FASTBOOT_LOOPBACK_DATA_MAX)))
		return ENOMEM;
	for (;;) {
		uint64_t length, left;
		uint64_t frame_deadline;
		bool is_download = false;
		if (monotonic_ms() >= session_deadline) {
			if (downloading && tcp_cleanup(client, true))
				error = client->error;
			else
				error = ETIMEDOUT;
			break;
		}
		if (staged && staged_deadline &&
		    monotonic_ms() >= staged_deadline) {
			(void)write_packet(fd, "FAILstaging expired",
					   sizeof("FAILstaging expired") - 1);
			staged = false;
			staged_deadline = 0;
			error = tcp_cleanup(client, false) ? client->error :
				ETIMEDOUT;
			break;
		}
		frame_deadline = tcp_read_deadline(session_deadline,
				downloading ? download_deadline :
				staged ? staged_deadline : 0);
		if ((error = read_packet_header(fd, &length, frame_deadline))) {
			if (downloading && tcp_cleanup(client, true)) {
				/* cleanup failure takes precedence */
			} else if (connection_closed(error)) {
				error = 0;
			}
			break;
		}
		if (downloading) {
			if (monotonic_ms() >= download_deadline) {
				(void)write_packet(fd, "FAILdownload timeout",
						   sizeof("FAILdownload timeout") - 1);
				error = tcp_cleanup(client, true) ? client->error :
					ETIMEDOUT;
				break;
			}
			if (length > expected - received) {
				for (left = length; left; ) {
					size_t part = left < FASTBOOT_LOOPBACK_DATA_MAX ?
						(size_t)left : FASTBOOT_LOOPBACK_DATA_MAX;
					if ((error = read_all_until(fd, buffer, part,
								    frame_deadline)))
						break;
					left -= part;
				}
				(void)write_packet(fd, "FAILdownload overrun",
						   sizeof("FAILdownload overrun") - 1);
				error = tcp_cleanup(client, true) ? client->error :
					EPROTO;
				break;
			}
			for (left = length; left; ) {
				size_t part = left < FASTBOOT_LOOPBACK_DATA_MAX ?
					(size_t)left : FASTBOOT_LOOPBACK_DATA_MAX;
				if ((error = read_all_until(fd, buffer, part,
							    frame_deadline)))
					break;
				if ((error = loopback_inject_data(client, buffer,
								 part)))
					break;
				left -= part;
			}
			if (error) {
				if (tcp_cleanup(client, true))
					error = client->error;
				break;
			}
			if (monotonic_ms() >= frame_deadline ||
			    monotonic_ms() >= download_deadline) {
				error = tcp_cleanup(client, true) ? client->error :
					ETIMEDOUT;
				break;
			}
			received += length;
			reply[0] = 0;
			error = loopback_reply(client, fd, reply, sizeof(reply),
					       tcp_deadline_within(download_deadline, 10));
			if (error && error != ETIMEDOUT) {
				error = tcp_cleanup(client, true) ? client->error :
					error;
				break;
			}
			if (!error) {
				if (!strncmp(reply, "FAIL", 4)) {
					downloading = false;
					break;
				}
				if (!strncmp(reply, "OKAY", 4) &&
				    received == expected) {
					if (monotonic_ms() >= tcp_earliest(
						session_deadline, download_deadline)) {
						error = tcp_cleanup(client, true) ?
							client->error : ETIMEDOUT;
						break;
					}
					downloading = false;
					staged = true;
					staged_deadline = monotonic_ms() +
						limits->staged_ms;
					continue;
				}
			}
			if (received < expected)
				continue;
			reply[0] = 0;
			error = loopback_reply(client, fd, reply, sizeof(reply),
					       tcp_earliest(session_deadline,
							    download_deadline));
			if (error) {
				error = tcp_cleanup(client, true) ? client->error :
					error;
				break;
			}
			if (!strncmp(reply, "FAIL", 4)) {
				downloading = false;
				break;
			}
			if (strncmp(reply, "OKAY", 4)) {
				error = tcp_cleanup(client, true) ? client->error :
					EPROTO;
				break;
			}
			downloading = false;
			staged = true;
			staged_deadline = monotonic_ms() + limits->staged_ms;
			continue;
		}
		if (length >= sizeof(command)) {
			error = EMSGSIZE;
			break;
		}
		if ((error = read_all_until(fd, buffer, (size_t)length,
					    tcp_read_deadline(session_deadline,
							      staged ? staged_deadline : 0))))
			break;
		memcpy(command, buffer, (size_t)length);
		command[length] = 0;
		if (staged && staged_deadline &&
		    monotonic_ms() >= staged_deadline) {
			staged = false;
			staged_deadline = 0;
			error = tcp_cleanup(client, false) ? client->error :
				ETIMEDOUT;
			break;
		}
		if (monotonic_ms() >= frame_deadline) {
			if (staged)
				(void)write_packet(fd, "FAILstaging expired",
						   sizeof("FAILstaging expired") - 1);
			staged = false;
			staged_deadline = 0;
			error = tcp_cleanup(client, false) ? client->error :
				ETIMEDOUT;
			break;
		}
		if (staged && strncmp(command, "flash:", 6) &&
		    strcmp(command, "oem install-manifest") &&
		    strcmp(command, "oem test-abort") &&
		    strcmp(command, "oem test-token") &&
		    strncmp(command, "oem image-sha256", 16)) {
			staged = false;
			staged_deadline = 0;
			if (tcp_cleanup(client, false)) {
				error = client->error;
				break;
			}
		}
		if (!strncmp(command, "download:", 9) &&
		    strlen(command) == 17) {
			char *end;
			expected = strtoull(command + 9, &end, 16);
			if (*end || !expected)
				expected = 0;
			else
				is_download = true;
		}
		if (is_download || !strncmp(command, "flash:", 6) ||
		    !strcmp(command, "oem install-manifest"))
			owns_transfer = true;
		error = loopback_inject(client, buffer, (size_t)length);
		if (error) {
			if (tcp_cleanup(client, downloading) && !client->error)
				client->error = error;
			if (client->error)
				error = client->error;
			break;
		}
		if (monotonic_ms() >= frame_deadline) {
			error = tcp_cleanup(client, downloading) ? client->error :
				ETIMEDOUT;
			break;
		}
		reply[0] = 0;
		error = loopback_reply(client, fd, reply, sizeof(reply),
				       tcp_deadline_within(session_deadline,
							!strncmp(command, "oem", 3) ?
							600000 : 120000));
		if (error) {
			error = tcp_cleanup(client, downloading) ? client->error :
				error;
			owns_transfer = false;
			break;
		}
		if (!strncmp(command, "flash:", 6) ||
		    !strcmp(command, "oem install-manifest")) {
			if (!strncmp(reply, "OKAY", 4)) {
				staged = false;
			} else {
				staged = false;
				if (tcp_cleanup(client, false)) {
					error = client->error;
					owns_transfer = false;
					break;
				}
			}
			owns_transfer = false;
		}
		if (!staged)
			staged_deadline = 0;
		if (is_download && !strncmp(reply, "DATA", 4)) {
			downloading = true;
			owns_transfer = true;
			received = 0;
			download_deadline = monotonic_ms() + limits->download_ms;
		}
	}
	if (owns_transfer || downloading || staged) {
		int cleanup_error = tcp_cleanup(client, downloading);
		if (!client->error)
			client->error = cleanup_error;
	}
	client->head = client->count = 0;
	free(buffer);
	return connection_closed(error) ? 0 : error;
}

int install_tcp_loopback_server(int bus, int port, unsigned sessions,
				const char *stop_path, const char *bind_address)
{
	struct sockaddr_in address = {
		.sin_family = AF_INET,
		.sin_port = htons((uint16_t)port),
	};
	struct timeval receive_timeout = { .tv_sec = FASTBOOT_TCP_IDLE_TIMEOUT };
	struct timeval send_timeout = { .tv_sec = 30 };
	fastboot_tcp_limits limits = tcp_limits();
	unsigned served = 0;
	uint64_t connection = 0;
	int listener, one = 1, error;
	if (!bind_address || !bind_address[0])
		bind_address = "127.0.0.1";
	if (inet_pton(AF_INET, bind_address, &address.sin_addr) != 1)
		return EINVAL;
	if ((error = loopback_start(bus)))
		return error;
	if ((listener = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)) < 0) {
		error = errno;
		goto out;
	}
	(void)setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if (bind(listener, (struct sockaddr *)&address, sizeof(address)) < 0 ||
	    listen(listener, 4) < 0) {
		error = errno;
		goto close_listener;
	}
	while (!sessions || served < sessions) {
		int fd = accept(listener, NULL, NULL);
		uint64_t id;
		if (fd < 0) {
			if (errno == EINTR) continue;
			error = errno;
			break;
		}
		id = ++connection;
		tcp_trace(id, "accept", "fd=%d", fd);
		(void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO,
				 &receive_timeout, sizeof(receive_timeout));
		(void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO,
				 &send_timeout, sizeof(send_timeout));
		fastboot_loopback_client *client = calloc(1, sizeof(*client));
		if (!client) {
			error = ENOMEM;
			close(fd);
			break;
		}
		if ((error = loopback_subscribe(client, bus))) {
			free(client);
			close(fd);
			break;
		}
		served++;
		error = serve_connection(fd, client, &limits, id);
		close(fd);
		int poisoned = client->error;
		if (client->subscription >= 0) {
			ipcbus_close(client->subscription);
		}
		free(client);
		if (poisoned) {
			error = poisoned;
			break;
		}
		if (stop_path && !access(stop_path, F_OK)) break;
		if (error) continue;
	}
close_listener:
	close(listener);
out:
	{
		int stop_error = loopback_stop_bus(bus);
		if (!error && stop_error)
			error = stop_error;
	}
	return error;
}
