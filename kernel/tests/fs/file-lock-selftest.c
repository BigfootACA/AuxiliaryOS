/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <defines.h>
#include <errno.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/fs/file-lock.h>
#include <kernel/mm/vma.h>
#include <kernel/task/fd.h>
#include <kernel/task/syscall.h>
#include <kernel/task/task-api.h>
#include <kernel/tests/selftest.h>
#include <sys/mman.h>
#include <stdlib.h>
#include "../../fs/core/lock-quota.h"

#define LOCK_SH 1
#define LOCK_EX 2
#define LOCK_NB 4
#define LOCK_UN 8
#define LOCK_MAND 32
#define F_SETLK 6
#define F_OFD_GETLK 36
#define F_OFD_SETLK 37
#define F_RDLCK 0
#define F_WRLCK 1
#define F_UNLCK 2

typedef struct test_flock {
	short type, whence;
	off_t start, length;
	pid_t pid;
} test_flock;

typedef struct test_flock32 {
	int16_t type, whence;
	int32_t start, length, pid;
} test_flock32;

typedef struct test_itimerval32 {
	int32_t interval_sec, interval_usec, value_sec, value_usec;
} test_itimerval32;

static int range_call(mm_struct *mm, int fd, int command, uintn_t address, test_flock *lock)
{
	if (mm_copy_to_user(mm, address, lock, sizeof(*lock)))
		return -EFAULT;
	int result = (int)syscall_dispatch(SYS_fcntl, fd, command, address, 0, 0, 0);
	if (!result && mm_copy_from_user(mm, lock, address, sizeof(*lock)))
		return -EFAULT;
	return result;
}

static int lock_call(int fd, int operation)
{
	return (int)syscall_dispatch(SYS_flock, fd, operation, 0, 0, 0, 0);
}

static unsigned hook_unlocks;

static int test_flock_hook(file *fo, unsigned int operation)
{
	(void)fo;
	if ((operation & ~FILE_LOCK_NB) == FILE_LOCK_UN)
		hook_unlocks++;
	return 0;
}

static const file_operations test_flock_ops = {.flock = test_flock_hook};

static int selftest(void)
{
	const char *path = "/tmp/file-lock-selftest";
	task *current = task_current();
	fd_table *saved = current->files, *table = fdtable_new();
	mm_struct *saved_mm = current->mm, *mm = NULL;
	file *first = NULL, *second = NULL;
	int first_fd = -1, second_fd = -1, duplicate = -1;
	struct fd_snapshot snapshot={0};
	bool snapshot_held=false;
	unsigned passed = 0, failed = 0;
	if (!table || file_open(NULL, &first, path, FILE_CREATE | FILE_RW) ||
	    file_open(NULL, &second, path, FILE_RW))
		goto out;
	current->files = table;
	first_fd = fd_install(first, 0, 0);
	if (first_fd < 0)
		goto out;
	first = NULL;
	second_fd = fd_install(second, 0, 0);
	if (second_fd < 0)
		goto out;
	second = NULL;
#define CHECK(condition, description)                                                              \
	do {                                                                                       \
		if (condition)                                                                     \
			passed++;                                                                  \
		else {                                                                             \
			failed++;                                                                  \
			log_error("FAIL: %s", description);                                        \
		}                                                                                  \
	} while (0)
	unsigned quotas[LOCK_QUOTA_GLOBAL / LOCK_QUOTA_PER_USER + 1] = {0};
	unsigned total = 0;
	bool per_user_extra = false;
	for (unsigned index = 0; index < ARRAY_SIZE(quotas); index++) {
		while (quotas[index] < LOCK_QUOTA_PER_USER &&
		       file_lock_quota_acquire(2147483600U + index, UINT64_MAX)) {
			quotas[index]++;
			total++;
		}
		if (!index) {
			per_user_extra = file_lock_quota_acquire(2147483600U, UINT64_MAX);
			if (per_user_extra)
				file_lock_quota_release(2147483600U);
		}
	}
	bool global_extra = file_lock_quota_acquire(2147483600U + ARRAY_SIZE(quotas) - 1,
						    UINT64_MAX);
	CHECK(quotas[0] == LOCK_QUOTA_PER_USER && !per_user_extra,
	      "per-user lock quota has a hard limit");
	CHECK(total == LOCK_QUOTA_GLOBAL && !global_extra,
	      "global lock quota has a hard limit");
	if (global_extra)
		file_lock_quota_release(2147483600U + ARRAY_SIZE(quotas) - 1);
	for (unsigned index = 0; index < ARRAY_SIZE(quotas); index++)
		while (quotas[index]) {
			quotas[index]--;
			file_lock_quota_release(2147483600U + index);
		}
	CHECK(lock_call(first_fd, LOCK_SH) == 0, "shared lock acquired");
	CHECK(lock_call(-1, LOCK_MAND | LOCK_EX) == 0, "legacy mandatory flock ignored");
	CHECK(lock_call(second_fd, LOCK_SH | LOCK_NB) == 0, "shared locks coexist");
	CHECK(lock_call(second_fd, LOCK_EX | LOCK_NB) == -EWOULDBLOCK,
	      "conflicting conversion fails");
	CHECK(lock_call(first_fd, LOCK_EX | LOCK_NB) == 0,
	      "failed conversion dropped the old lock");
	CHECK(lock_call(first_fd, LOCK_SH) == 0 && lock_call(second_fd, LOCK_SH) == 0,
	      "exclusive lock can be downgraded");
	CHECK(lock_call(second_fd, LOCK_UN) == 0, "shared unlock succeeds");
	CHECK(lock_call(second_fd, LOCK_EX | LOCK_NB) == -EWOULDBLOCK,
	      "exclusive lock conflicts with shared lock");
	CHECK(lock_call(first_fd, LOCK_UN) == 0, "first shared unlock succeeds");
	CHECK(lock_call(first_fd, LOCK_EX) == 0, "exclusive lock acquired");
	duplicate = (int)syscall_dispatch(SYS_dup, first_fd, 0, 0, 0, 0, 0);
	CHECK(duplicate >= 0, "description duplicated");
	CHECK(fd_close(first_fd) == 0, "original descriptor closed");
	first_fd = -1;
	CHECK(lock_call(second_fd, LOCK_EX | LOCK_NB) == -EWOULDBLOCK,
	      "duplicate retains exclusive lock");
	if (duplicate >= 0) {
		fd_close(duplicate);
		duplicate = -1;
	}
	CHECK(lock_call(second_fd, LOCK_EX | LOCK_NB) == 0, "last close releases exclusive lock");
	CHECK(lock_call(second_fd, LOCK_UN) == 0,
	      "release the second description before testing pinned close");
	if(!file_open(NULL,&first,path,FILE_RW)){
		first_fd=fd_install(first,0,0);
		if(first_fd>=0)first=NULL;
	}
	CHECK(first_fd>=0&&lock_call(first_fd,LOCK_EX|LOCK_NB)==0,
	      "acquire a lock on a description kept alive by a snapshot");
	if(first_fd>=0&&fd_snapshot_get(first_fd,&snapshot)==0)snapshot_held=true;
	CHECK(snapshot_held,"hold an object reference across its last descriptor close");
	if(first_fd>=0){
		CHECK(fd_close(first_fd)==0,"close the pinned flock description");
		first_fd=-1;
	}
	CHECK(lock_call(second_fd,LOCK_EX|LOCK_NB)==0,
	      "last descriptor close releases flock while file references remain");
	CHECK(lock_call(second_fd,LOCK_UN)==0,"release the pinned-close test lock");
	if(snapshot_held){
		fd_snapshot_put(&snapshot);
		snapshot_held=false;
	}
	file *hook_file = calloc(1, sizeof(*hook_file));
	if (hook_file) {
		hook_file->flags = FILE_READ;
		hook_file->ops = &test_flock_ops;
		hook_unlocks = 0;
		CHECK(file_flock(hook_file, FILE_LOCK_EX) == 0 &&
			  file_flock(hook_file, FILE_LOCK_UN) == 0,
		      "flock hook acquires and unlocks");
		file_flock_release(hook_file);
		CHECK(hook_unlocks == 1, "close does not unlock an already unlocked hook");
		free(hook_file);
	} else {
		failed++;
		log_error("FAIL: flock hook fixture");
	}
	struct fd_snapshot hook_snapshot = {0};
	int hook_fd = -1;
	bool hook_snapshot_held = false;
	hook_file = file_new();
	if (hook_file) {
		hook_file->flags = FILE_READ;
		hook_file->ops = &test_flock_ops;
		hook_fd = fd_install(hook_file, 0, 0);
		if (hook_fd >= 0)
			hook_file = NULL;
	}
	hook_unlocks = 0;
	CHECK(hook_fd >= 0, "install flock hook description");
	if (hook_fd >= 0) {
		CHECK(lock_call(hook_fd, LOCK_EX | LOCK_NB) == 0,
		      "acquire flock through hook description");
		hook_snapshot_held = fd_snapshot_get(hook_fd, &hook_snapshot) == 0;
	}
	CHECK(hook_snapshot_held, "pin flock hook description across final close");
	if (hook_fd >= 0) {
		CHECK(fd_close(hook_fd) == 0, "close last flock hook descriptor");
		hook_fd = -1;
	}
	CHECK(hook_unlocks == 1, "last descriptor close unlocks hook once");
	if (hook_snapshot_held) {
		fd_snapshot_put(&hook_snapshot);
		hook_snapshot_held = false;
	}
	CHECK(hook_unlocks == 1, "final object release does not unlock hook twice");
	if (hook_file)
		file_unref(hook_file);
	mm = mm_new();
	if (mm && !mm_map_area(mm, 0x53000000, PAGE_SIZE, PROT_READ | PROT_WRITE,
			       MAP_PRIVATE | MAP_ANONYMOUS, NULL, 0)) {
		const uintn_t address = 0x53000000;
		current->mm = mm;
		test_flock range = {.type = F_WRLCK, .start = 0, .length = 100};
		CHECK(range_call(mm, second_fd, F_SETLK, address, &range) == 0,
		      "POSIX byte range acquired");
		range = (test_flock){.type = F_UNLCK, .start = 40, .length = 20};
		CHECK(range_call(mm, second_fd, F_SETLK, address, &range) == 0,
		      "POSIX byte range split");
		range = (test_flock){.type = F_WRLCK, .start = 40, .length = 20};
		CHECK(range_call(mm, second_fd, F_OFD_GETLK, address, &range) == 0 &&
			  range.type == F_UNLCK,
		      "split leaves an unlocked hole");
		range.type = F_WRLCK;
		CHECK(range_call(mm, second_fd, F_OFD_SETLK, address, &range) == 0,
		      "acquire OFD lock in split hole");
		test_flock32 old = {.type = F_WRLCK, .start = 40, .length = 20};
		CHECK(!mm_copy_to_user(mm, address, &old, sizeof(old)) &&
			  syscall_dispatch_arm_eabi(55, second_fd, 5, address, 0, 0, 0) == 0 &&
			  !mm_copy_from_user(mm, &old, address, sizeof(old)) &&
			  old.type == F_WRLCK && old.start == 40 && old.length == 20 &&
			  old.pid == -1,
		      "32-bit F_GETLK reports an OFD conflict");
		range = (test_flock){.type = F_WRLCK, .start = 40, .length = 20};
		CHECK(!mm_copy_to_user(mm, address, &range, sizeof(range)) &&
			  syscall_dispatch_arm_eabi(221, second_fd, 12, address, 0, 0, 0) == 0 &&
			  !mm_copy_from_user(mm, &range, address, sizeof(range)) &&
			  range.type == F_WRLCK && range.pid == -1,
		      "32-bit F_GETLK64 reports an OFD conflict");
		range = (test_flock){.type = F_UNLCK, .start = 40, .length = 20};
		CHECK(range_call(mm, second_fd, F_OFD_SETLK, address, &range) == 0,
		      "release OFD lock in split hole");
		range = (test_flock){.type = F_WRLCK, .start = 1000,
				     .length = (int64_t)INT32_MAX + 10};
		CHECK(range_call(mm, second_fd, F_OFD_SETLK, address, &range) == 0,
		      "acquire long OFD record");
		old = (test_flock32){.type = F_WRLCK, .start = 1000, .length = 0};
		CHECK(!mm_copy_to_user(mm, address, &old, sizeof(old)) &&
			  syscall_dispatch_arm_eabi(55, second_fd, 5, address, 0, 0, 0) == 0 &&
			  !mm_copy_from_user(mm, &old, address, sizeof(old)) &&
			  old.type == F_WRLCK && old.length == INT32_MAX,
		      "32-bit GETLK clamps long conflicting length");
		range = (test_flock){.type = F_UNLCK, .start = 1000, .length = 0};
		CHECK(range_call(mm, second_fd, F_OFD_SETLK, address, &range) == 0,
		      "release long OFD record");
		range = (test_flock){.type = F_WRLCK, .start = 0, .length = 100};
		CHECK(range_call(mm, second_fd, F_OFD_GETLK, address, &range) == 0 &&
			  range.type == F_WRLCK && range.start == 0 && range.length == 40,
		      "OFD query sees first POSIX range");
		range = (test_flock){.type = F_WRLCK, .start = 40, .length = 20};
		CHECK(range_call(mm, second_fd, F_SETLK, address, &range) == 0,
		      "adjacent POSIX ranges merge");
		range = (test_flock){.type = F_WRLCK, .start = 0, .length = 100};
		CHECK(range_call(mm, second_fd, F_OFD_GETLK, address, &range) == 0 &&
			  range.type == F_WRLCK && range.start == 0 && range.length == 100,
		      "OFD query sees merged POSIX range");
		range = (test_flock){.type = F_RDLCK, .start = 0, .length = 1};
		CHECK(range_call(mm, second_fd, F_OFD_SETLK, address, &range) == -EAGAIN,
		      "OFD and POSIX locks conflict");
		CHECK(syscall_dispatch(SYS_close_range, FD_MAX - 1, FD_MAX - 1, 6, 0, 0, 0) == 0,
		      "unshare with CLOEXEC succeeds");
		table = current->files;
		range = (test_flock){.type = F_WRLCK, .start = 0, .length = 100};
		CHECK(range_call(mm, second_fd, F_OFD_GETLK, address, &range) == 0 &&
			  range.type == F_WRLCK,
		      "unsharing a private table preserves POSIX locks");
		range = (test_flock){.type = F_WRLCK, .start = 0, .length = 100};
		CHECK(range_call(mm, second_fd, F_SETLK, address, &range) == 0,
		      "prepare lock for pinned table test");
		struct fd_snapshot snapshot;
		int pinned = fd_snapshot_get(second_fd, &snapshot);
		CHECK(!pinned, "pin descriptor table");
		CHECK(syscall_dispatch(SYS_close_range, FD_MAX - 1, FD_MAX - 1, 6, 0, 0, 0) == 0,
		      "unshare with pinned table succeeds");
		table = current->files;
		if (!pinned)
			fd_snapshot_put(&snapshot);
		range = (test_flock){.type = F_WRLCK, .start = 0, .length = 100};
		CHECK(range_call(mm, second_fd, F_OFD_GETLK, address, &range) == 0 &&
			  range.type == F_WRLCK,
		      "descriptor pin does not make the table shared");
		range = (test_flock){.type = F_WRLCK, .start = 0, .length = 100};
		CHECK(range_call(mm, second_fd, F_SETLK, address, &range) == 0,
		      "prepare lock for shared table test");
		fd_table *shared = fdtable_ref(table);
		CHECK(syscall_dispatch(SYS_close_range, FD_MAX - 1, FD_MAX - 1, 6, 0, 0, 0) == 0,
		      "unshare a shared table succeeds");
		table = current->files;
		range = (test_flock){.type = F_WRLCK, .start = 0, .length = 100};
		CHECK(range_call(mm, second_fd, F_OFD_GETLK, address, &range) == 0 &&
			  range.type == F_WRLCK,
		      "shared old table retains its POSIX lock");
		duplicate = (int)syscall_dispatch(SYS_dup, second_fd, 0, 0, 0, 0, 0);
		CHECK(duplicate >= 0 && fd_close(duplicate) == 0,
		      "close a descriptor in the unshared table");
		duplicate = -1;
		range = (test_flock){.type = F_WRLCK, .start = 0, .length = 100};
		CHECK(range_call(mm, second_fd, F_OFD_GETLK, address, &range) == 0 &&
			  range.type == F_WRLCK,
		      "closing the new table does not release the old owner's lock");
		fdtable_unref(shared);
		range = (test_flock){.type = F_WRLCK, .start = 0, .length = 100};
		CHECK(range_call(mm, second_fd, F_OFD_GETLK, address, &range) == 0 &&
			  range.type == F_UNLCK,
		      "last old table close releases its POSIX lock");
		range = (test_flock){.type = F_WRLCK, .start = 0, .length = 100};
		CHECK(range_call(mm, second_fd, F_SETLK, address, &range) == 0,
		      "prepare shared table range close");
		duplicate = (int)syscall_dispatch(SYS_dup, second_fd, 0, 0, 0, 0, 0);
		shared = fdtable_ref(table);
		CHECK(duplicate >= 0 && syscall_dispatch(SYS_close_range, duplicate, duplicate, 2,
							  0, 0, 0) == 0,
		      "unshare and close a shared descriptor");
		table = current->files;
		duplicate = -1;
		range = (test_flock){.type = F_WRLCK, .start = 0, .length = 100};
		CHECK(range_call(mm, second_fd, F_OFD_GETLK, address, &range) == 0 &&
			  range.type == F_WRLCK,
		      "unshare range close preserves the old owner's lock");
		fdtable_unref(shared);
		range = (test_flock){.type = F_UNLCK, .start = 0, .length = 0};
		CHECK(range_call(mm, second_fd, F_SETLK, address, &range) == 0,
		      "release POSIX ranges before quota test");
		CHECK(lock_call(second_fd, LOCK_UN) == 0, "release flock before quota test");
		uid_t original_uid = current->euid;
		current->euid = 2147483640U;
		uint64_t saved_limit = current->rlimits[10].cur;
		current->rlimits[10].cur = 1;
		range = (test_flock){.type = F_WRLCK, .start = 0, .length = 1};
		CHECK(range_call(mm, second_fd, F_SETLK, address, &range) == 0,
		      "acquire first quota-limited record");
		CHECK(lock_call(second_fd, LOCK_EX | LOCK_NB) == -ENOLCK,
		      "flock shares record lock quota");
		uid_t saved_uid = current->euid;
		current->euid = 2147483641U;
		range.start = 4;
		CHECK(range_call(mm, second_fd, F_OFD_SETLK, address, &range) == 0,
		      "another user has a separate lock quota");
		current->euid = saved_uid;
		range.type = F_UNLCK;
		CHECK(range_call(mm, second_fd, F_OFD_SETLK, address, &range) == 0,
		      "release record charged to another user");
		range.type = F_WRLCK;
		range.start = 2;
		CHECK(range_call(mm, second_fd, F_SETLK, address, &range) == -ENOLCK,
		      "disjoint record exceeds lock quota");
		CHECK(range_call(mm, second_fd, F_OFD_SETLK, address, &range) == -ENOLCK,
		      "OFD record shares lock quota");
		range.start = 1;
		range.length = 2;
		CHECK(range_call(mm, second_fd, F_SETLK, address, &range) == 0,
		      "adjacent record merges at quota");
		range = (test_flock){.type = F_UNLCK, .start = 1, .length = 1};
		CHECK(range_call(mm, second_fd, F_SETLK, address, &range) == -ENOLCK,
		      "splitting at quota fails without changing the record");
		range = (test_flock){.type = F_WRLCK, .start = 0, .length = 3};
		CHECK(range_call(mm, second_fd, F_OFD_GETLK, address, &range) == 0 &&
			  range.type == F_WRLCK && range.start == 0 && range.length == 3,
		      "failed split leaves the original record intact");
		range = (test_flock){.type = F_UNLCK, .start = 2, .length = 1};
		CHECK(range_call(mm, second_fd, F_SETLK, address, &range) == 0,
		      "trimming a record works at quota");
		range = (test_flock){.type = F_UNLCK, .start = 0, .length = 0};
		CHECK(range_call(mm, second_fd, F_SETLK, address, &range) == 0,
		      "unlock returns lock quota");
		range = (test_flock){.type = F_WRLCK, .start = 2, .length = 1};
		CHECK(range_call(mm, second_fd, F_SETLK, address, &range) == 0,
		      "released quota can be reused");
		duplicate = (int)syscall_dispatch(SYS_dup, second_fd, 0, 0, 0, 0, 0);
		CHECK(duplicate >= 0 && fd_close(duplicate) == 0,
		      "closing a duplicate releases POSIX records");
		duplicate = -1;
		range.start = 4;
		CHECK(range_call(mm, second_fd, F_SETLK, address, &range) == 0,
		      "close returns quota for another record");
		current->rlimits[10].cur = saved_limit;
		current->euid = original_uid;
		test_itimerval32 timer = {.value_sec = 20}, previous = {0}, remaining = {0};
		int armed = mm_copy_to_user(mm, address, &timer, sizeof(timer)) ? -EFAULT :
			(int)syscall_dispatch_arm_eabi(104, 0, address, address + 128,
						0, 0, 0);
		if (!armed)
			(void)mm_copy_from_user(mm, &previous, address + 128, sizeof(previous));
		timer = (test_itimerval32){0};
		int disarmed = mm_copy_to_user(mm, address, &timer, sizeof(timer)) ? -EFAULT :
			(int)syscall_dispatch_arm_eabi(104, 0, address, address + 160,
						0, 0, 0);
		if (!disarmed)
			(void)mm_copy_from_user(mm, &remaining, address + 160, sizeof(remaining));
		CHECK(!armed && !disarmed && (remaining.value_sec || remaining.value_usec) &&
			  remaining.value_sec <= 20,
		      "32-bit itimerval arms and reports a timer");
		if (!armed && !mm_copy_to_user(mm, address, &previous, sizeof(previous)))
			(void)syscall_dispatch_arm_eabi(104, 0, address, 0, 0, 0, 0);
		current->mm = saved_mm;
	} else {
		failed++;
		log_error("FAIL: byte range fixture");
	}
#undef CHECK
out:
	if(snapshot_held)
		fd_snapshot_put(&snapshot);
	if (first_fd >= 0)
		fd_close(first_fd);
	if (second_fd >= 0)
		fd_close(second_fd);
	if (duplicate >= 0)
		fd_close(duplicate);
	current->files = saved;
	current->mm = saved_mm;
	if (mm)
		mm_unref(mm);
	if (first)
		file_unref(first);
	if (second)
		file_unref(second);
	if (table)
		fdtable_unref(table);
	file *cleanup = NULL;
	if (!file_open(NULL, &cleanup, path, FILE_READ)) {
		(void)file_remove(cleanup);
		file_unref(cleanup);
	}
	if (!passed)
		failed++;
	log_info("file lock self test: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(file_lock, "file-lock", "file lock semantics", selftest, SELFTEST_DEFAULT);
