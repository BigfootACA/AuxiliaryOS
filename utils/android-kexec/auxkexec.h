/* SPDX-License-Identifier: GPL-2.0 */
/* The /dev/auxkexec interface, shared by the module and its loader. */
#ifndef AUXKEXEC_H
#define AUXKEXEC_H
#include <linux/ioctl.h>
#include <linux/types.h>

#define AUXKEXEC_MAX_SEGMENTS 3
#define AUXKEXEC_MAX_AVOID 128
#define AUXKEXEC_MAX_RAM 32
/*
 * Slots in the /memory reg a full-memory jump fills; AuxOS's memory map
 * (MEM_MAP_MAX) also holds the reserved and MMIO entries.
 */
#define AUXKEXEC_MEM_SLOTS 600
/*
 * Entries in the tree's /chosen auxiliaryos,hotplug-memory: the pages the
 * scan found free page by page that the /memory reg did not take, for
 * AuxOS to add once its allocator runs.
 */
#define AUXKEXEC_EXTRA_SLOTS 32768

/*
 * Give AuxOS every 64 KiB block the running kernel provably owns, found at
 * the jump once only CPU 0 is left; the tree carries an empty /memory reg
 * of AUXKEXEC_MEM_SLOTS entries for it (struct auxkexec_segment).
 */
#define AUXKEXEC_PLAN_FULL_MEM (1U << 0)

/*
 * Every destination, declared first: physical address (4K aligned), length.
 * AUXKEXEC_DEST_AUTO lets the module place it in free memory it claims; the
 * address it chose comes back in dest.
 */
#define AUXKEXEC_DEST_AUTO (~0ULL)
struct auxkexec_plan {
	__u32 count;
	__u32 avoid_count;	/* ranges a placed destination must not touch */
	struct {
		__u64 dest;
		__u64 len;
	} range[AUXKEXEC_MAX_SEGMENTS];
	struct {
		__u64 start;
		__u64 end;
	} avoid[AUXKEXEC_MAX_AVOID];	/* the new tree's reservations */
	/*
	 * Free RAM for AuxOS, claimed from the allocator after the
	 * destinations are placed: only pages the running kernel can prove it
	 * owns, never memory it has lent away. 0 claims none.
	 */
	__u64 ram_want;
	__u32 ram_count;	/* out: claimed runs */
	__u32 flags;		/* AUXKEXEC_PLAN_* */
	struct {
		__u64 start;
		__u64 end;
	} ram[AUXKEXEC_MAX_RAM];	/* out */
};

/* The bytes of one declared destination, given once. */
struct auxkexec_segment {
	__u64 buf;		/* user pointer */
	__u64 len;
	__u64 dest;		/* the start of a declared destination */
	/*
	 * The tree's segment under AUXKEXEC_PLAN_FULL_MEM: the offset of its
	 * /memory reg data and its entry count (two 64-bit cells each); 0 in
	 * every other segment.
	 */
	__u64 mem_reg;
	__u32 mem_slots;
	/* likewise for its auxiliaryos,hotplug-memory data; 0 for none */
	__u32 extra_slots;
	__u64 extra_reg;
};

/* Where to enter: the Image's first byte, and the tree (8 byte aligned). */
struct auxkexec_arm {
	__u64 entry;
	__u64 dtb;
};

/*
 * Where the running kernel placed a /reserved-memory node: name in, base
 * and size out (its reserved_mem record; ENOENT when it has none).
 */
struct auxkexec_reserved {
	char name[64];
	__u64 base;
	__u64 size;
};

#define AUXKEXEC_IOC_PLAN	_IOWR('K', 1, struct auxkexec_plan)
#define AUXKEXEC_IOC_SEGMENT	_IOW('K', 2, struct auxkexec_segment)
#define AUXKEXEC_IOC_ARM	_IOW('K', 3, struct auxkexec_arm)
#define AUXKEXEC_IOC_DISARM	_IO('K', 4)
#define AUXKEXEC_IOC_RESERVED	_IOWR('K', 5, struct auxkexec_reserved)

#endif
