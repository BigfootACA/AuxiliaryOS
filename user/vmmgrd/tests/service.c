// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../bus.h"
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static struct vmmgr_server server;
static unsigned int passed, failed;
static unsigned int resources;
static int owner_error;

static void check(bool ok, const char *name)
{
	if (ok)
		passed++;
	else {
		failed++;
		fprintf(stderr, "vmmgrd service: FAIL: %s\n", name);
	}
}

static int live(void *data, const struct vmmgr_caller *caller)
{
	(void)data;
	(void)caller;
	return owner_error;
}

static int prepare(void *data, const struct vmmgr_vm *vm)
{
	(void)data;
	(void)vm;
	resources++;
	return 0;
}

static int release(void *data, const struct vmmgr_vm *vm)
{
	(void)data;
	(void)vm;
	resources--;
	return 0;
}

static int call(int bus, const char *path, const char *name, ipcbus_value *v)
{
	ipcbus_result result = { .timeout_ms = 3000 };
	int status;

	if (ipcbus_call_method(bus, path, name, v, &result) < 0)
		return -errno;
	status = result.status;
	ipcbus_result_release(bus, &result);
	return status;
}

static void event(int bus, int sub, const ipcbus_message *msg, void *data)
{
	(void)bus;
	(void)sub;
	(void)msg;
	(void)data;
}

static int spoof(int bus, ipcbus_call *request,
		 const ipcbus_message *msg, void *data)
{
	(void)bus;
	(void)request;
	(void)msg;
	(void)data;
	return -EACCES;
}

static void test_client(uid_t uid, const char *path, uint64_t instance)
{
	static const char *const props[] = {
		"Identity", "Status", "Configuration", "Limits", "Usage",
	};
	static const char *const methods[] = { "Start", "Stop", "Destroy" };
	char vm[192], operation[192];
	ipcbus_value *empty = ipcbus_value_map();
	int bus = ipcbus_create();
	bool owner = uid == 1001;

	check(bus >= 0 && empty, "open independent client");
	if (bus < 0 || !empty)
		return;
	snprintf(vm, sizeof(vm), "%s/vms/%llu", path, (unsigned long long)instance);
	snprintf(operation, sizeof(operation), "%s/operations/%llu", path,
		 (unsigned long long)instance);
	for (unsigned int i = 0; i < ARRAY_SIZE(props); i++) {
		ipcbus_result result = {0};
		int rc = ipcbus_read_property(bus, vm, props[i], &result);

		check(owner ? rc == 0 : rc < 0 && errno == EACCES,
		      "each private property enforces uid ACL");
		if (rc == 0)
			ipcbus_result_release(bus, &result);
		int sub = ipcbus_watch_property(bus, vm, props[i], event, NULL);

		check(owner ? sub >= 0 : sub < 0 && errno == EACCES,
		      "each private property watch enforces uid ACL");
		if (sub >= 0)
			ipcbus_close(sub);
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(methods); i++)
		check(call(bus, vm, methods[i], empty) ==
		      (owner ? -ENOTSUP : -EACCES), "each VM control checks uid");
	int sub = ipcbus_subscribe(bus, vm, "Events", event, NULL);

	check(owner ? sub >= 0 : sub < 0 && errno == EACCES,
	      "private VM channel enforces uid ACL");
	if (sub >= 0)
		ipcbus_close(sub);
	check(call(bus, operation, "Cancel", empty) ==
	      (owner ? -ENOTSUP : -EACCES), "private operation cancel checks uid");
	ipcbus_result status = {0};
	int rc = ipcbus_read_property(bus, operation, "Status", &status);

	check(owner ? rc == 0 : rc < 0 && errno == EACCES,
	      "private operation status checks uid");
	if (!rc)
		ipcbus_result_release(bus, &status);
	sub = ipcbus_watch_property(bus, operation, "Status", event, NULL);
	check(owner ? sub >= 0 : sub < 0 && errno == EACCES,
	      "private operation watch checks uid");
	if (sub >= 0)
		ipcbus_close(sub);
	check(ipcbus_write_property(bus, vm, "Status", empty) < 0 &&
	      errno == EACCES, "owning client cannot overwrite service state");
	check(ipcbus_create_method(bus, path, "Spoof", spoof, NULL) < 0 &&
	      errno == EACCES, "client cannot claim the service prefix");
	ipcbus_result limits = {0};
	int64_t reserved = -1;

	rc = ipcbus_call_method(bus, path, "GetLimits", empty, &limits);
	check(rc == 0 && !limits.status &&
	      ipcbus_view_int(ipcbus_view_get(ipcbus_view_get(limits.value,
			     "reserved"), "vms"), &reserved) &&
	      reserved == (owner ? 1 : 0), "GetLimits only reports the caller uid");
	if (!rc)
		ipcbus_result_release(bus, &limits);
	ipcbus_value *page = ipcbus_value_map();
	ipcbus_result listed = {0};

	ipcbus_value_set(page, "cursor", ipcbus_value_null());
	ipcbus_value_set(page, "limit", ipcbus_value_int(64));
	ipcbus_value_set(page, "epoch", ipcbus_value_null());
	ipcbus_value_set(page, "revision", ipcbus_value_null());
	rc = ipcbus_call_method(bus, path, "List", page, &listed);
	check(rc == 0 && !listed.status &&
	      ipcbus_view_count(ipcbus_view_get(listed.value, "items")) ==
	      (owner ? 1 : 0), "List filters private VM rows before returning");
	if (!rc)
		ipcbus_result_release(bus, &listed);
	ipcbus_value_free(page);
	ipcbus_value *find = ipcbus_value_map();

	ipcbus_value_set(find, "request", ipcbus_value_string("foreign-request"));
	check(call(bus, path, "FindRequest", find) == -ENOENT,
	      "FindRequest exposes no foreign request record");
	ipcbus_value_free(find);
	check(call(bus, path, "Create", empty) == -ENOTSUP,
	      "public creation stays gated even in the test-only service");
	ipcbus_value_set(empty, "owner", ipcbus_value_int(1001));
	check(call(bus, path, "Create", empty) == -EINVAL,
	      "Create rejects a payload owner rather than trusting it");
	ipcbus_value_free(empty);
	ipcbus_destroy(bus);
}

static void test_server_child(int writefd, uid_t uid, uint64_t instance)
{
	unsigned int counts[2];

	passed = failed = 0;
	if (setgid(uid) < 0 || setuid(uid) < 0)
		_exit(2);
	if (uid) {
		test_client(uid, server.path, instance);
	} else {
		static const char *const methods[] = { "Start", "Stop", "Destroy" };
		char vm[192];
		int bus = ipcbus_create();
		ipcbus_value *empty = ipcbus_value_map();

		snprintf(vm, sizeof(vm), "%s/vms/%llu", server.path,
			 (unsigned long long)instance);
		for (unsigned int i = 0; i < ARRAY_SIZE(methods); i++)
			check(call(bus, vm, methods[i], empty) == -EACCES,
			      "root public methods still reject a foreign owner");
		check(call(bus, server.path, "Create", empty) == -ENOTSUP,
		      "root cannot enable missing caller lifetime support");
		ipcbus_value_set(empty, "uid", ipcbus_value_int(1001));
		check(call(bus, server.path, "Create", empty) == -EINVAL,
		      "root Create does not accept a uid field");
		ipcbus_value_free(empty);
		ipcbus_destroy(bus);
	}
	counts[0] = passed;
	counts[1] = failed;
	if (write(writefd, counts, sizeof(counts)) != sizeof(counts))
		_exit(3);
	close(writefd);
	_exit(failed ? 1 : 0);
}

static void run_client(uid_t uid, uint64_t instance)
{
	int pipefd[2], status;
	unsigned int counts[2] = {0};
	pid_t pid;

	int rc = pipe(pipefd);

	check(rc == 0, "create child result pipe");
	if (rc < 0)
		return;
	pid = fork();
	check(pid >= 0, "fork credential-isolated caller");
	if (!pid) {
		close(pipefd[0]);
		test_server_child(pipefd[1], uid, instance);
	}
	if (pid < 0) {
		close(pipefd[0]);
		close(pipefd[1]);
		return;
	}
	close(pipefd[1]);
	for (;;) {
		struct pollfd fds[] = {
			{ server.bus, POLLIN, 0 }, { pipefd[0], POLLIN | POLLHUP, 0 },
		};

		if (poll(fds, 2, 10000) <= 0) {
			check(false, "child makes bounded protocol progress");
			kill(pid, SIGKILL);
			break;
		}
		if (fds[0].revents)
			check(ipcbus_poll(server.bus, 0) >= 0, "dispatch client calls");
		if (fds[1].revents) {
			check(read(pipefd[0], counts, sizeof(counts)) == sizeof(counts),
			      "receive exact child results");
			break;
		}
	}
	close(pipefd[0]);
	check(waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
	      !WEXITSTATUS(status), "caller permission assertions pass");
	passed += counts[0];
	failed += counts[1];
}

static void daemon_smoke(void)
{
	int pipefd[2], status;
	pid_t pid;

	if (pipe(pipefd) < 0) {
		check(false, "create daemon startup pipe");
		return;
	}
	pid = fork();
	if (!pid) {
		char fd[24];
		static char *const args[] = { "vmmgrd", NULL };

		close(pipefd[0]);
		snprintf(fd, sizeof(fd), "%d", pipefd[1]);
		if (setenv("ESYSMGR_STARTUP_FD", fd, 1))
			_exit(2);
		execv("/bin/vmmgrd", args);
		_exit(3);
	}
	close(pipefd[1]);
	check(pid > 0, "launch the production daemon");
	if (pid < 0) {
		close(pipefd[0]);
		return;
	}
	struct pollfd ready = { pipefd[0], POLLIN, 0 };
	char answer[3];
	bool started = poll(&ready, 1, 10000) > 0 &&
		read(pipefd[0], answer, sizeof(answer)) == sizeof(answer) &&
		!memcmp(answer, "OK\n", sizeof(answer));

	check(started, "startup acknowledgment follows complete bus registration");
	close(pipefd[0]);
	if (started) {
		int bus = ipcbus_create();
		ipcbus_result result = {0};
		bool usable = true;
		int rc = ipcbus_read_property(bus, VMMGR_PATH, "Info", &result);
		ipcbus_value *empty = ipcbus_value_map();

		check(rc == 0 && ipcbus_view_bool(ipcbus_view_get(result.value,
		      "ready"), &usable) && !usable,
		      "production service advertises that creation is gated");
		if (!rc)
			ipcbus_result_release(bus, &result);
		check(call(bus, VMMGR_PATH, "Create", empty) == -ENOTSUP,
		      "production has no fake backend activation path");
		int64_t reservations = -1;

		rc = ipcbus_call_method(bus, VMMGR_PATH, "GetLimits", empty, &result);
		check(!rc && !result.status &&
		      ipcbus_view_int(ipcbus_view_get(ipcbus_view_get(result.value,
			     "reserved"), "vms"), &reservations) && !reservations,
		      "gated production Create leaves no reservations");
		if (!rc)
			ipcbus_result_release(bus, &result);
		ipcbus_value_free(empty);
		ipcbus_destroy(bus);
	}
	kill(pid, started ? SIGTERM : SIGKILL);
	check(waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
	      !WEXITSTATUS(status), "production daemon handles orderly stop");
}

static void publication_failure(const struct vmmgr_caller *who,
				const struct vmmgr_request *req)
{
	char path[192];
	uint64_t instance;
	unsigned int count;
	uint64_t ids[VMMGR_MAX_VMS], revision;
	ipcbus_result result = {0};

	snprintf(path, sizeof(path), "%s/vms/%llu", server.path,
		 (unsigned long long)(server.manager.next_instance + 1));
	int collision = ipcbus_create_property(server.bus, path, "Configuration",
				       IPCBUS_PROP_READONLY, NULL, NULL, NULL);

	check(collision >= 0, "inject an actual private-object name collision");
	check(vmmgr_create(&server.manager, who, req, &instance) != 0 &&
	      !instance && !resources,
	      "partial bus publication rolls back backend ownership");
	vmmgr_list(&server.manager, who->uid, ids, &count, &revision);
	check(!count, "failed publication does not enter the private collection");
	check(ipcbus_read_property(server.bus, path, "Identity", &result) < 0 &&
	      errno == ENOENT, "rollback removes earlier private members");
	if (collision >= 0)
		ipcbus_close(collision);
}

static unsigned int retained_bindings(struct vmmgr_server *server, uid_t uid)
{
	unsigned int count = 0;

	for (unsigned int i = 0; i < VMMGR_HISTORY; i++)
		if (server->bindings[i].instance &&
		    server->bindings[i].uid == uid &&
		    server->bindings[i].destroyed)
			count++;
	return count;
}

static void binding_uid_cap(void)
{
	static struct vmmgr_server bounded;
	struct vmmgr_hooks hooks = {
		.contained = true, .peer_live = live,
		.prepare = prepare, .release = release, .data = &bounded,
	};
	struct vmmgr_caller owner = {
		.uid = 1001, .process = 7001, .connection = 7002,
		.initial_userns = true,
	};
	struct vmmgr_caller other = {
		.uid = 1002, .process = 7003, .connection = 7004,
		.initial_userns = true,
	};
	static struct vmmgr_request req = {
		.name = "retained", .ram = 2 * VMMGR_MIB,
		.memory = 68 * VMMGR_MIB, .cpus = 1,
		.pids = 32, .quota_us = 100000,
	};
	unsigned int before = resources;
	char service[128];
	uint64_t instance = 0;
	bool filled = true;

	snprintf(service, sizeof(service), "%s/bindings/%d", server.path, getpid());
	check(!vmmgr_server_open(&bounded, service, &hooks),
	      "publish manager for retained binding cap test");
	if (bounded.bus < 0)
		return;
	bounded.runtime = true;
	bounded.manager.allowed[1] = owner.uid;
	bounded.manager.allowed[2] = other.uid;
	bounded.manager.allowed_count = 3;
	for (unsigned int i = 0; i < VMMGR_HISTORY_PER_UID; i++) {
		int error = vmmgr_create(&bounded.manager, &owner, &req, &instance);

		if (!error)
			error = vmmgr_destroy(&bounded.manager, owner.uid,
					      bounded.manager.epoch, instance);
		if (error || !instance) {
			filled = false;
			break;
		}
	}
	check(filled && retained_bindings(&bounded, owner.uid) ==
		      VMMGR_HISTORY_PER_UID && resources == before,
	      "fill one uid's retained binding budget");
	instance = 0;
	int error = vmmgr_create(&bounded.manager, &owner, &req, &instance);

	check(error == ENOSPC && !instance && resources == before,
	      "one uid cannot exceed its retained binding budget");
	if (!error && instance)
		(void)vmmgr_destroy(&bounded.manager, owner.uid,
				    bounded.manager.epoch, instance);
	instance = 0;
	error = vmmgr_create(&bounded.manager, &other, &req, &instance);
	check(!error && instance && retained_bindings(&bounded, other.uid) == 0,
	      "a full uid binding history does not block another uid");
	if (!error && instance)
		(void)vmmgr_destroy(&bounded.manager, other.uid,
				    bounded.manager.epoch, instance);
	check(!vmmgr_server_close(&bounded),
	      "close retained binding cap manager");
}

int main(void)
{
	struct vmmgr_hooks hooks = {
		.contained = true, .peer_live = live,
		.prepare = prepare, .release = release,
	};
	struct vmmgr_caller who = {
		.uid = 1001, .process = 100, .connection = 200,
		.initial_userns = true,
	};
	static struct vmmgr_request req = {
		.name = "private", .ram = 2 * VMMGR_MIB,
		.memory = 68 * VMMGR_MIB, .cpus = 1,
		.pids = 32, .quota_us = 100000,
	};
	char path[128];
	uint64_t instance;

	snprintf(path, sizeof(path), "/test/vmmgrd/%d", getpid());
	check(!vmmgr_server_open(&server, path, &hooks), "publish test-only service");
	if (failed)
		goto done;
	server.manager.allowed[1] = 1001;
	server.manager.allowed[2] = 1002;
	server.manager.allowed_count = 3;
	check(!vmmgr_create(&server.manager, &who, &req, &instance),
	      "prepare private objects using test-only backend");
	if (!instance)
		goto close;
	struct vmmgr_vm *before = malloc(sizeof(*before));
	struct vmmgr_vm *after = malloc(sizeof(*after));

	check(before && after, "allocate lifecycle snapshots");
	if (before && after) {
		vmmgr_get(&server.manager, who.uid, server.manager.epoch,
			   instance, before);
		owner_error = EAGAIN;
		check(vmmgr_transition(&server, who.uid, server.manager.epoch,
			instance, true, before->revision, 100) == EAGAIN,
		      "Start reports unknown owner as retryable");
		check(vmmgr_transition(&server, who.uid, server.manager.epoch,
			instance, false, 0, 100) == EAGAIN,
		      "Stop reports unknown owner as retryable");
		vmmgr_get(&server.manager, who.uid, server.manager.epoch,
			   instance, after);
		check(!memcmp(before, after, sizeof(*before)) && resources == 1,
		      "unknown Start and Stop preserve state, revision and resources");
		owner_error = 0;
	}
	free(before);
	free(after);
	run_client(1001, instance);
	run_client(1002, instance);
	run_client(0, instance);
	check(!vmmgr_revoke(&server.manager, who.process, 0) && !resources,
	      "common teardown drops private objects and fake resources");
	binding_uid_cap();
	publication_failure(&who, &req);
	static char *const tests[] = {
		"/bin/ipcbus-death-selftest",
#ifdef CONFIG_SELFTEST
		"/bin/vmmgrd-owner-selftest",
#endif
	};

	for (unsigned int i = 0; i < ARRAY_SIZE(tests); i++) {
		pid_t child = fork();
		int status;

		if (!child) {
			char *const args[] = { tests[i], NULL };

			execv(tests[i], args);
			_exit(127);
		}
		check(child > 0 && waitpid(child, &status, 0) == child &&
		      WIFEXITED(status) && !WEXITSTATUS(status),
		      "owner lookup failure and recovery tests pass");
	}
	daemon_smoke();
close:
	check(!vmmgr_server_close(&server), "close service bus");
done:
	printf("vmmgrd service: %u passed, %u failed\n", passed, failed);
	return failed ? 1 : 0;
}
