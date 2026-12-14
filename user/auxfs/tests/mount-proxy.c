// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../auxfs.h"

#include <auxinstall/service.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static unsigned checks;
static unsigned failures;

static void check(int condition, const char *name)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL auxfs mount-proxy: %s\n", name);
	}
}

static int read_exact(int fd, void *data, size_t size)
{
	unsigned char *bytes = data;
	size_t used = 0;

	while (used < size) {
		ssize_t received = read(fd, bytes + used, size - used);

		if (received < 0 && errno == EINTR)
			continue;
		if (received <= 0)
			return -1;
		used += (size_t)received;
	}
	return 0;
}

static int write_all(int fd, const void *data, size_t size)
{
	const unsigned char *bytes = data;
	size_t used = 0;

	while (used < size) {
		ssize_t written = write(fd, bytes + used, size - used);

		if (written < 0 && errno == EINTR)
			continue;
		if (written <= 0)
			return -1;
		used += (size_t)written;
	}
	return 0;
}

static int read_until_eof(int fd, void *data, size_t capacity, size_t *length)
{
	unsigned char *bytes = data;
	size_t used = 0;

	for (;;) {
		struct pollfd event = {.fd = fd,
			.events = POLLIN | POLLHUP | POLLERR};
		ssize_t received;
		int ready;

		do {
			ready = poll(&event, 1, 5000);
		} while (ready < 0 && errno == EINTR);
		if (ready <= 0)
			return -1;
		if (used < capacity) {
			received = read(fd, bytes + used, capacity - used);
			if (received < 0 && errno == EINTR)
				continue;
			if (received < 0)
				return -1;
			if (!received)
				break;
			used += (size_t)received;
			continue;
		}
		{
			unsigned char extra;

			received = read(fd, &extra, 1);
			if (received < 0 && errno == EINTR)
				continue;
			if (received != 0)
				return -1;
		}
		break;
	}
	*length = used;
	return 0;
}

static int send_mount_reply(int fd, int source, const char *reply)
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
	bool ok = true;

	received = recvmsg(fd, &request_message, 0);
	check(received > 0 && (size_t)received < sizeof(request),
		"receive the mount request");
	if (received <= 0 || (size_t)received >= sizeof(request))
		return -1;
	request[received] = 0;
	ok = !memcmp(request, "{\"v\":1,\"op\":\"mount\"}\n",
		sizeof("{\"v\":1,\"op\":\"mount\"}\n") - 1);
	check(ok,
		"mount request matches the regular frame");
	if (source >= 0) {
		cmsg = CMSG_FIRSTHDR(&reply_message);
		cmsg->cmsg_level = SOL_SOCKET;
		cmsg->cmsg_type = SCM_RIGHTS;
		cmsg->cmsg_len = CMSG_LEN(sizeof(source));
		memcpy(CMSG_DATA(cmsg), &source, sizeof(source));
	}
	ok = sendmsg(fd, &reply_message, 0) == (ssize_t)strlen(reply);
	check(ok, "send the mount reply");
	return ok ? 0 : -1;
}

static void test_mount_reply(void)
{
	unsigned char zero = 0xff;
	int pair[2], source, received = -1, status;
	static const char response_prefix[] =
		"{\"v\":1,\"ok\":true,\"mountpoint\":\"/run/auxinstall/files\",";
	static const char response_suffix[] =
		"\"flags\":\"ro,nosuid,nodev,noexec\"}\n";
	char response[sizeof(response_prefix) + sizeof(response_suffix)];

	memcpy(response, response_prefix, sizeof(response_prefix) - 1);
	memcpy(response + sizeof(response_prefix) - 1, response_suffix,
		sizeof(response_suffix));

	check(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) == 0,
		"create the mount proxy socketpair");
	source = open("/dev/zero", O_RDONLY | O_CLOEXEC);
	check(source >= 0, "open a descriptor to pass");
	if (!fork()) {
		close(pair[0]);
		int failed = send_mount_reply(pair[1], source, response);
		close(source);
		close(pair[1]);
		_exit(failed ? 1 : 0);
	}
	close(pair[1]);
	check(auxfs_mount_proxy_request(pair[0], AUXFS_MOUNTPOINT,
		&received) == 0, "mount request succeeds");
	check(received >= 0 && fcntl(received, F_GETFD) & FD_CLOEXEC,
		"the received descriptor is close-on-exec");
	check(read(received, &zero, 1) == 1 && zero == 0,
		"the received descriptor refers to the passed file");
	check(wait(&status) > 0 && WIFEXITED(status) && !WEXITSTATUS(status),
		"the mount reply helper ended cleanly");
	close(received);
	close(source);
	close(pair[0]);
}

static void test_mount_rejects_error(void)
{
	int pair[2], received = -1, status;

	check(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) == 0,
		"create the rejecting mount socketpair");
	if (!fork()) {
		close(pair[0]);
		int failed = send_mount_reply(pair[1], -1, "{\"v\":1,\"ok\":false}\n");
		close(pair[1]);
		_exit(failed ? 1 : 0);
	}
	close(pair[1]);
	check(auxfs_mount_proxy_request(pair[0], AUXFS_MOUNTPOINT,
		&received) == -EIO, "an error reply rejects the mount");
	check(received < 0, "no descriptor is returned on error");
	check(wait(&status) > 0 && WIFEXITED(status) && !WEXITSTATUS(status),
		"the rejecting mount helper ended cleanly");
	close(pair[0]);
}

static void test_relay_request(bool first_install)
{
	static const char regular[] = "{\"v\":1,\"op\":\"mount\"}\n";
	static const char initial[] =
		"{\"v\":1,\"op\":\"mount\",\"first_install\":true}\n";
	const char *expected = first_install ? initial : regular;
	char received[sizeof(initial)];
	int pair[2];

	check(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) == 0,
		"create the relay request socketpair");
	check(auxfs_mount_proxy_relay_request(pair[0], first_install) == 0,
		"send the relay mount request");
	check(read_exact(pair[1], received, strlen(expected)) == 0 &&
		!memcmp(received, expected, strlen(expected)),
		"the relay request bytes match the expected frame");
	close(pair[0]);
	close(pair[1]);
}

static int open_relay_listener(void)
{
	static const char endpoint[] = AUXINSTALL_MOUNT_ENDPOINT;
	struct sockaddr_un address = {0};
	socklen_t length = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 +
		strlen(endpoint));
	int listener;

	address.sun_family = AF_UNIX;
	memcpy(address.sun_path + 1, endpoint, strlen(endpoint));
	listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (listener < 0)
		return -1;
	if (bind(listener, (const struct sockaddr *)&address, length) ||
		listen(listener, 4)) {
		close(listener);
		return -1;
	}
	return listener;
}

static int open_production_guard(void)
{
	static const char endpoint[] = "auxinstall.mount.v1";
	struct sockaddr_un address = {0};
	socklen_t length = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 +
		strlen(endpoint));
	int listener;

	address.sun_family = AF_UNIX;
	memcpy(address.sun_path + 1, endpoint, strlen(endpoint));
	listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (listener < 0)
		return -1;
	if (bind(listener, (const struct sockaddr *)&address, length) ||
		listen(listener, 1)) {
		close(listener);
		return -1;
	}
	return listener;
}

struct relay_result {
	size_t received;
	bool match;
	int exit_code;
	bool started;
};

static struct relay_result run_relay(bool send_payload, bool host_eof)
{
	static const char request[] = "{\"v\":1,\"op\":\"mount\"}\n";
	static const char relay_reply[] = "{\"v\":1,\"ok\":true,\"relay\":true}\n";
	static unsigned char payload[8192], received[8192];
	struct relay_result result = {.exit_code = -1};
	struct pollfd event;
	int listener, control = -1, input[2] = {-1, -1}, output[2] = {-1, -1};
	int status = -1;
	pid_t child;

	for (size_t index = 0; index < sizeof(payload); index++)
		payload[index] = (unsigned char)(index * 31 + 7);
	listener = open_relay_listener();
	if (listener < 0 || pipe(input) || pipe(output)) {
		if (listener >= 0)
			close(listener);
		return result;
	}
#ifdef F_SETPIPE_SZ
	(void)fcntl(output[1], F_SETPIPE_SZ, 4096);
#endif
	child = fork();
	if (child < 0) {
		close(listener);
		close(input[0]);
		close(input[1]);
		close(output[0]);
		close(output[1]);
		return result;
	}
	if (!child) {
		close(listener);
		close(input[1]);
		close(output[0]);
		if (dup2(input[0], STDIN_FILENO) < 0 ||
			dup2(output[1], STDOUT_FILENO) < 0)
			_exit(125);
		if (input[0] > STDERR_FILENO)
			close(input[0]);
		if (output[1] > STDERR_FILENO)
			close(output[1]);
		_exit(auxfs_mount_proxy_relay(false) < 0 ? 1 : 0);
	}
	close(input[0]);
	close(output[1]);
	control = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
	if (control < 0)
		goto done;
	result.started = true;
	{
		char got[sizeof(request)];

		check(read_exact(control, got, sizeof(request) - 1) == 0 &&
			!memcmp(got, request, sizeof(request) - 1),
			"relay sends the mount request");
	}
	check(write(control, relay_reply, sizeof(relay_reply) - 1) ==
		(ssize_t)(sizeof(relay_reply) - 1),
		"helper sends the relay acknowledgement");
	if (send_payload)
		check(write(control, payload, sizeof(payload)) ==
			(ssize_t)sizeof(payload), "helper sends the final payload");
	if (host_eof) {
		close(input[1]);
		input[1] = -1;
	}
	close(control);
	control = -1;
	for (;;) {
		ssize_t got;
		int ready;

		if (result.received == sizeof(received))
			break;
		event = (struct pollfd){.fd = output[0],
			.events = POLLIN | POLLHUP | POLLERR};
		ready = poll(&event, 1, 5000);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready <= 0)
			break;
		got = read(output[0], received + result.received,
			sizeof(received) - result.received);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			break;
		result.received += (size_t)got;
	}
	if (send_payload && result.received == sizeof(payload)) {
		result.match = !memcmp(received, payload, sizeof(payload));
	}
done:
	if (control >= 0)
		close(control);
	if (input[1] >= 0)
		close(input[1]);
	close(output[0]);
	close(listener);
	if (child > 0 && waitpid(child, &status, 0) == child &&
		WIFEXITED(status))
		result.exit_code = WEXITSTATUS(status);
	return result;
}

static void test_relay_flushes_on_helper_close(void)
{
	struct relay_result result = run_relay(true, false);

	check(result.started, "start the relay client");
	check(result.received == 8192 && result.match,
		"the client receives the complete payload after the helper closes");
	check(result.exit_code == 1,
		"the relay reports the helper closing before the host stream ended");
}

static void test_relay_helper_failure(void)
{
	struct relay_result result = run_relay(false, false);

	check(result.started, "start the relay client without a payload");
	check(result.received == 0, "no stale bytes reach the client");
	check(result.exit_code == 1,
		"the relay reports a helper that closes before the session ends");
}

static void test_relay_host_eof_succeeds(void)
{
	struct relay_result result = run_relay(true, true);

	check(result.started, "start the relay client with host EOF");
	check(result.received == 8192 && result.match,
		"host EOF flushes the final payload");
	check(result.exit_code == 0,
		"host EOF ends the relay cleanly");
}

static pid_t spawn_relay_process(int listener, int input_fd, int input_write,
	int output_read, int output_fd)
{
	pid_t child = fork();

	if (child != 0)
		return child;
	close(listener);
	if (input_write >= 0)
		close(input_write);
	if (output_read >= 0)
		close(output_read);
	if (dup2(input_fd, STDIN_FILENO) < 0 ||
		dup2(output_fd, STDOUT_FILENO) < 0)
		_exit(125);
	if (input_fd > STDERR_FILENO)
		close(input_fd);
	if (output_fd > STDERR_FILENO)
		close(output_fd);
	_exit(auxfs_mount_proxy_relay(false) < 0 ? 1 : 0);
}

static int set_relay_nonblock(int fd)
{
	int flags = fcntl(fd, F_GETFL);

	if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
		return -1;
	return 0;
}

static void test_relay_full_duplex_backpressure(void)
{
	static const char request[] = "{\"v\":1,\"op\":\"mount\"}\n";
	static const char relay_reply[] = "{\"v\":1,\"ok\":true,\"relay\":true}\n";
	static unsigned char host[1024 * 1024], helper[2 * 1024 * 1024];
	static unsigned char got_host[sizeof(host)], got_helper[sizeof(helper)];
	unsigned char extra = 0;
	size_t host_sent = 0, helper_sent = 0;
	size_t got_host_size = 0, got_helper_size = 0;
	bool host_done = false, helper_done = false, input_closed = false;
	bool control_read_eof = false, control_write_closed = false;
	bool output_read_eof = false, failed = false;
	int listener = -1, input[2] = {-1, -1}, output[2] = {-1, -1};
	int control = -1, status = -1;
	pid_t child = -1;

	for (size_t index = 0; index < sizeof(host); index++)
		host[index] = (unsigned char)(index * 17 + 3);
	for (size_t index = 0; index < sizeof(helper); index++)
		helper[index] = (unsigned char)(index * 29 + 11);
	listener = open_relay_listener();
	check(listener >= 0 && !pipe(input) && !pipe(output),
		"prepare the full-duplex relay fds");
	if (listener < 0 || input[0] < 0 || output[0] < 0)
		goto done;
	child = spawn_relay_process(listener, input[0], input[1], output[0],
		output[1]);
	check(child > 0, "start the full-duplex relay client");
	if (child <= 0)
		goto done;
	close(input[0]);
	input[0] = -1;
	close(output[1]);
	output[1] = -1;
	control = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
	check(control >= 0, "accept the full-duplex relay");
	if (control < 0)
		goto done;
	{
		char got[sizeof(request)];

		check(read_exact(control, got, sizeof(request) - 1) == 0 &&
			!memcmp(got, request, sizeof(request) - 1),
			"full-duplex relay sends the mount request");
	}
	check(write_all(control, relay_reply, sizeof(relay_reply) - 1) == 0,
		"full-duplex helper sends the relay acknowledgement");
	check(!set_relay_nonblock(input[1]) && !set_relay_nonblock(control) &&
		!set_relay_nonblock(output[0]),
		"prepare nonblocking full-duplex streams");
	while (!host_done || !helper_done) {
		bool progress = false;
		bool host_blocked = false, helper_blocked = false;

		if (!host_done) {
			ssize_t written = write(input[1], host + host_sent,
				sizeof(host) - host_sent);

			if (written > 0) {
				host_sent += (size_t)written;
				host_done = host_sent == sizeof(host);
				progress = true;
			} else if (written < 0 && errno == EINTR) {
				progress = true;
			} else if (written < 0 && (errno == EAGAIN ||
				errno == EWOULDBLOCK)) {
				host_blocked = true;
			} else {
				failed = true;
				break;
			}
		}
		if (!helper_done) {
			ssize_t written = write(control, helper + helper_sent,
				sizeof(helper) - helper_sent);

			if (written > 0) {
				helper_sent += (size_t)written;
				helper_done = helper_sent == sizeof(helper);
				progress = true;
			} else if (written < 0 && errno == EINTR) {
				progress = true;
			} else if (written < 0 && (errno == EAGAIN ||
				errno == EWOULDBLOCK)) {
				helper_blocked = true;
			} else {
				failed = true;
				break;
			}
		}
		if (!progress && (host_done || host_blocked) &&
			(helper_done || helper_blocked))
			break;
	}
	check(!failed, "fill both full-duplex directions without errors");
	check(!failed && host_sent < sizeof(host) &&
		helper_sent < sizeof(helper),
		"both relay directions fill under backpressure");
	if (failed || host_done || helper_done)
		goto done;
	while (!output_read_eof) {
		struct pollfd events[4];
		nfds_t count = 0;
		int input_index = -1, control_read_index = -1;
		int control_write_index = -1, output_index = -1;
		int ready;

		if (!input_closed) {
			input_index = (int)count;
			events[count++] = (struct pollfd){.fd = input[1],
				.events = POLLOUT | POLLHUP | POLLERR};
		}
		if (!control_read_eof) {
			control_read_index = (int)count;
			events[count++] = (struct pollfd){.fd = control,
				.events = POLLIN | POLLHUP | POLLERR};
		}
		if (!control_write_closed && helper_sent < sizeof(helper)) {
			control_write_index = (int)count;
			events[count++] = (struct pollfd){.fd = control,
				.events = POLLOUT | POLLHUP | POLLERR};
		}
		if (!output_read_eof) {
			output_index = (int)count;
			events[count++] = (struct pollfd){.fd = output[0],
				.events = POLLIN | POLLHUP | POLLERR};
		}
		if (!count)
			break;
		do {
			ready = poll(events, count, 5000);
		} while (ready < 0 && errno == EINTR);
		if (ready <= 0) {
			failed = true;
			break;
		}
		if (input_index >= 0 && events[input_index].revents) {
			ssize_t written;

			if (events[input_index].revents & (POLLERR | POLLNVAL)) {
				failed = true;
				break;
			}
			written = write(input[1], host + host_sent,
				sizeof(host) - host_sent);
			if (written > 0) {
				host_sent += (size_t)written;
				host_done = host_sent == sizeof(host);
			} else if (written < 0 && errno != EINTR &&
				errno != EAGAIN && errno != EWOULDBLOCK) {
				failed = true;
				break;
			}
			if (host_done) {
				close(input[1]);
				input[1] = -1;
				input_closed = true;
			}
		}
		if (control_read_index >= 0 &&
			events[control_read_index].revents) {
			unsigned char *destination = &extra;
			size_t capacity = 1;
			ssize_t received;

			if (events[control_read_index].revents &
				(POLLERR | POLLNVAL)) {
				failed = true;
				break;
			}
			if (got_host_size < sizeof(host)) {
				destination = got_host + got_host_size;
				capacity = sizeof(host) - got_host_size;
			}
			received = read(control, destination, capacity);
			if (received > 0) {
				if (got_host_size < sizeof(host))
					got_host_size += (size_t)received;
				else
					failed = true;
			} else if (!received) {
				control_read_eof = true;
			} else if (errno != EINTR && errno != EAGAIN &&
				errno != EWOULDBLOCK) {
				failed = true;
			}
			if (failed)
				break;
		}
		if (control_write_index >= 0 &&
			events[control_write_index].revents &&
			helper_sent < sizeof(helper)) {
			ssize_t written;

			if (events[control_write_index].revents &
				(POLLERR | POLLNVAL)) {
				failed = true;
				break;
			}
			written = write(control, helper + helper_sent,
				sizeof(helper) - helper_sent);
			if (written > 0) {
				helper_sent += (size_t)written;
				helper_done = helper_sent == sizeof(helper);
			} else if (written < 0 && errno != EINTR &&
				errno != EAGAIN && errno != EWOULDBLOCK) {
				failed = true;
				break;
			}
		}
		if (output_index >= 0 && events[output_index].revents) {
			unsigned char *destination = &extra;
			size_t capacity = 1;
			ssize_t received;

			if (events[output_index].revents & (POLLERR | POLLNVAL)) {
				failed = true;
				break;
			}
			if (got_helper_size < sizeof(helper)) {
				destination = got_helper + got_helper_size;
				capacity = sizeof(helper) - got_helper_size;
			}
			received = read(output[0], destination, capacity);
			if (received > 0) {
				if (got_helper_size < sizeof(helper))
					got_helper_size += (size_t)received;
				else
					failed = true;
			} else if (!received) {
				output_read_eof = true;
			} else if (errno != EINTR && errno != EAGAIN &&
				errno != EWOULDBLOCK) {
				failed = true;
			}
			if (failed)
				break;
		}
		if (control_read_eof && helper_sent == sizeof(helper) &&
			!control_write_closed) {
			if (shutdown(control, SHUT_WR)) {
				failed = true;
				break;
			}
			control_write_closed = true;
		}
	}
	check(!failed, "pump both full-duplex streams under backpressure");
	check(host_done && got_host_size == sizeof(host) &&
		!memcmp(got_host, host, sizeof(host)),
		"full-duplex host stream matches byte for byte");
	check(helper_done && got_helper_size == sizeof(helper) &&
		!memcmp(got_helper, helper, sizeof(helper)),
		"full-duplex helper stream matches byte for byte");
	check(control_read_eof && control_write_closed && output_read_eof,
		"full-duplex relay drains both streams to EOF");
done:
	if (control >= 0)
		close(control);
	if (input[0] >= 0)
		close(input[0]);
	if (input[1] >= 0)
		close(input[1]);
	if (output[0] >= 0)
		close(output[0]);
	if (output[1] >= 0)
		close(output[1]);
	close(listener);
	if (child > 0) {
		check(waitpid(child, &status, 0) == child && WIFEXITED(status) &&
			!WEXITSTATUS(status),
			"full-duplex relay exits cleanly");
	}
}

static void test_relay_host_payload_eof(void)
{
	static const char request[] = "{\"v\":1,\"op\":\"mount\"}\n";
	static const char relay_reply[] = "{\"v\":1,\"ok\":true,\"relay\":true}\n";
	static unsigned char host[8192], reply[1024];
	static unsigned char got_host[sizeof(host)], got_reply[sizeof(reply)];
	size_t got_reply_size = 0;
	int listener = -1, input[2] = {-1, -1}, output[2] = {-1, -1};
	int control = -1, status = -1;
	pid_t child = -1;

	for (size_t index = 0; index < sizeof(host); index++)
		host[index] = (unsigned char)(index * 13 + 5);
	for (size_t index = 0; index < sizeof(reply); index++)
		reply[index] = (unsigned char)(index * 7 + 1);
	listener = open_relay_listener();
	check(listener >= 0 && !pipe(input) && !pipe(output),
		"prepare the host-EOF relay fds");
	if (listener < 0 || input[0] < 0 || output[0] < 0)
		goto done;
	child = spawn_relay_process(listener, input[0], input[1], output[0],
		output[1]);
	check(child > 0, "start the host-EOF relay client");
	if (child <= 0)
		goto done;
	close(input[0]);
	input[0] = -1;
	close(output[1]);
	output[1] = -1;
	control = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
	check(control >= 0, "accept the host-EOF relay");
	if (control < 0)
		goto done;
	{
		char got[sizeof(request)];

		check(read_exact(control, got, sizeof(request) - 1) == 0 &&
			!memcmp(got, request, sizeof(request) - 1),
			"host-EOF relay sends the mount request");
	}
	check(write_all(control, relay_reply, sizeof(relay_reply) - 1) == 0,
		"host-EOF helper sends the relay acknowledgement");
	check(write_all(input[1], host, sizeof(host)) == 0,
		"the host sends its payload before EOF");
	close(input[1]);
	input[1] = -1;
	check(read_exact(control, got_host, sizeof(host)) == 0 &&
		!memcmp(got_host, host, sizeof(host)),
		"the helper receives the complete host payload after EOF");
	check(write_all(control, reply, sizeof(reply)) == 0,
		"the helper sends its final reply");
	close(control);
	control = -1;
	check(read_until_eof(output[0], got_reply, sizeof(got_reply),
		&got_reply_size) == 0 &&
		got_reply_size == sizeof(reply) &&
		!memcmp(got_reply, reply, sizeof(reply)),
		"the host receives the complete final reply");
done:
	if (control >= 0)
		close(control);
	if (input[0] >= 0)
		close(input[0]);
	if (input[1] >= 0)
		close(input[1]);
	if (output[0] >= 0)
		close(output[0]);
	if (output[1] >= 0)
		close(output[1]);
	close(listener);
	if (child > 0) {
		check(waitpid(child, &status, 0) == child && WIFEXITED(status) &&
			!WEXITSTATUS(status),
			"host payload followed by EOF ends the relay cleanly");
	}
}

static void test_relay_rejects_stdin_error(void)
{
	static const char request[] = "{\"v\":1,\"op\":\"mount\"}\n";
	static const char relay_reply[] = "{\"v\":1,\"ok\":true,\"relay\":true}\n";
	unsigned char drained[16];
	size_t drained_size = 0;
	int listener = -1, output[2] = {-1, -1}, directory = -1;
	int control = -1, status = -1;
	pid_t child = -1;

	listener = open_relay_listener();
	directory = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	check(listener >= 0 && directory >= 0 && !pipe(output),
		"prepare the failing-stdin relay fds");
	if (listener < 0 || directory < 0 || output[0] < 0)
		goto done;
	child = spawn_relay_process(listener, directory, -1, -1, output[1]);
	check(child > 0, "start the failing-stdin relay client");
	if (child <= 0)
		goto done;
	close(directory);
	directory = -1;
	close(output[1]);
	output[1] = -1;
	control = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
	check(control >= 0, "accept the failing-stdin relay");
	if (control < 0)
		goto done;
	{
		char got[sizeof(request)];

		check(read_exact(control, got, sizeof(request) - 1) == 0 &&
			!memcmp(got, request, sizeof(request) - 1),
			"failing-stdin relay sends the mount request");
	}
	check(write_all(control, relay_reply, sizeof(relay_reply) - 1) == 0,
		"failing-stdin helper sends the relay acknowledgement");
	check(read_until_eof(control, drained, sizeof(drained),
		&drained_size) == 0, "the relay closes control after the stdin error");
	close(control);
	control = -1;
done:
	if (control >= 0)
		close(control);
	if (directory >= 0)
		close(directory);
	if (output[0] >= 0)
		close(output[0]);
	if (output[1] >= 0)
		close(output[1]);
	close(listener);
	if (child > 0) {
		check(waitpid(child, &status, 0) == child && WIFEXITED(status) &&
			WEXITSTATUS(status) != 0,
			"a hard stdin read error fails the relay");
	}
}

static void test_relay_undelivered_input_fails(void)
{
	static const char request[] = "{\"v\":1,\"op\":\"mount\"}\n";
	static const char relay_reply[] = "{\"v\":1,\"ok\":true,\"relay\":true}\n";
	static unsigned char host[100 * 1024], reply[2048];
	static unsigned char got_reply[sizeof(reply)];
	size_t got_reply_size = 0;
	int listener = -1, input[2] = {-1, -1}, output[2] = {-1, -1};
	int control = -1, status = -1;
	pid_t child = -1;

	for (size_t index = 0; index < sizeof(host); index++)
		host[index] = (unsigned char)(index * 19 + 9);
	for (size_t index = 0; index < sizeof(reply); index++)
		reply[index] = (unsigned char)(index * 23 + 7);
	listener = open_relay_listener();
	check(listener >= 0 && !pipe(input) && !pipe(output),
		"prepare the undelivered-input relay fds");
	if (listener < 0 || input[0] < 0 || output[0] < 0)
		goto done;
	child = spawn_relay_process(listener, input[0], input[1], output[0],
		output[1]);
	check(child > 0, "start the undelivered-input relay client");
	if (child <= 0)
		goto done;
	close(input[0]);
	input[0] = -1;
	close(output[1]);
	output[1] = -1;
	control = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
	check(control >= 0, "accept the undelivered-input relay");
	if (control < 0)
		goto done;
	{
		char got[sizeof(request)];

		check(read_exact(control, got, sizeof(request) - 1) == 0 &&
			!memcmp(got, request, sizeof(request) - 1),
			"undelivered-input relay sends the mount request");
	}
	check(write_all(control, relay_reply, sizeof(relay_reply) - 1) == 0,
		"undelivered-input helper sends the relay acknowledgement");
	check(write_all(input[1], host, sizeof(host)) == 0,
		"the host queues more input than the helper socket holds");
	close(input[1]);
	input[1] = -1;
	check(poll(NULL, 0, 50) == 0,
		"the relay observes host EOF before the helper closes");
	check(write_all(control, reply, sizeof(reply)) == 0,
		"the helper sends its final reply without taking host input");
	close(control);
	control = -1;
	check(read_until_eof(output[0], got_reply, sizeof(got_reply),
		&got_reply_size) == 0,
		"the final reply is drained before the relay fails");
	check(got_reply_size == sizeof(reply) &&
		!memcmp(got_reply, reply, sizeof(reply)),
		"the final reply bytes match");
done:
	if (control >= 0)
		close(control);
	if (input[0] >= 0)
		close(input[0]);
	if (input[1] >= 0)
		close(input[1]);
	if (output[0] >= 0)
		close(output[0]);
	if (output[1] >= 0)
		close(output[1]);
	close(listener);
	if (child > 0) {
		check(waitpid(child, &status, 0) == child && WIFEXITED(status) &&
			WEXITSTATUS(status) != 0,
			"undelivered host input fails the relay");
	}
}

int main(void)
{
	int guard = open_production_guard();

	(void)signal(SIGPIPE, SIG_IGN);
	check(guard >= 0, "reserve the production mount endpoint for the test");
	test_relay_request(false);
	test_relay_request(true);
	test_mount_reply();
	test_mount_rejects_error();
	test_relay_flushes_on_helper_close();
	test_relay_helper_failure();
	test_relay_host_eof_succeeds();
	test_relay_full_duplex_backpressure();
	test_relay_host_payload_eof();
	test_relay_rejects_stdin_error();
	test_relay_undelivered_input_fails();
	if (guard >= 0)
		close(guard);
	printf("auxfs mount-proxy: %u checks, %u failures\n", checks, failures);
	return failures != 0;
}
