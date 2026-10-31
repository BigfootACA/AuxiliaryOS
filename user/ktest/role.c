// SPDX-License-Identifier: LGPL-3.0-or-later
/*
 * System-role credentials and their exec-time transitions.
 */
#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdint.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/prctl.h>
#include<sys/wait.h>
#include<syscall.h>
#include<unistd.h>

extern char **environ;
#ifndef PR_AUX_SET_EXEC_ROLE
#define PR_AUX_SET_EXEC_ROLE 0x415801
#define PR_AUX_GRANT_ADMIN 1
enum aux_role {
	AUX_ROLE_NONE,
	AUX_ROLE_SERVICE,
	AUX_ROLE_ADMIN,
	AUX_ROLE_MANAGER,
};
#endif
#ifndef SYS_clone3
#define SYS_clone3 435
#endif
#ifndef CLONE_NEWUSER
#define CLONE_NEWUSER 0x10000000
#endif
#ifndef CLONE_NEWPID
#define CLONE_NEWPID 0x20000000
#endif

void ktest_check(bool ok, const char *what);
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
	char *text = calloc(1, 8192);
	ssize_t n = 0;
	int fd = text ? open(path, O_RDONLY | O_CLOEXEC) : -1;

	if (fd >= 0)
		n = read(fd, text, 8191);

	if (fd >= 0)
		close(fd);
	if (n <= 0) {
		free(text);
		return -1;
	}
	int role = AUX_ROLE_NONE;
	text[n] = 0;
	if (strstr(text, "AuxRole:\tmanager"))
		role = AUX_ROLE_MANAGER;
	else if (strstr(text, "AuxRole:\tservice"))
		role = AUX_ROLE_SERVICE;
	else if (strstr(text, "AuxRole:\tadmin"))
		role = AUX_ROLE_ADMIN;
	free(text);
	return role;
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
	char *argv[] = {"ktest", "--role-probe", "direct", NULL};
	char *envp[] = {"PATH=/bin", NULL};

	if (prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_SERVICE, "logd", 0, 0))
		_exit(2);
	execve("/bin/ktests", argv, envp);
	_exit(errno == EPERM ? 128 + EPERM : 127);
}

static void admin_denied_exec(void)
{
	char *argv[] = {"ktest", "--role-probe", "admin", NULL};
	char *envp[] = {"PATH=/bin", NULL};

	if (!prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_ADMIN, 0,
		PR_AUX_GRANT_ADMIN, 0))
		_exit(0);
	if (errno != EPERM)
		_exit(2);
	execve("/bin/ktests", argv, envp);
	_exit(127);
}

static void user_namespace_clear(void)
{
	struct clone_args args = {.flags = CLONE_NEWUSER, .exit_signal = SIGCHLD};
	pid_t pid = (pid_t)syscall(SYS_clone3, &args, sizeof(args), 0, 0, 0, 0);

	if (pid < 0)
		_exit(1);
	if (!pid)
		_exit(role_probe() == AUX_ROLE_NONE ? 0 : 2);
	_exit(wait_status(pid) == 0 ? 0 : 3);
}

static void pid_namespace_manager(void)
{
	struct clone_args args = {.flags = CLONE_NEWPID, .exit_signal = SIGCHLD};
	int sync[2], result;
	char token;
	pid_t pid = (pid_t)syscall(SYS_clone3, &args, sizeof(args), 0, 0, 0, 0);

	if (pipe(sync))
		_exit(1);
	if (pid < 0)
		_exit(2);
	if (!pid) {
		pid_t child;

		close(sync[0]);
		if (role_probe() != AUX_ROLE_MANAGER)
			_exit(3);
		child = fork();
		if (child == 0) {
			char *argv[] = {"ktest", "--role-probe", "direct", NULL};
			char *envp[] = {"PATH=/bin", NULL};

			execve("/bin/ktests", argv, envp);
			_exit(4);
		}
		result = wait_status(child);
		if (write(sync[1], &result, 1) != 1)
			_exit(5);
		_exit(0);
	}
	close(sync[1]);
	if (read(sync[0], &token, 1) != 1)
		result = -1;
	else
		result = (unsigned char)token;
	close(sync[0]);
	wait_status(pid);
	_exit(result == 0 ? 0 : 6);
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

static int service_role_probe(void)
{
	char text[64];
	int fd;
	ssize_t n;

	if (prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_NONE, 0, 0, 0))
		return 0;
	for (unsigned int attempt = 0; attempt < 200; attempt++) {
		fd = open("/run/role-probe", O_RDONLY | O_CLOEXEC);
		n = fd >= 0 ? read(fd, text, sizeof(text) - 1) : -1;
		if (fd >= 0)
			close(fd);
		if (n > 0) {
			text[n] = 0;
			return strstr(text, "AuxRole:\tservice") != NULL;
		}
		usleep(50000);
	}
	return 0;
}

static void service_probe_start(void);
void role_service_start(void);

void test_roles(void)
{
	int manager_role;

	check(child_exec(direct_exec) == 0, "ordinary exec starts with no role");
	check(child_exec(pending_untrusted_exec) == 128 + EPERM,
		"a pending role cannot execute an untrusted image");
	check(child_exec(admin_denied_exec) == 0,
		"only an admin grantor can request an admin role");
	check(child_exec(user_namespace_clear) == 0,
		"entering a user namespace clears a role");
	check(child_exec(pid_namespace_manager) == 0,
		"PID namespace identity cannot create the manager role");

	manager_role = role_probe_pid("/proc/1/status");
	check(manager_role == AUX_ROLE_MANAGER,
		"the initial process keeps the manager role");
	(void)prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_NONE, 0, 0, 0);
	role_service_start();
	check(service_role_probe() == 1,
		"a kifs service has the service role");
}

static void service_probe_start(void)
{
	static char *argv[] = {"esysctl", "start", "role-probe", NULL};
	static char *envp[] = {"PATH=/bin:/sbin:/usr/bin:/usr/sbin", NULL};

	execve("/bin/esysctl", argv, envp);
	_exit(127);
}

void role_service_start(void)
{
	(void)child_exec(service_probe_start);
}
