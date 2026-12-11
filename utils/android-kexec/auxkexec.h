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
 * The tree's /chosen auxiliaryos,unusable-memory: the pages AuxOS must not
 * touch, one bit each, by System RAM range; /memory goes over as it is.
 * Big-endian: u32 magic, u32 version, u32 granule (bytes per bit), u32 range
 * count, u32 CRC-32 (IEEE) of the header, table and bits with this field as
 * zero, u32 zero, then per range u64 base and u64 bits, then the ranges'
 * bits back to back, least significant bit first. A set bit is a page the running kernel
 * could not prove free; a /memory page outside the ranges is unusable too.
 * The room holds 64 ranges and 32 GiB of RAM in 4 KiB pages.
 */
#define AUXKEXEC_UNUSABLE_MAGIC 0x4158554dU	/* "AXUM" */
#define AUXKEXEC_UNUSABLE_VERSION 2U
#define AUXKEXEC_BITMAP_RANGES 64
#define AUXKEXEC_BITMAP_HEADER (24 + AUXKEXEC_BITMAP_RANGES * 16)
#define AUXKEXEC_BITMAP_BYTES (AUXKEXEC_BITMAP_HEADER + (32ULL << 30) / 4096 / 8)

/*
 * Give AuxOS every page the running kernel provably owns, found at the jump
 * once only CPU 0 is left: the tree carries a zeroed unusable-memory bitmap
 * for it (struct auxkexec_segment) and keeps its /memory.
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
	 * auxiliaryos,unusable-memory data and its length; 0 in every other
	 * segment.
	 */
	__u64 bitmap_reg;
	__u32 bitmap_len;
	__u32 pad;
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
