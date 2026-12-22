// SPDX-License-Identifier: LGPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L
#include "auxfs.h"

#include <auxinstall/service.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#ifndef AUXINSTALL_MOUNT_ENDPOINT
#define AUXINSTALL_MOUNT_ENDPOINT "auxinstall.mount.v1"
#endif
#define AUXFS_MOUNT_PROXY_MAX_REPLY 256U
#define AUXFS_MOUNT_PROXY_RESPONSE \
	"{\"v\":1,\"ok\":true,\"mountpoint\":\"" \
	AUXFS_MOUNTPOINT \
	"\",\"flags\":\"ro,nosuid,nodev,noexec\"}\n"
#define AUXFS_MOUNT_PROXY_RELAY_RESPONSE \
	"{\"v\":1,\"ok\":true,\"relay\":true}\n"

static socklen_t mount_proxy_address(struct sockaddr_un *address)
{
	size_t length = strlen(AUXINSTALL_MOUNT_ENDPOINT);

	if (length + 1 >= sizeof(address->sun_path))
		return 0;
	memset(address, 0, sizeof(*address));
	address->sun_family = AF_UNIX;
	memcpy(address->sun_path + 1, AUXINSTALL_MOUNT_ENDPOINT, length);
	return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + length);
}

int auxfs_mount_proxy_connect(void)
{
	struct sockaddr_un address;
	socklen_t address_length;
	int fd;

	address_length = mount_proxy_address(&address);
	if (!address_length)
		return -ENAMETOOLONG;
	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -errno;
	if (connect(fd, (const struct sockaddr *)&address, address_length) < 0) {
		int error = -errno;

		close(fd);
		return error;
	}
	return fd;
}

static int write_request(int fd, const char *mountpoint, bool first_install)
{
	static const char regular[] = "{\"v\":1,\"op\":\"mount\"}\n";
	static const char initial[] = "{\"v\":1,\"op\":\"mount\",\"first_install\":true}\n";
	const char *request = first_install ? initial : regular;
	size_t offset = 0;
	size_t length = strlen(request);

	if (strcmp(mountpoint, AUXFS_MOUNTPOINT))
		return -EINVAL;
	while (offset < length) {
		ssize_t written = send(fd, request + offset, length - offset,
			MSG_NOSIGNAL);

		if (written < 0) {
			if (errno == EINTR)
				continue;
			return -errno;
		}
		if (!written)
			return -EIO;
		offset += (size_t)written;
	}
	return 0;
}

static int append_reply(int fd, char *reply, size_t *length)
{
	while (!*length || reply[*length - 1] != '\n') {
		ssize_t received;

		if (*length == AUXFS_MOUNT_PROXY_MAX_REPLY)
			return -EOVERFLOW;
		received = read(fd, reply + *length,
			AUXFS_MOUNT_PROXY_MAX_REPLY - *length);
		if (received < 0) {
			if (errno == EINTR)
				continue;
			return -errno;
		}
		if (!received)
			return -EIO;
		*length += (size_t)received;
	}
	return 0;
}

static int response_status(const char *reply, size_t length)
{
	if (length == sizeof(AUXFS_MOUNT_PROXY_RESPONSE) - 1 &&
		!memcmp(reply, AUXFS_MOUNT_PROXY_RESPONSE, length))
		return 0;
	return length && reply[length - 1] == '\n' ? -EIO : -EPROTO;
}

int auxfs_mount_proxy_request(int control_fd, const char *mountpoint,
	int *fuse_fd)
{
	union {
		struct cmsghdr align;
		unsigned char data[CMSG_SPACE(sizeof(int))];
	} control = {0};
	char reply[AUXFS_MOUNT_PROXY_MAX_REPLY];
	struct iovec iov = { .iov_base = reply, .iov_len = sizeof(reply) };
	struct msghdr message = {
		.msg_iov = &iov,
		.msg_iovlen = 1,
		.msg_control = control.data,
		.msg_controllen = sizeof(control.data),
	};
	struct cmsghdr *cmsg;
	size_t length = 0;
	ssize_t received;
	int received_fd = -1;
	int result;

	if (control_fd < 0 || !mountpoint || !fuse_fd)
		return -EINVAL;
	*fuse_fd = -1;
	result = write_request(control_fd, mountpoint, false);
	if (result < 0)
		return result;
	received = recvmsg(control_fd, &message, MSG_CMSG_CLOEXEC);
	if (received < 0)
		return -errno;
	if (!received)
		return -EIO;
	length = (size_t)received;
	if (length > sizeof(reply))
		return -EOVERFLOW;
	for (cmsg = CMSG_FIRSTHDR(&message); cmsg;
		cmsg = CMSG_NXTHDR(&message, cmsg)) {
		int passed;

		if (cmsg->cmsg_level != SOL_SOCKET ||
			cmsg->cmsg_type != SCM_RIGHTS)
			continue;
		if (cmsg->cmsg_len != CMSG_LEN(sizeof(passed)) || received_fd >= 0) {
			if (received_fd >= 0)
				close(received_fd);
			return -EPROTO;
		}
		memcpy(&passed, CMSG_DATA(cmsg), sizeof(passed));
		received_fd = passed;
	}
	if (message.msg_flags & (MSG_CTRUNC | MSG_TRUNC)) {
		if (received_fd >= 0)
			close(received_fd);
		return -EPROTO;
	}
	result = append_reply(control_fd, reply, &length);
	if (result < 0)
		goto fail;
	result = response_status(reply, length);
	if (result < 0 || received_fd < 0) {
		if (result >= 0)
			result = -EPROTO;
		goto fail;
	}
	*fuse_fd = received_fd;
	return 0;

fail:
	if (received_fd >= 0)
		close(received_fd);
	return result;
}

struct relay_buffer {
	unsigned char *data;
	size_t offset;
	size_t length;
	int eof;
};

static int relay_set_nonblock(int fd)
{
	int flags = fcntl(fd, F_GETFL);

	if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
		return -errno;
	return 0;
}

static int relay_copy(int control_fd)
{
	struct relay_buffer to_control = {0}, to_stdout = {0};
	bool stdin_eof = false, helper_eof = false;
	int result;

	to_control.data = malloc(65536);
	to_stdout.data = malloc(65536);
	if (!to_control.data || !to_stdout.data) {
		free(to_control.data);
		free(to_stdout.data);
		return -ENOMEM;
	}
	result = relay_set_nonblock(STDIN_FILENO);
	if (!result)
		result = relay_set_nonblock(STDOUT_FILENO);
	if (!result)
		result = relay_set_nonblock(control_fd);
	if (result)
		goto done;
	while (!to_control.eof || to_control.length ||
		!to_stdout.eof || to_stdout.length) {
		struct pollfd events[4];
		nfds_t count = 0;
		int input_index = -1, control_index = -1, output_index = -1;
		int ready;

		if (!to_control.eof && to_control.offset + to_control.length < 65536) {
			input_index = (int)count;
			events[count++] = (struct pollfd){.fd = STDIN_FILENO,
				.events = POLLIN | POLLHUP | POLLERR | POLLNVAL};
		}
		if (!to_stdout.eof && to_stdout.offset + to_stdout.length < 65536) {
			control_index = (int)count;
			events[count++] = (struct pollfd){.fd = control_fd,
				.events = POLLIN | POLLHUP | POLLERR | POLLNVAL};
		}
		if (to_control.length) {
			output_index = (int)count;
			events[count++] = (struct pollfd){.fd = control_fd,
				.events = POLLOUT | POLLERR | POLLNVAL};
		}
		if (to_stdout.length) {
			events[count++] = (struct pollfd){.fd = STDOUT_FILENO,
				.events = POLLOUT | POLLERR | POLLNVAL};
		}
		if (!count)
			break;
		do {
			ready = poll(events, count, -1);
		} while (ready < 0 && errno == EINTR);
		if (ready < 0) {
			result = -errno;
			break;
		}
		if (input_index >= 0 && events[input_index].revents) {
			ssize_t received = read(STDIN_FILENO,
				to_control.data + to_control.offset + to_control.length,
				65536 - to_control.offset - to_control.length);

			if (received > 0)
				to_control.length += (size_t)received;
			else if (!received) {
				stdin_eof = true;
				to_control.eof = 1;
				if (!to_control.length)
					(void)shutdown(control_fd, SHUT_WR);
			} else if (errno != EINTR && errno != EAGAIN &&
				errno != EWOULDBLOCK) {
				result = -errno;
				to_control.eof = 1;
				to_control.offset = 0;
				to_control.length = 0;
				(void)shutdown(control_fd, SHUT_WR);
			}
		}
		if (control_index >= 0 && events[control_index].revents) {
			ssize_t received = read(control_fd,
				to_stdout.data + to_stdout.offset + to_stdout.length,
				65536 - to_stdout.offset - to_stdout.length);

			if (received > 0)
				to_stdout.length += (size_t)received;
			else if (!received) {
				helper_eof = true;
				to_stdout.eof = 1;
				to_control.eof = 1;
				if (!result && (to_control.length || !stdin_eof))
					result = -EPIPE;
				to_control.offset = 0;
				to_control.length = 0;
			} else if (errno != EINTR && errno != EAGAIN &&
				errno != EWOULDBLOCK) {
				result = -errno;
				helper_eof = true;
				to_stdout.eof = 1;
				to_control.eof = 1;
				to_control.offset = 0;
				to_control.length = 0;
			}
		}
		if (!helper_eof && output_index >= 0 &&
			events[output_index].revents) {
			ssize_t written = write(control_fd,
				to_control.data + to_control.offset, to_control.length);

			if (written > 0) {
				to_control.offset += (size_t)written;
				to_control.length -= (size_t)written;
				if (!to_control.length) {
					to_control.offset = 0;
					if (to_control.eof)
						(void)shutdown(control_fd, SHUT_WR);
				}
			} else if (!written) {
				result = -EIO;
				break;
			} else if (written < 0 && errno != EINTR && errno != EAGAIN &&
				errno != EWOULDBLOCK) {
				result = -errno;
				to_control.eof = 1;
				to_control.offset = 0;
				to_control.length = 0;
			}
		}
		if (to_stdout.length) {
			ssize_t written = write(STDOUT_FILENO,
				to_stdout.data + to_stdout.offset, to_stdout.length);

			if (written > 0) {
				to_stdout.offset += (size_t)written;
				to_stdout.length -= (size_t)written;
				if (!to_stdout.length)
					to_stdout.offset = 0;
			} else if (!written) {
				result = -EIO;
				break;
			} else if (written < 0 && errno != EINTR && errno != EAGAIN &&
				errno != EWOULDBLOCK) {
				result = -errno;
				break;
			}
		}
	}
done:
	free(to_control.data);
	free(to_stdout.data);
	return result;
}

static int read_relay_response(int fd)
{
	static const char expected[] = AUXFS_MOUNT_PROXY_RELAY_RESPONSE;
	char received[sizeof(expected)];

	for (size_t offset = 0; offset < sizeof(expected) - 1; offset++) {
		ssize_t count;

		do {
			count = read(fd, received + offset, 1);
		} while (count < 0 && errno == EINTR);
		if (count != 1)
			return count < 0 ? -errno : -EIO;
	}
	return memcmp(received, expected, sizeof(expected) - 1) ? -EPROTO : 0;
}

int auxfs_mount_proxy_relay(bool first_install)
{
	int control_fd, result;

	control_fd = auxfs_mount_proxy_connect();
	if (control_fd < 0)
		return control_fd;
	result = write_request(control_fd, AUXFS_MOUNTPOINT, first_install);
	if (!result)
		result = read_relay_response(control_fd);
	if (!result)
		result = relay_copy(control_fd);
	close(control_fd);
	return result;
}

int auxfs_mount_proxy_relay_request(int control_fd, bool first_install)
{
	if (control_fd < 0)
		return -EINVAL;
	return write_request(control_fd, AUXFS_MOUNTPOINT, first_install);
}
