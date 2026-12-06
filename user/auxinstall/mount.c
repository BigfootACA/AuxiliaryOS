// SPDX-License-Identifier: LGPL-3.0-or-later
#include "mount.h"

#include <auxinstall/service.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#define AUXINSTALL_MOUNT_REQUEST_TIMEOUT 5000
#define AUXINSTALL_MOUNT_REQUEST "{\"v\":1,\"op\":\"mount\"}\n"
#define AUXINSTALL_MOUNT_RESPONSE \
	"{\"v\":1,\"ok\":true,\"mountpoint\":\"" \
	AUX_INSTALL_AUXFS_MOUNT \
	"\",\"flags\":\"ro,nosuid,nodev,noexec\"}\n"

static int send_all(int fd, const void *data, size_t size)
{
	const char *bytes = data;

	while (size) {
		ssize_t count = send(fd, bytes, size, MSG_NOSIGNAL);

		if (count < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (!count)
			return EPIPE;
		bytes += count;
		size -= (size_t)count;
	}
	return 0;
}

static int send_error(int fd, int error)
{
	char response[96];
	int length = snprintf(response, sizeof(response),
		"{\"v\":1,\"ok\":false,\"error\":%d}\n", error);

	if (length < 0 || (size_t)length >= sizeof(response))
		return EOVERFLOW;
	return send_all(fd, response, (size_t)length);
}

static int send_success(int fd, int fuse_fd)
{
	static const char response[] = AUXINSTALL_MOUNT_RESPONSE;
	char control[CMSG_SPACE(sizeof(fuse_fd))] = {0};
	struct cmsghdr *message;
	struct iovec vector = {
		.iov_base = (void *)response,
		.iov_len = sizeof(response) - 1,
	};
	struct msghdr packet = {
		.msg_iov = &vector,
		.msg_iovlen = 1,
		.msg_control = control,
		.msg_controllen = sizeof(control),
	};
	ssize_t sent;

	message = CMSG_FIRSTHDR(&packet);
	message->cmsg_level = SOL_SOCKET;
	message->cmsg_type = SCM_RIGHTS;
	message->cmsg_len = CMSG_LEN(sizeof(fuse_fd));
	memcpy(CMSG_DATA(message), &fuse_fd, sizeof(fuse_fd));
	sent = sendmsg(fd, &packet, MSG_NOSIGNAL);
	if (sent < 0)
		return errno;
	return sent == (ssize_t)(sizeof(response) - 1) ? 0 : EIO;
}

static int send_relay_success(int fd)
{
	static const char response[] = AUXINSTALL_MOUNT_RELAY_RESPONSE;

	return send_all(fd, response, sizeof(response) - 1);
}

static int receive_request(int fd)
{
	static const char request[] = AUXINSTALL_MOUNT_REQUEST;
	char received[sizeof(request) + 1] = {0};
	size_t size = 0;

	for (;;) {
		struct pollfd event = {.fd = fd, .events = POLLIN};
		ssize_t count;
		int ready = poll(&event, 1, AUXINSTALL_MOUNT_REQUEST_TIMEOUT);

		if (ready < 0 && errno == EINTR)
			continue;
		if (ready < 0)
			return errno;
		if (!ready)
			return ETIMEDOUT;
		if (event.revents & (POLLERR | POLLNVAL))
			return EIO;
		count = recv(fd, received + size, sizeof(received) - size, 0);
		if (count < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (!count)
			return EPIPE;
		size += (size_t)count;
		if (size > sizeof(request) - 1)
			return EINVAL;
		if (received[size - 1] != '\n')
			continue;
		if (size != sizeof(request) - 1 || memcmp(received, request, size))
			return EINVAL;
		count = recv(fd, received, 1, MSG_DONTWAIT);
		if (count > 0)
			return EINVAL;
		if (count < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
			return errno;
		return 0;
	}
}

int auxinstall_mount_proxy_relay_handshake(int client)
{
	int error;

	if (client < 0)
		return EINVAL;
	error = receive_request(client);
	if (error) {
		(void)send_error(client, error);
		return error;
	}
	error = send_relay_success(client);
	return error;
}

static int real_open_fuse(void *context)
{
	int fd;

	(void)context;
	fd = open("/dev/fuse", O_RDWR | O_CLOEXEC);
	return fd >= 0 ? fd : -errno;
}

static int real_attach(void *context, int fuse_fd)
{
	const struct auxinstall_mount_credentials *credentials = context;
	uid_t uid = credentials ? credentials->uid : 0;
	gid_t gid = credentials ? credentials->gid : 0;
	char options[128];
	int length;

	if (mkdir("/run/auxinstall", 0755) < 0 && errno != EEXIST)
		return errno;
	if (mkdir(AUX_INSTALL_AUXFS_MOUNT, 0755) < 0 && errno != EEXIST)
		return errno;

	length = auxinstall_mount_format_options(options, sizeof(options), fuse_fd,
		uid, gid);
	if (length < 0)
		return -length;
	if (mount("auxfs", AUX_INSTALL_AUXFS_MOUNT, "fuse",
		MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC, options) < 0)
		return errno;
	return 0;
}

int auxinstall_mount_format_options(char *buffer, size_t size, int fuse_fd,
	uid_t uid, gid_t gid)
{
	char options[96];
	int length;

	length = snprintf(options, sizeof(options),
		"fd=%d,rootmode=40000,user_id=%u,group_id=%u,default_permissions,allow_other",
		fuse_fd, (unsigned int)uid, (unsigned int)gid);
	if (length < 0 || (size_t)length >= sizeof(options) ||
		!buffer || !size || (size_t)length >= size)
		return -EOVERFLOW;
	memcpy(buffer, options, (size_t)length + 1);
	return length;
}

static int real_detach(void *context)
{
	(void)context;
	if (umount2(AUX_INSTALL_AUXFS_MOUNT, MNT_DETACH) < 0)
		return errno;
	return 0;
}

const struct auxinstall_mount_ops auxinstall_mount_real_ops = {
	.open_fuse = real_open_fuse,
	.attach = real_attach,
	.detach = real_detach,
};

void auxinstall_mount_proxy_init(struct auxinstall_mount_proxy *proxy)
{
	if (!proxy)
		return;
	*proxy = (struct auxinstall_mount_proxy){.lease_fd = -1, .fuse_fd = -1};
}

bool auxinstall_mount_peer_allowed(uid_t uid, gid_t gid)
{
	return uid == 0 && gid == 0;
}

int auxinstall_mount_proxy_close(struct auxinstall_mount_proxy *proxy,
	const struct auxinstall_mount_ops *ops)
{
	int error = 0;

	if (!proxy || !ops)
		return EINVAL;
	if (proxy->lease_fd >= 0) {
		close(proxy->lease_fd);
		proxy->lease_fd = -1;
	}
	if (proxy->mounted) {
		error = ops->detach(ops->context);
		proxy->mounted = false;
	}
	if (proxy->fuse_fd >= 0) {
		close(proxy->fuse_fd);
		proxy->fuse_fd = -1;
	}
	return error;
}

int auxinstall_mount_proxy_accept(struct auxinstall_mount_proxy *proxy,
	int client, uid_t uid, gid_t gid, const struct auxinstall_mount_ops *ops)
{
	int error;

	if (!proxy || client < 0 || !ops || !ops->open_fuse || !ops->attach ||
		!ops->detach) {
		if (client >= 0)
			close(client);
		return EINVAL;
	}
	if (!auxinstall_mount_peer_allowed(uid, gid)) {
		close(client);
		return EACCES;
	}
	if (proxy->lease_fd >= 0 || proxy->mounted) {
		error = send_error(client, EBUSY);
		close(client);
		return error ? error : EBUSY;
	}
	error = receive_request(client);
	if (error) {
		(void)send_error(client, error);
		close(client);
		return error;
	}
	proxy->fuse_fd = ops->open_fuse(ops->context);
	if (proxy->fuse_fd < 0) {
		error = -proxy->fuse_fd;
		proxy->fuse_fd = -1;
		(void)send_error(client, error);
		close(client);
		return error;
	}
	error = ops->attach(ops->context, proxy->fuse_fd);
	if (error) {
		close(proxy->fuse_fd);
		proxy->fuse_fd = -1;
		(void)send_error(client, error);
		close(client);
		return error;
	}
	proxy->mounted = true;
	error = send_success(client, proxy->fuse_fd);
	if (error) {
		(void)auxinstall_mount_proxy_close(proxy, ops);
		close(client);
		return error;
	}
	proxy->lease_fd = client;
	return 0;
}

int auxinstall_mount_proxy_poll(struct auxinstall_mount_proxy *proxy,
	const struct auxinstall_mount_ops *ops)
{
	struct pollfd event;
	int ready;

	if (!proxy || !ops)
		return EINVAL;
	if (proxy->lease_fd < 0)
		return 0;
	event = (struct pollfd){.fd = proxy->lease_fd,
		.events = POLLIN | POLLHUP | POLLERR | POLLNVAL};
	ready = poll(&event, 1, 0);
	if (ready < 0)
		return errno;
	if (!ready)
		return 0;
	return auxinstall_mount_proxy_close(proxy, ops);
}
