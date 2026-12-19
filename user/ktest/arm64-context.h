/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KTEST_ARM64_CONTEXT_H
#define KTEST_ARM64_CONTEXT_H
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>

typedef struct arm64_context_failure{
	int64_t code;
	uint64_t actual,expected,anchor;
	uint64_t regs[31],sp,pc,pstate,tls,fpcr,fpsr,pad;
	uint64_t vectors[64];
}arm64_context_failure;
_Static_assert(offsetof(arm64_context_failure,vectors)==336,"snapshot vector offset");
_Static_assert(sizeof(arm64_context_failure)==848,"snapshot size");

extern long ktest_arm64_context_probe(unsigned loops,int fd,void*pages,
	arm64_context_failure*failure,int child_fd,void*shared,bool block);
extern int ktest_arm64_context_worker(void);
extern int ktest_arm64_got_check(void);
extern const char*ktest_arm64_context_executable;
extern bool ktest_arm64_context_tlb,ktest_arm64_context_external;
extern bool ktest_arm64_context_block;
extern void ktest_arm64_context_dump(const arm64_context_failure*failure);
extern int ktest_arm64_context_fault_setup(void);
#endif
