/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "../../kernel/drivers/usb/gadget/fastboot/fastboot.h"
#include "install.h"

#define FASTBOOT_TCP_PACKET_MAX (64U * 1024U * 1024U)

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

static int tcp_reply(void *private, const char *data, size_t length)
{
	uint8_t header[8];
	uint64_t size = length;
	int fd = *(int *)private;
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

static int serve_connection(int fd, install_state *state)
{
	uint8_t init[4];
	char reply[96];
	fastboot_session session;
	int error;
	if ((error = read_all(fd, init, sizeof(init))))
		return error;
	if (memcmp(init, "FB01", sizeof(init)))
		return EPROTO;
	if ((error = write_all(fd, init, sizeof(init))))
		return error;
	fastboot_session_init(&session, install_backend(state), true, tcp_reply, &fd);
	fastboot_session_authorize(&session, state->allow_names,
				   state->allow_count);
	for (;;) {
		void *packet = NULL;
		size_t length = 0;
		if ((error = read_packet(fd, &packet, &length))) {
			if (error == EPIPE || error == ECONNRESET)
				error = 0;
			break;
		}
		if (session.downloading) {
			printf("fastboot-selftest: data %zu bytes\n", length);
			error = fastboot_data(&session, packet, length);
		} else {
			memcpy(reply, packet, length < sizeof(reply) ? length :
			       sizeof(reply) - 1);
			reply[length < sizeof(reply) ? length : sizeof(reply) - 1] = 0;
			printf("fastboot-selftest: command %s\n", reply);
			error = fastboot_command(&session, packet, length);
		}
		free(packet);
		if (!error && state->authorize_pending) {
			fastboot_session_authorize(&session, state->allow_names,
						   state->allow_count);
			state->authorize_pending = false;
		}
		if (error || state->done)
			break;
	}
	if (session.downloading)
		install_drop_download(state);
	return error;
}

int install_tcp_server(install_state *state, int port, unsigned sessions)
{
	struct sockaddr_in address = {
		.sin_family = AF_INET,
		.sin_port = htons((uint16_t)port),
		.sin_addr.s_addr = htonl(INADDR_ANY),
	};
	unsigned served = 0;
	int listener, one = 1, error = 0;
	if ((listener = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)) < 0)
		return errno;
	(void)setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if (bind(listener, (struct sockaddr *)&address, sizeof(address)) < 0 ||
	    listen(listener, 1) < 0) {
		error = errno;
		goto out;
	}
	while (!state->done && (!sessions || served < sessions)) {
		int client = accept(listener, NULL, NULL);
		if (client < 0) {
			if (errno == EINTR) continue;
			error = errno;
			break;
		}
		served++;
		error = serve_connection(client, state);
		close(client);
		if (error) break;
	}
out:
	close(listener);
	return error;
}
