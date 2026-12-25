/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The kexec-into-auxos generic netlink family, shared by the module and its
 * loader: the commands and attributes, and the records both sides fill in.
 */
#ifndef KEXEC_INTO_AUXOS_H
#define KEXEC_INTO_AUXOS_H
#include <linux/netlink.h>
#include <linux/types.h>

#define KEXEC_INTO_AUXOS_MAX_SEGMENTS 3
#define KEXEC_INTO_AUXOS_MAX_AVOID 128
#define KEXEC_INTO_AUXOS_MAX_RAM 32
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
#define KEXEC_INTO_AUXOS_UNUSABLE_MAGIC 0x4158554dU	/* "AXUM" */
#define KEXEC_INTO_AUXOS_UNUSABLE_VERSION 2U
#define KEXEC_INTO_AUXOS_BITMAP_RANGES 64
#define KEXEC_INTO_AUXOS_BITMAP_HEADER (24 + KEXEC_INTO_AUXOS_BITMAP_RANGES * 16)
#define KEXEC_INTO_AUXOS_BITMAP_BYTES \
	(KEXEC_INTO_AUXOS_BITMAP_HEADER + (32ULL << 30) / 4096 / 8)

/*
 * /chosen auxiliaryos,shared-memory, big-endian: u32 version, u32 count,
 * then per entry u64 base and u64 length (0: only an address in it is
 * known). The memory another owner, such as the secure world, may write
 * while AuxOS can access it too. The loader leaves zeroed room, and a
 * version still 0 after the jump says that no complete list could be made.
 */
#define KEXEC_INTO_AUXOS_SHARED_VERSION 1U
#define KEXEC_INTO_AUXOS_SHARED_BYTES (8 + 255 * 16)

/*
 * Give AuxOS every page the running kernel provably owns, found at the jump
 * once only CPU 0 is left: the tree carries a zeroed unusable-memory bitmap
 * for it (struct kexec_into_auxos_segment) and keeps its /memory.
 */
#define KEXEC_INTO_AUXOS_PLAN_FULL_MEM (1U << 0)
/*
 * Place every destination at the jump instead of now (with FULL_MEM, every
 * range KEXEC_INTO_AUXOS_DEST_AUTO, no RAM wanted): a long-running Android
 * has no contiguous run left for an Image, the jump has, once only CPU 0 is
 * left and each page's state is fixed. The plan gives each range a stand-in
 * address above every physical one; segments, the tree's initramfs
 * properties and the arm use those, and the jump moves them to the places
 * it finds. The Image is placed 2 MB aligned (text_offset 0).
 */
#define KEXEC_INTO_AUXOS_PLAN_LATE (1U << 1)

/*
 * Every destination, declared first: physical address (4K aligned), length.
 * KEXEC_INTO_AUXOS_DEST_AUTO lets the module place it in free memory it
 * claims; the address it chose comes back in dest.
 */
#define KEXEC_INTO_AUXOS_DEST_AUTO (~0ULL)
struct kexec_into_auxos_plan {
	__u32 count;
	__u32 avoid_count;	/* ranges a placed destination must not touch */
	struct {
		__u64 dest;
		__u64 len;
	} range[KEXEC_INTO_AUXOS_MAX_SEGMENTS];
	struct {
		__u64 start;
		__u64 end;
	} avoid[KEXEC_INTO_AUXOS_MAX_AVOID];	/* the new tree's reservations */
	/*
	 * Free RAM for AuxOS, claimed from the allocator after the
	 * destinations are placed: only pages the running kernel can prove it
	 * owns, never memory it has lent away. 0 claims none.
	 */
	__u64 ram_want;
	__u32 ram_count;	/* out: claimed runs */
	__u32 flags;		/* KEXEC_INTO_AUXOS_PLAN_* */
	struct {
		__u64 start;
		__u64 end;
	} ram[KEXEC_INTO_AUXOS_MAX_RAM];	/* out */
};

/* The bytes of one declared destination, given once (CMD_SEGMENT). */
struct kexec_into_auxos_segment {
	__u64 len;
	__u64 dest;		/* the start of a declared destination */
	/*
	 * The tree's segment under KEXEC_INTO_AUXOS_PLAN_FULL_MEM: the offset of
	 * its auxiliaryos,unusable-memory data and its length; 0 in every other
	 * segment.
	 */
	__u64 bitmap_reg;
	__u32 bitmap_len;
	/* The same for its auxiliaryos,shared-memory, KEXEC_INTO_AUXOS_SHARED_BYTES long; 0 without. */
	__u32 shared_reg;
	/*
	 * The tree's segment under KEXEC_INTO_AUXOS_PLAN_LATE: the offsets of
	 * the 64-bit values of /chosen linux,initrd-start and linux,initrd-end,
	 * which the jump rewrites; 0 without an initramfs and in every other
	 * segment.
	 */
	__u64 initrd_start;
	__u64 initrd_end;
};

/* Where to enter: the Image's first byte, and the tree (8 byte aligned). */
struct kexec_into_auxos_arm {
	__u64 entry;
	__u64 dtb;
};

/*
 * Where the running kernel placed a /reserved-memory node: name in, base
 * and size out (its reserved_mem record; ENOENT when it has none).
 */
struct kexec_into_auxos_reserved {
	char name[64];
	__u64 base;
	__u64 size;
};

/*
 * The generic netlink family. Every command needs CAP_SYS_ADMIN, both of
 * the socket's opener and of the sender. A plan belongs to the socket that
 * sent CMD_PLAN: only it may add segments and arm, and closing it before
 * arming drops the plan. The jump itself is a reboot with the trigger.
 */
/* GENL_NAMSIZ leaves 15 characters for a family name */
#define KEXEC_INTO_AUXOS_GENL_NAME "kexec-auxos"
#define KEXEC_INTO_AUXOS_GENL_VERSION 1

enum kexec_into_auxos_cmd {
	KEXEC_INTO_AUXOS_CMD_UNSPEC,
	/*
	 * In: DEST per destination in order (no START: placed by the module),
	 * AVOID per reservation, RAM_WANT, FLAGS. Reply: DEST per destination
	 * with where it went, RAM per claimed run.
	 */
	KEXEC_INTO_AUXOS_CMD_PLAN,
	/*
	 * In: FD, read from offset 0; LEN; ADDR, the start of a declared
	 * destination; BITMAP_REG, BITMAP_LEN as in struct
	 * kexec_into_auxos_segment.
	 */
	KEXEC_INTO_AUXOS_CMD_SEGMENT,
	KEXEC_INTO_AUXOS_CMD_ARM,	/* in: ENTRY, DTB */
	KEXEC_INTO_AUXOS_CMD_DISARM,
	/* in: NAME of a /reserved-memory node; reply: ADDR, LEN */
	KEXEC_INTO_AUXOS_CMD_RESERVED,
	KEXEC_INTO_AUXOS_CMD_GET,	/* reply: STATE */
	__KEXEC_INTO_AUXOS_CMD_MAX,
};

enum kexec_into_auxos_attr {
	KEXEC_INTO_AUXOS_A_UNSPEC,
	KEXEC_INTO_AUXOS_A_PAD,
	KEXEC_INTO_AUXOS_A_DEST,	/* nest of KEXEC_INTO_AUXOS_RANGE_* */
	KEXEC_INTO_AUXOS_A_AVOID,	/* nest of KEXEC_INTO_AUXOS_RANGE_* */
	KEXEC_INTO_AUXOS_A_RAM_WANT,	/* u64 */
	KEXEC_INTO_AUXOS_A_FLAGS,	/* u32, KEXEC_INTO_AUXOS_PLAN_* */
	KEXEC_INTO_AUXOS_A_RAM,		/* nest of KEXEC_INTO_AUXOS_RANGE_* */
	KEXEC_INTO_AUXOS_A_FD,		/* u32 */
	KEXEC_INTO_AUXOS_A_LEN,		/* u64 */
	KEXEC_INTO_AUXOS_A_ADDR,	/* u64 */
	KEXEC_INTO_AUXOS_A_BITMAP_REG,	/* u64 */
	KEXEC_INTO_AUXOS_A_BITMAP_LEN,	/* u32 */
	KEXEC_INTO_AUXOS_A_ENTRY,	/* u64 */
	KEXEC_INTO_AUXOS_A_DTB,		/* u64 */
	KEXEC_INTO_AUXOS_A_NAME,	/* string */
	KEXEC_INTO_AUXOS_A_STATE,	/* u32, KEXEC_INTO_AUXOS_STATE_* */
	KEXEC_INTO_AUXOS_A_INITRD_START,	/* u64 */
	KEXEC_INTO_AUXOS_A_INITRD_END,	/* u64 */
	KEXEC_INTO_AUXOS_A_SHARED_REG,	/* u32 */
	__KEXEC_INTO_AUXOS_A_MAX,
};
#define KEXEC_INTO_AUXOS_A_MAX (__KEXEC_INTO_AUXOS_A_MAX - 1)

enum kexec_into_auxos_range_attr {
	KEXEC_INTO_AUXOS_RANGE_UNSPEC,
	KEXEC_INTO_AUXOS_RANGE_PAD,
	KEXEC_INTO_AUXOS_RANGE_START,	/* u64 */
	KEXEC_INTO_AUXOS_RANGE_LEN,	/* u64 */
	__KEXEC_INTO_AUXOS_RANGE_MAX,
};
#define KEXEC_INTO_AUXOS_RANGE_MAX (__KEXEC_INTO_AUXOS_RANGE_MAX - 1)

enum kexec_into_auxos_state {
	KEXEC_INTO_AUXOS_STATE_IDLE,
	KEXEC_INTO_AUXOS_STATE_PLANNED,
	KEXEC_INTO_AUXOS_STATE_ARMED,
};

#endif
