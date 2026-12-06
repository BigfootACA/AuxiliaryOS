// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../mount.h"

#include <auxinstall/service.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

struct fake_mount {
	unsigned int opened;
	unsigned int attached;
	unsigned int detached;
};

static unsigned int checks;
static unsigned int failures;

static void check(int condition, const char *name)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL auxinstall mount: %s\n", name);
	}
}

static int fake_open(void *context)
{
	struct fake_mount *fake = context;
	int fd = open("/dev/null", O_RDWR | O_CLOEXEC);

	if (fd >= 0)
		fake->opened++;
	return fd >= 0 ? fd : -1;
}

static int fake_attach(void *context, int fuse_fd)
{
	struct fake_mount *fake = context;

	(void)fuse_fd;
	fake->attached++;
	return 0;
}

static int fake_detach(void *context)
{
	struct fake_mount *fake = context;

	fake->detached++;
	return 0;
}

static int connect_pair(int pair[2])
{
	return socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair);
}

static int send_mount_request(int fd)
{
	static const char request[] = "{\"v\":1,\"op\":\"mount\"}\n";

	return send(fd, request, sizeof(request) - 1, 0) ==
		(ssize_t)(sizeof(request) - 1) ? 0 : -1;
}

static int receive_success(int fd)
{
	static const char response[] =
		"{\"v\":1,\"ok\":true,\"mountpoint\":\"/run/auxinstall/files\","
		"\"flags\":\"ro,nosuid,nodev,noexec\"}\n";
	char data[sizeof(response)];
	char control[CMSG_SPACE(sizeof(int))] = {0};
	struct iovec vector = {.iov_base = data, .iov_len = sizeof(data)};
	struct msghdr message = {
		.msg_iov = &vector,
		.msg_iovlen = 1,
		.msg_control = control,
		.msg_controllen = sizeof(control),
	};
	struct cmsghdr *header;
	int received_fd = -1;
	ssize_t size;

	size = recvmsg(fd, &message, MSG_CMSG_CLOEXEC);
	if (size != (ssize_t)(sizeof(response) - 1) ||
		memcmp(data, response, sizeof(response) - 1))
		return -1;
	for (header = CMSG_FIRSTHDR(&message); header;
		header = CMSG_NXTHDR(&message, header))
		if (header->cmsg_level == SOL_SOCKET &&
			header->cmsg_type == SCM_RIGHTS &&
			header->cmsg_len == CMSG_LEN(sizeof(int)))
			memcpy(&received_fd, CMSG_DATA(header), sizeof(received_fd));
	if (received_fd < 0)
		return -1;
	close(received_fd);
	return 0;
}

static int receive_busy(int fd)
{
	static const char response[] = "{\"v\":1,\"ok\":false,\"error\":16}\n";
	char data[sizeof(response)];

	return recv(fd, data, sizeof(data), 0) == (ssize_t)(sizeof(response) - 1) &&
		!memcmp(data, response, sizeof(response) - 1) ? 0 : -1;
}

int main(void)
{
	struct auxinstall_mount_ops ops = {
		.open_fuse = fake_open,
		.attach = fake_attach,
		.detach = fake_detach,
	};
	struct auxinstall_mount_proxy proxy;
	struct fake_mount fake = {0};
	int first[2] = {-1, -1};
	int second[2] = {-1, -1};
	int rejected[2] = {-1, -1};
	char ignored;
	char options[128];

	check(auxinstall_mount_format_options(options, sizeof(options), 7, 2000,
		2000) > 0 && !strcmp(options,
		"fd=7,rootmode=40000,user_id=2000,group_id=2000,default_permissions,allow_other"),
		"FUSE mount options use directory mode, peer ids, and default permissions");
	check(auxinstall_mount_peer_allowed(0, 0), "root peer allowed");
	check(!auxinstall_mount_peer_allowed(2000, 2000), "shell peer refused");
	check(!auxinstall_mount_peer_allowed(2000, 0), "wrong shell group refused");
	check(!auxinstall_mount_peer_allowed(1000, 1000), "other peer refused");
	ops.context = &fake;
	auxinstall_mount_proxy_init(&proxy);
	check(!connect_pair(first), "create first connection");
	if (first[0] >= 0 && first[1] >= 0) {
		check(!send_mount_request(first[1]), "send mount request");
		check(!auxinstall_mount_proxy_accept(&proxy, first[0], 0, 0,
			&ops), "root mount request succeeds");
		check(!receive_success(first[1]), "receive FUSE fd with response");
		check(fake.opened == 1 && fake.attached == 1 && proxy.mounted,
			"one FUSE mount lease active");
		check(!connect_pair(second), "create second connection");
		if (second[0] >= 0 && second[1] >= 0) {
			check(!send_mount_request(second[1]), "send duplicate mount request");
			check(auxinstall_mount_proxy_accept(&proxy, second[0], 0, 0, &ops) ==
				EBUSY, "second mount request refused");
			check(!receive_busy(second[1]), "duplicate request reports busy");
			close(second[1]);
		}
		close(first[1]);
		check(!auxinstall_mount_proxy_poll(&proxy, &ops),
			"disconnect cleans mount lease");
		check(fake.detached == 1 && !proxy.mounted && proxy.lease_fd < 0,
			"disconnect unmounts and closes lease");
	}
	check(!connect_pair(rejected), "create unauthorized connection");
	if (rejected[0] >= 0 && rejected[1] >= 0) {
		check(auxinstall_mount_proxy_accept(&proxy, rejected[0], 1000, 1000,
			&ops) == EACCES, "unauthorized request refused");
		check(recv(rejected[1], &ignored, 1, 0) == 0,
			"unauthorized peer receives no response");
		close(rejected[1]);
	}
	printf("auxinstall mount: %u checks, %u failures\n", checks, failures);
	return failures != 0;
}
