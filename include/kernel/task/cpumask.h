/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TASK_CPUMASK_H
#define KERNEL_TASK_CPUMASK_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

#define CPUMASK_MAX_CPUS 256U
#define CPUMASK_WORDS ((CPUMASK_MAX_CPUS+63U)/64U)

typedef struct cpumask{
	uint64_t bits[CPUMASK_WORDS];
}cpumask_t;

extern void cpumask_zero(cpumask_t*mask);
extern void cpumask_fill(cpumask_t*mask);
extern bool cpumask_empty(const cpumask_t*mask);
extern void cpumask_set(cpumask_t*mask,unsigned cpu);
extern void cpumask_clear(cpumask_t*mask,unsigned cpu);
extern bool cpumask_test(const cpumask_t*mask,unsigned cpu);
extern void cpumask_copy(cpumask_t*dst,const cpumask_t*src);
extern bool cpumask_equal(const cpumask_t*left,const cpumask_t*right);
extern void cpumask_and(cpumask_t*dst,const cpumask_t*left,const cpumask_t*right);
extern void cpumask_or(cpumask_t*dst,const cpumask_t*left,const cpumask_t*right);
extern void cpumask_andnot(cpumask_t*dst,const cpumask_t*left,const cpumask_t*right);
extern unsigned cpumask_weight(const cpumask_t*mask);
extern int cpumask_first(const cpumask_t*mask);
extern int cpumask_next(const cpumask_t*mask,unsigned cpu);
extern size_t cpumask_format_list(const cpumask_t*mask,char*buffer,size_t size);
extern size_t cpumask_format_hex(const cpumask_t*mask,char*buffer,size_t size);
extern bool cpumask_parse_list(const char*text,cpumask_t*mask);

#endif
