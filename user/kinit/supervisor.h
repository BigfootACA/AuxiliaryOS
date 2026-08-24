/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_KINIT_SUPERVISOR_H
#define AUXILIARYOS_USER_KINIT_SUPERVISOR_H

#include<stdbool.h>
#include<stdint.h>
#include<sys/types.h>

#define KINIT_GETTY_RESTART_MS 1000U
#define KINIT_DESKTOP_RESTART_MS 5000U

typedef struct kinit_supervisor_ops kinit_supervisor_ops;
typedef struct kinit_supervisor_service kinit_supervisor_service;
typedef struct kinit_supervisor_event kinit_supervisor_event;
typedef struct kinit_supervisor kinit_supervisor;

enum kinit_supervisor_event_flag{
	KINIT_EVENT_GETTY_STARTED=1U<<0,
	KINIT_EVENT_DESKTOP_STARTED=1U<<1,
	KINIT_EVENT_GETTY_START_FAILED=1U<<2,
	KINIT_EVENT_DESKTOP_START_FAILED=1U<<3,
	KINIT_EVENT_GETTY_EXITED=1U<<4,
	KINIT_EVENT_DESKTOP_EXITED=1U<<5,
	KINIT_EVENT_WAIT_FAILED=1U<<6,
};

struct kinit_supervisor_ops{
	pid_t(*spawn)(void*opaque,const char*path,char*const argv[]);
	pid_t(*wait)(void*opaque,pid_t pid,int*status,int options);
	int(*now_ms)(void*opaque,uint64_t*value);
};

struct kinit_supervisor_service{
	const char*path;
	char*const*argv;
	pid_t pid;
	uint64_t retry_at;
	int last_status;
};

struct kinit_supervisor_event{
	unsigned flags;
	unsigned adopted_reaped;
	int getty_status;
	int desktop_status;
	int getty_error;
	int desktop_error;
	int wait_error;
};

struct kinit_supervisor{
	const kinit_supervisor_ops*ops;
	void*opaque;
	kinit_supervisor_service getty;
	kinit_supervisor_service desktop;
};

extern int kinit_supervisor_init(
	kinit_supervisor*supervisor,const kinit_supervisor_ops*ops,void*opaque,
	char*const getty_argv[],char*const desktop_argv[]
);
extern int kinit_supervisor_step(
	kinit_supervisor*supervisor,bool desktop_available,
	kinit_supervisor_event*event
);

#endif
