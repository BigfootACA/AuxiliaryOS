/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _SECCOMP_PRIVATE_H
#define _SECCOMP_PRIVATE_H
#include<linux/filter.h>
#include<linux/seccomp.h>
#include<stdint.h>
#include<stdbool.h>

#define SECCOMP_MAX_INSNS 4096U
#define SECCOMP_MAX_PATH 32768U

struct seccomp_filter{
	uint32_t refs;
	unsigned len,path_insns,count;
	struct seccomp_filter*prev;
	struct sock_filter insns[];
};

extern int seccomp_filter_validate(const struct sock_filter*code,unsigned len);
extern uint32_t seccomp_filter_run(const struct seccomp_filter*filter,const struct seccomp_data*data);
#endif
