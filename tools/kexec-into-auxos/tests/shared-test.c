// SPDX-License-Identifier: GPL-2.0
/*
 * Host checks for the list of memory the secure world may write: when it is
 * given, what is on it, and that anything missing leaves it out.
 */
#include <stdio.h>
#include <stdlib.h>
#include "kernel-shim/kia_shim.h"

#define RAM_START 0x80000000ULL
#define RAM_END 0x90000000ULL
#define KSYM_NAME_LEN 512
#define scnprintf snprintf
#define max(a, b) ((a) > (b) ? (a) : (b))
#define min(a, b) ((a) < (b) ? (a) : (b))
#define rcu_read_lock_sched() do { } while (0)
#define rcu_read_unlock_sched() do { } while (0)
#define pfn_valid(pfn) ((pfn) >= PHYS_PFN(RAM_START) && (pfn) < PHYS_PFN(RAM_END))

struct module;
static const char *unloaded, *hidden;
static unsigned long bad_address;
static bool bogus_size;

/* What the drivers hold, laid out unlike each other on purpose. */
struct bridge { u64 handle; struct list_head list; u64 paddr; s64 refs; };
static struct list_head bridge_list_head, mem_buf_list, mem_buf_xfer_mem_list;
static u64 coh_pmem, disp_buf_paddr;
static struct { u64 size; void *vaddr; u64 paddr; } enc_qseelog_info, enc_tzlog_info;
static const struct { const char *module, *name; void *at; size_t size; } known[] = {
	{ "qcom_scm", "bridge_list_head", &bridge_list_head, sizeof(bridge_list_head) },
	{ "tz_log_dlkm", "coh_pmem", &coh_pmem, sizeof(coh_pmem) },
	{ "tz_log_dlkm", "disp_buf_paddr", &disp_buf_paddr, sizeof(disp_buf_paddr) },
	{ "tz_log_dlkm", "enc_qseelog_info", &enc_qseelog_info, sizeof(enc_qseelog_info) },
	{ "tz_log_dlkm", "enc_tzlog_info", &enc_tzlog_info, sizeof(enc_tzlog_info) },
	{ "mem_buf", "mem_buf_list", &mem_buf_list, sizeof(mem_buf_list) },
	{ "mem_buf", "mem_buf_xfer_mem_list", &mem_buf_xfer_mem_list, sizeof(mem_buf_xfer_mem_list) },
};

static struct module *find_module(const char *name)
{
	return unloaded && !strcmp(unloaded, name) ? NULL : (struct module *)known;
}

static unsigned long kallsyms_lookup_name(const char *name)
{
	char full[128];

	for (unsigned int i = 0; i < ARRAY_SIZE(known); i++) {
		snprintf(full, sizeof(full), "%s:%s", known[i].module, known[i].name);
		if (!strcmp(full, name) && (!hidden || strcmp(hidden, known[i].name)))
			return (unsigned long)known[i].at;
	}
	return 0;
}

static int kallsyms_lookup_size_offset(unsigned long at, unsigned long *size, unsigned long *offset)
{
	for (unsigned int i = 0; i < ARRAY_SIZE(known); i++)
		if ((unsigned long)known[i].at == at) {
			*size = bogus_size && known[i].at == &enc_tzlog_info ? -PAGE_SIZE : known[i].size;
			*offset = 0;
			return 1;
		}
	return 0;
}

static long copy_from_kernel_nofault(void *dst, const void *src, size_t size)
{
	if (bad_address && (unsigned long)src == bad_address)
		return -EFAULT;
	memcpy(dst, src, size);
	return 0;
}

#include "../kexec-into-auxos-shared.c"

u64 full_mem_bitmap_reg = 0x1000;
static u8 written[KEXEC_INTO_AUXOS_SHARED_BYTES];
static u64 written_at;
static unsigned int passed, failed;

bool staged_write(u64 dst, const void *buf, size_t len)
{
	written_at = dst;
	memcpy(written, buf, len);
	return true;
}

static void check(bool ok, const char *what)
{
	printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
	ok ? passed++ : failed++;
}

/* The entries of the list a jump gives, or -1 when it gives none. */
static int jump(void)
{
	memset(written, 0, sizeof(written));
	shared_wanted = true;
	shared_offset = 0x40;
	shared_find();
	if (!shared_write())
		return -2;
	return ((__be32 *)written)[0] == KEXEC_INTO_AUXOS_SHARED_VERSION ? (int)((__be32 *)written)[1] : -1;
}

/* A jump gives no list, nothing of one, and says that this record (from 1) is why. */
static bool refused(u32 record, enum shared_why why)
{
	if (jump() != -1 || ((__be32 *)written)[1] != (record << 16 | why))
		return false;
	for (unsigned int i = 1; i < sizeof(written) / 8; i++)
		if (((__be64 *)written)[i])
			return false;
	return true;
}

static bool listed(u64 pa)
{
	for (unsigned int i = 0; i < ((__be32 *)written)[1]; i++)
		if (((__be64 *)written)[1 + i * 2] == pa && !((__be64 *)written)[2 + i * 2])
			return true;
	return false;
}

static struct bridge *bridge_add(u64 paddr)
{
	/* each in a page of its own, so that nothing beside it is searched */
	struct bridge *b = aligned_alloc(PAGE_SIZE, PAGE_SIZE);

	memset(b, 0, PAGE_SIZE);
	b->paddr = paddr;
	b->handle = 7;
	b->list.prev = bridge_list_head.prev;
	b->list.next = &bridge_list_head;
	bridge_list_head.prev->next = &b->list;
	bridge_list_head.prev = &b->list;
	return b;
}

int main(void)
{
	static const char *const drivers[] = { "bridge_list_head", "coh_pmem", "mem_buf_list" };
	static const u32 records[] = { 1, 2, 6 };
	struct list_head lent, *next;
	struct bridge *b;

	INIT_LIST_HEAD(&bridge_list_head);
	INIT_LIST_HEAD(&mem_buf_list);
	INIT_LIST_HEAD(&mem_buf_xfer_mem_list);
	check(jump() == 0 && written_at == 0x1040, "nothing registered: an empty list, written where the tree has room");
	bridge_add(0x80400000);
	b = bridge_add(0x80500000);
	bridge_add(0x80400000);
	coh_pmem = 0x81000000;
	disp_buf_paddr = 0x100;	/* no address in RAM */
	enc_tzlog_info.paddr = 0x82000040;
	check(jump() == 4 && listed(0x80400000) && listed(0x80500000) && listed(0x81000000) && listed(0x82000000),
	      "each buffer once, by its page, wherever its record keeps it");
	unloaded = "tz_log_dlkm";
	check(jump() == 2 && !listed(0x81000000), "a driver that is not loaded has registered nothing");
	unloaded = "qcom_scm";
	check(refused(1, SHARED_NOT_LOADED), "without the driver every buffer goes through there is no list");
	unloaded = NULL;
	for (unsigned int i = 0; i < ARRAY_SIZE(drivers); i++) {
		hidden = drivers[i];
		check(refused(records[i], SHARED_NO_SYMBOL), "a loaded driver whose record is not found: no list, and which one");
	}
	hidden = NULL;
	bad_address = (unsigned long)&b->list;
	check(refused(1, SHARED_UNREADABLE), "an entry that cannot be read: no list");
	bad_address = (unsigned long)&enc_tzlog_info;
	check(refused(5, SHARED_UNREADABLE), "nor can one be given without a driver's own object");
	bogus_size = true;
	bad_address = (unsigned long)(&enc_tzlog_info + 1);
	check(jump() == 4 && listed(0x82000000), "but its size may be said to go past it, to where nothing is mapped");
	bogus_size = false;
	bad_address = 0;
	next = b->list.prev;
	b->list.prev = &b->list;
	check(refused(1, SHARED_BROKEN_LIST), "a list that does not hold together: no list");
	b->list.prev = next;
	check(jump() == 4, "and there is one again once it does");
	lent.next = lent.prev = &mem_buf_list;
	mem_buf_list.next = mem_buf_list.prev = &lent;
	check(refused(6, SHARED_NOT_EMPTY), "memory still lent to another VM: no list");
	INIT_LIST_HEAD(&mem_buf_list);
	for (unsigned int i = 0; i < SHARED_ENTRIES; i++)
		bridge_add(0x84000000 + i * PAGE_SIZE);
	check(refused(1, SHARED_NO_ROOM), "more buffers than the room holds: no list, not a part of it");
	shared_wanted = false;
	written_at = 0;
	check(shared_write() && !written_at, "a tree without the room is left alone");
	printf("%u passed, %u failed\n", passed, failed);
	return failed != 0;
}
