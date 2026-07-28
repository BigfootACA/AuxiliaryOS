/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * User address spaces
 *
 * A user process owns an mm_struct: its own TTBR0 page table plus the list of
 * regions that describe what is supposed to be mapped where. The page table
 * is the hardware's view and the region list is the kernel's; the fault
 * handler is what keeps them in agreement, populating a page only once the
 * process actually touches it.
 *
 */

#ifndef _KERNEL_VMA_H
#define _KERNEL_VMA_H
#ifdef __cplusplus
extern "C"{
#endif
typedef struct vm_area vm_area;
typedef struct mm_struct mm_struct;

// where a user process lives, the whole of the TTBR0 half
#define VIRT_USER_START ULL(0x0000000000010000)
#define VIRT_USER_END   (BITMASK(PHY_ADDR_BITS)+1)
// the default stack sits just below the top of the user address space
#define VIRT_USER_STACK_TOP  ULL(0x0000800000000000)
#define VIRT_USER_STACK_SIZE SIZE_1MB
// where mmap hands out addresses when the caller does not care
#define VIRT_USER_MMAP_BASE  ULL(0x0000400000000000)

// region protection, matches the PROT_* a user passes to mmap
#define VM_READ  BIT(0)
#define VM_WRITE BIT(1)
#define VM_EXEC  BIT(2)

// region kind
#define VM_PRIVATE   BIT(8)  // writes stay private to this address space
#define VM_SHARED    BIT(9)  // writes go through to the backing object
#define VM_ANON      BIT(10) // no backing file, starts as zeroes
#define VM_GROWSDOWN BIT(11) // a stack, may extend downwards on fault
#define VM_FIXED     BIT(12) // the caller demanded this exact address

#if defined(HAVE_list)&&defined(HAVE_uintn_t)&&defined(HAVE_off_t)&&defined(HAVE_file)
struct vm_area{
	list node;
	// page aligned, end is exclusive
	uintn_t start;
	uintn_t end;
	uint32_t prot;
	uint32_t flags;
	// NULL for an anonymous region, otherwise a reference is held
	file*backing;
	off_t offset;
};
#define HAVE_vm_area

#if defined(HAVE_spinlock)
struct mm_struct{
	/*
	 * The TTBR0 root, a kernel pointer; the hardware gets its physical
	 * form. Declared through an incomplete struct so that a caller does
	 * not have to pull the arch mmu header in just to hold an mm.
	 */
	struct mmu_table*root;
	// regions, kept sorted by start address
	list*areas;
	spinlock lock;
	int refcnt;
	// program break, moved by the brk syscall
	uintn_t brk_start;
	uintn_t brk_end;
	// where the initial stack was placed
	uintn_t stack_top;
	// how many pages this address space currently has mapped
	size_t mapped_pages;
};
#define HAVE_mm_struct
#endif
#endif

#if defined(HAVE_mm_struct)

// kernel/mm/vma.c: create an empty address space with its own page table
extern mm_struct*mm_new(void);
extern mm_struct*mm_ref(mm_struct*mm);
extern void mm_unref(mm_struct*mm);

// kernel/mm/vma.c: make mm the address space of the calling cpu
extern void mm_activate(mm_struct*mm);

// kernel/mm/vma.c: drop back to a kernel only address space
extern void mm_deactivate(void);

// kernel/mm/vma.c: the region covering addr, or NULL
extern vm_area*mm_find_area(mm_struct*mm,uintn_t addr);

/*
 * kernel/mm/vma.c: declare a region. Nothing is mapped: the pages are
 * allocated by the fault handler when the process first touches them.
 */
extern int mm_map_area(
	mm_struct*mm,
	uintn_t start,
	size_t len,
	uint32_t prot,
	uint32_t flags,
	file*backing,
	off_t offset
);

// kernel/mm/vma.c: remove a range, splitting regions that only partly overlap
extern int mm_unmap_area(mm_struct*mm,uintn_t start,size_t len);

// kernel/mm/vma.c: find a free run of len bytes, 0 when there is none
extern uintn_t mm_find_free_area(mm_struct*mm,uintn_t hint,size_t len);

// kernel/mm/vma.c: map one page of a region, used by the fault handler
extern int mm_populate_page(mm_struct*mm,vm_area*area,uintn_t addr);

/*
 * kernel/mm/vma.c: copy bytes into a user region, allocating pages as it
 * goes. The ELF loader uses this to place segment contents before the
 * process runs, when there is no fault handler context to rely on.
 */
extern int mm_write_user(mm_struct*mm,uintn_t addr,const void*src,size_t len);

// kernel/mm/vma.c: zero a user range, allocating pages as it goes
extern int mm_zero_user(mm_struct*mm,uintn_t addr,size_t len);

/*
 * kernel/mm/vma.c: copy across the user boundary. Both go through the
 * kernel's mapping of the underlying page rather than dereferencing the user
 * pointer, so a bad pointer is EFAULT rather than a fault inside the kernel.
 */
extern int mm_copy_from_user(mm_struct*mm,void*dst,uintn_t src,size_t len);
extern int mm_copy_to_user(mm_struct*mm,uintn_t dst,const void*src,size_t len);
extern int mm_copy_str_from_user(mm_struct*mm,char*dst,uintn_t src,size_t len);

// kernel/mm/vma.c: log every region
extern void mm_dump(mm_struct*mm);

#if defined(HAVE_fault_info)
// kernel/mm/vma.c: resolve a fault against the current address space
extern bool mm_user_fault(fault_info*fi);
#endif
#endif

#ifdef __cplusplus
}
#endif
#endif
