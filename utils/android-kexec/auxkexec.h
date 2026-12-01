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
	__u32 ram_pad;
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
