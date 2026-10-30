/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef CORO_PRIVATE_H
#define CORO_PRIVATE_H
#include<coro.h>
#include<errno.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/epoll.h>
#include<signal.h>
#include"context.h"

typedef struct coro_loop coro_loop;
typedef struct coro_cleanup coro_cleanup;
typedef struct coro_bus coro_bus;
enum coro_state{CORO_NEW,CORO_READY,CORO_RUNNING,CORO_WAITING,CORO_DONE};
enum coro_wait{CORO_WAIT_NONE,CORO_WAIT_TIMER,CORO_WAIT_SCOPE,CORO_WAIT_FD,CORO_WAIT_QUEUE};

struct coro_cleanup{
	coro_cleanup*next;
	void(*fn)(void*);
	void*arg;
};

struct coro_task{
	coro_frame frame;
	coro_stack stack;
	coro_loop*loop;
	coro_scope*scope,*scopes;
	coro_task*next,*ready_next,*wait_next,*all_next;
	coro_fn fn;
	void*arg;
	coro_cleanup*cleanup;
	uint64_t id;
	char name[48];
	enum coro_state state;
	enum coro_wait wait;
	coro_deadline deadline,started;
	size_t heap_index;
	unsigned operations,shield;
	size_t fd_count,scope_count,cleanup_count;
	bool cancelled;
	int result,wake_error;
	void(*unlink)(coro_task*);
	void*wait_object;
};

struct coro_scope{
	coro_scope*next;
	coro_task*owner,*children,*waiter;
	coro_loop*loop;
	coro_deadline deadline;
	size_t live;
	int error;
	bool cancelled,closed;
};

struct coro_fd{
	coro_fd*next;
	coro_loop*loop;
	coro_task*reader,*writer;
	uint64_t id;
	int fd;
	unsigned events;
	unsigned references;
	coro_task*owner;
};

struct coro_loop{
	coro_frame scheduler;
	coro_task*current,*ready,*ready_tail,*all;
	coro_task**heap;
	size_t heap_count,heap_capacity,tasks,stack_bytes;
	coro_scope root;
	coro_config config;
	coro_fd*fds;
	coro_bus*buses;
	uint64_t next_id;
	int epoll_fd;
	bool cleaning;
	coro_stack alternate;
	stack_t old_alternate;
};

extern coro_loop*__coro_loop(void);
extern int __coro_fail(int error);
extern int __coro_suspend(enum coro_wait wait,coro_deadline deadline);
extern void __coro_wake(coro_task*task,int error);
extern void __coro_cancel(coro_task*task);
extern void __coro_fd_event(coro_loop*loop,uint64_t id,unsigned events);
extern int __coro_fd_update(coro_fd*fd);
extern void __coro_fd_put(coro_fd*fd);
extern coro_deadline __coro_deadline(coro_deadline requested);
extern int __coro_fault_init(coro_loop*loop);
extern void __coro_fault_destroy(coro_loop*loop);
extern int __coro_bus_poll(coro_loop*loop);
extern int __coro_bus_timeout(coro_loop*loop,int timeout);
extern void __coro_bus_destroy(coro_loop*loop);
#endif
