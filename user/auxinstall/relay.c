/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "relay.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#define AUXINSTALL_RELAY_BUFFER 65536U

struct auxinstall_relay_buffer {
	unsigned char *data;
	size_t offset;
	size_t length;
	int eof;
};

static int auxinstall_relay_nonblock(int fd)
{
	int flags = fcntl(fd, F_GETFL);

	if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
		return -errno;
	return 0;
}

/*
 * The child is watched through a pidfd: once it has exited for whatever reason, such as a manifest
 * below the floor, the client gets the rest of its output and is let go, which frees the relay slot.
 * The client is watched for a hangup the whole time, also while it is not read because both buffers
 * are full, so a client that leaves cannot keep the relay behind a helper that has gone quiet.
 */
int auxinstall_relay_copy(int client, int provider, int child)
{
	struct auxinstall_relay_buffer to_provider = {0}, to_client = {0};
	bool gone = false;
	int result = 0;

	to_provider.data = malloc(AUXINSTALL_RELAY_BUFFER);
	to_client.data = malloc(AUXINSTALL_RELAY_BUFFER);
	if (!to_provider.data || !to_client.data) {
		result = ENOMEM;
		goto done;
	}
	if (auxinstall_relay_nonblock(client) || auxinstall_relay_nonblock(provider)) {
		result = errno;
		goto done;
	}
	while (!to_provider.eof || to_provider.length ||
		!to_client.eof || to_client.length) {
		struct pollfd events[6];
		nfds_t count = 0;
		int client_read = -1, provider_read = -1, client_watch;
		int client_write = -1, provider_write = -1, child_event = -1;
		int ready;

		if (!to_provider.eof && to_provider.offset + to_provider.length < AUXINSTALL_RELAY_BUFFER) {
			client_read = (int)count;
			events[count++] = (struct pollfd){.fd = client,
				.events = POLLIN | POLLHUP | POLLERR | POLLNVAL};
		}
		if (!to_client.eof && to_client.offset + to_client.length < AUXINSTALL_RELAY_BUFFER) {
			provider_read = (int)count;
			events[count++] = (struct pollfd){.fd = provider,
				.events = POLLIN | POLLHUP | POLLERR | POLLNVAL};
		}
		if (to_provider.length) {
			provider_write = (int)count;
			events[count++] = (struct pollfd){.fd = provider,
				.events = POLLOUT | POLLERR | POLLNVAL};
		}
		if (to_client.length) {
			client_write = (int)count;
			events[count++] = (struct pollfd){.fd = client,
				.events = POLLOUT | POLLERR | POLLNVAL};
		}
		/* No events asked for: a hangup or error is still reported, and POLLIN would not stay quiet. */
		client_watch = (int)count;
		events[count++] = (struct pollfd){.fd = client, .events = 0};
		if (!gone) {
			child_event = (int)count;
			events[count++] = (struct pollfd){.fd = child, .events = POLLIN};
		}
		do {
			ready = poll(events, count, gone ? AUXINSTALL_RELAY_DRAIN_TIMEOUT : -1);
		} while (ready < 0 && errno == EINTR);
		if (ready < 0) {
			result = errno;
			break;
		}
		if (!ready) {
			/* A client that does not take the last output cannot hold the relay. */
			result = ETIMEDOUT;
			break;
		}
		if (events[client_watch].revents & (POLLHUP | POLLERR | POLLNVAL)) {
			result = EPIPE;
			break;
		}
		if (child_event >= 0 && events[child_event].revents) {
			/* Nothing more can be asked of the child: drop what was meant for it, finish what it said. */
			gone = true;
			to_provider.eof = 1;
			to_provider.length = 0;
			result = ECHILD;
		}
		if (client_read >= 0 && events[client_read].revents && !gone) {
			ssize_t received = read(client,
				to_provider.data + to_provider.offset + to_provider.length,
				AUXINSTALL_RELAY_BUFFER - to_provider.offset - to_provider.length);

			if (received > 0)
				to_provider.length += (size_t)received;
			else if (!received || (received < 0 && errno != EINTR &&
				errno != EAGAIN && errno != EWOULDBLOCK)) {
				to_provider.eof = 1;
				result = EPIPE;
				break;
			}
		}
		if (provider_read >= 0 && events[provider_read].revents) {
			ssize_t received = read(provider,
				to_client.data + to_client.offset + to_client.length,
				AUXINSTALL_RELAY_BUFFER - to_client.offset - to_client.length);

			if (received > 0)
				to_client.length += (size_t)received;
			else if (!received || (received < 0 && errno != EINTR &&
				errno != EAGAIN && errno != EWOULDBLOCK))
				to_client.eof = 1;
		}
		if (provider_write >= 0 && events[provider_write].revents) {
			ssize_t written = write(provider,
				to_provider.data + to_provider.offset, to_provider.length);

			if (written > 0) {
				to_provider.offset += (size_t)written;
				to_provider.length -= (size_t)written;
				if (!to_provider.length) {
					to_provider.offset = 0;
					if (to_provider.eof)
						(void)shutdown(provider, SHUT_WR);
				}
			} else if (written < 0 && errno != EINTR && errno != EAGAIN &&
				errno != EWOULDBLOCK) {
				result = errno;
				break;
			}
		}
		if (client_write >= 0 && events[client_write].revents) {
			ssize_t written = write(client,
				to_client.data + to_client.offset, to_client.length);

			if (written > 0) {
				to_client.offset += (size_t)written;
				to_client.length -= (size_t)written;
				if (!to_client.length)
					to_client.offset = 0;
			} else if (written < 0 && errno != EINTR && errno != EAGAIN &&
				errno != EWOULDBLOCK) {
				result = errno;
				break;
			}
		}
	}
done:
	free(to_provider.data);
	free(to_client.data);
	return result;
}

void auxinstall_relay_stop(pid_t child, int pidfd)
{
	struct pollfd event = {.fd = pidfd, .events = POLLIN};
	int ready = 0;

	(void)kill(child, SIGTERM);
	if (pidfd >= 0) {
		do {
			ready = poll(&event, 1, AUXINSTALL_RELAY_DRAIN_TIMEOUT);
		} while (ready < 0 && errno == EINTR);
	}
	if (ready <= 0)
		(void)kill(child, SIGKILL);
	while (waitpid(child, NULL, 0) < 0 && errno == EINTR)
		;
}
