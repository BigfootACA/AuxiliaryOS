/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_NODEMASK_H
#define KERNEL_MM_NODEMASK_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

/*
 * Sparse firmware node IDs are preserved, so the bit width is independent of
 * the number of nodes actually present.
 */
#define NUMA_MAX_NODES 256U
#define NODEMASK_WORDS ((NUMA_MAX_NODES+63U)/64U)

typedef struct nodemask{
	uint64_t bits[NODEMASK_WORDS];
}nodemask_t;

extern void nodemask_zero(nodemask_t*mask);
extern void nodemask_fill(nodemask_t*mask);
extern bool nodemask_empty(const nodemask_t*mask);
extern bool nodemask_full(const nodemask_t*mask);
extern void nodemask_set(nodemask_t*mask,unsigned node);
extern void nodemask_clear(nodemask_t*mask,unsigned node);
extern bool nodemask_test(const nodemask_t*mask,unsigned node);
extern void nodemask_copy(nodemask_t*dst,const nodemask_t*src);
extern bool nodemask_equal(const nodemask_t*left,const nodemask_t*right);
extern void nodemask_and(nodemask_t*dst,const nodemask_t*left,const nodemask_t*right);
extern void nodemask_or(nodemask_t*dst,const nodemask_t*left,const nodemask_t*right);
extern void nodemask_andnot(nodemask_t*dst,const nodemask_t*left,const nodemask_t*right);
extern unsigned nodemask_weight(const nodemask_t*mask);
extern int nodemask_first(const nodemask_t*mask);
extern int nodemask_next(const nodemask_t*mask,unsigned node);
extern bool nodemask_parse_list(const char*text,nodemask_t*mask);
extern size_t nodemask_format_list(const nodemask_t*mask,char*buffer,size_t size);
extern size_t nodemask_format_hex(const nodemask_t*mask,char*buffer,size_t size);

#endif
