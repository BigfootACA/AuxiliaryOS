/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _CORO_H
#define _CORO_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<sys/types.h>
#include<sys/socket.h>

typedef uint64_t coro_deadline;
typedef int(*coro_fn)(void*);
typedef struct coro_scope coro_scope;
typedef struct coro_task coro_task;
typedef struct coro_fd coro_fd;
typedef struct coro_cleanup coro_cleanup;

#define CORO_NEVER UINT64_MAX
#define CORO_STACK_DEFAULT (64U*1024U)
#define CORO_STACK_MIN (32U*1024U)
#define CORO_STACK_MAX (1024U*1024U)

typedef struct coro_config{
	const char*poller;
	size_t max_tasks;
	size_t max_stack_bytes;
	size_t stack_size;
	bool processes;
}coro_config;

typedef struct coro_options{
	const char*name;
	size_t stack_size;
	void(*cleanup_arg)(void*);
	int run_cancelled;
}coro_options;

/* Base C calling conventions only; no yielding from signals or SIMD variants. */
extern int coro_supported(void);
extern coro_deadline coro_now(void);
extern int coro_run(const coro_config*config,coro_fn main,void*arg);
extern coro_scope*coro_scope_open(coro_deadline deadline);
extern int coro_spawn(coro_scope*scope,const coro_options*options,coro_fn fn,
	void*arg,uint64_t*out);
extern void coro_scope_cancel(coro_scope*scope);
extern int coro_scope_join(coro_scope*scope);
extern int coro_scope_close(coro_scope*scope);
extern int coro_yield(void);
extern int coro_checkpoint(void);
extern int coro_sleep_until(coro_deadline deadline);
extern int coro_cleanup_push(void(*fn)(void*),void*arg,coro_cleanup**out);
extern int coro_cleanup_pop(coro_cleanup*cleanup,int run);
extern int coro_fd_adopt(int fd,coro_fd**out);
extern int coro_fd_adopt_event(int fd,coro_fd**out);
extern int coro_fd_interrupt(coro_fd*fd);
#ifdef CONFIG_SELFTEST
/* Test seam: called before a wait registers its reader. */
extern void(*coro_test_wait_hook)(void);
#endif
extern int coro_fd_close(coro_fd*fd);
extern int coro_fd_detach(coro_fd*fd,int*number);
extern int coro_fd_number(const coro_fd*fd);
extern int coro_fd_take(coro_fd*fd);
extern int coro_wait_fd(coro_fd*fd,unsigned events,coro_deadline deadline,unsigned*ready);
extern ssize_t coro_read(coro_fd*fd,void*buffer,size_t size,coro_deadline deadline);
extern ssize_t coro_write(coro_fd*fd,const void*buffer,size_t size,coro_deadline deadline);
extern int coro_write_all(coro_fd*fd,const void*buffer,size_t size,
	coro_deadline deadline,size_t*committed);
extern int coro_accept(coro_fd*listener,struct sockaddr*peer,socklen_t*length,
	coro_deadline deadline,coro_fd**out);
extern int coro_connect(coro_fd*fd,const struct sockaddr*peer,socklen_t length,
	coro_deadline deadline);

#endif
