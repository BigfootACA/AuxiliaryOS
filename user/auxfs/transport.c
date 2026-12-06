#define _POSIX_C_SOURCE 200809L
#include "transport.h"

#include <auxinstall/provider.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>

int auxfs_transport_init(struct auxfs_transport *transport, int input, int output)
{
	int input_flags, output_flags;

	transport->input = input;
	transport->output = output;
	transport->dead = 1;
	input_flags = fcntl(input, F_GETFL);
	output_flags = fcntl(output, F_GETFL);
	if (input_flags < 0 || output_flags < 0 ||
	    fcntl(input, F_SETFL, input_flags | O_NONBLOCK) < 0)
		return -1;
	if (fcntl(output, F_SETFL, output_flags | O_NONBLOCK) < 0) {
		(void)fcntl(input, F_SETFL, input_flags);
		return -1;
	}
	transport->dead = 0;
	return 0;
}

uint64_t auxfs_transport_clock(void *context)
{
	struct timespec now;

	(void)context;
	if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
		return 0;
	return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

static int transfer(struct auxfs_transport *transport, void *buffer,
	size_t length, uint64_t deadline, size_t *transferred, int writing)
{
	size_t done = 0;
	int fd = writing ? transport->output : transport->input;
	struct pollfd pollfd = { .fd = fd, .events = writing ? POLLOUT : POLLIN };

	*transferred = 0;
	if (transport->dead)
		return AUX_PROVIDER_E_IO;
	while (done < length) {
		uint64_t now = auxfs_transport_clock(transport);
		uint64_t remaining;
		ssize_t count;
		int ready;

		if (now >= deadline)
			goto dead;
		remaining = deadline - now;
		ready = poll(&pollfd, 1, remaining > INT_MAX ? INT_MAX : (int)remaining);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready <= 0 || (pollfd.revents & POLLNVAL))
			goto dead;
		if (writing)
			count = write(fd, (const char *)buffer + done, length - done);
		else
			count = read(fd, (char *)buffer + done, length - done);
		if (count < 0 && (errno == EINTR || errno == EAGAIN))
			continue;
		if (count <= 0)
			goto dead;
		done += (size_t)count;
	}
	*transferred = done;
	return AUX_PROVIDER_OK;
dead:
	transport->dead = 1;
	return AUX_PROVIDER_E_IO;
}

int auxfs_transport_read(void *context, void *buffer, size_t length,
	uint64_t deadline, size_t *transferred)
{
	return transfer(context, buffer, length, deadline, transferred, 0);
}

int auxfs_transport_write(void *context, const void *buffer, size_t length,
	uint64_t deadline, size_t *transferred)
{
	return transfer(context, (void *)buffer, length, deadline, transferred, 1);
}
