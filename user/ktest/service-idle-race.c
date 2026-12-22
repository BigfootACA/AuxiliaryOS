#include <errno.h>
#include <fcntl.h>
#include <ipcbus.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/capability.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "../esysmgr/lease-auth.c"

#define MGR "/system/esysmgr"
#define UNIT "test-service-idle"
#define SERVICE "/apps/test-service-idle"
#define FAILED_SERVICE "/apps/test-service-idle-fail"
#define DEPENDENT "test-service-idle-dependent"

static unsigned checks, failures, running;
static uint64_t dead_owner, watched_owner;
static bool wait_status(int bus, const char *want, unsigned timeout);

static void check(bool ok, const char *what)
{
	checks++;
	printf("ff-service-idle-race: %s: %s\n", ok ? "ok" : "FAIL", what);
	if (!ok)
		failures++;
}

static void lease_role_policy_test(void)
{
	static const struct {
		uint8_t role;
		const char *name;
	} roles[] = {
		{AUX_ROLE_NONE, "ordinary"},
		{AUX_ROLE_SERVICE, "service"},
		{AUX_ROLE_ACCESSIBILITY, "accessibility"},
		{AUX_ROLE_MANAGER, "manager"},
		{AUX_ROLE_ADMIN, "admin"},
	};
	for (size_t index = 0; index < sizeof(roles) / sizeof(*roles); index++) {
		ipcbus_message msg = {.uid = 1000, .role = roles[index].role};
		check(service_lease_role_default_allowed(&msg) ==
		      (roles[index].role == AUX_ROLE_SERVICE),
		      roles[index].role == AUX_ROLE_SERVICE ?
		      "the service role has the default lease grant" :
		      !strcmp(roles[index].name, "ordinary") ?
		      "ordinary users need an explicit lease grant" :
		      !strcmp(roles[index].name, "accessibility") ?
		      "accessibility needs an explicit lease grant" :
		      !strcmp(roles[index].name, "manager") ?
		      "manager needs an explicit lease grant" :
		      "admin needs an explicit lease grant");
	}
	for (uint8_t role = AUX_ROLE_NONE; role <= AUX_ROLE_ACCESSIBILITY; role++) {
		ipcbus_message msg = {.uid = 0, .role = role};
		check(service_lease_role_default_allowed(&msg),
		      "root retains the default lease grant for every role");
	}
}

static void lease_quota_policy_test(void)
{
	check(!service_lease_quota_reached(255, 0, 223, 0),
	      "the last slot below the 256 global lease cap remains available");
	check(service_lease_quota_reached(256, 0, 223, 0),
	      "the 256 global lease cap rejects one more lease");
	check(!service_lease_quota_reached(223, 0, 223, 1000),
	      "the last non-root slot below the 224 lease cap remains available");
	check(service_lease_quota_reached(224, 0, 224, 1000),
	      "the 224 non-root lease cap rejects one more lease");
	check(!service_lease_quota_reached(31, 31, 31, 0) &&
	      service_lease_quota_reached(32, 32, 32, 0),
	      "a UID can reach 32 leases but cannot exceed its per-UID cap");
}

static uint64_t now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static void sleep_ms(unsigned ms)
{
	struct timespec delay = {
		.tv_sec = ms / 1000,
		.tv_nsec = (long)(ms % 1000) * 1000000,
	};
	while (nanosleep(&delay, &delay) < 0 && errno == EINTR)
		continue;
}

static int grant_client_policy(int bus)
{
	static const gid_t group = 65533;
	if (setgroups(1, &group) < 0)
		return -errno;
	return ipcbus_set_policy(bus, "/tests", 0, (int64_t)group) < 0 ? -errno : 0;
}

static bool pid1_context_switches(uint64_t *count)
{
	char text[4096], *line;
	ssize_t size;
	int fd = open("/proc/1/status", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	size = read(fd, text, sizeof(text) - 1);
	close(fd);
	if (size <= 0)
		return false;
	text[size] = 0;
	for (line = text; line && *line; ) {
		char *end = strchr(line, '\n');
		if (!strncmp(line, "AuxCtxSwitches:", 15)) {
			char *value = line + 15;
			while (*value == ' ' || *value == '\t')
				value++;
			*count = strtoull(value, NULL, 10);
			return true;
		}
		if (!end)
			break;
		line = end + 1;
	}
	return false;
}

static bool pid1_has_periodic_switches(unsigned duration_ms,unsigned period_ms,
	unsigned tolerance_ms,unsigned minimum)
{
	uint64_t previous,last_change=now_ms(),deadline=last_change+duration_ms;
	unsigned matches=0;
	/* Ignore unrelated wakes; detect repeated idle-deadline callbacks. */
	if(!pid1_context_switches(&previous))return true;
	while(now_ms()<deadline){
		uint64_t current,now;
		sleep_ms(20);
		if(!pid1_context_switches(&current))return true;
		if(current==previous)continue;
		now=now_ms();
		if(now-last_change>=period_ms-tolerance_ms&&
		   now-last_change<=period_ms+tolerance_ms)matches++;
		last_change=now;
		previous=current;
	}
	printf("ff-service-idle-race: PID 1 observed %u %u-ms wake intervals\n",
		matches,period_ms);
	return matches>=minimum;
}

static int32_t alive(int bus, ipcbus_call *call, const ipcbus_message *msg, void *data)
{
	(void)bus;
	(void)call;
	(void)msg;
	(void)data;
	return 0;
}

static int call(int bus, const char *method, const char *name, int64_t *lease)
{
	ipcbus_value *args = ipcbus_value_map();
	ipcbus_result reply = {0};
	int status;
	if (!args)
		return -ENOMEM;
	ipcbus_value_set(args, "path", ipcbus_value_string(name));
	if (lease && !strcmp(method, "ReleaseLease"))
		ipcbus_value_set(args, "lease", ipcbus_value_int(*lease));
	status = ipcbus_call_method(bus, MGR, method, args, &reply);
	if (status < 0)
		status = -errno;
	else {
		status = reply.status;
		if (!status && lease && !strcmp(method, "AcquireLease") &&
		    !ipcbus_view_int(ipcbus_view_get(reply.value, "lease"), lease))
			status = -EPROTO;
	}
	ipcbus_result_release(bus, &reply);
	ipcbus_value_free(args);
	return status;
}

static int release_all(int bus)
{
	ipcbus_value *args = ipcbus_value_map();
	ipcbus_result reply = {0};
	int status;
	if (!args)
		return -ENOMEM;
	status = ipcbus_call_method(bus, MGR, "ReleaseLeases", args, &reply);
	status = status < 0 ? -errno : reply.status;
	ipcbus_result_release(bus, &reply);
	ipcbus_value_free(args);
	return status;
}

static int watch_client(int bus, const char *path)
{
	ipcbus_value *args = ipcbus_value_map();
	ipcbus_result reply = {0};
	int status;
	if (!args)
		return -ENOMEM;
	ipcbus_value_set(args, "path", ipcbus_value_string(path));
	ipcbus_value_set(args, "member", ipcbus_value_string("Alive"));
	ipcbus_value_set(args, "ownerEpoch", ipcbus_value_int((int64_t)ipcbus_bus_id(bus)));
	status = ipcbus_call_method(bus, MGR, "WatchLeaseClient", args, &reply);
	if (status < 0)
		status = -errno;
	else
		status = reply.status;
	ipcbus_result_release(bus, &reply);
	ipcbus_value_free(args);
	return status;
}

static int bound_unit(int bus, const char *method)
{
	ipcbus_value *args = ipcbus_value_map();
	ipcbus_result reply = {0};
	int status;
	if (!args)
		return -ENOMEM;
	ipcbus_value_set(args, "name", ipcbus_value_string("test-client-death"));
	status = ipcbus_call_method(bus, MGR, method, args, &reply);
	status = status < 0 ? -errno : reply.status;
	ipcbus_result_release(bus, &reply);
	ipcbus_value_free(args);
	return status;
}

static int job_named(int bus, const char *method, const char *name)
{
	ipcbus_value *args = ipcbus_value_map();
	ipcbus_result reply = {0};
	int status;
	if (!args)
		return -ENOMEM;
	ipcbus_value_set(args, "name", ipcbus_value_string(name));
	status = ipcbus_call_method(bus, MGR, method, args, &reply);
	status = status < 0 ? -errno : reply.status;
	ipcbus_result_release(bus, &reply);
	ipcbus_value_free(args);
	return status;
}

static int job_unit(int bus, const char *method)
{
	return job_named(bus, method, UNIT);
}

static void unit_event(int bus, int sub, const ipcbus_message *msg, void *data)
{
	const char *name = ipcbus_view_string(ipcbus_view_get(msg->value, "name"), NULL);
	const char *status = ipcbus_view_string(ipcbus_view_get(msg->value, "status"), NULL);
	(void)bus;
	(void)sub;
	(void)data;
	if (name && status && !strcmp(name, UNIT) && !strcmp(status, "running"))
		running++;
}

static void death_event(int bus, int sub, const ipcbus_message *msg, void *data)
{
	int64_t owner;
	(void)bus;
	(void)sub;
	(void)data;
	if (ipcbus_view_int(ipcbus_view_get(msg->value, "bus"), &owner) &&
	    (uint64_t)owner == watched_owner)
		dead_owner = (uint64_t)owner;
}

struct quota_result {
	int setup, watch_limit, lease_limit, recovery_watch, recovery_lease;
	uint64_t owner;
	int64_t lease;
};

static void quota_client(int output, int input)
{
	struct quota_result result = {.setup = -1};
	int buses[5] = {-1, -1, -1, -1, -1};
	char path[64], signal;
	int64_t lease = 0;
	if (setgid(1000) || setuid(1000))
		goto report;
	for (int index = 0; index < 5; index++) {
		snprintf(path, sizeof(path), "/tests/lease-quota-%d", index);
		buses[index] = ipcbus_create();
		if (buses[index] < 0 ||
		    ipcbus_create_method(buses[index], path, "Alive", alive, NULL) < 0)
			goto report;
		ipcbus_set_timeout(buses[index], 5000);
		if (index < 2 && watch_client(buses[index], path))
			goto report;
	}
	result.watch_limit = watch_client(buses[2], "/tests/lease-quota-2");
	for (int index = 0; index < 32; index++) {
		if (call(buses[0], "AcquireLease", SERVICE, &lease))
			goto report;
		if (!index)
			result.lease = lease;
	}
	result.lease_limit = call(buses[1], "AcquireLease", SERVICE, &lease);
	result.owner = ipcbus_bus_id(buses[0]);
	result.setup = 0;
report:
	(void)write(output, &result, sizeof(result));
	if (!result.setup && read(input, &signal, 1) == 1) {
		ipcbus_destroy(buses[0]);
		buses[0] = -1;
		(void)write(output, &signal, 1);
		if (read(input, &signal, 1) == 1) {
			result.recovery_watch = watch_client(buses[1], "/tests/lease-quota-1");
			result.recovery_lease = call(buses[1], "AcquireLease", SERVICE, &lease);
			(void)write(output, &result, sizeof(result));
		}
	}
	for (int index = 0; index < 5; index++)
		if (buses[index] >= 0)
			ipcbus_destroy(buses[index]);
	_exit(0);
}

static void quota_test(int observer)
{
	struct quota_result result = {0};
	int output[2], input[2], other_result[2], status, sub, root_bus;
	char signal = 'x';
	pid_t child, other;
	uint64_t deadline;
	if (pipe(output) || pipe(input) || pipe(other_result)) {
		check(false, "create quota client pipes");
		return;
	}
	sub = ipcbus_subscribe(observer, MGR, "ClientDeath", death_event, NULL);
	child = fork();
	if (!child) {
		close(output[0]);
		close(input[1]);
		quota_client(output[1], input[0]);
	}
	close(output[1]);
	close(input[0]);
	if (child < 0 || sub < 0 || read(output[0], &result, sizeof(result)) != sizeof(result) ||
	    result.setup) {
		check(false, "prepare the unprivileged quota client");
		goto out;
	}
	check(result.watch_limit == -ENOSPC, "one UID cannot exceed its client watch limit");
	check(result.lease_limit == -ENOSPC, "lease quota spans connections of one uid");
	root_bus = ipcbus_create();
	check(root_bus >= 0 &&
		  ipcbus_create_method(root_bus, "/tests/lease-quota-root", "Alive", alive, NULL) >= 0 &&
		  watch_client(root_bus, "/tests/lease-quota-root") == 0,
	      "root can register a watch when another uid reaches its limit");
	if (root_bus >= 0)
		ipcbus_destroy(root_bus);
	other = fork();
	if (!other) {
		int answers[3] = {-1, -1, -1};
		int bus = -1;
		int64_t lease = result.lease;
		close(other_result[0]);
		if (!setgid(1001) && !setuid(1001))
			bus = ipcbus_create();
		if (bus >= 0 &&
		    ipcbus_create_method(bus, "/tests/lease-quota-other", "Alive", alive, NULL) >= 0) {
			ipcbus_set_timeout(bus, 5000);
			answers[0] = watch_client(bus, "/tests/lease-quota-other");
			answers[1] = call(bus, "ReleaseLease", SERVICE, &lease);
			answers[2] = call(bus, "AcquireLease", SERVICE, &lease);
		}
		(void)write(other_result[1], answers, sizeof(answers));
		if (bus >= 0)
			ipcbus_destroy(bus);
		_exit(0);
	}
	if (other > 0) {
		int answers[3] = {-1, -1, -1};
		check(read(other_result[0], answers, sizeof(answers)) == sizeof(answers) &&
			  answers[0] == 0 && answers[2] == 0,
		      "another uid can watch and acquire after the quota is full");
		check(answers[1] == -ENOENT, "a different uid cannot release another lease");
		(void)waitpid(other, &status, 0);
	} else
		check(false, "fork another uid");
	dead_owner = 0;
	watched_owner = result.owner;
	(void)write(input[1], &signal, 1);
	check(read(output[0], &signal, 1) == 1, "disconnect the quota owner");
	deadline = now_ms() + 5000;
	while (dead_owner != result.owner && now_ms() < deadline)
		(void)ipcbus_poll(observer, 20);
	check(dead_owner == result.owner, "observe quota owner disconnect");
	(void)write(input[1], &signal, 1);
	check(read(output[0], &result, sizeof(result)) == sizeof(result) &&
		      result.recovery_watch == 0 && result.recovery_lease == 0,
	      "disconnect returns lease quota and failed acquisition releases its watch");
out:
	close(input[1]);
	if (child > 0)
		(void)waitpid(child, &status, 0);
	if (sub >= 0)
		ipcbus_close(sub);
	close(output[0]);
	close(other_result[0]);
	close(other_result[1]);
}

struct lease_access_result {
	int watch, acquire, release;
};

static void lease_access_client(int output, uid_t uid, gid_t gid, int capability,
	const char *path)
{
	struct lease_access_result result = {.watch = -EIO, .acquire = -EIO, .release = -EIO};
	struct __user_cap_header_struct header = {
		.version = _LINUX_CAPABILITY_VERSION_3,
	};
	struct __user_cap_data_struct caps[2] = {{0}};
	int bus = -1;
	int64_t lease = 0;
	if ((gid != (gid_t)-1 && setgid(gid)) ||
	    (capability >= 0 && prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0)) || setuid(uid))
		goto report;
	if (capability >= 0) {
		caps[(unsigned)capability / 32].effective = 1U << ((unsigned)capability % 32);
		caps[(unsigned)capability / 32].permitted = 1U << ((unsigned)capability % 32);
		if (capset(&header, caps))
			goto report;
	}
	bus = ipcbus_create();
	if (bus < 0 || ipcbus_create_method(bus, "/tests/lease-auth", "Alive", alive, NULL) < 0)
		goto report;
	result.watch = watch_client(bus, "/tests/lease-auth");
	if (!result.watch) {
		result.acquire = call(bus, "AcquireLease", path, &lease);
		if (!result.acquire)
			result.release = call(bus, "ReleaseLease", path, &lease);
	}
report:
	(void)write(output, &result, sizeof(result));
	if (bus >= 0)
		ipcbus_destroy(bus);
	_exit(0);
}

static struct lease_access_result lease_access_probe(uid_t uid, gid_t gid, int capability,
	const char *path)
{
	struct lease_access_result result = {.watch = -EIO, .acquire = -EIO, .release = -EIO};
	int output[2], status;
	pid_t child;
	if (pipe(output) < 0)
		return result;
	child = fork();
	if (!child) {
		close(output[0]);
		lease_access_client(output[1], uid, gid, capability, path);
	}
	close(output[1]);
	if (child > 0) {
		(void)read(output[0], &result, sizeof(result));
		(void)waitpid(child, &status, 0);
	}
	close(output[0]);
	return result;
}

static void lease_allow_test(void)
{
	struct lease_access_result group = lease_access_probe(1008, 2000, -1,
		"/apps/test-lease-group");
	struct lease_access_result capability = lease_access_probe(1009, (gid_t)-1,
		CAP_NET_BIND_SERVICE, "/apps/test-lease-capability");
	struct lease_access_result denied_group = lease_access_probe(1010, (gid_t)-1, -1,
		"/apps/test-lease-group");
	struct lease_access_result denied_capability = lease_access_probe(1010, (gid_t)-1, -1,
		"/apps/test-lease-capability");
	check(!group.watch && !group.acquire && !group.release,
	      "lease-allow groups authorizes watch, acquire and release");
	check(!capability.watch && !capability.acquire && !capability.release,
	      "lease-allow capabilities authorizes watch, acquire and release");
	check(denied_group.watch == -EACCES,
	      "a caller outside a group lease-allow rule cannot register a watch");
	check(denied_capability.watch == -EACCES,
	      "a caller without the named capability cannot register a watch");
}

struct bulk_lease_result {
	int setup;
};

static void bulk_lease_holder(int output, int input, uid_t uid)
{
	struct bulk_lease_result result = {.setup = -1};
	char signal, path[64];
	int bus = -1;
	int64_t lease = 0;
	if (setgid(uid) || setuid(uid))
		goto report;
	bus = ipcbus_create();
	snprintf(path, sizeof(path), "/tests/lease-bulk-%u", uid);
	if (bus < 0 || ipcbus_create_method(bus, path, "Alive", alive, NULL) < 0 ||
	    watch_client(bus, path))
		goto report;
	for (int index = 0; index < 32; index++)
		if (call(bus, "AcquireLease", SERVICE, &lease))
			goto report;
	result.setup = 0;
report:
	(void)write(output, &result, sizeof(result));
	if (!result.setup)
		(void)read(input, &signal, 1);
	if (bus >= 0)
		ipcbus_destroy(bus);
	_exit(0);
}

static void lease_boundary_test(int observer)
{
	int holder_output[7][2], holder_input[7][2];
	pid_t holders[7] = {-1, -1, -1, -1, -1, -1, -1};
	struct bulk_lease_result result = {.setup = -1};
	struct lease_access_result probe;
	int root = -1, status;
	char signal = 'x';
	bool ready = true, root_ready = true;
	int64_t lease = 0;
	for (int index = 0; index < 7; index++) {
		holder_output[index][0] = holder_output[index][1] = -1;
		holder_input[index][0] = holder_input[index][1] = -1;
	}
	for (int index = 0; index < 7; index++) {
		if (pipe(holder_output[index]) < 0 || pipe(holder_input[index]) < 0) {
			ready = false;
			break;
		}
		holders[index] = fork();
		if (!holders[index]) {
			close(holder_output[index][0]);
			close(holder_input[index][1]);
			bulk_lease_holder(holder_output[index][1], holder_input[index][0], 1000 + index);
		}
		if (holders[index] < 0) {
			ready = false;
			break;
		}
		close(holder_output[index][1]);
		holder_output[index][1] = -1;
		close(holder_input[index][0]);
		holder_input[index][0] = -1;
		if (read(holder_output[index][0], &result, sizeof(result)) != sizeof(result) || result.setup)
			ready = false;
	}
	check(ready, "seven authorized UIDs hold 224 leases on one service");
	probe = lease_access_probe(1007, (gid_t)-1, -1, SERVICE);
	check(ready && !probe.watch && probe.acquire == -ENOSPC,
	      "the 224 non-root lease cap rejects an eighth authorized UID");
	root = ipcbus_create();
	if (root < 0 || ipcbus_create_method(root, "/tests/lease-boundary-root", "Alive", alive, NULL) < 0 ||
	    watch_client(root, "/tests/lease-boundary-root"))
		root_ready = false;
	for (int index = 0; index < 32 && root_ready; index++)
		if (call(root, "AcquireLease", SERVICE, &lease))
			root_ready = false;
	check(ready && root_ready, "root can use the 32 slots reserved by the non-root lease cap");
	check(root >= 0 && call(root, "AcquireLease", SERVICE, &lease) == -ENOSPC,
	      "the 256 total lease cap rejects one more root lease");
	if (root >= 0)
		ipcbus_destroy(root);
	for (int index = 0; index < 7; index++) {
		if (holders[index] > 0) {
			(void)write(holder_input[index][1], &signal, 1);
			(void)waitpid(holders[index], &status, 0);
		}
		for (int side = 0; side < 2; side++) {
			if (holder_output[index][side] >= 0)
				close(holder_output[index][side]);
			if (holder_input[index][side] >= 0)
				close(holder_input[index][side]);
		}
	}
	(void)wait_status(observer, "stopped", 5000);
}

static void abandoned_watch_holder(int output, int input, uid_t uid)
{
	int buses[2] = {-1, -1}, result = 0;
	char path[80], signal;
	if (setgid(uid) < 0 || setuid(uid) < 0)
		result = -errno;
	for (int i = 0; i < 2 && !result; i++) {
		snprintf(path, sizeof(path), "/tests/abandoned-holder-%u-%d", uid, i);
		buses[i] = ipcbus_create();
		if (buses[i] < 0 || ipcbus_create_method(buses[i], path, "Alive", alive, NULL) < 0)
			result = -EIO;
		else
			result = watch_client(buses[i], path);
	}
	(void)write(output, &result, sizeof(result));
	(void)read(input, &signal, 1);
	for (int i = 0; i < 2; i++)
		if (buses[i] >= 0)
			ipcbus_destroy(buses[i]);
	_exit(0);
}

static void abandoned_watch_probe(int output, uid_t uid, bool retry_after_expiry)
{
	int bus = -1, result = -EIO;
	if (!setgid(uid) && !setuid(uid))
		bus = ipcbus_create();
	if (bus >= 0 &&
	    ipcbus_create_method(bus, "/tests/abandoned-watch-probe", "Alive", alive, NULL) >= 0)
		result = watch_client(bus, "/tests/abandoned-watch-probe");
	(void)write(output, &result, sizeof(result));
	if (retry_after_expiry) {
		sleep(11);
		result = bus >= 0 ? watch_client(bus, "/tests/abandoned-watch-probe") : -EIO;
		(void)write(output, &result, sizeof(result));
	}
	if (bus >= 0)
		ipcbus_destroy(bus);
	_exit(0);
}

static void abandoned_watch_test(void)
{
	int holder_output[6][2] = {{-1, -1}, {-1, -1}, {-1, -1},
				     {-1, -1}, {-1, -1}, {-1, -1}};
	int holder_input[6][2] = {{-1, -1}, {-1, -1}, {-1, -1},
				    {-1, -1}, {-1, -1}, {-1, -1}};
	int attacker_output[6][2] = {{-1, -1}, {-1, -1}, {-1, -1},
					       {-1, -1}, {-1, -1}, {-1, -1}};
	int attacker_input[6][2] = {{-1, -1}, {-1, -1}, {-1, -1},
					      {-1, -1}, {-1, -1}, {-1, -1}};
	int root_buses[4] = {-1, -1, -1, -1}, probe[2] = {-1, -1};
	int holder_result[6] = {-1, -1, -1, -1, -1, -1}, first = -1, expired = -1, status;
	int attacker_result[6] = {-1, -1, -1, -1, -1, -1};
	pid_t holders[6] = {-1, -1, -1, -1, -1, -1};
	pid_t attackers[6] = {-1, -1, -1, -1, -1, -1}, child = -1;
	char path[80], signal = 'x';
	bool attackers_denied = true, nonroot_full = true, root_full = true;
	for (int i = 0; i < 6; i++) {
		if (pipe(attacker_output[i]) < 0 || pipe(attacker_input[i]) < 0) {
			attackers_denied = false;
			break;
		}
		attackers[i] = fork();
		if (!attackers[i]) {
			close(attacker_output[i][0]);
			close(attacker_input[i][1]);
			abandoned_watch_holder(attacker_output[i][1], attacker_input[i][0], 1100 + i);
		}
		if (attackers[i] < 0) {
			attackers_denied = false;
			break;
		}
		close(attacker_output[i][1]);
		attacker_output[i][1] = -1;
		close(attacker_input[i][0]);
		attacker_input[i][0] = -1;
		if (read(attacker_output[i][0], &attacker_result[i], sizeof(attacker_result[i])) !=
		    sizeof(attacker_result[i]) || !attacker_result[i])
			attackers_denied = false;
	}
	check(attackers_denied, "six unauthorized UIDs cannot occupy the non-root watch pool");
	for (int i = 0; i < 6; i++) {
		if (pipe(holder_output[i]) < 0) {
			nonroot_full = false;
			break;
		}
		if (pipe(holder_input[i]) < 0) {
			close(holder_output[i][0]);
			close(holder_output[i][1]);
			holder_output[i][0] = holder_output[i][1] = -1;
			nonroot_full = false;
			break;
		}
		holders[i] = fork();
		if (!holders[i]) {
			close(holder_output[i][0]);
			close(holder_input[i][1]);
			abandoned_watch_holder(holder_output[i][1], holder_input[i][0], 1000 + i);
		}
		if (holders[i] < 0) {
			nonroot_full = false;
			break;
		}
		close(holder_output[i][1]);
		holder_output[i][1] = -1;
		close(holder_input[i][0]);
		holder_input[i][0] = -1;
		if (read(holder_output[i][0], &holder_result[i], sizeof(holder_result[i])) !=
		    sizeof(holder_result[i]) || holder_result[i])
			nonroot_full = false;
	}
	check(nonroot_full, "six UIDs fill all twelve non-root watch slots");
	if (!nonroot_full || pipe(probe) < 0) {
		check(false, "prepare lease-authorized watch limit probe");
		goto out;
	}
	child = fork();
	if (!child) {
		close(probe[0]);
		abandoned_watch_probe(probe[1], 1006, true);
	}
	close(probe[1]);
	probe[1] = -1;
	check(child > 0 && read(probe[0], &first, sizeof(first)) == sizeof(first) &&
	      first == -ENOSPC,
	      "the 12 non-root watch cap rejects a seventh authorized UID before root slots are full");
	if (child > 0)
		for (int i = 0; i < 4 && root_full; i++) {
			snprintf(path, sizeof(path), "/tests/abandoned-root-%d", i);
			root_buses[i] = ipcbus_create();
			if (root_buses[i] < 0 ||
			    ipcbus_create_method(root_buses[i], path, "Alive", alive, NULL) < 0 ||
			    watch_client(root_buses[i], path))
				root_full = false;
		}
	check(child > 0 && root_full, "root fills the four watch slots reserved from non-root callers");
	check(child > 0 && read(probe[0], &expired, sizeof(expired)) == sizeof(expired) &&
	      expired == 0,
	      "expired authorized watches return non-root capacity to a lease client");
	if (child > 0)
		(void)waitpid(child, &status, 0);
out:
	for (int i = 0; i < 6; i++) {
		if (attackers[i] > 0) {
			(void)write(attacker_input[i][1], &signal, 1);
			(void)waitpid(attackers[i], &status, 0);
		}
		for (int j = 0; j < 2; j++) {
			if (attacker_output[i][j] >= 0)
				close(attacker_output[i][j]);
			if (attacker_input[i][j] >= 0)
				close(attacker_input[i][j]);
		}
	}
	for (int i = 0; i < 6; i++) {
		if (holders[i] > 0) {
			(void)write(holder_input[i][1], &signal, 1);
			(void)waitpid(holders[i], &status, 0);
		}
		for (int j = 0; j < 2; j++) {
			if (holder_output[i][j] >= 0)
				close(holder_output[i][j]);
			if (holder_input[i][j] >= 0)
				close(holder_input[i][j]);
		}
	}
	for (int i = 0; i < 4; i++)
		if (root_buses[i] >= 0)
			ipcbus_destroy(root_buses[i]);
	if (probe[0] >= 0)
		close(probe[0]);
}

static bool wait_status_named(int bus, const char *name, const char *want, unsigned timeout)
{
	uint64_t deadline = now_ms() + timeout;
	do {
		ipcbus_value *args = ipcbus_value_map();
		ipcbus_result reply = {0};
		const char *status = NULL;
		bool match = false;
		if (!args)
			return false;
		ipcbus_value_set(args, "name", ipcbus_value_string(name));
		if (ipcbus_call_method(bus, MGR, "Get", args, &reply) >= 0 && !reply.status)
			status = ipcbus_view_string(ipcbus_view_get(reply.value, "status"), NULL);
		if (status && !strcmp(status, want))
			match = true;
		ipcbus_result_release(bus, &reply);
		ipcbus_value_free(args);
		if (match)
			return true;
		(void)ipcbus_poll(bus, 20);
	} while (now_ms() < deadline);
	return false;
}

static bool wait_status(int bus, const char *want, unsigned timeout)
{
	return wait_status_named(bus, UNIT, want, timeout);
}

static bool wait_running_for(int bus, const char *name, unsigned duration)
{
	uint64_t deadline = now_ms() + duration;
	do {
		if (!wait_status_named(bus, name, "running", 0))
			return false;
		(void)ipcbus_poll(bus, 20);
	} while (now_ms() < deadline);
	return wait_status_named(bus, name, "running", 0);
}

static void lease_dependency_order_test(int observer, bool dependency_first)
{
	const char *dependency = "/apps/test-lease-dependency";
	int bus = ipcbus_create();
	int64_t lease_a = 0, lease_b = 0;
	char path[64];
	bool setup = bus >= 0;
	snprintf(path, sizeof(path), "/tests/lease-order-%u", dependency_first);
	if (setup)
		setup = ipcbus_create_method(bus, path, "Alive", alive, NULL) >= 0 &&
			!watch_client(bus, path);
	if (setup && dependency_first) {
		setup = !call(bus, "AcquireLease", dependency, &lease_b) &&
			!call(bus, "AcquireLease", SERVICE, &lease_a);
	} else if (setup) {
		setup = !call(bus, "AcquireLease", SERVICE, &lease_a) &&
			!call(bus, "AcquireLease", dependency, &lease_b);
	}
	check(setup, dependency_first ?
	      "lease the Requires service before its dependency" :
	      "lease the dependency before its Requires service");
	if (setup) {
		if (dependency_first) {
			check(!call(bus, "ReleaseLease", dependency, &lease_b),
			      "release the Requires service lease first");
			check(wait_status_named(observer, "test-lease-dependency", "stopped", 5000) &&
			      wait_running_for(observer, "test-service-idle", 700),
			      "the dependency's direct lease survives its requirer stopping");
			check(!call(bus, "ReleaseLease", SERVICE, &lease_a) &&
			      wait_status(observer, "stopped", 5000),
			      "the lease-started dependency is reclaimed after its own lease ends");
		} else {
			check(!call(bus, "ReleaseLease", SERVICE, &lease_a),
			      "release the dependency's direct lease first");
			sleep_ms(350);
			bool active = wait_status_named(observer, "test-service-idle", "running", 0) &&
				wait_status_named(observer, "test-lease-dependency", "running", 0);
			bool polling=pid1_has_periodic_switches(1500,250,60,3);
			check(active && !polling,
				"an active Requires service keeps its lease dependency without polling");
			check(wait_status_named(observer, "test-service-idle", "running", 0) &&
				wait_status_named(observer, "test-lease-dependency", "running", 0),
				"the lease dependency remains active while its requirer runs");
			check(!call(bus, "ReleaseLease", dependency, &lease_b),
			      "release the Requires service lease");
			check(wait_status_named(observer, "test-lease-dependency", "stopped", 5000) &&
			      wait_status(observer, "stopped", 5000),
			      "lease-started dependency is reclaimed after its requirer stops");
		}
	}
	if (bus >= 0)
		ipcbus_destroy(bus);
}

static void drain(int bus, unsigned duration)
{
	uint64_t deadline = now_ms() + duration;
	while (now_ms() < deadline)
		(void)ipcbus_poll(bus, 20);
}

static void unprivileged_test(int observer)
{
	int ready[2], finish[2], result = -1, status = 0;
	char signal = 'x';
	pid_t child;
	if (pipe(ready) < 0) {
		check(false, "create the unprivileged client pipe");
		return;
	}
	if (pipe(finish) < 0) {
		close(ready[0]);
		close(ready[1]);
		check(false, "create the client finish pipe");
		return;
	}
	child = fork();
	if (!child) {
		int bus = -1, method = -1;
		int64_t lease = 0;
		close(ready[0]);
		close(finish[1]);
		if (setgid(1000) == 0 && setuid(1000) == 0)
			bus = ipcbus_create();
		if (bus >= 0) {
			ipcbus_set_timeout(bus, 5000);
			method = ipcbus_create_method(bus, "/tests/lease-unprivileged", "Alive",
						      alive, NULL);
			if (method >= 0 && !watch_client(bus, "/tests/lease-unprivileged"))
				result = call(bus, "AcquireLease", SERVICE, &lease);
		}
		(void)write(ready[1], &result, sizeof(result));
		(void)read(finish[0], &signal, 1);
		if (bus >= 0)
			ipcbus_destroy(bus);
		_exit(0);
	}
	close(ready[1]);
	close(finish[0]);
	if (child > 0) {
		check(read(ready[0], &result, sizeof(result)) == (ssize_t)sizeof(result) &&
			  result == 0,
		      "an unprivileged client acquires its own lease");
		if (!result)
			check(wait_status(observer, "running", 0),
			      "the unprivileged lease starts the service");
		(void)write(finish[1], &signal, 1);
		(void)waitpid(child, &status, 0);
		if (!result)
			check(wait_status(observer, "stopped", 5000),
			      "unprivileged disconnect releases its lease");
	} else
		check(false, "fork the unprivileged client");
	close(ready[0]);
	close(finish[1]);
}

static void lease_authorization_test(void)
{
	int output[2], answers[5] = {-1, -1, -1, -1, -1}, status;
	pid_t child;
	if (pipe(output) < 0) {
		check(false, "create lease authorization pipe");
		return;
	}
	child = fork();
	if (!child) {
		int bus = -1;
		int64_t lease = 0;
		close(output[0]);
		if (!setgid(1001) && !setuid(1001))
			bus = ipcbus_create();
		if (bus >= 0 &&
		    ipcbus_create_method(bus, "/tests/lease-authorization", "Alive", alive, NULL) >= 0) {
			ipcbus_set_timeout(bus, 5000);
			answers[0] = watch_client(bus, "/tests/lease-authorization");
			answers[1] = call(bus, "AcquireLease", "/apps/test-lease-root-only", &lease);
			answers[2] = watch_client(bus, "/tests/lease-authorization");
			answers[3] = call(bus, "AcquireLease", "/apps/test-lease-allowed", &lease);
			if (!answers[3])
				answers[4] = call(bus, "ReleaseLease", "/apps/test-lease-allowed", &lease);
		}
		(void)write(output[1], answers, sizeof(answers));
		if (bus >= 0)
			ipcbus_destroy(bus);
		_exit(0);
	}
	close(output[1]);
	bool result_read = child > 0 && read(output[0], answers, sizeof(answers)) == sizeof(answers);
	check(result_read && answers[0] == 0 && answers[1] == -EACCES,
	      "UID 1001 is denied a lease on a root-only service");
	check(result_read && answers[2] == 0 && answers[3] == 0 && answers[4] == 0,
	      "UID 1001 can lease a service that explicitly allows it");
	if (child > 0)
		(void)waitpid(child, &status, 0);
	close(output[0]);
}

static void explicit_start_test(int observer)
{
	int result_pipe[2], status, result = -1;
	pid_t child;
	check(job_unit(observer, "Start") == 0 && wait_status(observer, "running", 5000),
	      "root explicitly starts the lease service");
	if (pipe(result_pipe) < 0) {
		check(false, "create the explicit-start test pipe");
		return;
	}
	child = fork();
	if (!child) {
		int bus = -1;
		int64_t lease = 0;
		close(result_pipe[0]);
		if (!setgid(1000) && !setuid(1000))
			bus = ipcbus_create();
		if (bus >= 0 &&
		    ipcbus_create_method(bus, "/tests/lease-explicit", "Alive", alive, NULL) >= 0 &&
		    !watch_client(bus, "/tests/lease-explicit") &&
		    !call(bus, "AcquireLease", SERVICE, &lease))
			result = call(bus, "ReleaseLease", SERVICE, &lease);
		(void)write(result_pipe[1], &result, sizeof(result));
		if (bus >= 0)
			ipcbus_destroy(bus);
		_exit(0);
	}
	close(result_pipe[1]);
	if (child > 0) {
		check(read(result_pipe[0], &result, sizeof(result)) == sizeof(result) && !result,
		      "an unprivileged client acquires and releases the explicitly started service");
		(void)waitpid(child, &status, 0);
		drain(observer, 2000);
		check(wait_status(observer, "running", 0),
		      "an unprivileged lease cannot stop an explicitly started service");
	} else
		check(false, "fork the explicit-start client");
	close(result_pipe[0]);
	check(job_unit(observer, "Stop") == 0 && wait_status(observer, "stopped", 5000),
	      "stop the explicitly started service");
}

static void lease_release_all_test(int observer)
{
	int bus = ipcbus_create();
	int64_t first = 0, second = 0;
	bool setup = bus >= 0 &&
		ipcbus_create_method(bus, "/tests/lease-release-all", "Alive", alive, NULL) >= 0 &&
		!watch_client(bus, "/tests/lease-release-all");
	if (setup)
		setup = !call(bus, "AcquireLease", SERVICE, &first) &&
			!call(bus, "AcquireLease", SERVICE, &second) && first > 0 && second > 0;
	check(setup, "one connection acquires two leases for a service");
	check(setup && !release_all(bus), "ReleaseLeases releases every lease on its connection");
	check(setup && wait_status(observer, "stopped", 5000),
	      "releasing all connection leases makes the service idle");
	check(setup && call(bus, "AcquireLease", SERVICE, &first) == -EACCES &&
	      !watch_client(bus, "/tests/lease-release-all"),
	      "the final release removes its watch and permits registration again");
	if (setup && !call(bus, "AcquireLease", SERVICE, &first))
		(void)release_all(bus);
	if (bus >= 0)
		ipcbus_destroy(bus);
}

static void lease_takeover_test(int observer, bool dependent)
{
	int bus = ipcbus_create();
	int64_t lease = 0;
	const char *path = dependent ? "/tests/lease-dependent" : "/tests/lease-takeover";
	bool setup = bus >= 0 && ipcbus_create_method(bus, path, "Alive", alive, NULL) >= 0 &&
		!watch_client(bus, path) && !call(bus, "AcquireLease", SERVICE, &lease);
	check(setup, "start a service through a lease before root takes it over");
	if (setup) {
		check(job_named(observer, "Start", dependent ? DEPENDENT : UNIT) == 0 &&
		      (!dependent || wait_status_named(observer, DEPENDENT, "running", 5000)),
		      dependent ? "root starts a dependent of the leased service" :
				  "root explicitly starts the leased service");
		check(!call(bus, "ReleaseLease", SERVICE, &lease), "release the original lease");
		drain(observer, 2000);
		check(wait_status(observer, "running", 0) &&
		      (!dependent || wait_status_named(observer, DEPENDENT, "running", 0)),
		      dependent ? "a dependent keeps the service running after lease release" :
				  "root takeover keeps the service running after lease release");
	}
	if (bus >= 0)
		ipcbus_destroy(bus);
	if (dependent)
		(void)job_named(observer, "Stop", DEPENDENT);
	(void)job_unit(observer, "Stop");
	check(wait_status(observer, "stopped", 5000), "stop the taken-over service");
}

static void lease_restart_test(int observer, bool native, bool release_first, bool socket_restart)
{
	const char *name = native ? "test-lease-restart-native" : "test-lease-restart-fallback";
	const char *socket = "test-lease-restart-socket";
	const char *restart = socket_restart ? socket : name;
	const char *service = native ? "/apps/test-lease-restart-native" :
		"/apps/test-lease-restart-fallback";
	const char *label = socket_restart ? "socket restart preserves its leased service" : native ?
		(release_first ? "native restart after release preserves service" :
		 "native restart before release preserves service") :
		(release_first ? "fallback restart after release preserves service" :
		 "fallback restart before release preserves service");
	int ready[2], command[2], result = -1, status;
	char signal = 'x';
	pid_t child;
	bool setup, restarted = false;

	if (pipe(ready) < 0) {
		check(false, "create restart result pipe");
		return;
	}
	if (pipe(command) < 0) {
		close(ready[0]);
		close(ready[1]);
		check(false, "create restart command pipe");
		return;
	}
	child = fork();
	if (!child) {
		int bus = -1;
		int64_t lease = 0;
		close(ready[0]);
		close(command[1]);
		if (!setgid(1000) && !setuid(1000))
			bus = ipcbus_create();
		if (bus >= 0 &&
		    ipcbus_create_method(bus, "/tests/lease-restart", "Alive", alive, NULL) >= 0 &&
		    !watch_client(bus, "/tests/lease-restart"))
			result = call(bus, "AcquireLease", service, &lease);
		(void)write(ready[1], &result, sizeof(result));
		if (read(command[0], &signal, 1) == 1 && !result)
			result = call(bus, "ReleaseLease", service, &lease);
		else
			result = -1;
		(void)write(ready[1], &result, sizeof(result));
		if (bus >= 0)
			ipcbus_destroy(bus);
		_exit(0);
	}
	close(ready[1]);
	close(command[0]);
	setup = child > 0 && read(ready[0], &result, sizeof(result)) == sizeof(result) &&
		!result && wait_status_named(observer, name, "running", 5000);
	check(setup, "unprivileged lease starts a restart test service");
	if (setup && socket_restart) {
		setup = !job_named(observer, "Start", socket) &&
			wait_status_named(observer, socket, "running", 5000);
		check(setup, "start socket for lease restart test");
	}
	if (setup && !release_first)
		restarted = !job_named(observer, "Restart", restart) &&
			(!socket_restart || wait_status_named(observer, socket, "running", 5000)) &&
			wait_status_named(observer, name, "running", 5000);
	if (child > 0) {
		(void)write(command[1], &signal, 1);
		setup = setup && read(ready[0], &result, sizeof(result)) == sizeof(result) && !result;
	}
	check(setup, "unprivileged client releases restart test lease");
	if (setup && release_first)
		restarted = !job_named(observer, "Restart", restart) &&
			wait_status_named(observer, name, "running", 5000);
	if (child > 0)
		(void)waitpid(child, &status, 0);
	check(restarted, "root restarts the leased service");
	drain(observer, 3000);
	check(restarted && wait_status_named(observer, name, "running", 0), label);
	close(command[1]);
	close(ready[0]);
	if (socket_restart)
		(void)job_named(observer, "Stop", socket);
	(void)job_named(observer, "Stop", name);
	check(wait_status_named(observer, name, "stopped", 5000), "stop restart test service");
}

static void lease_provenance_test(int observer, bool automatic)
{
	const char *second = automatic ? "/apps/test-lease-auto" : "/apps/test-lease-dependency";
	const char *name = automatic ? "test-lease-auto" : "test-lease-dependency";
	int ready[2], command[2], result = -1, status;
	char signal = 'x';
	pid_t child;
	bool setup;

	if (pipe(ready) < 0 || pipe(command) < 0) {
		check(false, "create provenance test pipes");
		return;
	}
	child = fork();
	if (!child) {
		int bus = -1;
		int64_t first_lease = 0, second_lease = 0;
		close(ready[0]);
		close(command[1]);
		if (!setgid(1000) && !setuid(1000))
			bus = ipcbus_create();
		if (bus >= 0 &&
		    ipcbus_create_method(bus, "/tests/lease-provenance", "Alive", alive, NULL) >= 0 &&
		    !watch_client(bus, "/tests/lease-provenance") &&
		    (automatic || !call(bus, "AcquireLease", SERVICE, &first_lease)))
			result = call(bus, "AcquireLease", second, &second_lease);
		(void)write(ready[1], &result, sizeof(result));
		(void)read(command[0], &signal, 1);
		if (!result)
			result = call(bus, "ReleaseLease", second, &second_lease);
		if (!result && !automatic)
			result = call(bus, "ReleaseLease", SERVICE, &first_lease);
		(void)write(ready[1], &result, sizeof(result));
		if (bus >= 0)
			ipcbus_destroy(bus);
		_exit(0);
	}
	close(ready[1]);
	close(command[0]);
	setup = child > 0 && read(ready[0], &result, sizeof(result)) == sizeof(result) &&
		!result && wait_status_named(observer, name, "running", 5000);
	check(setup, automatic ? "lease starts automatic restart fixture" :
	      "leases start a service and its dependency");
	if (child > 0) {
		(void)write(command[1], &signal, 1);
		setup = setup && read(ready[0], &result, sizeof(result)) == sizeof(result) && !result;
		(void)waitpid(child, &status, 0);
	}
	check(setup, "release provenance test leases");
	if (automatic) {
		uint64_t deadline;
		bool restarted = false;

		check(setup && wait_status_named(observer, name, "stopped", 5000),
		      "automatic restart fixture exits after lease release");
		drain(observer, 1500);
		deadline = now_ms() + 3000;
		while (setup && now_ms() < deadline) {
			if (wait_status_named(observer, name, "running", 0)) {
				restarted = true;
				break;
			}
			(void)ipcbus_poll(observer, 20);
		}
		check(setup && !restarted,
		      "idle deadline cancels a pending automatic restart");
	} else {
		check(setup && wait_status_named(observer, name, "stopped", 5000) &&
		      wait_status_named(observer, UNIT, "stopped", 5000),
		      "lease-started dependency stops after both leases are released");
	}
	(void)job_named(observer, "Stop", name);
	(void)job_unit(observer, "Stop");
	close(command[1]);
	close(ready[0]);
}

static void lease_socket_dependency_test(int observer)
{
	const char *socket_name = "test-lease-dependency-socket";
	const char *dependent = "test-lease-dependency";
	struct sockaddr_un address = {.sun_family = AF_UNIX};
	socklen_t length;
	int ready[2], command[2], result = -1, status, fd = -1;
	char signal = 'x';
	pid_t child;
	bool setup;

	if (pipe(ready) < 0 || pipe(command) < 0) {
		check(false, "create socket dependency test pipes");
		return;
	}
	child = fork();
	if (!child) {
		int bus = -1;
		int64_t lease = 0;
		close(ready[0]);
		close(command[1]);
		if (!setgid(1000) && !setuid(1000))
			bus = ipcbus_create();
		if (bus >= 0 &&
		    ipcbus_create_method(bus, "/tests/lease-socket", "Alive", alive, NULL) >= 0 &&
		    !watch_client(bus, "/tests/lease-socket"))
			result = call(bus, "AcquireLease", SERVICE, &lease);
		(void)write(ready[1], &result, sizeof(result));
		(void)read(command[0], &signal, 1);
		if (!result)
			result = call(bus, "ReleaseLease", SERVICE, &lease);
		(void)write(ready[1], &result, sizeof(result));
		if (bus >= 0)
			ipcbus_destroy(bus);
		_exit(0);
	}
	close(ready[1]);
	close(command[0]);
	setup = child > 0 && read(ready[0], &result, sizeof(result)) == sizeof(result) &&
		!result && wait_status(observer, "running", 5000) &&
		!job_named(observer, "Start", socket_name) &&
		wait_status_named(observer, socket_name, "running", 5000);
	check(setup, "lease and socket prepare a dependent service");
	length = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 +
			     strlen(socket_name));
	memcpy(address.sun_path + 1, socket_name, strlen(socket_name));
	if (setup) {
		fd = socket(AF_UNIX, SOCK_STREAM, 0);
		setup = fd >= 0 && !connect(fd, (struct sockaddr *)&address, length);
	}
	check(setup && wait_status_named(observer, dependent, "running", 5000),
	      "socket activation starts the dependent service");
	if (child > 0) {
		(void)write(command[1], &signal, 1);
		setup = setup && read(ready[0], &result, sizeof(result)) == sizeof(result) && !result;
		(void)waitpid(child, &status, 0);
	}
	check(setup, "release the socket dependency lease");
	(void)job_named(observer, "Stop", socket_name);
	check(setup && wait_running_for(observer, "test-service-idle", 1000) &&
	      wait_status_named(observer, dependent, "running", 0),
	      "a socket-activated requirer keeps the lease dependency alive");
	(void)job_named(observer, "Stop", dependent);
	check(wait_status_named(observer, dependent, "stopped", 10000) &&
	      wait_status(observer, "stopped", 10000),
	      "the lease dependency is reclaimed after the socket requirer stops");
	check(wait_status_named(observer, socket_name, "stopped", 10000),
	      "stop the socket dependency fixture");
	if (fd >= 0)
		close(fd);
	close(command[1]);
	close(ready[0]);
}

static void lease_requirer_restart_test(int observer)
{
	const char *name = "test-lease-restart-dependent";
	const char *service = "/apps/test-lease-restart-dependent";
	int ready[2], command[2], result = -1, status;
	char signal = 'x';
	pid_t child;
	bool setup, held;

	if (pipe(ready) < 0 || pipe(command) < 0) {
		check(false, "create requirer restart test pipes");
		return;
	}
	child = fork();
	if (!child) {
		int bus = -1;
		int64_t lease = 0;
		close(ready[0]);
		close(command[1]);
		if (!setgid(1000) && !setuid(1000))
			bus = ipcbus_create();
		if (bus >= 0 &&
		    ipcbus_create_method(bus, "/tests/lease-requirer-restart", "Alive", alive, NULL) >= 0 &&
		    !watch_client(bus, "/tests/lease-requirer-restart"))
			result = call(bus, "AcquireLease", service, &lease);
		(void)write(ready[1], &result, sizeof(result));
		(void)read(command[0], &signal, 1);
		if (!result)
			result = call(bus, "ReleaseLease", service, &lease);
		(void)write(ready[1], &result, sizeof(result));
		if (bus >= 0)
			ipcbus_destroy(bus);
		_exit(0);
	}
	close(ready[1]);
	close(command[0]);
	setup = child > 0 && read(ready[0], &result, sizeof(result)) == sizeof(result) &&
		!result && wait_status_named(observer, name, "running", 5000) &&
		wait_status_named(observer, "test-service-idle", "running", 5000);
	check(setup, "a lease starts a service and its required dependency");
	held = setup && wait_status_named(observer, name, "stopped", 1500);
	check(held, "the requirer enters its restart delay");
	check(held && wait_running_for(observer, "test-service-idle", 600),
		"a dependency remains active while its requirer is restarting");
	check(held && wait_status_named(observer, name, "running", 2500),
		"the requirer restarts after the delay");
	check(held && wait_status_named(observer, "test-service-idle", "running", 0),
		"the lease dependency survives the requirer restart");
	if (child > 0) {
		(void)write(command[1], &signal, 1);
		setup = setup && read(ready[0], &result, sizeof(result)) == sizeof(result) && !result;
		(void)waitpid(child, &status, 0);
	}
	check(setup, "release the requirer restart lease");
	(void)job_named(observer, "Stop", name);
	(void)job_unit(observer, "Stop");
	check(wait_status_named(observer, name, "stopped", 5000) &&
		wait_status_named(observer, "test-service-idle", "stopped", 5000),
		"stop the requirer and its lease dependency");
	close(command[1]);
	close(ready[0]);
}

static void lease_stopping_restart_test(int observer)
{
	const char *name = "test-lease-stopping";
	const char *service = "/apps/test-lease-stopping";
	int ready[2], command[2], result = -1, status;
	char signal = 'x';
	pid_t child;
	bool setup, restarted;

	if (pipe(ready) < 0 || pipe(command) < 0) {
		check(false, "create stopping restart test pipes");
		return;
	}
	child = fork();
	if (!child) {
		int bus = -1;
		int64_t lease = 0;
		close(ready[0]);
		close(command[1]);
		if (!setgid(1000) && !setuid(1000))
			bus = ipcbus_create();
		if (bus >= 0 &&
		    ipcbus_create_method(bus, "/tests/lease-stopping", "Alive", alive, NULL) >= 0 &&
		    !watch_client(bus, "/tests/lease-stopping"))
			result = call(bus, "AcquireLease", service, &lease);
		(void)write(ready[1], &result, sizeof(result));
		(void)read(command[0], &signal, 1);
		if (!result)
			result = call(bus, "ReleaseLease", service, &lease);
		(void)write(ready[1], &result, sizeof(result));
		if (bus >= 0)
			ipcbus_destroy(bus);
		_exit(0);
	}
	close(ready[1]);
	close(command[0]);
	setup = child > 0 && read(ready[0], &result, sizeof(result)) == sizeof(result) &&
		!result && wait_status_named(observer, name, "running", 5000);
	check(setup, "lease starts the stopping restart fixture");
	setup = setup && !job_named(observer, "Stop", name) &&
		wait_status_named(observer, name, "stopping", 5000);
	check(setup, "the leased service reaches stopping");
	restarted = setup && !job_named(observer, "Restart", name);
	check(restarted, "root restarts a stopping leased service");
	if (child > 0) {
		(void)write(command[1], &signal, 1);
		setup = setup && read(ready[0], &result, sizeof(result)) == sizeof(result) && !result;
		(void)waitpid(child, &status, 0);
	}
	check(setup, "release the stopping restart lease");
	drain(observer, 300);
	restarted = restarted && wait_status_named(observer, name, "stopping", 0);
	check(restarted, "the idle deadline passes while the restart is stopping");
	restarted = restarted && wait_status_named(observer, name, "running", 10000);
	check(restarted, "the stopping restart completes after lease release");
	drain(observer, 1000);
	check(restarted && wait_status_named(observer, name, "running", 0),
	      "idle does not cancel the stopping restart");
	(void)job_named(observer, "Stop", name);
	check(wait_status_named(observer, name, "stopped", 10000),
	      "stop the stopping restart fixture");
	close(command[1]);
	close(ready[0]);
}

static void lease_waiting_restart_test(int observer)
{
	const char *name = "test-lease-waiting";
	const char *blocker = "test-lease-wait-blocker";
	const char *service = "/apps/test-lease-waiting";
	int ready[2], command[2], result = -1, status;
	char signal = 'x';
	pid_t child;
	bool setup, restarted;

	if (pipe(ready) < 0 || pipe(command) < 0) {
		check(false, "create waiting restart test pipes");
		return;
	}
	child = fork();
	if (!child) {
		int bus = -1;
		int64_t lease = 0;
		close(ready[0]);
		close(command[1]);
		if (!setgid(1000) && !setuid(1000))
			bus = ipcbus_create();
		if (bus >= 0 &&
		    ipcbus_create_method(bus, "/tests/lease-waiting", "Alive", alive, NULL) >= 0 &&
		    !watch_client(bus, "/tests/lease-waiting"))
			result = call(bus, "AcquireLease", service, &lease);
		(void)write(ready[1], &result, sizeof(result));
		(void)read(command[0], &signal, 1);
		if (!result)
			result = call(bus, "ReleaseLease", service, &lease);
		(void)write(ready[1], &result, sizeof(result));
		if (bus >= 0)
			ipcbus_destroy(bus);
		_exit(0);
	}
	close(ready[1]);
	close(command[0]);
	setup = child > 0 && wait_status_named(observer, name, "start-waiting", 5000);
	check(setup, "lease waits for the start-waiting fixture");
	restarted = setup && !job_named(observer, "Restart", name);
	check(restarted, "root restarts a start-waiting leased service");
	if (child > 0) {
		setup = setup && read(ready[0], &result, sizeof(result)) == sizeof(result) &&
			!result;
		(void)write(command[1], &signal, 1);
		setup = setup && read(ready[0], &result, sizeof(result)) == sizeof(result) && !result;
		(void)waitpid(child, &status, 0);
	}
	check(setup, "release the start-waiting lease");
	restarted = restarted && wait_status_named(observer, name, "running", 10000);
	drain(observer, 500);
	check(restarted && wait_status_named(observer, name, "running", 0),
	      "idle does not cancel the start-waiting restart");
	(void)job_named(observer, "Stop", name);
	(void)job_named(observer, "Stop", blocker);
	check(wait_status_named(observer, name, "stopped", 5000) &&
	      wait_status_named(observer, blocker, "stopped", 5000),
	      "stop the start-waiting restart fixture");
	close(command[1]);
	close(ready[0]);
}

static void lease_restart_error_test(int observer)
{
	const char *name = "test-lease-restart-error";
	const char *service = "/apps/test-lease-restart-error";
	int ready[2], command[2], result = -1, status;
	char signal = 'x';
	pid_t child;
	bool setup;

	if (pipe(ready) < 0 || pipe(command) < 0) {
		check(false, "create restart error test pipes");
		return;
	}
	child = fork();
	if (!child) {
		int bus = -1;
		int64_t lease = 0;
		close(ready[0]);
		close(command[1]);
		if (!setgid(1000) && !setuid(1000))
			bus = ipcbus_create();
		if (bus >= 0 &&
		    ipcbus_create_method(bus, "/tests/lease-restart-error", "Alive", alive, NULL) >= 0 &&
		    !watch_client(bus, "/tests/lease-restart-error"))
			result = call(bus, "AcquireLease", service, &lease);
		(void)write(ready[1], &result, sizeof(result));
		(void)read(command[0], &signal, 1);
		if (!result)
			result = call(bus, "ReleaseLease", service, &lease);
		(void)write(ready[1], &result, sizeof(result));
		if (bus >= 0)
			ipcbus_destroy(bus);
		_exit(0);
	}
	close(ready[1]);
	close(command[0]);
	setup = child > 0 && read(ready[0], &result, sizeof(result)) == sizeof(result) &&
		!result && wait_status_named(observer, name, "running", 5000);
	check(setup, "lease starts the restart error fixture");
	check(setup && !job_named(observer, "Reload", name),
	      "a reload stage holds the restart error fixture");
	check(setup && job_named(observer, "Restart", name) < 0,
	      "a failed native restart reports its error");
	if (child > 0) {
		(void)write(command[1], &signal, 1);
		setup = setup && read(ready[0], &result, sizeof(result)) == sizeof(result) && !result;
		(void)waitpid(child, &status, 0);
	}
	check(setup, "release the failed restart lease");
	check(setup && wait_status_named(observer, name, "stopped", 5000),
	      "a failed native restart keeps the lease-managed service stoppable");
	close(command[1]);
	close(ready[0]);
}

struct failed_call {
	bool done;
	int status;
};

static void failed_done(int bus, int async, const ipcbus_message *msg, void *data)
{
	struct failed_call *result = data;
	(void)bus;
	(void)async;
	result->status = msg->error ? -msg->error : msg->status;
	result->done = true;
}

static int watch_again(int bus,const char*path){
	uint64_t deadline=now_ms()+3000;
	int result;
	do{
		result=watch_client(bus,path);
		if(result!=-EBUSY)return result;
		(void)usleep(20000);
	}while(now_ms()<deadline);
	return result;
}

static void pending_watch_cleanup_test(int observer,bool cancel_call)
{
	int ready[2],command[2],output[2],answers[3]={-1,-1,-1},status;
	const char*name="test-lease-waiting";
	const char*path=cancel_call?"/tests/lease-cancel":"/tests/lease-eio";
	char signal='x';
	pid_t child;
	if(pipe(ready)<0||pipe(command)<0||pipe(output)<0){
		check(false,"create pending lease cleanup pipes");
		return;
	}
	(void)job_named(observer,"Stop","test-lease-waiting");
	(void)job_named(observer,"Stop","test-lease-wait-blocker");
	child=fork();
	if(!child){
		int bus=-1,async=-1;
		struct failed_call pending={0};
		ipcbus_value*args=ipcbus_value_map();
		close(ready[0]);close(command[1]);close(output[0]);
		if(!setgid(1000)&&!setuid(1000))bus=ipcbus_create();
		if(bus>=0&&args&&
		   ipcbus_create_method(bus,path,"Alive",alive,NULL)>=0&&
		   !watch_client(bus,path)&&
		   !ipcbus_value_set(args,"path",ipcbus_value_string("/apps/test-lease-waiting")))
			async=ipcbus_call_method_async(bus,MGR,"AcquireLease",args,15000,
				failed_done,&pending);
		answers[0]=async>=0?0:-EIO;
		(void)write(ready[1],answers,sizeof(answers));
		(void)read(command[0],&signal,1);
		if(async>=0&&cancel_call){
			answers[1]=ipcbus_close(async)<0?-errno:0;
		}else if(async>=0){
			uint64_t deadline=now_ms()+5000;
			while(!pending.done&&now_ms()<deadline)(void)ipcbus_poll(bus,20);
			answers[1]=pending.done?pending.status:-ETIMEDOUT;
		}
		answers[2]=bus>=0?watch_again(bus,path):-EIO;
		(void)write(output[1],answers,sizeof(answers));
		if(args)ipcbus_value_free(args);
		if(bus>=0)ipcbus_destroy(bus);
		_exit(0);
	}
	close(ready[1]);close(command[0]);close(output[1]);
	if(child>0){
		int started[3]={-1,-1,-1};
		bool setup=read(ready[0],started,sizeof(started))==sizeof(started)&&!started[0]&&
			wait_status_named(observer,name,"start-waiting",5000);
		if(!cancel_call&&setup)(void)job_named(observer,"Stop",name);
		(void)write(command[1],&signal,1);
		bool result=read(output[0],answers,sizeof(answers))==sizeof(answers)&&
			!answers[0]&&answers[2]==0;
		if(cancel_call)
			result=result&&!answers[1];
		else result=result&&answers[1]==-EIO;
		check(result,cancel_call?
			"canceling a pending lease removes its client watch":
			"an EIO lease reply removes its client watch");
		(void)waitpid(child,&status,0);
	}
	(void)job_named(observer,"Stop",name);
	(void)job_named(observer,"Stop","test-lease-wait-blocker");
	(void)wait_status_named(observer,name,"stopped",5000);
	(void)wait_status_named(observer,"test-lease-wait-blocker","stopped",5000);
	close(ready[0]);close(command[1]);close(output[0]);
}

static void failed_watch_test(int observer)
{
	int buses[2] = {-1, -1};
	struct failed_call results[2] = {0};
	const char *paths[2] = {"/tests/failed-lease-a", "/tests/failed-lease-b"};
	ipcbus_value *args = ipcbus_value_map();
	uint64_t deadline;
	int64_t lease;
	bool setup = args != NULL;
	if (args)
		ipcbus_value_set(args, "path", ipcbus_value_string(FAILED_SERVICE));
	for (int index = 0; index < 2 && setup; index++) {
		buses[index] = ipcbus_create();
		setup = buses[index] >= 0 &&
			ipcbus_create_method(buses[index], paths[index], "Alive", alive, NULL) >= 0 &&
			!watch_client(buses[index], paths[index]);
	}
	for (int index = 0; index < 2 && setup; index++)
		setup = ipcbus_call_method_async(buses[index], MGR, "AcquireLease", args,
						  12000, failed_done, &results[index]) >= 0;
	check(setup, "two watched clients wait for the same failing service");
	deadline = now_ms() + 15000;
	while (setup && (!results[0].done || !results[1].done) && now_ms() < deadline) {
		(void)ipcbus_poll(buses[0], 20);
		(void)ipcbus_poll(buses[1], 20);
	}
	check(setup && results[0].done && results[1].done &&
	      results[0].status < 0 && results[1].status < 0,
	      "startup failure reaches both waiting clients");
	for (int index = 0; index < 2 && setup; index++) {
		lease = 0;
		check(!watch_client(buses[index], paths[index]) &&
		      call(buses[index], "AcquireLease", SERVICE, &lease) == 0 && lease > 0,
		      index ? "second failed acquisition releases its watch" :
			      "first failed acquisition releases its watch");
		if (lease > 0)
			(void)call(buses[index], "ReleaseLease", SERVICE, &lease);
	}
	for (int index = 0; index < 2; index++)
		if (buses[index] >= 0)
			ipcbus_destroy(buses[index]);
	if (args)
		ipcbus_value_free(args);
	(void)wait_status(observer, "stopped", 5000);
}

int ff_service_idle_race_main(int argc, char **argv)
{
	int client = -1, other = -1, observer = -1, method = -1, other_method = -1, sub = -1;
	int policy;
	int64_t lease = 0, second = 0;
	unsigned starts;
	(void)argc;
	(void)argv;
	client = ipcbus_create();
	other = ipcbus_create();
	observer = ipcbus_create();
	check(client >= 0 && other >= 0 && observer >= 0, "create independent client connections");
	if (client < 0 || other < 0 || observer < 0)
		goto out;
	policy = grant_client_policy(observer);
	check(policy == 0, "grant unprivileged test clients publication under /tests");
	if (policy < 0)
		goto out;
	lease_role_policy_test();
	lease_quota_policy_test();
	ipcbus_set_timeout(client, 12000);
	ipcbus_set_timeout(other, 5000);
	ipcbus_set_timeout(observer, 5000);
	method = ipcbus_create_method(client, "/tests/lease-client", "Alive", alive, NULL);
	other_method = ipcbus_create_method(other, "/tests/lease-other", "Alive", alive, NULL);
	sub = ipcbus_subscribe(observer, MGR, "UnitChanged", unit_event, NULL);
	check(method >= 0 && other_method >= 0 && sub >= 0,
	      "publish client lifetimes and observe transitions");
	if (method < 0 || other_method < 0 || sub < 0)
		goto out;
	check(!watch_client(client, "/tests/lease-client") &&
		  !watch_client(other, "/tests/lease-other"),
	      "watch both client connections");
	check(call(client, "AcquireLease", SERVICE, &lease) == 0 && lease > 0,
	      "first lease waits for a running service");
	if (!lease)
		goto out;
	check(wait_status(observer, "running", 0), "the service is running after acquisition");
	check(call(other, "AcquireLease", SERVICE, &second) == 0 && second > 0 && second != lease,
	      "a second client receives its own lease");
	check(bound_unit(client, "StartBound") == 0, "a lease owner can also bind a service");
	check(bound_unit(client, "Stop") == 0, "stop the service bound to a lease owner");
	check(watch_client(client, "/tests/lease-client") == -EBUSY,
	      "stopping the bound service preserves its live lease watch");
	check(call(client, "ReleaseLease", SERVICE, &second) < 0,
	      "a client cannot release another client's lease");
	check(call(client, "ReleaseLease", SERVICE, &lease) == 0, "release the first lease");
	check(call(client, "ReleaseLease", SERVICE, &lease) < 0, "reject a duplicate release");
	check(watch_client(client, "/tests/lease-client") == 0,
	      "the final lease releases an unbound client watch");
	drain(observer, 500);
	check(wait_status(observer, "running", 1000),
	      "the remaining client keeps the service running");
	check(call(other, "ReleaseLease", SERVICE, &second) == 0,
	      "release the second client's lease");
	check(watch_client(other, "/tests/lease-other") == 0,
	      "the other client can register a fresh watch");
	check(call(other, "AcquireLease", SERVICE, &second) == 0 && second > 0,
	      "acquire during the idle interval");
	drain(observer, 500);
	check(wait_status(observer, "running", 1000), "new lease cancels the idle stop");
	starts = running;
	check(call(other, "ReleaseLease", SERVICE, &second) == 0, "release the replacement lease");
	check(watch_client(other, "/tests/lease-other") == 0,
	      "the replacement lease also releases its watch");
	check(wait_status(observer, "stopping", 5000),
	      "the idle deadline begins stopping the service");
	check(call(client, "AcquireLease", SERVICE, &lease) == 0 && lease > 0,
	      "acquire at the idle boundary");
	check(wait_status(observer, "running", 0),
	      "boundary acquisition waits for the replacement service");
	drain(observer, 100);
	check(running == starts + 1, "boundary acquisition starts exactly one replacement");
	ipcbus_destroy(client);
	client = -1;
	method = -1;
	check(wait_status(observer, "stopped", 5000),
	      "disconnect releases the final lease and stops the service");
	check(call(other, "AcquireLease", FAILED_SERVICE, &second) < 0,
	      "startup failure rejects acquisition");
	ipcbus_destroy(other);
	other = -1;
	unprivileged_test(observer);
	lease_authorization_test();
	lease_allow_test();
	quota_test(observer);
	lease_boundary_test(observer);
	abandoned_watch_test();
	lease_release_all_test(observer);
	lease_dependency_order_test(observer, false);
	lease_dependency_order_test(observer, true);
	explicit_start_test(observer);
	lease_takeover_test(observer, false);
	lease_takeover_test(observer, true);
	lease_restart_test(observer, false, false, false);
	lease_restart_test(observer, true, false, false);
	lease_restart_test(observer, false, true, false);
	lease_restart_test(observer, true, true, false);
	lease_restart_test(observer, false, false, true);
	lease_provenance_test(observer, false);
	lease_provenance_test(observer, true);
	lease_requirer_restart_test(observer);
	lease_socket_dependency_test(observer);
	lease_stopping_restart_test(observer);
	pending_watch_cleanup_test(observer, true);
	pending_watch_cleanup_test(observer, false);
	lease_waiting_restart_test(observer);
	lease_restart_error_test(observer);
	failed_watch_test(observer);
out:
	if (sub >= 0)
		ipcbus_close(sub);
	if (method >= 0)
		ipcbus_close(method);
	if (other_method >= 0)
		ipcbus_close(other_method);
	if (client >= 0)
		ipcbus_destroy(client);
	if (other >= 0)
		ipcbus_destroy(other);
	if (observer >= 0)
		ipcbus_destroy(observer);
	printf("ff-service-idle-race: %u checks, %u failures\n", checks, failures);
	return failures ? 1 : 0;
}
