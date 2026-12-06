// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../auxfs.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static void send_mount_reply(int fd, int source, const char *reply)
{
	char request[256];
	char control[CMSG_SPACE(sizeof(source))] = {0};
	ssize_t received;
	struct iovec request_iov = { .iov_base = request,
		.iov_len = sizeof(request) - 1 };
	struct msghdr request_message = { .msg_iov = &request_iov,
		.msg_iovlen = 1 };
	struct iovec reply_iov = { .iov_base = (void *)reply,
		.iov_len = strlen(reply) };
	struct msghdr reply_message = { .msg_iov = &reply_iov,
		.msg_iovlen = 1, .msg_control = control,
		.msg_controllen = source >= 0 ? sizeof(control) : 0 };
	struct cmsghdr *cmsg;

	received = recvmsg(fd, &request_message, 0);
	assert(received > 0 && (size_t)received < sizeof(request));
	request[received] = 0;
	assert(!memcmp(request, "{\"v\":1,\"op\":\"mount\"}\n",
		sizeof("{\"v\":1,\"op\":\"mount\"}\n") - 1));
	if (source >= 0) {
		cmsg = CMSG_FIRSTHDR(&reply_message);
		cmsg->cmsg_level = SOL_SOCKET;
		cmsg->cmsg_type = SCM_RIGHTS;
		cmsg->cmsg_len = CMSG_LEN(sizeof(source));
		memcpy(CMSG_DATA(cmsg), &source, sizeof(source));
	}
	assert(sendmsg(fd, &reply_message, 0) == (ssize_t)strlen(reply));
}

static void test_mount_reply(void)
{
	int pair[2], source, received = -1, status;
	static const char response_prefix[] =
		"{\"v\":1,\"ok\":true,\"mountpoint\":\"/run/auxinstall/files\",";
	static const char response_suffix[] =
		"\"flags\":\"ro,nosuid,nodev,noexec\"}\n";
	char response[sizeof(response_prefix) + sizeof(response_suffix)];

	memcpy(response, response_prefix, sizeof(response_prefix) - 1);
	memcpy(response + sizeof(response_prefix) - 1, response_suffix,
		sizeof(response_suffix));

	assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) == 0);
	source = open("/dev/zero", O_RDONLY | O_CLOEXEC);
	assert(source >= 0);
	if (!fork()) {
		close(pair[0]);
		send_mount_reply(pair[1], source, response);
		close(source);
		close(pair[1]);
		_exit(0);
	}
	close(pair[1]);
	assert(auxfs_mount_proxy_request(pair[0], AUXFS_MOUNTPOINT,
		&received) == 0);
	assert(received >= 0 && fcntl(received, F_GETFD) & FD_CLOEXEC);
	assert(read(received, &status, 1) == 1 && status == 0);
	assert(wait(&status) > 0 && WIFEXITED(status) && !WEXITSTATUS(status));
	close(received);
	close(source);
	close(pair[0]);
}

static void test_mount_rejects_error(void)
{
	int pair[2], received = -1, status;

	assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) == 0);
	if (!fork()) {
		close(pair[0]);
		send_mount_reply(pair[1], -1, "{\"v\":1,\"ok\":false}\n");
		close(pair[1]);
		_exit(0);
	}
	close(pair[1]);
	assert(auxfs_mount_proxy_request(pair[0], AUXFS_MOUNTPOINT,
		&received) == -EIO);
	assert(received < 0);
	assert(wait(&status) > 0 && WIFEXITED(status) && !WEXITSTATUS(status));
	close(pair[0]);
}

int main(void)
{
	test_mount_reply();
	test_mount_rejects_error();
	return 0;
}
