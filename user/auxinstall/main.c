/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "service.h"
#include "mount.h"
#include "relay.h"
#include "sessions.h"
#include "wasm.h"

#include <auxinstall/crypto-params.h>
#include <auxinstall/service.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <poll.h>
#include <signal.h>
#include <sys/pidfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define AUXINSTALL_REQUEST_TIMEOUT 5000
#define AUXINSTALL_ABORT_TIMEOUT 5000
#define AUXINSTALL_BUSY_LINE "{\"v\":1,\"ok\":false,\"error\":16}\n"

struct auxinstall_control_request {
	struct aux_install_command_request command;
	bool report;
};

/* Children of the status service: one session per client and the mount relay. */
struct auxinstall_children {
	pid_t relay;
	struct auxinstall_sessions sessions;
};

struct auxinstall_session_fds {
	int listeners[3];
	const struct auxinstall_mount_proxy *proxy;
};

static void close_session_fds(const struct auxinstall_session_fds *fds)
{
	if (!fds)
		return;
	for (unsigned index = 0; index < 3; index++)
		if (fds->listeners[index] >= 0)
			close(fds->listeners[index]);
	if (!fds->proxy)
		return;
	if (fds->proxy->lease_fd >= 0)
		close(fds->proxy->lease_fd);
	if (fds->proxy->fuse_fd >= 0)
		close(fds->proxy->fuse_fd);
}

static int exit_code_for(int error)
{
	if (!error)
		return AUX_INSTALL_EXIT_OK;
	if (error >= AUXINSTALL_WASM_ERROR_RUNTIME &&
		error <= AUXINSTALL_WASM_ERROR_LAST)
		return AUX_INSTALL_EXIT_MODULE;
	if (error == AUX_INSTALL_E_SIGNATURE || error == AUX_INSTALL_E_KEY ||
		error == AUX_INSTALL_E_FORMAT || error == AUX_INSTALL_E_ROLLBACK)
		return AUX_INSTALL_EXIT_MANIFEST;
	if (error == EACCES || error == EOPNOTSUPP || error == EPERM)
		return AUX_INSTALL_EXIT_POLICY;
	if (error == EBADMSG)
		return AUX_INSTALL_EXIT_VERIFY;
	if (error == EBUSY)
		return AUX_INSTALL_EXIT_BUSY;
	if (error == EALREADY)
		return AUX_INSTALL_EXIT_TRANSACTION;
	if (error == EIO || error == ENODEV || error == ENOENT || error == ETIMEDOUT)
		return AUX_INSTALL_EXIT_IO;
	if (error == EINVAL || error == EOVERFLOW)
		return AUX_INSTALL_EXIT_USAGE;
	return AUX_INSTALL_EXIT_INTERNAL;
}

static int parse_journal_id(struct auxinstall_service *service)
{
	return auxinstall_parse_install_id(service->journal.install_id,
		service->manifest.install_id);
}

static int command_parse(int argc, char **argv,
	struct aux_install_command_request *request)
{
	return aux_install_command_parse(argc - 1, (const char *const *)(argv + 1), request);
}

static int open_abstract_listener(const char *name)
{
	struct sockaddr_un address = {.sun_family = AF_UNIX};
	size_t name_size = strlen(name);
	int listener, error;

	if (name_size + 1 > sizeof(address.sun_path))
		return -EOVERFLOW;
	address.sun_path[0] = 0;
	memcpy(address.sun_path + 1, name, name_size);
	listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (listener < 0)
		return -errno;
	if (bind(listener, (struct sockaddr *)&address,
		(socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + name_size)) ||
		listen(listener, 4)) {
		error = errno;
		close(listener);
		return -error;
	}
	return listener;
}

static bool peer_allowed(int client, struct ucred *peer)
{
	socklen_t size = sizeof(*peer);

	return !getsockopt(client, SOL_SOCKET, SO_PEERCRED, peer, &size) &&
		(peer->uid == 0 || (peer->uid == AUXINSTALL_SHELL_ID && peer->gid == AUXINSTALL_SHELL_ID));
}

static int64_t now_ms(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now))
		return 0;
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* Read one request line; a peer that stalls is dropped when the deadline passes. */
static int read_request_line(int client, char *buffer, size_t capacity)
{
	int64_t deadline = now_ms() + AUXINSTALL_REQUEST_TIMEOUT;
	size_t length = 0;

	while (length + 1 < capacity) {
		struct pollfd event = {.fd = client, .events = POLLIN};
		int64_t left = deadline - now_ms();
		ssize_t received;
		int ready;

		if (left <= 0)
			return ETIMEDOUT;
		ready = poll(&event, 1, (int)left);
		if (ready < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (!ready)
			return ETIMEDOUT;
		if (event.revents & (POLLERR | POLLNVAL))
			return EIO;
		received = read(client, buffer + length, 1);
		if (received < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (!received)
			return EPIPE;
		if (buffer[length++] == '\n') {
			buffer[length] = 0;
			return 0;
		}
	}
	return EOVERFLOW;
}

/* A peer that already closed must not take the service down with SIGPIPE. */
static int send_all(int fd, const void *data, size_t size)
{
	const char *bytes = data;

	while (size) {
		ssize_t count = send(fd, bytes, size, MSG_NOSIGNAL);

		if (count < 0 && errno == ENOTSOCK)
			count = write(fd, bytes, size);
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

static const char *command_text(enum aux_install_command command)
{
	switch (command) {
	case AUX_INSTALL_COMMAND_PREFLIGHT:
		return "preflight";
	case AUX_INSTALL_COMMAND_INSTALL:
		return "install";
	case AUX_INSTALL_COMMAND_STATUS:
		return "status";
	case AUX_INSTALL_COMMAND_RESUME:
		return "resume";
	case AUX_INSTALL_COMMAND_ABORT:
		return "abort";
	default:
		return NULL;
	}
}

static int parse_control_request(const char *json,
	struct auxinstall_control_request *request)
{
	const char *command;

	if (!json || !request || !strstr(json, "{\"v\":1,"))
		return EINVAL;
	request->report = strstr(json, "\"op\":\"report\"") != NULL;
	if (strstr(json, "\"op\":\"start\"")) {
		request->report = false;
	} else if (strstr(json, "\"op\":\"cancel\"")) {
		request->report = false;
	} else if (!request->report && !strstr(json, "\"op\":\"status\"")) {
		return EINVAL;
	}
	command = strstr(json, "\"command\":\"");
	if (command) {
		const char *value = command + sizeof("\"command\":\"") - 1;
		const char *end = strchr(value, '\"');
		const char *argv[2];
		char name[16];
		size_t length;

		if (!end || end == value || (size_t)(end - value) >= sizeof(name))
			return EINVAL;
		length = (size_t)(end - value);
		memcpy(name, value, length);
		name[length] = 0;
		argv[0] = name;
		argv[1] = NULL;
		if (aux_install_command_parse(1, argv, &request->command))
			return EINVAL;
	} else if (strstr(json, "\"op\":\"cancel\"")) {
		request->command = (struct aux_install_command_request){
			.command = AUX_INSTALL_COMMAND_ABORT,
		};
	} else {
		request->command = (struct aux_install_command_request){
			.command = AUX_INSTALL_COMMAND_STATUS,
		};
	}
	if (request->command.command == AUX_INSTALL_COMMAND_PREFLIGHT ||
		request->command.command == AUX_INSTALL_COMMAND_INSTALL ||
		request->command.command == AUX_INSTALL_COMMAND_RESUME) {
		if (!strstr(json, "\"manifest\":\"" AUX_INSTALL_MANIFEST_NAME "\""))
			return EINVAL;
		request->command.manifest_name = AUX_INSTALL_MANIFEST_NAME;
		request->command.manifest_name_length = sizeof(AUX_INSTALL_MANIFEST_NAME) - 1;
	}
	return 0;
}

static int send_status_response(int client)
{
	static struct auxinstall_journal journal;
	static char response[AUX_INSTALL_STATUS_MAX];
	static char id[37];
	int error;

	/* A worker may be appending: look at the journal, never repair it. */
	memset(&journal, 0, sizeof(journal));
	error = auxinstall_journal_view(&journal);
	if (error) {
		static const char unavailable[] =
			"{\"v\":1,\"ok\":false,\"error\":\"journal\"}\n";
		(void)send_all(client, unavailable, sizeof(unavailable) - 1);
		return error;
	}
	{
		int length;

		if (journal.sequence)
			strcpy(id, journal.install_id);
		else
			strcpy(id, "00000000-0000-0000-0000-000000000000");
		if (journal.state == AUXINSTALL_TX_ABORTED ||
			journal.state == AUXINSTALL_TX_COMPLETED ||
			journal.state == AUXINSTALL_TX_FAILED)
			length = snprintf(response, sizeof(response),
				"{\"v\":1,\"ok\":true,\"install_id\":\"%s\","
				"\"state\":\"%s\",\"event_seq\":%llu,\"result\":%d}\n",
				id, auxinstall_state_name(journal.state),
				(unsigned long long)journal.sequence, journal.result);
		else
			length = snprintf(response, sizeof(response),
				"{\"v\":1,\"ok\":true,\"install_id\":\"%s\","
				"\"state\":\"%s\",\"event_seq\":%llu,\"result\":null}\n",
				id, auxinstall_state_name(journal.state),
				(unsigned long long)journal.sequence);
		if (length > 0 && (size_t)length < sizeof(response))
			(void)send_all(client, response, (size_t)length);
	}
	auxinstall_journal_close(&journal);
	return 0;
}

static int serve_status_client(int client)
{
	static char request[AUX_INSTALL_STATUS_MAX + 1];
	struct ucred peer;
	int error;

	if (!peer_allowed(client, &peer)) {
		close(client);
		return EACCES;
	}
	error = read_request_line(client, request, sizeof(request));
	if (error) {
		close(client);
		return error;
	}
	error = send_status_response(client);
	close(client);
	return error;
}

static int open_auxfs_key(const char *path)
{
	struct stat info;
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);

	if (fd < 0)
		return -errno;
	if (fstat(fd, &info)) {
		int error = errno;

		close(fd);
		return -error;
	}
	if (!S_ISREG(info.st_mode) || info.st_uid != 0 || (info.st_mode & 0077) ||
		info.st_size != AUX_INSTALL_KEY_SIZE) {
		int error = EACCES;

		close(fd);
		return -error;
	}
	return fd;
}

static void send_mount_error(int client, int error)
{
	char response[96];
	int length = snprintf(response, sizeof(response),
		"{\"v\":1,\"ok\":false,\"error\":%d}\n", error);

	if (length > 0 && (size_t)length < sizeof(response))
		(void)send(client, response, (size_t)length, MSG_NOSIGNAL);
}

static int run_auxfs_relay(int client)
{
	const char *argv[8] = {
		"auxfs", "--mount", AUX_INSTALL_AUXFS_MOUNT, NULL,
	};
	static char *const envp[] = {"PATH=/bin:/usr/bin", NULL};
	int keys[2] = {-1, -1}, pair[2] = {-1, -1};
	pid_t child = -1;
	int pidfd = -1, result;

	keys[0] = open_auxfs_key("/etc/auxinstall-fixture/wrap");
	keys[1] = open_auxfs_key("/etc/auxinstall-fixture/stage");
	if (keys[0] == -ENOENT && keys[1] == -ENOENT) {
		keys[0] = keys[1] = -1;
	} else if (keys[0] < 0 || keys[1] < 0) {
		result = keys[0] < 0 ? -keys[0] : -keys[1];
		send_mount_error(client, result);
		goto done;
	} else {
		argv[3] = "--cek-key-fd";
		argv[4] = "3";
		argv[5] = "--stage2-key-fd";
		argv[6] = "4";
		argv[7] = NULL;
	}
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair)) {
		result = errno;
		send_mount_error(client, result);
		goto done;
	}
	child = fork();
	if (child < 0) {
		result = errno;
		send_mount_error(client, result);
		goto done;
	}
	if (!child) {
		if (client > STDERR_FILENO)
			close(client);
		if (dup2(pair[1], STDIN_FILENO) < 0 || dup2(pair[1], STDOUT_FILENO) < 0 ||
			(keys[0] >= 0 && dup2(keys[0], 3) < 0) ||
			(keys[1] >= 0 && dup2(keys[1], 4) < 0) ||
			(keys[0] >= 0 && fcntl(3, F_SETFD, 0) < 0) ||
			(keys[1] >= 0 && fcntl(4, F_SETFD, 0) < 0))
			_exit(126);
		if (pair[0] > STDERR_FILENO)
			close(pair[0]);
		if (pair[1] > STDERR_FILENO)
			close(pair[1]);
		if (keys[0] > STDERR_FILENO && keys[0] != 3 && keys[0] != 4)
			close(keys[0]);
		if (keys[1] > STDERR_FILENO && keys[1] != 3 && keys[1] != 4)
			close(keys[1]);
		execve("/bin/auxfs", (char *const *)argv, envp);
		_exit(126);
	}
	close(pair[1]);
	pair[1] = -1;
	close(keys[0]);
	close(keys[1]);
	keys[0] = keys[1] = -1;
	pidfd = pidfd_open(child, 0);
	if (pidfd < 0) {
		result = errno;
		send_mount_error(client, result);
		goto done;
	}
	result = auxinstall_mount_proxy_relay_handshake(client);
	if (!result)
		result = auxinstall_relay_copy(client, pair[0], pidfd);
	auxinstall_relay_stop(child, pidfd);
	child = -1;
done:
	if (child > 0)
		auxinstall_relay_stop(child, pidfd);
	if (pidfd >= 0)
		close(pidfd);
	if (pair[0] >= 0)
		close(pair[0]);
	if (pair[1] >= 0)
		close(pair[1]);
	if (keys[0] >= 0)
		close(keys[0]);
	if (keys[1] >= 0)
		close(keys[1]);
	return result;
}

static bool relay_peer_allowed(uid_t uid, gid_t gid)
{
	return uid == AUXINSTALL_SHELL_ID && gid == AUXINSTALL_SHELL_ID;
}

/* Collect every finished child so the counters match what is really running. */
static void reap_children(struct auxinstall_children *children)
{
	for (;;) {
		pid_t pid = waitpid(-1, NULL, WNOHANG);

		if (pid <= 0)
			break;
		if (pid == children->relay)
			children->relay = -1;
		else
			(void)auxinstall_sessions_remove(&children->sessions, pid);
	}
}

static int accept_mount_client(struct auxinstall_mount_proxy *proxy, int listener,
	const struct auxinstall_session_fds *fds,
	const struct auxinstall_mount_ops *ops, struct auxinstall_children *children)
{
	struct ucred peer;
	struct auxinstall_mount_credentials credentials;
	struct auxinstall_mount_ops peer_ops;
	socklen_t peer_size = sizeof(peer);
	int client;

	client = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
	if (client < 0)
		return errno == EINTR ? 0 : errno;
	if (getsockopt(client, SOL_SOCKET, SO_PEERCRED, &peer, &peer_size)) {
		close(client);
		return errno;
	}
	if (relay_peer_allowed(peer.uid, peer.gid)) {
		reap_children(children);
		if (proxy->mounted || proxy->lease_fd >= 0 || children->relay > 0) {
			send_mount_error(client, EBUSY);
			close(client);
			return EBUSY;
		}
		children->relay = fork();
		if (children->relay < 0) {
			int error = errno;

			send_mount_error(client, error);
			close(client);
			children->relay = -1;
			return error;
		}
		if (!children->relay) {
			close_session_fds(fds);
			int error = run_auxfs_relay(client);

			close(client);
			_exit(error ? 1 : 0);
		}
		close(client);
		return 0;
	}
	credentials = (struct auxinstall_mount_credentials){
		.uid = peer.uid,
		.gid = peer.gid,
	};
	peer_ops = *ops;
	peer_ops.context = &credentials;
	return auxinstall_mount_proxy_accept(proxy, client, peer.uid, peer.gid,
		&peer_ops);
}

static __attribute__((noinline)) int execute_request(
	const struct aux_install_command_request *request,
	int output_fd)
{
	struct auxinstall_service *service;
	bool mutating = request->command == AUX_INSTALL_COMMAND_INSTALL ||
		request->command == AUX_INSTALL_COMMAND_RESUME ||
		request->command == AUX_INSTALL_COMMAND_ABORT;
	bool serialized = mutating || request->command == AUX_INSTALL_COMMAND_PREFLIGHT;
	bool no_final = false;
	uint64_t records;
	int error, result, lock_fd;

	service = malloc(sizeof(*service));
	if (!service)
		return AUX_INSTALL_EXIT_INTERNAL;
	auxinstall_service_init(service, output_fd);
	service->command = request->command;
	if (serialized) {
		/* Preflight can provision the floor, so serialize it with transaction writes. */
		error = auxinstall_journal_lock(&lock_fd);
		if (error == EBUSY) {
			(void)send_all(output_fd, AUXINSTALL_BUSY_LINE, sizeof(AUXINSTALL_BUSY_LINE) - 1);
			free(service);
			return AUX_INSTALL_EXIT_BUSY;
		}
		if (!error && mutating)
			error = auxinstall_journal_open(&service->journal);
		else if (!error)
			error = auxinstall_journal_view(&service->journal);
		/* A completed transaction whose floor update was cut short is finished first. */
		if (!error && mutating)
			error = auxinstall_floor_recover(&service->journal);
	} else {
		error = auxinstall_journal_view(&service->journal);
	}
	if (error) {
		auxinstall_emit_result(service, false, AUX_INSTALL_EXIT_TRANSACTION,
			"transaction journal unavailable");
		free(service);
		return AUX_INSTALL_EXIT_TRANSACTION;
	}
	records = service->journal.sequence;
	if (request->command == AUX_INSTALL_COMMAND_RESUME)
		service->resume = true;
	if (service->journal.sequence && (request->command == AUX_INSTALL_COMMAND_STATUS ||
		request->command == AUX_INSTALL_COMMAND_ABORT || service->resume)) {
		if (parse_journal_id(service))
			error = EINVAL;
		else
			service->have_install_id = true;
	}
	if (!error && (request->command == AUX_INSTALL_COMMAND_PREFLIGHT ||
		request->command == AUX_INSTALL_COMMAND_INSTALL || service->resume))
		error = auxinstall_load_manifest(service, request->manifest_name);
	if (!error && request->command == AUX_INSTALL_COMMAND_PREFLIGHT) {
		auxinstall_emit_step(service, AUX_INSTALL_STEP_PREFLIGHT,
			AUX_INSTALL_STEP_RUNNING, 0, false);
		error = auxinstall_preflight(service);
		if (!error) {
			(void)auxinstall_attest(service, AUX_INSTALL_ATTEST_PREFLIGHT, 0);
			auxinstall_emit_step(service, AUX_INSTALL_STEP_PREFLIGHT,
				AUX_INSTALL_STEP_DONE, 0, false);
		}
	} else if (!error && (request->command == AUX_INSTALL_COMMAND_INSTALL ||
		request->command == AUX_INSTALL_COMMAND_RESUME)) {
		error = auxinstall_run(service);
		/* A refusal before anything was recorded is a result, not an interruption. */
		if (error && service->journal.state == AUXINSTALL_TX_INTERRUPTED &&
			service->journal.sequence != records)
			no_final = true;
	} else if (!error && request->command == AUX_INSTALL_COMMAND_STATUS) {
		error = auxinstall_status_command(service);
	} else if (!error && request->command == AUX_INSTALL_COMMAND_ABORT) {
		error = auxinstall_abort(service);
	}
	if (!no_final) {
		result = exit_code_for(error);
		if (service->have_install_id && (request->command == AUX_INSTALL_COMMAND_INSTALL ||
			request->command == AUX_INSTALL_COMMAND_RESUME ||
			request->command == AUX_INSTALL_COMMAND_PREFLIGHT))
			(void)auxinstall_attest(service, AUX_INSTALL_ATTEST_RESULT, result);
		if (request->command == AUX_INSTALL_COMMAND_ABORT && !error)
			result = AUX_INSTALL_EXIT_OK;
		auxinstall_emit_result(service, !result, result,
			error ? "command failed" : NULL);
	} else {
		char message[64];

		snprintf(message, sizeof(message), "transaction interrupted error=%d", error);
		auxinstall_emit_log(service, AUX_INSTALL_LOG_ERROR, message);
		result = AUX_INSTALL_EXIT_IO;
	}
	if (service->device_fd >= 0)
		close(service->device_fd);
	if (service->esp_dir_fd >= 0)
		close(service->esp_dir_fd);
	free(service->manifest_bytes);
	auxinstall_journal_close(&service->journal);
	free(service);
	return result;
}

static int connect_abstract(const char *name)
{
	struct sockaddr_un address = {.sun_family = AF_UNIX};
	size_t length = strlen(name);
	int client;

	if (length + 1 > sizeof(address.sun_path))
		return -EOVERFLOW;
	address.sun_path[0] = 0;
	memcpy(address.sun_path + 1, name, length);
	client = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (client < 0)
		return -errno;
	if (connect(client, (struct sockaddr *)&address,
		(socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + length))) {
		int error = errno;

		close(client);
		return -error;
	}
	return client;
}

static int send_control_trailer(int client, int result)
{
	char trailer[64];
	int length = snprintf(trailer, sizeof(trailer),
		AUXINSTALL_CONTROL_TRAILER_PREFIX "%d}\n", result);

	return length > 0 && (size_t)length < sizeof(trailer) &&
		!send_all(client, trailer, (size_t)length) ? 0 : EIO;
}

/* One client, one process: a stalled peer or a long install blocks nobody else. */
static int serve_control_client(int client)
{
	struct auxinstall_control_request control = {0};
	struct ucred peer;
	static char request[AUX_INSTALL_STATUS_MAX + 1];
	int error, result;

	if (!peer_allowed(client, &peer)) {
		close(client);
		return EACCES;
	}
	error = read_request_line(client, request, sizeof(request));
	if (error || parse_control_request(request, &control)) {
		static const char response[] = "{\"v\":1,\"ok\":false,\"error\":22}\n";

		(void)send_all(client, response, sizeof(response) - 1);
		close(client);
		return EINVAL;
	}
	if (control.report || control.command.command == AUX_INSTALL_COMMAND_STATUS) {
		error = send_status_response(client);
		close(client);
		return error;
	}
	/* Also stops a worker that an earlier service left behind; one that stays is reported busy. */
	if (control.command.command == AUX_INSTALL_COMMAND_ABORT)
		(void)auxinstall_journal_stop_holder(AUXINSTALL_ABORT_TIMEOUT);
	result = execute_request(&control.command, client);
	(void)send_control_trailer(client, result);
	close(client);
	return result;
}

static void spawn_session(const struct auxinstall_session_fds *fds, int client,
	int (*serve)(int client), struct auxinstall_children *children)
{
	pid_t child;
	bool shell;
	int error;

	reap_children(children);
	error = auxinstall_sessions_admit(&children->sessions, client, &shell);
	if (error) {
		/* The refusal fits the empty socket buffer, so it cannot block the service. */
		if (error == EBUSY)
			(void)send(client, AUXINSTALL_BUSY_LINE, sizeof(AUXINSTALL_BUSY_LINE) - 1,
				MSG_NOSIGNAL | MSG_DONTWAIT);
		close(client);
		return;
	}
	child = fork();
	if (child < 0) {
		close(client);
		return;
	}
	if (!child) {
		close_session_fds(fds);
		_exit(serve(client) ? 1 : 0);
	}
	auxinstall_sessions_add(&children->sessions, child, shell);
	close(client);
}

static __attribute__((noinline)) int control_client(
	const struct aux_install_command_request *request)
{
	static char line[AUX_INSTALL_STATUS_MAX];
	const char *name = command_text(request->command);
	int client, length, result = AUX_INSTALL_EXIT_INTERNAL;
	size_t used = 0;

	if (!name)
		return AUX_INSTALL_EXIT_USAGE;
	client = connect_abstract(AUXINSTALL_CONTROL_ENDPOINT);
	if (client < 0)
		return exit_code_for(-client);
	if (request->manifest_name)
		length = snprintf(line, sizeof(line),
			"{\"v\":1,\"op\":\"start\",\"command\":\"%s\","
			"\"manifest\":\"%s\"}\n", name, request->manifest_name);
	else
		length = snprintf(line, sizeof(line),
			"{\"v\":1,\"op\":\"start\",\"command\":\"%s\"}\n", name);
	if (length < 0 || (size_t)length >= sizeof(line) ||
		write(client, line, (size_t)length) != length) {
		close(client);
		return AUX_INSTALL_EXIT_IO;
	}
	for (;;) {
		char byte;
		ssize_t received = read(client, &byte, 1);

		if (received < 0 && errno == EINTR)
			continue;
		if (received <= 0)
			break;
		if (used + 1 >= sizeof(line)) {
			close(client);
			return AUX_INSTALL_EXIT_IO;
		}
		line[used++] = byte;
		if (byte != '\n')
			continue;
		line[used] = 0;
		if (!strncmp(line, AUXINSTALL_CONTROL_TRAILER_PREFIX,
			sizeof(AUXINSTALL_CONTROL_TRAILER_PREFIX) - 1)) {
			if (sscanf(line + sizeof(AUXINSTALL_CONTROL_TRAILER_PREFIX) - 1,
				"%d", &result) != 1)
				result = AUX_INSTALL_EXIT_INTERNAL;
			used = 0;
			break;
		}
		if (write(STDOUT_FILENO, line, used) != (ssize_t)used) {
			close(client);
			return AUX_INSTALL_EXIT_IO;
		}
		used = 0;
	}
	close(client);
	return result;
}

__attribute__((noinline)) int auxinstall_status_daemon(void)
{
	struct auxinstall_mount_proxy mount_proxy;
	struct auxinstall_children children = {.relay = -1};
	struct auxinstall_session_fds session_fds;
	int status_listener, mount_listener, control_listener, error = 0;
	const struct auxinstall_mount_ops *mount_ops = &auxinstall_mount_real_ops;

	/* A client that closes early must not end the service, nor a worker mid-record. */
	(void)signal(SIGPIPE, SIG_IGN);
	/* The trusted metadata mount owns first-install provisioning. */
	error = auxinstall_floor_provision();
	if (error)
		fprintf(stderr,
			"auxinstall: metadata provisioning disabled; "
			"durable version floor unavailable: %s\n",
			strerror(error));
	status_listener = open_abstract_listener(AUXINSTALL_STATUS_ENDPOINT);
	if (status_listener < 0)
		return -status_listener;
	mount_listener = open_abstract_listener(AUXINSTALL_MOUNT_ENDPOINT);
	if (mount_listener < 0) {
		close(status_listener);
		return -mount_listener;
	}
	control_listener = open_abstract_listener(AUXINSTALL_CONTROL_ENDPOINT);
	if (control_listener < 0) {
		close(mount_listener);
		close(status_listener);
		return -control_listener;
	}
	auxinstall_mount_proxy_init(&mount_proxy);
	session_fds = (struct auxinstall_session_fds){
		.listeners = {status_listener, mount_listener, control_listener},
		.proxy = &mount_proxy,
	};
	for (;;) {
		struct pollfd events[4];
		nfds_t count = 3;
		int lease_index = -1;
		int ready;

		reap_children(&children);

		events[0] = (struct pollfd){.fd = status_listener, .events = POLLIN};
		events[1] = (struct pollfd){.fd = mount_listener, .events = POLLIN};
		events[2] = (struct pollfd){.fd = control_listener, .events = POLLIN};
		if (mount_proxy.lease_fd >= 0) {
			lease_index = (int)count;
			events[count++] = (struct pollfd){.fd = mount_proxy.lease_fd,
				.events = POLLIN | POLLHUP | POLLERR | POLLNVAL};
		}
		ready = poll(events, count, -1);
		if (ready < 0) {
			if (errno == EINTR)
				continue;
			error = errno;
			break;
		}
		if (lease_index >= 0 && events[lease_index].revents)
			(void)auxinstall_mount_proxy_poll(&mount_proxy, mount_ops);
		if (events[1].revents & POLLIN)
			(void)accept_mount_client(&mount_proxy, mount_listener,
				&session_fds, mount_ops, &children);
		if (events[2].revents & POLLIN) {
			int client = accept4(control_listener, NULL, NULL, SOCK_CLOEXEC);

			if (client >= 0)
				spawn_session(&session_fds, client, serve_control_client, &children);
			else if (errno != EINTR)
				error = errno;
		}
		if (events[0].revents & POLLIN) {
			int client = accept4(status_listener, NULL, NULL, SOCK_CLOEXEC);

			if (client >= 0)
				spawn_session(&session_fds, client, serve_status_client, &children);
			else if (errno != EINTR)
				error = errno;
		}
	}
	if (children.relay > 0) {
		(void)kill(children.relay, SIGTERM);
		(void)waitpid(children.relay, NULL, 0);
	}
	(void)auxinstall_mount_proxy_close(&mount_proxy, mount_ops);
	close(control_listener);
	close(mount_listener);
	close(status_listener);
	return error ? error : EIO;
}

static int emit_usage_error(void)
{
	struct auxinstall_service *service = malloc(sizeof(*service));

	if (!service)
		return AUX_INSTALL_EXIT_INTERNAL;
	auxinstall_service_init(service, STDOUT_FILENO);
	auxinstall_emit_result(service, false, AUX_INSTALL_EXIT_USAGE,
		"invalid command");
	free(service);
	return AUX_INSTALL_EXIT_USAGE;
}

int main(int argc, char **argv)
{
	struct aux_install_command_request request;
	int error;

	if (argc == 2 && !strcmp(argv[1], "--status-daemon"))
		return exit_code_for(auxinstall_status_daemon());
	error = command_parse(argc, argv, &request);
	if (error)
		return emit_usage_error();
	if (geteuid() != 0)
		return control_client(&request);
	return execute_request(&request, STDOUT_FILENO);
}
