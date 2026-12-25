/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Page fault dispatch
 *
 * Every abort used to go straight to fatal_exception(). This classifies the
 * fault first and gives the subsystem that owns the address a chance to fix
 * it up, which is what makes demand paging possible. Anything nobody claims
 * still falls through to the old fatal path, so an unexplained fault is as
 * loud as it ever was.
 *
 */

#ifndef _KERNEL_FAULT_H
#define _KERNEL_FAULT_H
#ifdef __cplusplus
extern "C"{
#endif
typedef enum fault_kind fault_kind;
typedef struct fault_info fault_info;

enum fault_kind{
	// the address has no translation at all
	FAULT_TRANSLATION,
	// mapped, but the access flag is clear
	FAULT_ACCESS_FLAG,
	// mapped and accessible, but the access is not allowed
	FAULT_PERMISSION,
	// alignment, external abort, anything we do not handle
	FAULT_OTHER,
};

#if defined(HAVE_uintn_t)&&defined(HAVE_bool)
struct fault_info{
	// faulting address, from FAR_EL1
	uintn_t addr;
	// address of the instruction that faulted
	uintn_t pc;
	fault_kind kind;
	// the access was a write
	bool write;
	// the fault was an instruction fetch rather than a data access
	bool exec;
	// the fault came from EL0
	bool user;
};
#define HAVE_fault_info

#if defined(HAVE_cpu_context)
/*
 * Try to resolve a fault. Returns true when the mapping has been fixed and
 * the faulting instruction should be retried, false to let the caller report
 * it as fatal.
 */
extern bool mm_handle_fault(cpu_context*ctx);
#endif

// kernel/mm/fault.c: number of faults resolved so far, for the self tests
extern uint64_t mm_fault_count(void);

// kernel/mm/vmalloc.c: populate one page of a vmalloc reservation
extern bool mm_vmalloc_fault(fault_info*fi);
#endif

#if defined(HAVE_size_t)
/*
 * kernel/mm/vmalloc.c: reserve a range of the vmalloc window. Nothing is
 * mapped until the memory is touched; each page is allocated by the fault
 * handler on first access.
 */
extern void*vmalloc(size_t size);
extern void*vzalloc(size_t size);
extern void vfree(void*addr);
#if defined(HAVE_uintn_t)
/* A range for good, for what the caller maps itself before there are pages to give out. */
extern uintn_t vmalloc_reserve_boot(size_t size);
#endif
#ifdef CONFIG_MODULES
extern int vfree_checked(void*addr);
#endif

// kernel/mm/vmalloc.c: bytes reserved and bytes actually populated
extern size_t vmalloc_reserved(void);
extern size_t vmalloc_populated(void);
extern void vmalloc_dump(void);
#endif

#ifdef __cplusplus
}
#endif
#endif
