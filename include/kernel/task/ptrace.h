/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TASK_PTRACE_H
#define KERNEL_TASK_PTRACE_H
#include<stdint.h>
#include<stdbool.h>
#include<sys/types.h>
#include<kernel/security/subject.h>

typedef struct task_ptrace_creds{
	struct security_identity security;
	uid_t uid,euid;
	gid_t gid,egid;
	pid_t tgid;
	uint64_t instance,mm_id;
	uint64_t effective,permitted;
	uint8_t role;
	char unit[64];
	uint64_t app;
	/* Bounded IPC credentials may not have one of the id fields. */
	uint8_t invalid;
	bool valid;
}task_ptrace_creds;
#endif
