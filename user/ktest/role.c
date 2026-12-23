// SPDX-License-Identifier: LGPL-3.0-or-later
/*
 * System-role credentials and their exec-time transitions.
 */
#include<tests/wait.h>
#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<ipcbus.h>
#include<poll.h>
#include<pty.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/prctl.h>
#include<sys/wait.h>
#include<syscall.h>
#include<sys/syscall.h>
#include<time.h>
#include<unistd.h>
#include<task-role.h>
#include<pthread.h>
#include<sched.h>

extern bool service_role_path_valid(const char *source, const char *name);

extern char **environ;
extern int __clone(int(*fn)(void*),void*stack,uintn_t flags,void*arg,
	int*parent_tid,void*tls,int*child_tid);
#ifndef PR_AUX_SET_EXEC_ROLE
#define PR_AUX_SET_EXEC_ROLE 0x415801
#define PR_AUX_GRANT_ADMIN 1
#define PR_AUX_GRANT_ACCESSIBILITY 2
enum aux_role {
	AUX_ROLE_NONE,
	AUX_ROLE_SERVICE,
	AUX_ROLE_ADMIN,
	AUX_ROLE_MANAGER,
	AUX_ROLE_ACCESSIBILITY,
};
#endif
#ifndef CLONE_NEWUSER
#define CLONE_NEWUSER 0x10000000
#endif
#ifndef CLONE_NEWPID
#define CLONE_NEWPID 0x20000000
#endif

void ktest_check(bool ok, const char *what);
void ktest_skip(const char *what);
#define check ktest_check

struct clone_args {
	uint64_t flags;
	uint64_t pidfd;
	uint64_t child_tid;
	uint64_t parent_tid;
	uint64_t exit_signal;
	uint64_t stack;
	uint64_t stack_size;
	uint64_t tls;
	uint64_t set_tid;
	uint64_t set_tid_size;
	uint64_t cgroup;
};

static int role_probe_pid(const char *path)
{
	pid_t pid;
	if(!strcmp(path,"/proc/self/status"))return task_role(getpid());
	else if(sscanf(path,"/proc/%d/status",&pid)==1&&pid>0)return task_role(pid);
	else{
		// a report of role-probe, which names the role on its first line
		char text[128];
		int fd=open(path,O_RDONLY|O_CLOEXEC);
		ssize_t n=fd>=0?read(fd,text,sizeof(text)-1):-1;
		if(fd>=0)close(fd);
		if(n<=0)return -1;
		text[n]=0;
		if(strstr(text,"AuxRole:\tnone"))return AUX_ROLE_NONE;
		if(strstr(text,"AuxRole:\tservice"))return AUX_ROLE_SERVICE;
		if(strstr(text,"AuxRole:\tadmin"))return AUX_ROLE_ADMIN;
		if(strstr(text,"AuxRole:\tmanager"))return AUX_ROLE_MANAGER;
		if(strstr(text,"AuxRole:\taccessibility"))return AUX_ROLE_ACCESSIBILITY;
		return -1;
	}
}

static int secure_probe(void)
{
	char **env = environ;
	const uintptr_t *aux;

	if (!env)
		return -1;
	while (*env)
		env++;
	for (aux = (const uintptr_t *)(env + 1); aux[0]; aux += 2)
		if (aux[0] == 23)
			return aux[1] != 0;
	return -1;
}

static int role_probe(void)
{
	return role_probe_pid("/proc/self/status");
}

static int wait_status(pid_t pid)
{
	int status;

	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
		return -1;
	return WEXITSTATUS(status);
}

static int child_exec(void (*test)(void))
{
	pid_t pid = fork();

	if (!pid) {
		test();
		_exit(0);
	}
	return pid > 0 ? wait_status(pid) : -1;
}

static void direct_exec(void)
{
	char *argv[] = {"ktest", "--role-probe", "direct", NULL};
	char *envp[] = {"PATH=/bin", NULL};

	execve("/bin/ktests", argv, envp);
	_exit(127);
}

static void pending_untrusted_exec(void)
{
	_exit(prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_SERVICE, "logd", 0, 0) < 0 &&
		errno == EPERM ? 0 : 1);
}

static void admin_denied_exec(void)
{
	_exit(prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_ADMIN, 0, 0, 0) < 0 &&
		errno == EPERM ? 0 : 1);
}

static void user_namespace_unsupported(void)
{
	struct clone_args args = {.flags = CLONE_NEWUSER, .exit_signal = SIGCHLD};
	int original = role_probe();
	pid_t pid = (pid_t)syscall(SYS_clone3, &args, sizeof(args), 0, 0, 0, 0);

	if (!pid)
		_exit(1);
	if (pid > 0)
		(void)wait_status(pid);
	_exit(pid == -EINVAL && role_probe() == original ? 0 : 2);
}

static void pid_namespace_manager(void)
{
	struct clone_args args = {.flags = CLONE_NEWPID, .exit_signal = SIGCHLD};
	pid_t pid = (pid_t)syscall(SYS_clone3, &args, sizeof(args), 0, 0, 0, 0);

	if (pid < 0)
		_exit(2);
	if (!pid) {
		ipcbus_result reply = {0};
		int bus = ipcbus_create();
		int result = bus >= 0 ? ipcbus_call_method(bus, "/kernel/boot",
			"CoreReady", NULL, &reply) : -1;
		bool denied = result >= 0 && (reply.status == -EPERM || reply.status == -EACCES);

		if (bus >= 0) {
			ipcbus_result_release(bus, &reply);
			ipcbus_destroy(bus);
		}
		_exit(getpid() == 1 && role_probe() == AUX_ROLE_NONE && denied ? 0 : 3);
	}
	_exit(wait_status(pid) == 0 ? 0 : 6);
}

static void*namespace_thread(void*arg){
	char byte;
	int*pipefd=arg;
	(void)read(pipefd[0],&byte,1);
	return NULL;
}

static void namespace_threads_denied(void){
	pthread_t thread;
	int pipefd[2];
	int ns=open("/proc/self/ns/user",O_RDONLY|O_CLOEXEC);
	if(ns<0||pipe(pipefd)||pthread_create(&thread,NULL,namespace_thread,pipefd))_exit(1);
	bool unshare_denied=unshare(CLONE_NEWUSER)<0&&errno==EINVAL;
	bool setns_denied=setns(ns,CLONE_NEWUSER)<0&&errno==EINVAL;
	(void)write(pipefd[1],"x",1);
	pthread_join(thread,NULL);
	close(pipefd[0]);
	close(pipefd[1]);
	close(ns);
	_exit(unshare_denied&&setns_denied?0:2);
}

static int namespace_vm_child(void*arg){
	(void)arg;
	return 3;
}

static void namespace_vm_denied(void){
	char*stack=malloc(65536);
	if(!stack)_exit(4);
	const uintn_t variants[]={CLONE_NEWUSER|0x100|SIGCHLD,CLONE_NEWUSER|0x10900};
	for(size_t index=0;index<sizeof(variants)/sizeof(variants[0]);index++){
		pid_t child=__clone(namespace_vm_child,stack+65536,variants[index],NULL,NULL,NULL,NULL);
		if(child>0){wait_status(child);_exit(1);}
		if(child!=-EINVAL)_exit(2);
	}
	_exit(0);
}

int role_probe_main(int argc, char **argv)
{
	int role = role_probe();

	if (argc != 3)
		return 127;
	if (!strcmp(argv[2], "direct"))
		return role == AUX_ROLE_NONE && secure_probe() == 0 ? 0 : 1;
	if (!strcmp(argv[2], "admin"))
		return role == AUX_ROLE_ADMIN && secure_probe() == 1 ? 0 : 3;
	return 127;
}

static int service_role_probe(const char *unit, const char *output)
{
	ipcbus_value *args = ipcbus_value_map();
	ipcbus_result reply = {0};
	int bus = ipcbus_create(), result = -1;

	unlink(output);
	if (!args || bus < 0)
		goto out;
	ipcbus_value_set(args, "name", ipcbus_value_string(unit));
	if (ipcbus_call_method(bus, "/system/esysmgr", "Start", args, &reply) < 0 || reply.status < 0)
		goto out;
	test_wait_loop_state("role probe publishes its PID","path=%s result=%d",output,result) {
		result = role_probe_pid(output);
		if (result >= 0)
			break;
		usleep(50000);
	}
out:
	if (bus >= 0) {
		ipcbus_result_release(bus, &reply);
		ipcbus_destroy(bus);
	}
	ipcbus_value_free(args);
	return result;
}

static bool role_probe_unit_uses_dedicated_binary(void)
{
	char text[1024];
	ssize_t n;
	int fd = open("/kifs/etc/esysmgr/units/role-probe.yaml",
		O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return false;
	n = read(fd, text, sizeof(text) - 1);
	close(fd);
	if (n <= 0)
		return false;
	text[n] = 0;
	return strstr(text, "command: /bin/role-probe2 ") != NULL;
}

/* Start a probe unit and wait until its report has marker in it. */
bool service_report(const char *unit, const char *output,
	const char *marker, char *text, size_t size)
{
	ipcbus_value *args = ipcbus_value_map();
	ipcbus_result reply = {0};
	int bus = ipcbus_create();
	bool found = false;
	struct timespec start, now;

	unlink(output);
	text[0] = 0;
	if (!args || bus < 0)
		goto out;
	clock_gettime(CLOCK_MONOTONIC, &start);
	ipcbus_value_set(args, "name", ipcbus_value_string(unit));
	if (ipcbus_call_method(bus, "/system/esysmgr", "Start", args, &reply) < 0 || reply.status < 0)
		goto out;
	test_wait_loop_state("role probe reports","unit=%s found=%d",unit,found) {
		int fd = open(output, O_RDONLY | O_CLOEXEC);
		ssize_t n = fd < 0 ? -1 : read(fd, text, size - 1);

		if (fd >= 0)
			close(fd);
		if (n > 0) {
			text[n] = 0;
			found = strstr(text, marker) != NULL;
			if (found)
				break;
		}
		/* A probe that never says what it was started for is a failure, not a wait for the whole run */
		clock_gettime(CLOCK_MONOTONIC, &now);
		if (now.tv_sec - start.tv_sec >= 60)
			break;
		usleep(50000);
	}
out:
	if (bus >= 0) {
		ipcbus_result_release(bus, &reply);
		ipcbus_destroy(bus);
	}
	ipcbus_value_free(args);
	return found;
}

/* The status CoreReady gave a probe of this variant, or INT_MIN without a report. */
static char ipc_last_text[256];

static int ipc_probe_status(const char *variant, bool *unsupported)
{
	char unit[64], output[64], text[256];
	const char *at;

	snprintf(unit, sizeof(unit), "test-role-ipc-%s", variant);
	snprintf(output, sizeof(output), "/run/role-ipc-%s", variant);
	*unsupported = false;
	if (!service_report(unit, output, "Call:", text, sizeof(text)))
		return INT_MIN;
	if (strstr(text, "Userns:\tunsupported")) {
		*unsupported = true;
		return INT_MIN;
	}
	strlcpy(ipc_last_text, text, sizeof(ipc_last_text));
	at = strstr(text, "CoreReady:\t");
	return at ? atoi(at + 11) : INT_MIN;
}

/*
 * What the session scope service of esysmgr said to the last probe, which asked
 * it about a scope that is not there: a caller it lets in as a full root admin
 * gets no such scope, any other the access denied.
 */
static int ipc_sessions_status(void)
{
	const char *at = strstr(ipc_last_text, "Sessions:\t");

	return at ? atoi(at + 10) : INT_MIN;
}

/*
 * Refused by the service, which says access denied: the caller is no full root
 * admin and no service that may make session scopes. Not EPERM, which is the
 * bus's own answer when it stopped the call before the service saw it.
 */
static bool ipc_sessions_denied(void)
{
	return ipc_sessions_status() == -EACCES;
}

static void test_role_ipc(void)
{
	bool unsupported;
	int status;

	status = ipc_probe_status("admin", &unsupported);
	check(status == 0, "a root admin shell may report core ready again");
	check(strstr(ipc_last_text, "Dumpable:\t0") != NULL,
		"an admin process may make itself dumpable");
	check(ipc_sessions_status() == -ENOENT,
		"the session scope service lets a root admin shell in: it finds no such scope");
	status = ipc_probe_status("fork", &unsupported);
	check(status == 0, "a root admin shell keeps admin through fork and exec");
	check(ipc_sessions_status() == -ENOENT, "and so does it for the admin that kept admin through fork and exec");
	status = ipc_probe_status("none", &unsupported);
	check(status == -EPERM, "root with every capability and no admin role is refused");
	check(ipc_sessions_denied(), "the session scope service denies root with no admin role");
	status = ipc_probe_status("ruid", &unsupported);
	check(status == -EPERM, "admin whose real uid is not root is refused");
	check(ipc_sessions_denied(),
		"the session scope service denies an admin whose real uid is not root");
	status = ipc_probe_status("euid", &unsupported);
	bool euid_denied = status == -EPERM || status == -EACCES;
	bool euid_role_cleared = strstr(ipc_last_text, "AuxRole:\tnone") != NULL &&
		strstr(ipc_last_text, "Uid:\t0\t2000\t2000") != NULL;
	check(euid_denied && euid_role_cleared,
		"admin with a non-root effective uid is refused with the role cleared");
	check(ipc_sessions_denied(),
		"the session scope service denies an admin whose effective uid is not root");
	status = ipc_probe_status("nocap", &unsupported);
	check(status == -EPERM, "admin with CAP_SYS_ADMIN dropped is refused");
	check(ipc_sessions_denied(), "the session scope service denies an admin with CAP_SYS_ADMIN dropped");
	status = ipc_probe_status("ptrace", &unsupported);
	check(status == -EPERM, "admin with CAP_SYS_PTRACE dropped is no full root and is refused");
	check(ipc_sessions_denied(),
		"the session scope service denies an admin with any capability dropped, not CAP_SYS_ADMIN alone");
	status = ipc_probe_status("service", &unsupported);
	check(status == -EPERM && strstr(ipc_last_text, "AuxRole:\tnone") != NULL,
		"root left by a service's exec is no admin: refused, with no role");
	check(ipc_sessions_denied(), "the session scope service denies root left by a service's exec");
	status = ipc_probe_status("service-fork", &unsupported);
	check(status == -EPERM && strstr(ipc_last_text, "AuxRole:\tnone") != NULL,
		"root left by a service's fork and exec is no admin");
	check(ipc_sessions_denied(), "the session scope service denies root left by a service's fork and exec");
	status = ipc_probe_status("service-ids", &unsupported);
	check(status == -EPERM && strstr(ipc_last_text, "AuxRole:\tnone") != NULL,
		"a service that changed its user ids and then execs is no admin");
	check(ipc_sessions_denied(), "the session scope service denies a service that changed its user ids and then execs");
	status = ipc_probe_status("drop", &unsupported);
	check(status == -EPERM && strstr(ipc_last_text, "AuxRole:\tnone") != NULL,
		"an admin worker that serves a user that is not root becomes none");
	check(ipc_sessions_denied(), "the session scope service denies an admin worker that serves a user that is not root");
	status = ipc_probe_status("keep", &unsupported);
	check(status == 0 && strstr(ipc_last_text, "AuxRole:\tadmin") != NULL,
		"an admin worker that serves root stays admin");
	check(ipc_sessions_status() == -ENOENT, "and the session scope service lets it in: it finds no such scope");
	status = ipc_probe_status("userns", &unsupported);
	if (unsupported)
		ktest_skip("root in a user namespace is refused: user namespaces are disabled");
	else
		check(status == -EPERM, "root in a user namespace is refused");
}

static bool priv_probe_none(const char *variant)
{
	char unit[64], output[64], text[256];

	snprintf(unit, sizeof(unit), "test-role-priv-%s", variant);
	snprintf(output, sizeof(output), "/run/role-priv-%s", variant);
	return service_report(unit, output, "AuxRole:", text, sizeof(text)) &&
		strstr(text, "AuxRole:\tnone");
}

static void test_role_grants(void)
{
	char text[256];

	check(priv_probe_none("suid-user"),
		"a setuid-root exec never makes a non-admin task admin");
	check(priv_probe_none("drop-exec"),
		"admin does not return at exec after root is given up");
	check(priv_probe_none("drop-suid"),
		"admin does not return at a setuid-root exec after root is given up");
	check(priv_probe_none("nnp"), "no_new_privs ends admin at exec");
	check(priv_probe_none("noroot"), "SECBIT_NOROOT ends admin at exec");

	check(service_report("test-role-name-spoof", "/run/role-name-spoof",
		"Spoof:", text, sizeof(text)) && strstr(text, "admin=0"),
		"a task named like the role line is no admin to the role check");
	check(service_report("test-role-grant-root", "/run/role-grant-root",
		"AuxRole:", text, sizeof(text)) && strstr(text, "AuxRole:\tadmin"),
		"a service with the grant opens a root shell as admin (ssh root session path)");
	check(service_report("test-role-console-root", "/run/role-console-root",
		"AuxRole:", text, sizeof(text)) && strstr(text, "AuxRole:\tadmin") &&
		strstr(text, "Uid:\t0\t0\t0\t0"),
		"console login of the root account yields an admin uid 0 shell, from a login that was not admin before");
	check(service_report("test-role-console-user", "/run/role-console-user",
		"AuxRole:", text, sizeof(text)) && strstr(text, "AuxRole:\tnone") &&
		strstr(text, "Uid:\t2000\t2000\t2000\t2000") && strstr(text, "Groups:\t \n"),
		"console login of a non-root account yields an ordinary shell as that account, with none of the caller's groups");
	check(service_report("test-role-console-minus", "/run/role-console-minus",
		"Login:", text, sizeof(text)) && strstr(text, "Login:\trefused"),
		"console login refuses an account whose user id is -1, which setresuid would keep");
	check(service_report("test-role-grant-nogrant", "/run/role-grant-nogrant",
		"AuxRole:", text, sizeof(text)) && strstr(text, "AuxRole:\tnone"),
		"a service without the grant opens a root shell with no role");
	check(service_report("test-role-grant-groups", "/run/role-grant-groups",
		"AuxRole:", text, sizeof(text)) && strstr(text, "AuxRole:\tnone"),
		"changing the groups before asking for admin ends the grant");
	check(service_report("test-role-grant-user", "/run/role-grant-user",
		"AuxRole:", text, sizeof(text)) && strstr(text, "AuxRole:\tnone"),
		"a service opens a non-root user's shell with no role (ssh non-root session path)");
	check(service_report("test-role-grant-dropped", "/run/role-grant-dropped",
		"AuxRole:", text, sizeof(text)) && strstr(text, "AuxRole:\tnone"),
		"a service that dropped its admin grant opens no admin shell, even for root (ssh session of a non-root user)");
}

/* The real getty, started as the unit it is, on a PTY: what a person at a console meets. */
struct getty_term {
	int master;
	size_t len;
	char seen[4096];
};

static int unit_start(const char *unit)
{
	ipcbus_value *args = ipcbus_value_map();
	ipcbus_result reply = {0};
	int bus = ipcbus_create(), result = -1;

	if (args && bus >= 0) {
		ipcbus_value_set(args, "name", ipcbus_value_string(unit));
		if (ipcbus_call_method(bus, "/system/esysmgr", "Start", args, &reply) >= 0 && reply.status >= 0)
			result = 0;
	}
	if (bus >= 0) {
		ipcbus_result_release(bus, &reply);
		ipcbus_destroy(bus);
	}
	ipcbus_value_free(args);
	return result;
}

/* Read the terminal until text is in what it wrote; with a line, until that line is whole. */
static char *getty_expect(struct getty_term *t, const char *text, bool line)
{
	size_t n = strlen(text);
	char *at = NULL;
	struct timespec start, now;

	clock_gettime(CLOCK_MONOTONIC, &start);
	test_wait_loop_state(text, "seen=%zu", t->len) {
		struct pollfd p = {.fd = t->master, .events = POLLIN};
		ssize_t got;

		at = memmem(t->seen, t->len, text, n);
		if (at && (!line || memchr(at, '\n', t->len - (size_t)(at - t->seen))))
			break;
		at = NULL;
		/* A terminal that never says it is a failure, not a wait for the whole run */
		clock_gettime(CLOCK_MONOTONIC, &now);
		if (now.tv_sec - start.tv_sec >= 30)
			break;
		if (t->len == sizeof(t->seen) - 1) {
			memmove(t->seen, t->seen + sizeof(t->seen) / 2, sizeof(t->seen) / 2 - 1);
			t->len = sizeof(t->seen) / 2 - 1;
		}
		if (poll(&p, 1, 100) > 0) {
			got = read(t->master, t->seen + t->len, sizeof(t->seen) - 1 - t->len);
			if (got <= 0)
				break;
			t->len += (size_t)got;
			t->seen[t->len] = 0;
		}
	}
	return at;
}

/* The value of a status field in what the terminal wrote, up to its line end. */
static void getty_field(struct getty_term *t, const char *key, char *out, size_t size)
{
	char *at = memmem(t->seen, t->len, key, strlen(key));
	size_t n = 0;

	out[0] = 0;
	if (!at)
		return;
	at += strlen(key);
	while (at + n < t->seen + t->len && at[n] != '\r' && at[n] != '\n' && n < size - 1) {
		out[n] = at[n];
		n++;
	}
	out[n] = 0;
}

/* The task whose status carries role, as the login that is waiting for its account does. */
static pid_t task_with_role(const char *role)
{
	struct entry {
		uint64_t ino;
		int64_t off;
		uint16_t reclen;
		uint8_t type;
		char name[];
	};
	char *text = malloc(8192), line[128], path[64];
	union { uint64_t align; char bytes[1024]; } buf;
	int dir = open("/proc", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	pid_t found = -1;
	ssize_t length;

	snprintf(line, sizeof(line), "\nAuxRole:\t%s\n", role);
	while (text && dir >= 0 && found < 0 && (length = getdents64(dir, buf.bytes, sizeof(buf.bytes))) > 0) {
		for (ssize_t at = 0; at < length && found < 0;) {
			struct entry *entry = (void *)(buf.bytes + at);
			int fd;
			ssize_t n;

			if (entry->reclen < offsetof(struct entry, name) + 1 || entry->reclen > length - at)
				break;
			at += entry->reclen;
			if (atoi(entry->name) <= 0)
				continue;
			snprintf(path, sizeof(path), "/proc/%s/status", entry->name);
			fd = open(path, O_RDONLY | O_CLOEXEC);
			n = fd < 0 ? -1 : read(fd, text, 8191);
			if (fd >= 0)
				close(fd);
			if (n > 0) {
				text[n] = 0;
				if (strstr(text, line))
					found = atoi(entry->name);
			}
		}
	}
	if (dir >= 0)
		close(dir);
	free(text);
	return found;
}

struct getty_login {
	bool refused;
	char waiting[64], role[64], uid[64], groups[64];
};

/* Run unit on a new PTY, give it account, and read what the shell's own children are. */
static bool getty_login(const char *unit, const char *account, struct getty_login *r)
{
	static struct getty_term t;
	char tty[64], role[96], command[64];
	int slave;
	pid_t pid;
	bool ok = false;

	memset(r, 0, sizeof(*r));
	memset(&t, 0, sizeof(t));
	if (openpty(&t.master, &slave, tty, NULL, NULL))
		return false;
	unlink("/run/getty-pty-tty");
	if (symlink(tty, "/run/getty-pty-tty") || unit_start(unit) < 0 || !getty_expect(&t, "login: ", false))
		goto out;
	snprintf(role, sizeof(role), "service %s", unit);
	pid = task_with_role(role);
	if (pid > 0)
		strlcpy(r->waiting, role, sizeof(r->waiting));
	t.len = 0;
	snprintf(command, sizeof(command), "%s\n", account);
	if (write(t.master, command, strlen(command)) < 0)
		goto out;
	if (strstr(account, "minus")) {
		r->refused = getty_expect(&t, "Login incorrect", false) != NULL;
		ok = true;
		goto out;
	}
	t.len = 0;
	if (write(t.master, "cat /proc/self/status\n", 22) != 22 || !getty_expect(&t, "AuxRole:\t", true))
		goto out;
	getty_field(&t, "AuxRole:\t", r->role, sizeof(r->role));
	getty_field(&t, "\nUid:\t", r->uid, sizeof(r->uid));
	getty_field(&t, "\nGroups:\t", r->groups, sizeof(r->groups));
	ok = write(t.master, "exit\n", 5) == 5;
	test_wait_loop("the shell of the login ends") {
		char path[64];

		snprintf(path, sizeof(path), "/proc/%d/status", (int)pid);
		if (pid <= 0 || access(path, F_OK))
			break;
		usleep(50000);
	}
out:
	close(slave);
	close(t.master);
	unlink("/run/getty-pty-tty");
	return ok;
}

static void test_getty_pty(void)
{
	struct getty_login r;

	check(getty_login("test-getty-pty-root", "root", &r) &&
		!strcmp(r.waiting, "service test-getty-pty-root") &&
		!strcmp(r.role, "admin") && !strcmp(r.uid, "0\t0\t0\t0"),
		"getty waits for the account as its service, not admin, and a root login is an admin shell");
	check(getty_login("test-getty-pty-user", "logintest", &r) &&
		!strcmp(r.waiting, "service test-getty-pty-user") &&
		!strcmp(r.role, "none") && !strcmp(r.uid, "2001\t2001\t2001\t2001") && !strcmp(r.groups, " "),
		"a console login of an ordinary account is that account's shell with no role and no groups");
	check(getty_login("test-getty-pty-minus", "loginminus", &r) && r.refused,
		"a console login refuses an account whose id is -1");
	check(getty_login("test-getty-login-root", "root", &r) &&
		!strcmp(r.waiting, "service test-getty-login-root") &&
		!strcmp(r.role, "none") && !strcmp(r.uid, "0\t0\t0\t0"),
		"a login program chosen with -l starts without the grant: root gets no role");
	check(getty_login("test-getty-login-user", "logintest", &r) &&
		!strcmp(r.role, "none") && !strcmp(r.uid, "2001\t2001\t2001\t2001") && !strcmp(r.groups, " "),
		"a login program chosen with -l logs an ordinary account in the same way");
}

static void test_role_unit_paths(void)
{
	check(service_role_path_valid(
		"/kifs/etc/esysmgr/units/role-probe.yaml", "role-probe"),
		"a trusted unit accepts an exact role path");
	check(!service_role_path_valid(
		"/kifs/etc/esysmgr/units/role-probe.conf", "role-probe"),
		"a wrong suffix is rejected");
	check(!service_role_path_valid(
		"/kifs/etc/esysmgr/units/nested/role-probe.yaml", "role-probe"),
		"a nested trusted path is rejected");
	check(!service_role_path_valid(
		"/kifs/etc/esysmgr/units/role-probe-extra.yaml", "role-probe"),
		"a lookalike name is rejected");
}

void test_roles(void)
{
	int manager_role;

	test_role_unit_paths();
	check(role_probe_unit_uses_dedicated_binary(),
		"the role transition unit invokes the dedicated role-probe2 binary");
	check(child_exec(direct_exec) == 0, "ordinary exec starts with no role");
	check(child_exec(pending_untrusted_exec) == 0,
		"ordinary root cannot request a service role");
	check(child_exec(admin_denied_exec) == 0,
		"only an admin grantor can request an admin role");
	check(child_exec(user_namespace_unsupported) == 0,
		"an unsupported user namespace request preserves the role");
	check(child_exec(pid_namespace_manager) == 0,
		"PID namespace identity cannot create the manager role");
	check(child_exec(namespace_threads_denied)==0,
		"threaded processes cannot unshare or join user namespaces");
	check(child_exec(namespace_vm_denied)==0,
		"a user namespace cannot share memory or join a thread group");

	manager_role = role_probe_pid("/proc/1/status");
	check(manager_role == AUX_ROLE_MANAGER,
		"the initial process keeps the manager role");
	check(service_role_probe("role-probe", "/run/role-probe") == AUX_ROLE_SERVICE,
		"an immutable kifs service has the service role");
	check(service_role_probe("test-role-accessibility", "/run/role-accessibility") ==
		AUX_ROLE_ACCESSIBILITY,
		"the stamped accessibility service keeps its role on same-image exec");
	check(service_role_probe("test-role-accessibility-other",
		"/run/role-accessibility-other") == AUX_ROLE_NONE,
		"the stamped accessibility service loses its role on other-image exec");
	check(service_role_probe("test-role-service-egid",
		"/run/role-service-egid")==AUX_ROLE_SERVICE,
		"an active service keeps its role across an effective-group change");
	check(service_role_probe("test-role-accessibility-egid",
		"/run/role-accessibility-egid")==AUX_ROLE_NONE,
		"an accessibility role is cleared by an effective-group change");
	check(service_role_probe("test-role-pending-service-egid",
		"/run/role-pending-service-egid")==AUX_ROLE_NONE,
		"an effective-group change clears a pending service transition");
	check(service_role_probe("test-role-pending-accessibility-egid",
		"/run/role-pending-accessibility-egid")==AUX_ROLE_NONE,
		"an effective-group change clears a pending accessibility transition");
	check(service_role_probe("test-role-service", "/run/role-exec") == AUX_ROLE_NONE,
		"ordinary exec clears a service role");
	check(service_role_probe("test-role-admin", "/run/role-admin") == AUX_ROLE_ADMIN,
		"an immutable kifs service can grant the admin role");
	check(service_role_probe("test-role-userns", "/run/role-userns") == AUX_ROLE_SERVICE,
		"a rejected user namespace request preserves the service role");
	check(service_role_probe("test-role-admin-drop", "/run/role-admin-drop") == AUX_ROLE_NONE,
		"giving up all root user IDs clears the admin role");
	check(service_role_probe("test-role-pending-admin-drop","/run/role-pending-admin-drop")==AUX_ROLE_NONE,
		"giving up root before exec clears a pending admin grant");
	test_role_ipc();
	test_role_grants();
	test_getty_pty();
}
