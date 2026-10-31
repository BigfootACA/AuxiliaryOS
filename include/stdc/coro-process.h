/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _CORO_PROCESS_H
#define _CORO_PROCESS_H
#include<coro.h>

typedef struct coro_process coro_process;
typedef struct coro_process_options{
	const char*path;
	char*const*argv;
	char*const*envp;
	int input,output,error;
	bool controlling_terminal;
	coro_deadline deadline;
}coro_process_options;

/* Spawn through the loop launcher; the child only configures fds and execs. */
extern int coro_process_spawn(const coro_process_options*options,coro_process**out);
extern int coro_process_wait(coro_process*child,coro_deadline deadline,int*status);
extern int coro_process_close(coro_process*child);
#endif
