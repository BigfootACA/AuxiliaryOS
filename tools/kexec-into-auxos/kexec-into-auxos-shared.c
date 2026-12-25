// SPDX-License-Identifier: GPL-2.0
/*
 * kexec-into-auxos: the memory another owner may write after the jump while
 * AuxOS can reach it too. The secure world keeps the buffers drivers
 * registered with it, and writes to them on a later call, whoever makes it.
 * No page flag tells, and AuxOS cannot find out by an access: the drivers'
 * own records are the only source, read at the jump and written over the
 * placeholder of /chosen auxiliaryos,shared-memory:
 *   u32 version (1), u32 count, then per entry u64 base and u64 length,
 *   0 where only an address in the buffer is known. Big-endian.
 *
 * The list is complete or it is not given: without the driver every buffer
 * is registered through, with a record that cannot be found or read, or
 * with memory still lent to or borrowed from another VM, the placeholder's
 * version stays 0, and AuxOS leaves alone what the list would have allowed.
 * The count then says why, for the log: the record, from 1, in the upper
 * half and a shared_why in the lower one.
 *
 * No structure of a driver is assumed. A record is searched for words that
 * are addresses in RAM, and each counts as shared: one too many keeps a few
 * free pages out, and nothing depends on where a build puts a field.
 */
#include <linux/kallsyms.h>
#include <linux/list.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/uaccess.h>
#include "kexec-into-auxos-internal.h"

enum shared_kind {
	SHARED_WORD,	/* a variable that holds an address, or 0 */
	SHARED_OBJECT,	/* a structure with addresses in it */
	SHARED_LIST,	/* a list head; its entries are such structures */
	SHARED_EMPTY,	/* a list head that must have no entry */
};

static const struct {
	const char *module, *symbol;
	enum shared_kind kind;
	bool needed;	/* no list without this driver */
} shared_from[] = {
	/* every buffer registered with the secure world */
	{ "qcom_scm", "bridge_list_head", SHARED_LIST, true },
	/* its log */
	{ "tz_log_dlkm", "coh_pmem", SHARED_WORD },
	{ "tz_log_dlkm", "disp_buf_paddr", SHARED_WORD },
	{ "tz_log_dlkm", "enc_qseelog_info", SHARED_OBJECT },
	{ "tz_log_dlkm", "enc_tzlog_info", SHARED_OBJECT },
	/* memory given to or taken from another VM */
	{ "mem_buf", "mem_buf_list", SHARED_EMPTY },
	{ "mem_buf", "mem_buf_xfer_mem_list", SHARED_EMPTY },
};

#define SHARED_ENTRIES ((KEXEC_INTO_AUXOS_SHARED_BYTES - 8) / 16)
#define SHARED_LIST_MAX 4096
/* what of a list entry is searched, around its list head */
#define SHARED_BEFORE 128
#define SHARED_AFTER 256
/* what describes one buffer is smaller than this */
#define SHARED_OBJECT_MAX 256

bool shared_wanted;
s64 shared_offset;
static unsigned long shared_at[ARRAY_SIZE(shared_from)];
static size_t shared_size[ARRAY_SIZE(shared_from)];
static enum shared_why {
	SHARED_FINE,
	SHARED_NOT_LOADED,
	SHARED_NO_SYMBOL,
	SHARED_NO_SIZE,
	SHARED_UNREADABLE,
	SHARED_BROKEN_LIST,
	SHARED_NOT_EMPTY,
	SHARED_NO_ROOM,
} shared_why;
static u32 shared_missing;	/* the reason shared_find() already knows */
static __be64 shared_data[KEXEC_INTO_AUXOS_SHARED_BYTES / 8];
static unsigned int shared_count;

/* When the plan is armed, while symbols may still be looked up. */
void shared_find(void)
{
	char name[KSYM_NAME_LEN];

	shared_missing = 0;
	for (unsigned int i = 0; i < ARRAY_SIZE(shared_from); i++) {
		enum shared_why why = SHARED_FINE;
		unsigned long offset;
		bool loaded;

		rcu_read_lock_sched();
		loaded = find_module(shared_from[i].module) != NULL;
		rcu_read_unlock_sched();
		shared_at[i] = 0;
		if (loaded) {
			scnprintf(name, sizeof(name), "%s:%s", shared_from[i].module, shared_from[i].symbol);
			shared_at[i] = kallsyms_lookup_name(name);
			if (!shared_at[i])
				why = SHARED_NO_SYMBOL;
			else if (!kallsyms_lookup_size_offset(shared_at[i], &shared_size[i], &offset) || offset)
				why = SHARED_NO_SIZE;
		} else if (shared_from[i].needed) {
			why = SHARED_NOT_LOADED;
		}
		if (why && !shared_missing)
			shared_missing = (i + 1) << 16 | why;
	}
}

static bool shared_no(enum shared_why why)
{
	shared_why = why;
	return false;
}

static bool shared_add(u64 pa)
{
	__be64 *entry = shared_data + 1;

	pa &= PAGE_MASK;
	for (unsigned int i = 0; i < shared_count; i++)
		if (entry[i * 2] == cpu_to_be64(pa))
			return true;
	if (shared_count == SHARED_ENTRIES)
		return shared_no(SHARED_NO_ROOM);
	entry[shared_count * 2] = cpu_to_be64(pa);
	entry[shared_count * 2 + 1] = 0;
	shared_count++;
	return true;
}

/*
 * Every word of [at, at + size) that is an address in RAM. Linux 6.6 counts
 * a module's symbol up to the end of its text, which for data is no size at
 * all, so an object's may go past what is mapped (upto). The object itself
 * is mapped whole: it ends at the latest where nothing can be read.
 */
static bool shared_search(unsigned long at, size_t size, bool upto)
{
	for (size_t off = 0; off + sizeof(u64) <= size; off += sizeof(u64)) {
		u64 word;

		if (copy_from_kernel_nofault(&word, (const void *)(at + off), sizeof(word)))
			return (upto && off) || shared_no(SHARED_UNREADABLE);
		if (word >= PAGE_SIZE && !(word >> 48) && pfn_valid(PHYS_PFN(word)) && !shared_add(word))
			return false;
	}
	return true;
}

/* Only the page the entry lies in: what is before or after it may not be mapped. */
static bool shared_list(unsigned long head, bool empty)
{
	struct list_head at;
	unsigned long node, prev = head;
	unsigned int count = 0;

	if (copy_from_kernel_nofault(&at, (const void *)head, sizeof(at)))
		return shared_no(SHARED_UNREADABLE);
	for (node = (unsigned long)at.next; node != head; node = (unsigned long)at.next) {
		unsigned long page = node & PAGE_MASK;
		unsigned long start = max(node - SHARED_BEFORE, page);
		unsigned long end = min(node + SHARED_AFTER, page + PAGE_SIZE);

		if (empty)
			return shared_no(SHARED_NOT_EMPTY);
		if (copy_from_kernel_nofault(&at, (const void *)node, sizeof(at)))
			return shared_no(SHARED_UNREADABLE);
		if (++count > SHARED_LIST_MAX || (unsigned long)at.prev != prev)
			return shared_no(SHARED_BROKEN_LIST);
		if (!shared_search(start, end - start, false))
			return false;
		prev = node;
	}
	return true;
}

/*
 * With only this CPU left and IRQs off: fills the placeholder, or leaves its
 * version 0. Gives false only when the staged tree cannot be written.
 */
bool shared_write(void)
{
	__be32 *head = (__be32 *)shared_data;
	u32 missing = shared_missing;

	if (!shared_wanted)
		return true;
	memset(shared_data, 0, sizeof(shared_data));
	shared_count = 0;
	for (unsigned int i = 0; !missing && i < ARRAY_SIZE(shared_from); i++) {
		bool good = true;

		if (!shared_at[i])
			continue;
		switch (shared_from[i].kind) {
		case SHARED_WORD:
			good = shared_search(shared_at[i], sizeof(u64), false);
			break;
		case SHARED_OBJECT:
			good = shared_search(shared_at[i], min(shared_size[i], (size_t)SHARED_OBJECT_MAX), true);
			break;
		case SHARED_LIST:
			good = shared_list(shared_at[i], false);
			break;
		case SHARED_EMPTY:
			good = shared_list(shared_at[i], true);
			break;
		}
		if (!good)
			missing = (i + 1) << 16 | shared_why;
	}
	/* not a part of a list */
	if (missing)
		memset(shared_data, 0, sizeof(shared_data));
	head[0] = cpu_to_be32(missing ? 0 : KEXEC_INTO_AUXOS_SHARED_VERSION);
	head[1] = cpu_to_be32(missing ?: shared_count);
	/* a late placement moves the bitmap's address, and the list lies in the same tree */
	return staged_write(full_mem_bitmap_reg + shared_offset, shared_data, sizeof(shared_data));
}
