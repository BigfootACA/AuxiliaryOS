/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ipcbus.h>
#include <sys/socket.h>
#include "install.h"

#define FASTBOOT_TCP_PACKET_MAX (1024U * 1024U)
#define FASTBOOT_LOOPBACK_DATA_MAX (64U * 1024U)
#define FASTBOOT_LOOPBACK_PATH "/test/usb/fastboot"
#define FASTBOOT_LOOPBACK_QUEUE 16U

typedef struct fastboot_loopback_client {
	int bus, subscription;
	char replies[FASTBOOT_LOOPBACK_QUEUE][256];
	unsigned head, count;
	int error;
} fastboot_loopback_client;

static int write_all(int fd, const void *data, size_t length)
{
	const uint8_t *cursor = data;
	while (length) {
		ssize_t used = send(fd, cursor, length, 0);
		if (used < 0 && errno == EINTR)
			continue;
		if (used <= 0)
			return used < 0 ? errno : EIO;
		cursor += used;
		length -= (size_t)used;
	}
	return 0;
}

static int read_all(int fd, void *data, size_t length)
{
	uint8_t *cursor = data;
	while (length) {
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

static int read_packet(int fd, void **data, size_t *length)
{
	uint8_t header[8];
	uint64_t size = 0;
	int error;
	if ((error = read_all(fd, header, sizeof(header))))
		return error;
	for (size_t i = 0; i < sizeof(header); i++)
		size = (size << 8) | header[i];
	if (!size)
		return EPIPE;
	if (size > FASTBOOT_TCP_PACKET_MAX)
		return EMSGSIZE;
	if (!(*data = malloc((size_t)size)))
		return ENOMEM;
	if ((error = read_all(fd, *data, (size_t)size))) {
		free(*data);
		*data = NULL;
		return error;
	}
	*length = (size_t)size;
	return 0;
}

static bool connection_closed(int error)
{
	return error == EPIPE || error == ECONNRESET || error == ECONNABORTED;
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

static int loopback_open(fastboot_loopback_client *client, int bus)
{
	ipcbus_result result = {0};
	int error;
	memset(client, 0, sizeof(*client));
	client->bus = bus;
	client->subscription = -1;
	if ((error = ipcbus_call_method(bus, FASTBOOT_LOOPBACK_PATH, "Start",
					NULL, &result)) < 0)
		return errno;
	error = result.status < 0 ? -result.status : 0;
	ipcbus_result_release(bus, &result);
	if (error)
		return error;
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

static bool terminal_reply(const char *reply)
{
	return !strncmp(reply, "OKAY", 4) || !strncmp(reply, "FAIL", 4) ||
		!strncmp(reply, "DATA", 4);
}

static int loopback_wait(fastboot_loopback_client *client, int fd)
{
	for (unsigned spins = 0; spins < 30000; spins++) {
		if (client->count) {
			char *reply = client->replies[client->head];
			client->head = (client->head + 1) % FASTBOOT_LOOPBACK_QUEUE;
			client->count--;
			int error = write_packet(fd, reply, strlen(reply));
			if (error)
				return error;
			if (terminal_reply(reply))
				return 0;
			continue;
		}
		if (client->error)
			return client->error;
		if (ipcbus_poll(client->bus, 10) < 0 && errno != EINTR)
			return errno;
	}
	return ETIMEDOUT;
}

static int serve_connection(int fd, fastboot_loopback_client *client)
{
	uint8_t init[4];
	char command[FASTBOOT_COMMAND_MAX];
	uint64_t expected = 0, received = 0;
	bool downloading = false;
	int error;
	if ((error = read_all(fd, init, sizeof(init))))
		return connection_closed(error) ? 0 : error;
	if (memcmp(init, "FB01", sizeof(init)))
		return 0;
	if ((error = write_all(fd, init, sizeof(init))))
		return connection_closed(error) ? 0 : error;
	for (;;) {
		void *packet = NULL;
		size_t length = 0;
		if ((error = read_packet(fd, &packet, &length))) {
			if (connection_closed(error))
				error = 0;
			break;
		}
		if (downloading) {
			received += length;
			error = loopback_inject_data(client, packet, length);
			free(packet);
			if (error)
				break;
			if (received < expected)
				continue;
			downloading = false;
			error = loopback_wait(client, fd);
		} else {
			size_t text = length < sizeof(command) ? length :
				sizeof(command) - 1;
			memcpy(command, packet, text);
			command[text] = 0;
			if (!strncmp(command, "download:", 9) &&
			    strlen(command) == 17) {
				char *end;
				expected = strtoull(command + 9, &end, 16);
				if (*end || !expected)
					expected = 0;
				else
					downloading = true,
					received = 0;
			}
			error = loopback_inject(client, packet, length);
			free(packet);
			if (error)
				break;
			error = loopback_wait(client, fd);
		}
		if (error)
			break;
	}
	client->head = client->count = 0;
	return connection_closed(error) ? 0 : error;
}

int install_tcp_loopback_server(int bus, int port, unsigned sessions,
				const char *stop_path)
{
	struct sockaddr_in address = {
		.sin_family = AF_INET,
		.sin_port = htons((uint16_t)port),
		.sin_addr.s_addr = htonl(INADDR_ANY),
	};
	fastboot_loopback_client *client = NULL;
	unsigned served = 0;
	int listener, one = 1, error;
	if (!(client = calloc(1, sizeof(*client))))
		return ENOMEM;
	if ((error = loopback_open(client, bus))) {
		free(client);
		return error;
	}
	if ((listener = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)) < 0) {
		error = errno;
		goto out;
	}
	(void)setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if (bind(listener, (struct sockaddr *)&address, sizeof(address)) < 0 ||
	    listen(listener, 1) < 0) {
		error = errno;
		goto close_listener;
	}
	while (!sessions || served < sessions) {
		int fd = accept(listener, NULL, NULL);
		if (fd < 0) {
			if (errno == EINTR) continue;
			error = errno;
			break;
		}
		served++;
		error = serve_connection(fd, client);
		close(fd);
		if (stop_path && !access(stop_path, F_OK)) break;
		if (error) continue;
	}
close_listener:
	close(listener);
out:
	if (client->subscription >= 0)
		ipcbus_close(client->subscription);
	free(client);
	return error;
}
