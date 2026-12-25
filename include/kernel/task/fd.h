/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Per process file descriptor table
 *
 * A descriptor is an index into a fixed array of slots, each holding a
 * reference on a file. Which state lives where matters and is not arbitrary:
 *
 *   - The *open file description* is struct file. Its position and its
 *     access flags are shared by every descriptor that refers to it, which
 *     is what dup() and fork() are supposed to give you.
 *   - The *descriptor* is a slot here. FD_CLOEXEC belongs to the slot, not
 *     to the description, because dup() must not copy it.
 *
 * The directory cursor is kept in the slot too, which is a deliberate
 * deviation. file_open() hands back a shared object for "/" and for any path
 * ending in "." or "..", so a cursor stored in the description would be
 * shared between unrelated processes reading the same directory. Since
 * file_readdir() takes the position as an argument rather than keeping one,
 * putting it here costs nothing and closes that hole.
 *
 */

#ifndef _KERNEL_FD_H
#define _KERNEL_FD_H
#include<stdbool.h>
#ifdef __cplusplus
extern "C"{
#endif
typedef struct fd_entry fd_entry;
typedef struct fd_table fd_table;
typedef void (*fdtable_teardown_hook)(fd_table *table);

/*
 * A fixed table. Concurrent iperf3 streams open roughly two descriptors per
 * parallel flow plus control sockets, so 512 slots keep -P 128 comfortable
 * while remaining a few kilobytes per process.
 */
#define FD_MAX 512

/*
 * A folder opened for reading, read permission checked then, as Linux
 * checks it: listed through this descriptor whoever lists, later. One
 * without it, named with O_PATH or come some other way, is checked when
 * listed. Never seen by F_GETFD.
 */
#define FD_LISTABLE 0x100U

#if defined(HAVE_file)&&defined(HAVE_spinlock)&&defined(HAVE_size_t)&&defined(HAVE_uint32_t)
struct fd_entry{
	// holds a reference, NULL when the slot is free
	file*f;
	/* Reserved syscall result slot; not visible through fd_get(). */
	bool reserved;
	/* Changes whenever the descriptor identity is replaced or removed. */
	uint64_t generation;
	// FD_CLOEXEC, and the kernel's own FD_LISTABLE
	uint32_t flags;
	// where the next getdents64 continues from
	size_t dir_pos;
};
#define HAVE_fd_entry

struct fd_table{
	spinlock lock;
	int refcnt;
	int owners;
	fd_entry fds[FD_MAX];
};
#define HAVE_fd_table

struct fd_snapshot{
	fd_table*table;
	file*file;
	uint32_t flags;
	size_t dir_pos;
	uint64_t generation;
	int fd;
};

// kernel/task/fd.c: an empty table with one reference
extern fd_table*fdtable_new(void);

/*
 * kernel/task/fd.c: duplicate a table for fork. The descriptions are shared
 * rather than copied, as POSIX requires: parent and child see one position
 * per open file, not two.
 */
extern fd_table*fdtable_clone(fd_table*src);

extern fd_table*fdtable_ref(fd_table*t);
extern void fdtable_unref(fd_table*t);
/* Copy the live table into fresh and publish it without an allocation step. */
extern void fdtable_install(fd_table**table,fd_table*fresh);

/*
 * Install the single subsystem hook run after an exec closed descriptors and
 * before a table is finally freed. It drops what it keeps for descriptors
 * the table no longer holds; a table being freed holds none.
 */
extern int fdtable_register_teardown_hook(fdtable_teardown_hook hook);

// close every descriptor carrying FD_CLOEXEC after a successful execve
extern void fdtable_close_exec(fd_table*t);

/*
 * kernel/task/fd.c: look a descriptor up in the calling task's table and
 * take a reference on it. The caller must file_unref() what it gets back;
 * without that the file could be closed by another thread mid syscall.
 * Returns NULL and sets errno to EBADF when the slot is empty.
 */
extern file*fd_get(int fd);

/* Hold a file and its epoll-visible descriptor lifetime across fd-table work. */
extern file*fd_get_inflight(int fd);

/* Hold one descriptor's file, flags, cursor and slot identity together. */
extern int fd_snapshot_get(int fd,struct fd_snapshot*out);
extern int fd_snapshot_set_dir_pos(struct fd_snapshot*snapshot,size_t dir_pos);
extern void fd_snapshot_put(struct fd_snapshot*snapshot);

/* Read or update descriptor flags while holding the table lock. */
extern int fd_get_flags(int fd,uint32_t*flags);
extern int fd_update_flags(int fd,uint32_t clear,uint32_t set);
#ifdef CONFIG_SELFTEST
extern void fd_flags_test_set_hook(void(*hook)(int fd));
#endif
extern int fd_dir_pos_set(int fd,struct file*expected,size_t pos);

/*
 * kernel/task/fd.c: put a file in the lowest free slot at or above `from`,
 * consuming the caller's reference on success. Returns the descriptor or a
 * negative errno.
 */
extern int fd_install(file*f,int from,uint32_t flags);

/* Reserve an unpublished descriptor for multi-result atomic publication. */
extern int fd_reserve(int from);
extern int fd_install_reserved(int fd,file*f,uint32_t flags);
extern int fd_install_reserved_pair(
	int first_fd,file*first,uint32_t first_flags,
	int second_fd,file*second,uint32_t second_flags
);
/*
 * Publish a set of reserved slots atomically. On success the caller's file
 * references in files become descriptor references; on failure they remain
 * owned by the caller. No slot is published unless every slot is valid.
 */
extern int fd_install_reserved_array(
	const int *fds, file **files, size_t count, uint32_t flags
);
extern void fd_unreserve(int fd);

// kernel/task/fd.c: put a file in one specific slot, closing whatever was there
extern int fd_install_at(int fd,file*f,uint32_t flags);
// how many descriptors the current task may have: its RLIMIT_NOFILE, the table at most
extern int fd_limit(void);

// kernel/task/fd.c: release a descriptor, 0 or a positive errno
extern int fd_close(int fd);

/*
 * Release fd only if it still refers to expected. Returns ESTALE without
 * changing the slot when the number was closed and reused meanwhile. The
 * caller must hold a reference on expected for as long as the comparison.
 */
extern int fd_close_exact(int fd,file*expected);

// kernel/task/fd.c: how many descriptors the calling task has open
extern size_t fd_count(void);

/*
 * kernel/task/fd.c: attach the three standard descriptors to the console.
 * Called for a process that has no parent to inherit them from.
 */
extern int fd_open_std(void);

// kernel/task/fd.c: register the console pseudo filesystem, once, at boot
extern void console_file_init(void);
#endif

#ifdef __cplusplus
}
#endif
#endif
