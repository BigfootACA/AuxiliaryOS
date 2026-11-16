/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <syscall.h>
#include <tests/wait.h>
#include <unistd.h>

#if defined(__x86_64__)
#define SYS_FLOCK 73
#define SYS_SETITIMER 38
#elif defined(__arm__)
#define SYS_FLOCK 143
#define SYS_SETITIMER 104
#else
#define SYS_FLOCK 32
#define SYS_SETITIMER 103
#endif
#define LOCK_EX 2
#define LOCK_NB 4

extern void ktest_check(bool ok, const char *what);

static int lock_file(int fd, int operation)
{
	return (int)syscall(SYS_FLOCK, fd, operation, 0, 0, 0, 0);
}

static struct flock range_lock(short type, off_t start, off_t length)
{
	return (struct flock){
	    .l_type = type, .l_whence = SEEK_SET, .l_start = start, .l_len = length};
}

static volatile sig_atomic_t lock_signal;

struct lock_itimerval {
#if defined(__arm__)
	struct { int32_t tv_sec, tv_usec; } interval, value;
#else
	struct timeval interval, value;
#endif
};

static void lock_signal_handler(int signal)
{
	(void)signal;
	lock_signal = 1;
}

static bool wait_child_sleeping(pid_t child)
{
	char path[64], state[512];
	uint64_t start = test_wait_now();
	snprintf(path, sizeof(path), "/proc/%d/stat", child);
	while (test_wait_now() - start < 10000) {
		int fd = open(path, O_RDONLY);
		int length = fd < 0 ? -1 : read(fd, state, sizeof(state) - 1);
		if (fd >= 0)
			close(fd);
		if (length <= 0)
			return false;
		state[length] = 0;
		char *end = strrchr(state, ')');
		if (end && end[1] == ' ' && end[2] == 'S')
			return true;
		if (end && end[1] == ' ' && (end[2] == 'Z' || end[2] == 'X'))
			return false;
		sched_yield();
	}
	return false;
}

static void test_lock_pid_namespaces(const char *path)
{
	int identities[2], events[2], release[2], status = 0;
	int owner = open(path, O_RDWR);
	struct flock lock = range_lock(F_WRLCK, 0, 1);
	if (owner < 0 || fcntl(owner, F_SETLK, &lock)) {
		ktest_check(false, "prepare PID namespace lock");
		if (owner >= 0)
			close(owner);
		return;
	}
	if (pipe(identities)) {
		ktest_check(false, "create PID identity pipe");
		close(owner);
		return;
	}
	if (pipe(events)) {
		ktest_check(false, "create PID event pipe");
		close(identities[0]);
		close(identities[1]);
		close(owner);
		return;
	}
	if (pipe(release)) {
		ktest_check(false, "create PID release pipe");
		close(identities[0]);
		close(identities[1]);
		close(events[0]);
		close(events[1]);
		close(owner);
		return;
	}
	pid_t outer = fork();
	if (!outer) {
		close(identities[0]);
		close(events[0]);
		close(release[1]);
		if (unshare(CLONE_NEWPID))
			_exit(1);
		pid_t inner = fork();
		if (!inner) {
			close(identities[1]);
			int fd = open(path, O_RDWR);
			struct flock probe = range_lock(F_WRLCK, 0, 1);
			struct flock held = range_lock(F_WRLCK, 1, 1);
			char result = fd >= 0 && fcntl(fd, F_GETLK, &probe) == 0 &&
				      probe.l_type == F_WRLCK && probe.l_pid == 0 &&
				      fcntl(fd, F_SETLK, &held) == 0;
			char byte;
			if (write(events[1], &result, 1) != 1 || read(release[0], &byte, 1) != 1)
				_exit(2);
			_exit(result ? 0 : 3);
		}
		close(events[1]);
		close(release[0]);
		if (inner < 0 || write(identities[1], &inner, sizeof(inner)) != sizeof(inner))
			_exit(4);
		_exit(test_waitpid(inner, &status, 0) == inner && WIFEXITED(status) &&
			      WEXITSTATUS(status) == 0
			  ? 0
			  : 5);
	}
	close(identities[1]);
	close(events[1]);
	close(release[0]);
	pid_t inner = -1;
	char result = 0;
	struct pollfd descriptors[2] = {{.fd = identities[0], .events = POLLIN},
					{.fd = events[0], .events = POLLIN}};
	if (outer > 0 && test_wait_poll(&descriptors[0], 1, -1) > 0 &&
	    read(identities[0], &inner, sizeof(inner)) == sizeof(inner) &&
	    test_wait_poll(&descriptors[1], 1, -1) > 0)
		read(events[0], &result, 1);
	struct flock probe = range_lock(F_WRLCK, 1, 1);
	ktest_check(result && inner > 0 && fcntl(owner, F_GETLK, &probe) == 0 &&
			probe.l_type == F_WRLCK && probe.l_pid == inner,
		    "range lock owner PID translates across namespaces");
	if (outer > 0) {
		(void)write(release[1], "x", 1);
		ktest_check(test_waitpid(outer, &status, 0) == outer && WIFEXITED(status) &&
				WEXITSTATUS(status) == 0,
			    "namespace lock owner exits cleanly");
	}
	close(identities[0]);
	close(events[0]);
	close(release[1]);
	close(owner);
}

void test_file_lock(void)
{
#if defined(__arm__)
	struct lock_itimerval arm_timer = {.value = {.tv_usec = 100000}}, arm_old = {0};
	void (*arm_handler)(int) = signal(SIGALRM, lock_signal_handler);
	lock_signal = 0;
	int arm_result = (int)syscall(SYS_SETITIMER, 0, (uintn_t)&arm_timer,
				      (uintn_t)&arm_old, 0, 0, 0);
	if (!arm_result)
		(void)poll(NULL, 0, 1000);
	ktest_check(!arm_result && lock_signal, "ARM setitimer delivers SIGALRM");
	if (!arm_result)
		(void)syscall(SYS_SETITIMER, 0, (uintn_t)&arm_old, 0, 0, 0, 0);
	signal(SIGALRM, arm_handler);
#endif
	const char *path = "/tmp/ktest-file-lock";
	int ready[2], release[2], status = 0;
	int owner = open(path, O_CREAT | O_RDWR | O_TRUNC, 0600);
	int contender = open(path, O_RDWR);
	char byte = 0;
	pid_t child;
	if (owner < 0 || contender < 0) {
		ktest_check(false, "open independent file lock descriptions");
		goto out;
	}
#if defined(__arm__)
	ktest_check(fchown(owner, (uid_t)-1, (gid_t)-1) == 0,
		    "ARM fchown does not collide with fcntl");
	ktest_check(listxattr(path, NULL, 0) >= 0,
		    "ARM listxattr does not collide with execve");
	pid_t exec_child = fork();
	if (!exec_child) {
		char *const args[] = {"/usr/bin/ktest", "--euid-probe", NULL};
		char *const env[] = {NULL};
		execve(args[0], args, env);
		_exit(127);
	}
	ktest_check(exec_child > 0 && waitpid(exec_child, &status, 0) == exec_child &&
			WIFEXITED(status) && WEXITSTATUS(status) == (geteuid() & 0xff),
		    "ARM execve does not collide with fcntl64");
#endif
	if (lock_file(owner, LOCK_EX)) {
		ktest_check(false, "acquire exclusive flock before fork");
		goto out;
	}
	if (pipe(ready)) {
		ktest_check(false, "create file lock readiness pipe");
		goto out;
	}
	if (pipe(release)) {
		ktest_check(false, "create file lock release pipe");
		close(ready[0]);
		close(ready[1]);
		goto out;
	}
	child = fork();
	if (!child) {
		close(ready[0]);
		close(release[1]);
		close(contender);
		if (write(ready[1], "r", 1) != 1 || read(release[0], &byte, 1) != 1)
			_exit(1);
		close(owner);
		_exit(0);
	}
	close(ready[1]);
	close(release[0]);
	if (child < 0) {
		ktest_check(false, "fork file lock owner");
		close(ready[0]);
		close(release[1]);
		goto out;
	}
	ktest_check(read(ready[0], &byte, 1) == 1, "child inherits locked description");
	close(owner);
	owner = -1;
	ktest_check(lock_file(contender, LOCK_EX | LOCK_NB) == -EWOULDBLOCK,
		    "child retains flock after parent closes");
	ktest_check(write(release[1], "x", 1) == 1, "release child lock owner");
	close(ready[0]);
	close(release[1]);
	ktest_check(waitpid(child, &status, 0) == child && WIFEXITED(status) &&
			WEXITSTATUS(status) == 0,
		    "child closes inherited description");
	ktest_check(lock_file(contender, LOCK_EX | LOCK_NB) == 0,
		    "last child close releases flock");
	close(contender);
	contender = -1;
	if (pipe(ready)) {
		ktest_check(false, "create killed owner readiness pipe");
		goto out;
	}
	child = fork();
	if (!child) {
		close(ready[0]);
		int fd = open(path, O_RDWR);
		if (fd < 0 || lock_file(fd, LOCK_EX) || write(ready[1], "r", 1) != 1)
			_exit(1);
		for (;;)
			pause();
	}
	close(ready[1]);
	if (child < 0) {
		ktest_check(false, "fork killable file lock owner");
		close(ready[0]);
		goto out;
	}
	ktest_check(read(ready[0], &byte, 1) == 1, "child acquires flock before kill");
	close(ready[0]);
	ktest_check(kill(child, SIGKILL) == 0, "kill file lock owner");
	ktest_check(waitpid(child, &status, 0) == child && WIFSIGNALED(status),
		    "wait for killed owner");
	contender = open(path, O_RDWR);
	ktest_check(contender >= 0 && lock_file(contender, LOCK_EX | LOCK_NB) == 0,
		    "killed owner releases flock");
	if (contender >= 0)
		close(contender), contender = -1;
	int range = open(path, O_RDWR);
	int observer = open(path, O_RDWR);
	struct flock lock = range_lock(F_WRLCK, 0, 100);
	struct flock hole = range_lock(F_UNLCK, 40, 20);
	struct flock probe = range_lock(F_WRLCK, 40, 20);
	ktest_check(range >= 0 && observer >= 0 && fcntl(range, F_SETLK, &lock) == 0,
		    "acquire POSIX byte range");
	ktest_check(range >= 0 && fcntl(range, F_SETLK, &hole) == 0, "split POSIX byte range");
	pid_t range_child = fork();
	if (!range_child) {
		int fd = open(path, O_RDWR);
		struct flock first = range_lock(F_WRLCK, 0, 40);
		struct flock empty = range_lock(F_WRLCK, 40, 20);
		int ok = fd >= 0 && fcntl(fd, F_OFD_GETLK, &empty) == 0 &&
			 empty.l_type == F_UNLCK && fcntl(fd, F_OFD_GETLK, &first) == 0 &&
			 first.l_type == F_WRLCK && first.l_start == 0 && first.l_len == 40;
		close(fd);
		_exit(ok ? 0 : 1);
	}
	ktest_check(range_child > 0 && waitpid(range_child, &status, 0) == range_child &&
			WIFEXITED(status) && WEXITSTATUS(status) == 0,
		    "query POSIX range and unlocked hole from another process");
	lock = range_lock(F_WRLCK, 40, 20);
	ktest_check(range >= 0 && fcntl(range, F_SETLK, &lock) == 0, "merge adjacent POSIX ranges");
	probe = range_lock(F_WRLCK, 0, 100);
	range_child = fork();
	if (!range_child) {
		int fd = open(path, O_RDWR);
		int ok = fd >= 0 && fcntl(fd, F_OFD_GETLK, &probe) == 0 &&
			 probe.l_type == F_WRLCK && probe.l_start == 0 && probe.l_len == 100;
		probe.l_pid = 0;
		ok = ok && fcntl(fd, F_OFD_SETLK, &probe) == -1 && errno == EAGAIN;
		close(fd);
		_exit(ok ? 0 : 1);
	}
	ktest_check(range_child > 0 && waitpid(range_child, &status, 0) == range_child &&
			WIFEXITED(status) && WEXITSTATUS(status) == 0,
		    "merged POSIX range conflicts with OFD lock");
	if (observer >= 0)
		close(observer), observer = -1;
	probe = range_lock(F_WRLCK, 0, 100);
	ktest_check(range >= 0 && fcntl(range, F_OFD_GETLK, &probe) == 0 && probe.l_type == F_UNLCK,
		    "closing another descriptor releases POSIX locks");
	if (range >= 0)
		close(range), range = -1;
	int signal_ready[2], signal_result[2];
	if (pipe(signal_ready)) {
		ktest_check(false, "create range lock readiness pipe");
		goto out;
	}
	if (pipe(signal_result)) {
		ktest_check(false, "create range lock result pipe");
		close(signal_ready[0]);
		close(signal_ready[1]);
		goto out;
	}
	lock = range_lock(F_WRLCK, 0, 1);
	range = open(path, O_RDWR);
	if (range >= 0 && fcntl(range, F_SETLK, &lock) == 0) {
		range_child = fork();
		if (!range_child) {
			char ready = 'r';
			int fd = open(path, O_RDWR);
			signal(SIGUSR1, lock_signal_handler);
			close(signal_ready[0]);
			close(signal_result[0]);
			write(signal_ready[1], &ready, 1);
			struct flock blocking = range_lock(F_WRLCK, 0, 1);
			int result =
			    fd < 0 ? EBADF : (fcntl(fd, F_SETLKW, &blocking) < 0 ? errno : 0);
			write(signal_result[1], &result, sizeof(result));
			_exit(result == EINTR && lock_signal ? 0 : 1);
		}
		close(signal_ready[1]);
		close(signal_result[1]);
		char ready;
		int result = 0;
		struct pollfd ready_poll = {.fd = signal_ready[0], .events = POLLIN};
		ktest_check(range_child > 0 && test_wait_poll(&ready_poll, 1, -1) > 0 &&
				read(signal_ready[0], &ready, 1) == 1,
			    "start interruptible range lock");
		bool sleeping = range_child > 0 && wait_child_sleeping(range_child);
		ktest_check(sleeping, "range lock waiter blocks before signal");
		if (!sleeping) {
			close(range);
			range = -1;
		}
		ktest_check(range_child > 0 && kill(range_child, SIGUSR1) == 0,
			    "signal blocked range lock");
		struct pollfd result_poll = {.fd = signal_result[0], .events = POLLIN};
		if (range_child > 0 && test_wait_poll(&result_poll, 1, -1) > 0)
			(void)read(signal_result[0], &result, sizeof(result));
		ktest_check(range_child > 0 &&
				test_waitpid(range_child, &status, 0) == range_child &&
				WIFEXITED(status) && WEXITSTATUS(status) == 0 && result == EINTR,
			    "blocked range lock returns EINTR");
	} else {
		ktest_check(false, "acquire range lock before signal test");
		close(signal_ready[1]);
		close(signal_result[1]);
	}
	close(signal_ready[0]);
	close(signal_result[0]);
	if (range >= 0)
		close(range);
	range = open(path, O_RDWR);
	lock = range_lock(F_WRLCK, 0, 1);
	if (range < 0 || fcntl(range, F_SETLK, &lock) || pipe(ready)) {
		ktest_check(false, "prepare two-process deadlock test");
		if (range >= 0)
			close(range);
		goto out;
	}
	range_child = fork();
	if (!range_child) {
		close(ready[0]);
		int fd = open(path, O_RDWR);
		struct flock held = range_lock(F_WRLCK, 1, 1);
		struct flock blocked = range_lock(F_WRLCK, 0, 1);
		if (fd < 0 || fcntl(fd, F_SETLK, &held) || write(ready[1], "r", 1) != 1)
			_exit(1);
		int result = fcntl(fd, F_SETLKW, &blocked);
		int error = errno;
		close(fd);
		_exit(!result ? 0 : error == EDEADLK ? 2 : 1);
	}
	close(ready[1]);
	struct pollfd deadlock_ready = {.fd = ready[0], .events = POLLIN};
	bool started = range_child > 0 && test_wait_poll(&deadlock_ready, 1, -1) > 0 &&
		       read(ready[0], &byte, 1) == 1;
	ktest_check(started, "second process holds its range");
	close(ready[0]);
	int cycle_result = -1, cycle_error = 0;
	bool armed_ok = false;
	if (started) {
		struct flock blocked = range_lock(F_WRLCK, 1, 1);
		struct lock_itimerval timer = {.value = {.tv_sec = 30}}, old_timer = {0};
		void (*old_handler)(int) = signal(SIGALRM, lock_signal_handler);
		int armed =
		    (int)syscall(SYS_SETITIMER, 0, (uintn_t)&timer, (uintn_t)&old_timer, 0, 0, 0);
		if (!armed) {
			armed_ok = true;
			cycle_result = fcntl(range, F_SETLKW, &blocked);
			cycle_error = errno;
			(void)syscall(SYS_SETITIMER, 0, (uintn_t)&old_timer, 0, 0, 0, 0);
		} else
			ktest_check(false, "arm deadlock test timeout");
		signal(SIGALRM, old_handler);
	}
	close(range);
	bool child_done = range_child > 0 && test_waitpid(range_child, &status, 0) == range_child &&
			  WIFEXITED(status);
	ktest_check(child_done, "deadlock waiter completes after unlock");
	ktest_check(armed_ok && child_done &&
			((cycle_result == -1 && cycle_error == EDEADLK && WEXITSTATUS(status) == 0) ||
			 (cycle_result == 0 && WEXITSTATUS(status) == 2)),
		    "two-process range lock cycle returns EDEADLK");
	int proc_first = open("/proc/version", O_RDONLY);
	int proc_second = open("/proc/version", O_RDONLY);
	bool proc_locked = proc_first >= 0 && lock_file(proc_first, LOCK_EX) == 0;
	ktest_check(proc_locked && proc_second >= 0 &&
			lock_file(proc_second, LOCK_EX | LOCK_NB) == -EWOULDBLOCK,
		    "procfs file descriptions contend for flock");
	if (proc_first >= 0)
		close(proc_first);
	if (proc_second >= 0)
		close(proc_second);
	test_lock_pid_namespaces(path);
out:
	if (owner >= 0)
		close(owner);
	if (contender >= 0)
		close(contender);
	unlink(path);
}
