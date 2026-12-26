/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_UNUSABLE_H
#define KERNEL_MM_UNUSABLE_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>

/*
 * A kexec from a running system hands over its /memory banks as they are,
 * with the pages AuxOS must not touch in /chosen auxiliaryos,unusable-memory:
 * memory the old kernel lent away, pinned for a device, or still in use. All
 * fields big-endian:
 *   u32 magic MM_UNUSABLE_MAGIC, u32 version MM_UNUSABLE_VERSION,
 *   u32 granule (bytes per bit), u32 range count (at most
 *   MM_UNUSABLE_MAX_RANGES), u32 CRC-32 (IEEE) of the header, range table
 *   and bits with this field taken as zero, u32 zero; then per range u64
 *   base and u64 bits, sorted and apart, then the ranges' bits back to back,
 *   least significant bit first. Fields are read byte by byte: the property
 *   is only 4-byte aligned. A set bit is a page AuxOS must not touch; so is
 *   every page of a bank outside the ranges. Bytes past the bits are room
 *   the loader reserved and are not checked.
 * /chosen auxiliaryos,kexec-handover marks such a tree: with it, a missing
 * or unreadable bitmap stops the boot, since /memory alone would hand out
 * memory another owner holds.
 */
#define MM_UNUSABLE_PROP "auxiliaryos,unusable-memory"
#define MM_KEXEC_HANDOVER_PROP "auxiliaryos,kexec-handover"
#define MM_SHARED_PROP "auxiliaryos,shared-memory"
#define MM_UNUSABLE_MAGIC 0x4158554dU	/* "AXUM" */
#define MM_UNUSABLE_VERSION 2U
#define MM_UNUSABLE_MAX_RANGES 64U
#define MM_UNUSABLE_HEADER 24U

#if defined(HAVE_size_t)&&defined(HAVE_uintn_t)
/*
 * Check a bitmap's layout and checksum. Gives 0, EPROTONOSUPPORT for a
 * version or granule this kernel does not know, EBADMSG for a checksum that
 * does not match, or EINVAL for one that does not hold together (lengths,
 * ranges, alignment).
 */
extern int mm_unusable_check(const void*data,size_t len);

/*
 * Read the tree's bitmap: before the firmware source is chosen, and again
 * once the boot can report (fatal). A handover with no usable bitmap makes
 * every page unusable at first, and panics on the fatal call.
 */
extern void mm_unusable_init(bool fatal);

/*
 * Compare a list of the memory the old system shares with other owners to the
 * bitmap, and warn of each entry it does not mark whole; *unmarked is their
 * number. Gives 0, or why the list cannot be used: ENODATA when the old system
 * could not make it, else as mm_unusable_check() does.
 */
extern int mm_shared_check(const void*data,size_t len,unsigned*unmarked);

/* Whether a bitmap is in force: false on every boot that is not a kexec handover. */
extern bool mm_unusable_active(void);

/* Whether AuxOS must leave the page at pfn alone. */
extern bool mm_page_unusable(uintn_t pfn);
/* Release a verified, page-aligned old-system reservation to new RAM. */
extern int mm_unusable_release(uintn_t base,size_t len);

/*
 * The first run of usable pages in [*base, end): moves *base to its start
 * and gives its length in bytes, or 0 when there is none. Without a bitmap
 * the whole range is one run.
 */
extern size_t mm_usable_next(uintn_t*base,uintn_t end);

/*
 * Like mm_usable_next(), but a page outside every range is not marked: for
 * reserved and firmware entries, which the old system's map never listed.
 */
extern size_t mm_unmarked_next(uintn_t*base,uintn_t end);

/* Whether a and b lie in the same range of the bitmap (always without one). */
extern bool mm_unusable_same_range(uintn_t a,uintn_t b);

/* Whether [base, base+len) holds any page AuxOS must leave alone. */
extern bool mm_range_has_unusable(uintn_t base,size_t len);

/*
 * Whether [base, base+len) holds a page the bitmap marks: inside one of its
 * ranges and kept by the old system. Unlike mm_range_has_unusable(), a page
 * outside every range (MMIO, firmware, the bitmap's absence) is not marked.
 * No kernel mapping may cover a marked page (see mm_map_virt_to_phy()).
 */
extern bool mm_range_marked(uintn_t base,size_t len);

/* Bytes the bitmap marks inside the RAM it covers (for the boot report). */
extern uint64_t mm_unusable_bytes(void);

#ifdef CONFIG_MM_SELFTEST
/* test: use this bitmap (NULL to drop it) as if the tree held it */
extern int mm_unusable_test_set(const void*data,size_t len);
/* test: act as a handover whose bitmap was refused (or not) */
extern void mm_unusable_test_refuse(bool refused);
#endif
#endif

#endif
