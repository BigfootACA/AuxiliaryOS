/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TASK_SYSCALL_EPOLL_EPOLL_PRIVATE_H
#define KERNEL_TASK_SYSCALL_EPOLL_EPOLL_PRIVATE_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<poll.h>
#include<sys/epoll.h>
#include<sys/stat.h>
#include<reference/esr.h>
#include<context.h>
#include"../task.h"
#include<kernel/fs/filesystem.h>
#include<kernel/task/fd.h>
#include<kernel/task/poll.h>
#include<kernel/task/signal.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>

#define EPOLL_SOURCE_INITIAL 32U
#define EPOLL_NEST_MAX 4U
#define EPOLL_GRAPH_VISIT_MAX 4096U
#define EPOLL_ALWAYS (EPOLLERR|EPOLLHUP)
#define EPOLL_PRIVATE (EPOLLEXCLUSIVE|EPOLLWAKEUP|EPOLLONESHOT|EPOLLET)
#define EPOLL_EXCLUSIVE_ALLOWED \
	(EPOLLIN|EPOLLOUT|EPOLLERR|EPOLLHUP|EPOLLWAKEUP|EPOLLET|EPOLLEXCLUSIVE)

typedef struct epoll_instance epoll_instance;
typedef struct epoll_watch epoll_watch;

struct epoll_watch{
	epoll_watch*next;
	file*target;
	epoll_instance*notify_ep;
	int fd;
	uint64_t delivery_token;
	struct epoll_event event;
	uint64_t signature;
	bool edge_ready;
	bool disabled;
};

struct epoll_instance{
	epoll_instance*next;
	file*owner;
	epoll_watch*watches;
	epoll_watch*cursor;
	wait_queue control_wait;
	size_t refs;
	bool closed;
};

typedef struct epoll_snapshot{
	file*target;
	int fd;
	struct epoll_event event;
	bool disabled;
}epoll_snapshot;

typedef struct epoll_scan_context{
	epoll_instance*ancestors[EPOLL_NEST_MAX+1];
	unsigned depth;
}epoll_scan_context;

struct epoll_timespec64{
	int64_t tv_sec;
	int64_t tv_nsec;
};

extern spinlock epoll_lock;
extern epoll_instance*epoll_instances;
extern const file_operations epoll_file_ops;
extern int epoll_resize_array(void**array,size_t count,size_t size);
extern epoll_instance*epoll_from_file(file*fo);
extern epoll_instance*epoll_instance_get_locked(epoll_instance*ep);
extern void epoll_instance_put(epoll_instance*ep);
extern epoll_watch*epoll_find_locked(epoll_instance*ep,file*target,int fd);
extern bool epoll_graph_valid_locked(void);
extern int epoll_scan(epoll_instance*ep,poll_table*outer,struct epoll_event*events,uint64_t*delivery_ids,int maxevents,bool consume,epoll_scan_context*context);
extern uint32_t epoll_file_poll(file*fo,poll_table*table);
extern void epoll_restore_deliveries(epoll_instance*ep,const uint64_t*ids,size_t count);

#endif
