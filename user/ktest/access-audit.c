#include <errno.h>
#include <fcntl.h>
#include <ipcbus.h>
#include <linux/lsm.h>
#include <signal.h>
#include <stdc/syscall.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/capability.h>
#include <sys/klog.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "access.h"

extern void ktest_check(bool ok, const char *what);

enum { AUDIT_CAP_SETPCAP = 8 };

struct audit_test_state {
	bool received;
	bool complete;
	bool avc_received;
	bool capsetpcap_received;
	bool attr_received;
	pid_t pid;
};

static int audit_replay_cap(int bus, pid_t pid, int64_t want)
{
	ipcbus_writer writer;
	ipcbus_result reply = {0};
	int found = 0;
	int64_t after = 0;
	int result = 0;
	ipcbus_writer_init(&writer, NULL, 0);
	for (unsigned page = 0; page < 256 && !result; page++) {
		ipcbus_writer_reset(&writer);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer, "after");
		ipcbus_write_int(&writer, after);
		ipcbus_write_map_end(&writer);
		result = ipcbus_call_method_writer(bus, "/kernel/security", "Replay", &writer, &reply);
		if (result) result = -errno;
		if (!result) {
			if (reply.status) result = reply.status;
			else {
				ipcbus_view events = ipcbus_view_get(reply.value, "events");
				for (size_t index = 0; index < ipcbus_view_count(events); index++) {
					ipcbus_view event = ipcbus_view_at(events, index);
					int64_t event_pid, cap;
					size_t length;
					const char *type = ipcbus_view_string(ipcbus_view_get(event, "type"), &length);
					if (type && length == sizeof("CAP_DENIED") - 1 &&
						!memcmp(type, "CAP_DENIED", length) &&
						ipcbus_view_int(ipcbus_view_get(event, "pid"), &event_pid) &&
						ipcbus_view_int(ipcbus_view_get(event, "cap"), &cap) &&
						cap == want &&
						event_pid == pid) found = 1;
				}
				int64_t next = after;
				ipcbus_view_int(ipcbus_view_get(reply.value, "next"), &next);
				result = found ? 1 : next > after ? 0 : 2;
				after = next;
			}
			ipcbus_result_release(bus, &reply);
		}
	}
	ipcbus_writer_fini(&writer);
	return result == 2 ? 0 : result;
}

static int audit_replay(int bus, pid_t pid)
{
	return audit_replay_cap(bus, pid, CAP_SYS_TIME);
}

static int audit_flood_page(int bus, int64_t after, int64_t *newest,
	unsigned *records, unsigned *logged, unsigned *suppressed)
{
	ipcbus_writer writer;
	ipcbus_result reply = {0};
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "after"); ipcbus_write_int(&writer, after);
	ipcbus_write_map_end(&writer);
	int result = ipcbus_call_method_writer(bus, "/kernel/security", "Replay", &writer, &reply);
	bool have_reply = !result;
	if (!result && !reply.status) {
		int64_t value;
		if (!ipcbus_view_int(ipcbus_view_get(reply.value, "newest"), newest) ||
			!ipcbus_view_int(ipcbus_view_get(reply.value, "kmsg_suppressed"), &value)) result = -1;
		else if (suppressed) *suppressed = (unsigned)value;
		ipcbus_view events = ipcbus_view_get(reply.value, "events");
		for (size_t index = 0; index < ipcbus_view_count(events); index++) {
			ipcbus_view event = ipcbus_view_at(events, index);
			int64_t pid, cap;
			bool emitted;
			if (!ipcbus_view_int(ipcbus_view_get(event, "pid"), &pid) || pid != getpid() ||
				!ipcbus_view_int(ipcbus_view_get(event, "cap"), &cap) ||
				cap != CAP_SYS_TIME) continue;
			if (!ipcbus_view_bool(ipcbus_view_get(event, "kmsg"), &emitted)) result = -1;
			else {
				if (records) (*records)++;
				if (logged && emitted) (*logged)++;
			}
		}
	} else result = -1;
	if (have_reply) ipcbus_result_release(bus, &reply);
	ipcbus_writer_fini(&writer);
	return result;
}

static void audit_event(int bus, int sub, const ipcbus_message *message, void *data)
{
	struct audit_test_state *state = data;
	int64_t pid, cap;
	size_t length;
	const char *type;
	(void)bus;
	(void)sub;
	if (message->type != IPCBUS_MSG_EVENT) return;
	type = ipcbus_view_string(ipcbus_view_get(message->value, "type"), &length);
	if (type && length == sizeof("AVC_DENIED") - 1 &&
		!memcmp(type, "AVC_DENIED", length)) {
		const char *perms = ipcbus_view_string(ipcbus_view_get(message->value, "perms"), NULL);
		if (perms && !strcmp(perms, "getselfattr") &&
			ipcbus_view_int(ipcbus_view_get(message->value, "pid"), &pid) &&
			pid == state->pid)
			state->attr_received = true;
		if (perms && !strcmp(perms, "task_kill") &&
			ipcbus_view_int(ipcbus_view_get(message->value, "pid"), &pid) &&
			pid == state->pid) state->avc_received = true;
	}
	if (type && length == sizeof("CAP_DENIED") - 1 &&
		!memcmp(type, "CAP_DENIED", length) &&
		ipcbus_view_int(ipcbus_view_get(message->value, "pid"), &pid) &&
		ipcbus_view_int(ipcbus_view_get(message->value, "cap"), &cap) &&
		pid == state->pid && cap == AUDIT_CAP_SETPCAP)
		state->capsetpcap_received = true;
	if (type && length == sizeof("CAP_DENIED") - 1 &&
		!memcmp(type, "CAP_DENIED", length) &&
		ipcbus_view_int(ipcbus_view_get(message->value, "pid"), &pid) &&
		ipcbus_view_int(ipcbus_view_get(message->value, "cap"), &cap) &&
		cap == CAP_SYS_TIME &&
		pid == state->pid) {
		int64_t seq, time_ns, syscall_nr, result;
		bool permissive;
		const char *comm = ipcbus_view_string(ipcbus_view_get(message->value, "comm"), NULL);
		const char *tclass = ipcbus_view_string(ipcbus_view_get(message->value, "tclass"), NULL);
		const char *perms = ipcbus_view_string(ipcbus_view_get(message->value, "perms"), NULL);
		const char *arch = ipcbus_view_string(ipcbus_view_get(message->value, "arch"), NULL);
		state->complete = comm && !strcmp(comm, "lsm-deny") && tclass &&
			!strcmp(tclass, "capability") && perms && !strcmp(perms, "sys_time") &&
			arch && *arch && ipcbus_view_string(ipcbus_view_get(message->value, "exe"), NULL) &&
			ipcbus_view_string(ipcbus_view_get(message->value, "scontext"), NULL) &&
			ipcbus_view_string(ipcbus_view_get(message->value, "tcontext"), NULL) &&
			ipcbus_view_string(ipcbus_view_get(message->value, "object"), NULL) &&
			ipcbus_view_bool(ipcbus_view_get(message->value, "permissive"), &permissive) &&
			ipcbus_view_int(ipcbus_view_get(message->value, "seq"), &seq) && seq > 0 &&
			ipcbus_view_int(ipcbus_view_get(message->value, "time_ns"), &time_ns) && time_ns > 0 &&
			ipcbus_view_int(ipcbus_view_get(message->value, "syscall_nr"), &syscall_nr) &&
			ipcbus_view_int(ipcbus_view_get(message->value, "result"), &result) && result > 0;
		state->received = true;
	}
}

static void audit_security(void)
{
	char command_line[1024];
	int cmdline = open("/proc/cmdline", O_RDONLY);
	if (cmdline < 0) return;
	ssize_t length = read(cmdline, command_line, sizeof(command_line) - 1);
	close(cmdline);
	if (length <= 0) return;
	command_line[length] = 0;
	if (!strstr(command_line, "security_test=yes")) return;
	struct audit_test_state state = { .pid = getpid() };
	char original[16] = {0};
	struct timespec now, deadline;
	int bus = ipcbus_create();
	int sub = bus < 0 ? -1 : ipcbus_subscribe(bus, "/kernel/security", "Events", audit_event, &state);
	ktest_check(sub >= 0, "audit: privileged subscriber can subscribe");
	pid_t child = fork();
	if (!child) {
		if (sub >= 0) close(sub);
		if (bus >= 0) ipcbus_destroy(bus);
		if (setgid(65534) || setuid(65534)) _exit(2);
		int unpriv = ipcbus_create();
		if (unpriv < 0) _exit(3);
		errno = 0;
		int result = ipcbus_subscribe(unpriv, "/kernel/security", "Events", audit_event, &state);
		_exit(result < 0 && errno == EACCES ? 0 : 1);
	}
	int status = 0;
	ktest_check(child > 0 && waitpid(child, &status, 0) == child &&
		WIFEXITED(status) && WEXITSTATUS(status) == 0,
		"audit: unprivileged subscriber is denied");
	child = fork();
	if (!child) {
		struct __user_cap_header_struct header = { .version = _LINUX_CAPABILITY_VERSION_3 };
		struct __user_cap_data_struct caps[2] = {0};
		if (sub >= 0) close(sub);
		if (bus >= 0) ipcbus_destroy(bus);
		if (capset(&header, caps)) _exit(2);
		int unpriv = ipcbus_create();
		if (unpriv < 0) _exit(3);
		errno = 0;
		int result = ipcbus_subscribe(unpriv, "/kernel/security", "Events", audit_event, &state);
		_exit(result < 0 && errno == EACCES ? 0 : 1);
	}
	status = 0;
	ktest_check(child > 0 && waitpid(child, &status, 0) == child &&
		WIFEXITED(status) && WEXITSTATUS(status) == 0,
		"audit: uid zero without capabilities cannot subscribe");
	ktest_check(prctl(PR_GET_NAME, original, 0, 0, 0) == 0 &&
		clock_gettime(CLOCK_REALTIME, &now) == 0 &&
		prctl(PR_SET_NAME, "lsm-deny", 0, 0, 0) == 0,
		"audit: prepare capability denial fixture");
	errno = 0;
	int denied_sub = ipcbus_subscribe(bus, "/kernel/security", "Events", audit_event, &state);
	ktest_check(denied_sub < 0 && errno == EACCES,
		"audit: capability security veto denies subscription");
	if (denied_sub >= 0) close(denied_sub);
	errno = 0;
	ktest_check(clock_settime(CLOCK_REALTIME, &now) == -1 && errno == EPERM,
		"audit: capability denial reaches caller");
	errno = 0;
	ktest_check(kill(getpid(), 0) == -1 && errno == EACCES,
		"audit: security hook denial reaches caller");
	prctl(PR_SET_NAME, original, 0, 0, 0);
	clock_gettime(CLOCK_MONOTONIC, &deadline);
	deadline.tv_sec++;
	while (sub >= 0 && (!state.received || !state.avc_received)) {
		clock_gettime(CLOCK_MONOTONIC, &now);
		if (now.tv_sec > deadline.tv_sec ||
			(now.tv_sec == deadline.tv_sec && now.tv_nsec >= deadline.tv_nsec)) break;
		if (ipcbus_poll(bus, 10) < 0 && errno != EINTR) break;
	}
	ktest_check(state.received, "audit: subscriber receives capability denial and caller pid");
	ktest_check(state.avc_received, "audit: subscriber receives security hook denial");
	ktest_check(state.complete, "audit: denial record contains the complete security schema");
	child = fork();
	if (!child) {
		struct __user_cap_header_struct header = { .version = _LINUX_CAPABILITY_VERSION_3 };
		struct __user_cap_data_struct caps[2] = {0};
		char context[64] = {0};
		uint32_t size = sizeof(context);
		if (capset(&header, caps) || prctl(PR_SET_NAME, "lsm-attr-deny", 0, 0, 0))
			_exit(2);
		errno = 0;
		if (prctl(PR_CAPBSET_DROP, CAP_SYS_TIME, 0, 0, 0) != -1 || errno != EPERM)
			_exit(3);
		_exit(syscall(SYS_lsm_get_self_attr, LSM_ATTR_CURRENT, context, &size, 0, 0, 0) == -EACCES ? 0 : 4);
	}
	status = 0;
	bool direct_ok = child > 0 && waitpid(child, &status, 0) == child &&
		WIFEXITED(status) && WEXITSTATUS(status) == 0;
	state.pid = child;
	clock_gettime(CLOCK_MONOTONIC, &deadline);
	deadline.tv_sec++;
	while (sub >= 0 && (!state.capsetpcap_received || !state.attr_received)) {
		clock_gettime(CLOCK_MONOTONIC, &now);
		if (now.tv_sec > deadline.tv_sec ||
			(now.tv_sec == deadline.tv_sec && now.tv_nsec >= deadline.tv_nsec))
			break;
		if (ipcbus_poll(bus, 10) < 0 && errno != EINTR)
			break;
	}
	ktest_check(direct_ok && state.capsetpcap_received, "audit: PR_CAPBSET_DROP denial is recorded");
	ktest_check(direct_ok && state.attr_received, "audit: getselfattr denial is recorded");
	child = fork();
	if (!child) {
		if (setgid(65533) || setuid(65533)) _exit(2);
		struct timespec child_time = {0};
		_exit(clock_settime(CLOCK_REALTIME, &child_time) < 0 && errno == EPERM ? 0 : 1);
	}
	status = 0;
	bool child_ok = child > 0 && waitpid(child, &status, 0) == child &&
		WIFEXITED(status) && WEXITSTATUS(status) == 0;
	state.pid = child;
	state.received = false;
	clock_gettime(CLOCK_MONOTONIC, &deadline);
	deadline.tv_sec++;
	while (sub >= 0 && !state.received) {
		clock_gettime(CLOCK_MONOTONIC, &now);
		if (now.tv_sec > deadline.tv_sec ||
			(now.tv_sec == deadline.tv_sec && now.tv_nsec >= deadline.tv_nsec)) break;
		if (ipcbus_poll(bus, 10) < 0 && errno != EINTR) break;
	}
	state.pid = getpid();
	int log_size = klogctl(SYSLOG_ACTION_SIZE_BUFFER, NULL, 0);
	char *kernel_log = log_size > 0 ? malloc((size_t)log_size + 1) : NULL;
	int log_length = kernel_log ? klogctl(SYSLOG_ACTION_READ_ALL, kernel_log, log_size) : -1;
	if (log_length >= 0) kernel_log[log_length] = 0;
	ktest_check(child_ok && state.received && log_length >= 0 &&
		strstr(kernel_log, "avc: denied { sys_time }") != NULL &&
		strstr(kernel_log, "scontext=unknown tcontext=unknown tclass=capability") != NULL,
		"audit: kmsg includes the denial and security contexts");
	free(kernel_log);
	child = fork();
	if (!child) {
		if (setgid(65532) || setuid(65532))
			_exit(2);
		int size = klogctl(SYSLOG_ACTION_SIZE_BUFFER, NULL, 0);
		char *log = size > 0 ? malloc((size_t)size + 1) : NULL;
		int length = log ? klogctl(SYSLOG_ACTION_READ_ALL, log, size) : -1;
		if (length < 0)
			_exit(3);
		log[length] = 0;
		char *line = strstr(log, "avc: denied { sys_time }");
		if (!line)
			_exit(4);
		char *end = strchr(line, '\n');
		if (end)
			*end = 0;
		_exit(strstr(line, "pid=") && strstr(line, "uid=") &&
			strstr(line, "scontext=") && strstr(line, "tcontext=") &&
			strstr(line, "tclass=") && strstr(line, "result=") &&
			!strstr(line, "comm=") && !strstr(line, "exe=") &&
			!strstr(line, "path=") && !strstr(line, "object=") ? 0 : 5);
	}
	status = 0;
	ktest_check(child > 0 && waitpid(child, &status, 0) == child &&
		WIFEXITED(status) && WEXITSTATUS(status) == 0,
		"audit: unprivileged kmsg reader sees only documented fields");
	ktest_check(bus >= 0 && audit_replay(bus, state.pid) == 1,
		"audit: privileged reader replays capability denial");
	int64_t before = 0, after = 0;
	unsigned suppressed_before = 0, suppressed_after = 0, records = 0, logged = 0;
	int stats = audit_flood_page(bus, 0, &before, NULL, NULL, &suppressed_before);
	prctl(PR_SET_NAME, "lsm-deny", 0, 0, 0);
	for (unsigned index = 0; index < 20; index++) (void)clock_settime(CLOCK_REALTIME, &now);
	prctl(PR_SET_NAME, original, 0, 0, 0);
	stats |= audit_flood_page(bus, before, &after, &records, &logged, &suppressed_after);
	ktest_check(!stats && records == 20 && logged <= 10 &&
		suppressed_after >= suppressed_before + 20 - logged,
		"audit: flood limits kmsg and accounts for every denial");
	child = fork();
	if (!child) {
		struct __user_cap_header_struct header = { .version = _LINUX_CAPABILITY_VERSION_3 };
		struct __user_cap_data_struct caps[2] = {0};
		if (sub >= 0) close(sub);
		if (bus >= 0) ipcbus_destroy(bus);
		if (capset(&header, caps)) _exit(2);
		int unpriv = ipcbus_create();
		if (unpriv < 0) _exit(3);
		_exit(audit_replay(unpriv, state.pid) == -EACCES ? 0 : 1);
	}
	status = 0;
	ktest_check(child > 0 && waitpid(child, &status, 0) == child &&
		WIFEXITED(status) && WEXITSTATUS(status) == 0,
		"audit: uid zero without capabilities cannot replay ring");
	child = fork();
	if (!child) {
		if (sub >= 0) close(sub);
		if (bus >= 0) ipcbus_destroy(bus);
		if (setgid(65534) || setuid(65534)) _exit(2);
		int unpriv = ipcbus_create();
		if (unpriv < 0) _exit(3);
		_exit(audit_replay(unpriv, state.pid) == -EACCES ? 0 : 1);
	}
	status = 0;
	ktest_check(child > 0 && waitpid(child, &status, 0) == child &&
		WIFEXITED(status) && WEXITSTATUS(status) == 0,
		"audit: unprivileged reader cannot replay ring");
	/* A write clears set-id bits unless its caller has CAP_FSETID; that probe is no denial. */
	const char *probe = "/tmp/audit-fsetid-probe";
	int probe_fd = open(probe, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	bool probe_ok = probe_fd >= 0 && fchmod(probe_fd, 0666) == 0;
	if (probe_fd >= 0) close(probe_fd);
	child = fork();
	if (!child) {
		if (sub >= 0) close(sub);
		if (bus >= 0) ipcbus_destroy(bus);
		if (setgid(65531) || setuid(65531)) _exit(2);
		int fd = open(probe, O_WRONLY);
		if (fd < 0) _exit(3);
		_exit(write(fd, "x", 1) == 1 && close(fd) == 0 ? 0 : 4);
	}
	status = 0;
	child_ok = probe_ok && child > 0 && waitpid(child, &status, 0) == child &&
		WIFEXITED(status) && WEXITSTATUS(status) == 0;
	ktest_check(child_ok && bus >= 0 && audit_replay_cap(bus, child, CAP_FSETID) == 0,
		"audit: an unprivileged write that drops set-id bits records no capability denial");
	unlink(probe);
	if (sub >= 0) close(sub);
	if (bus >= 0) ipcbus_destroy(bus);
}

KTEST_ACCESS(audit_security_test, "audit-security", audit_security);

static void audit_flood(void)
{
	pid_t child = fork();
	if (!child) {
		struct timespec value = {0};
		if (setgid(42421) || setuid(42421))
			_exit(2);
		for (unsigned index = 0; index < 10000; index++) {
			errno = 0;
			if (clock_settime(CLOCK_REALTIME, &value) != -1 || errno != EPERM)
				_exit(3);
		}
		_exit(0);
	}
	int status = 0;
	ktest_check(child > 0 && waitpid(child, &status, 0) == child &&
		WIFEXITED(status) && WEXITSTATUS(status) == 0,
		"audit: unprivileged flood produces 10000 denials");
}

KTEST_ACCESS(audit_flood_test, "audit-flood", audit_flood);
