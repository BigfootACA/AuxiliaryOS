/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_POLL_H
#define _KERNEL_POLL_H
#include<stddef.h>
#include<stdint.h>
#include<poll.h>
#include<kernel/task/task.h>

struct file;
typedef uint32_t poll_mask_t;
typedef struct poll_table poll_table;
typedef void*(*poll_owner_get_t)(void*owner);
typedef void(*poll_owner_put_t)(void*owner);

struct poll_table{
	wait_queue**queues;
	void**owners;
	poll_owner_get_t*owner_get;
	poll_owner_put_t*owner_put;
	uint64_t*generations;
	uint32_t*keys;
	bool*exclusive;
	/* Syscall waiters set this when the backing arrays may grow. */
	bool growable;
	/* Private recursion state propagated through nested poll callbacks. */
	void*scan_context;
	size_t count;
	size_t capacity;
	int error;
};

extern void poll_wait(struct file*fo,wait_queue*queue,poll_table*table);
extern void poll_wait_exclusive(
	struct file*fo,wait_queue*queue,poll_table*table
);
extern void poll_wait_ref(
	wait_queue*queue,poll_table*table,void*owner,
	poll_owner_get_t get,poll_owner_put_t put,bool exclusive
);
extern void poll_wait_ref_key(
	wait_queue*queue,poll_table*table,void*owner,
	poll_owner_get_t get,poll_owner_put_t put,bool exclusive,
	uint32_t key
);
extern void poll_wait_key(
	struct file*fo,wait_queue*queue,poll_table*table,uint32_t key
);
extern void poll_wait_exclusive_key(
	struct file*fo,wait_queue*queue,poll_table*table,uint32_t key
);
extern void poll_table_release(poll_table*table);
// kernel/task/syscall_epoll/core.c: an epoll instance holds its watched files
extern bool file_is_epoll(struct file*fo);
extern bool poll_table_sources_changed(const poll_table*table);
extern bool poll_table_same_sources(
	const poll_table*first,const poll_table*second
);

#endif
