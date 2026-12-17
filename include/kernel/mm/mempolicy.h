/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_MEMPOLICY_H
#define KERNEL_MM_MEMPOLICY_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/initdata.h>
#include<kernel/mm/nodemask.h>
#include<linux/mempolicy.h>

struct mm_struct;
struct page;
struct task;
typedef struct page page;

typedef struct mempolicy mempolicy_t;
typedef struct mempolicy_mode_ops mempolicy_mode_ops;

struct mempolicy{
	unsigned refs;
	uint16_t mode;
	uint16_t flags;
	const mempolicy_mode_ops*ops;
	nodemask_t user;
	nodemask_t effective;
	nodemask_t basis;
};

struct mempolicy_mode_ops{
	uint16_t mode;
	const char*name;
	int(*prepare)(mempolicy_t*,const nodemask_t*);
	struct page*(*alloc)(mempolicy_t*,uint64_t,bool,uint32_t);
};

#define REGISTER_MEMPOLICY_MODE(_key,_mode,_name,_prepare,_alloc) \
	static const mempolicy_mode_ops mempolicy_mode_##_key={\
		.mode=(_mode),.name=(_name),.prepare=(_prepare),.alloc=(_alloc),\
	};\
	INITDATA(mempolicy_mode_##_key,INITDATA_MEMPOLICY_MODE,&mempolicy_mode_##_key)

extern const mempolicy_mode_ops*mempolicy_mode_find(unsigned mode);
extern mempolicy_t*mempolicy_create(unsigned mode,unsigned flags,const nodemask_t*user);
extern mempolicy_t*mempolicy_ref(mempolicy_t*policy);
extern void mempolicy_put(mempolicy_t*policy);
extern int mempolicy_prepare_effective(mempolicy_t*policy,const nodemask_t*user);
extern page*mempolicy_alloc_page(
	mempolicy_t*policy,uint64_t offset,bool by_offset,uint32_t flags
);
extern page*mempolicy_alloc_accounted(
	mempolicy_t*policy,const nodemask_t*allowed,int preferred,bool strict,
	uint64_t offset,bool by_offset,uint32_t flags
);
extern int mempolicy_target_node(
	mempolicy_t*policy,uint64_t offset,bool by_offset
);
extern int mempolicy_rebind(mempolicy_t*policy,const nodemask_t*allowed);
extern int mempolicy_rebind_task(struct task*task,const nodemask_t*allowed);
extern int mempolicy_rebind_mm(struct mm_struct*mm,const nodemask_t*allowed);
extern int mempolicy_migrate_mm(struct mm_struct*mm,const nodemask_t*allowed);
extern int mempolicy_next_node(mempolicy_t*policy);
extern int mempolicy_local_node(void);
extern void mm_migration_wait(void);
extern int mempolicy_node_at(const nodemask_t*mask,uint64_t ordinal);
extern uint64_t mempolicy_interleave_index(
	mempolicy_t*policy,uint64_t offset,bool by_offset
);

extern mempolicy_t*mempolicy_task_ref(struct task*task);
extern void mempolicy_task_replace(struct task*task,mempolicy_t*policy);
extern void mempolicy_task_release(struct task*task);

extern int mempolicy_get_nodes(
	struct mm_struct*mm,uintn_t user,uintn_t maxnode,nodemask_t*mask
);
extern int mempolicy_put_nodes(
	struct mm_struct*mm,uintn_t user,uintn_t maxnode,const nodemask_t*mask
);

extern int mempolicy_vma_get(struct mm_struct*mm,uintn_t address,mempolicy_t**out);
extern int mempolicy_bind_vma(
	struct mm_struct*mm,uintn_t start,size_t len,mempolicy_t*policy
);
extern int mempolicy_check_vma(
	struct mm_struct*mm,uintn_t start,size_t len,const nodemask_t*allowed
);

#ifdef CONFIG_MM_SELFTEST
extern void mm_mempolicy_test_set_unlock_hook(void(*hook)(struct mm_struct*,uintn_t));
extern void mm_mempolicy_test_after_unlock(struct mm_struct*mm,uintn_t address);
extern void mm_migration_test_set_hook(void(*hook)(void));
extern void mm_migration_test_set_wait_hook(void(*hook)(void));
extern int mm_migration_test_lock(void);
extern void mm_migration_test_unlock(void);
#endif

#endif
