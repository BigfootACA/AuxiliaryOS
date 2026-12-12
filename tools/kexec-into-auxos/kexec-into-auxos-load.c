// SPDX-License-Identifier: GPL-2.0
/*
 * kexec-into-auxos-load: stage AuxOS for the kexec-into-auxos module, from a
 * rooted Android.
 *
 *	kexec-into-auxos-load [options] IMAGE INITRAMFS
 *	  -c CMDLINE    the AuxOS command line (required)
 *	  -t TREE       the tree to edit (default: the live tree)
 *	  -l TREE       the running kernel's tree (default /sys/firmware/fdt); a
 *	                TREE other than it gets the live tree's memory nodes
 *	  -a ADDR       the Image's physical address (default 0xa8200000); "auto"
 *	                lets the module place the Image, initramfs and tree in
 *	                free memory it claims when arming
 *	  -e ADDR       the initramfs ends below this (default 0xb8000000)
 *	  -o FILE       write the edited tree to FILE
 *	  -m DIR        pin dynamic reserved-memory nodes where Android placed them:
 *	                asked of the module when it is loaded, else read
 *	                from DIR/<node>/{base_pfn,count} (default
 *	                /sys/kernel/debug/cma when it exists; "none" to skip)
 *	  -b FILE       refuse while FILE lists a secure-heap dma-buf (default
 *	                /sys/kernel/debug/dma_buf/bufinfo when it exists)
 *	  -i FILE       reserve every part of the tree's memory that FILE (Android's
 *	                /proc/iomem, read as root) does not list as System RAM and
 *	                no reserved-memory node covers: dynamic no-map placements
 *	                (default /proc/iomem; "none" to skip)
 *	  -p KEY        append KEY=value as the bootloader gave it to Android (from
 *	                /proc/cmdline, else /proc/bootconfig); repeatable. Default:
 *	                androidboot.serialno, androidboot.slot_suffix,
 *	                msm_drm.dsi_display0 and mem, which AuxOS reads from the
 *	                bootloader's command line
 *	  -k DIR        the RTC AuxOS's clock is calibrated against: its counter
 *	                (DIR/since_epoch) and CLOCK_REALTIME, read together, go on
 *	                its node (DIR/device/of_node) as auxos,rtc-reference
 *	                (default /sys/class/rtc/rtc0; "none" to skip)
 *	  -C SECONDS    test only: CLOCK_REALTIME reads SECONDS
 *	  -n            plan and check only; do not touch
 *	                /dev/kexec-into-auxos
 *	  -f            test only: skip the loader's own destination checks, so
 *	                the module's are what stops a bad plan
 *	  -d            disarm the module and exit
 *	  -s            print whether the module is idle, holds a plan or is armed
 *
 * It edits the tree's /chosen (bootargs, initrd range; this boot's seeds,
 * EFI and crash-kernel pointers dropped) and gives rtc0's node this boot's
 * RTC reference when Android's clock is set, places the three payloads the way
 * the bootloader does, checks every destination against the tree's memory
 * and reserved regions, then declares, streams and arms. A dynamic
 * reserved-memory node it cannot place is refused, not guessed. The jump itself is `setprop sys.powerctl reboot,kexec-into-auxos`.
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <libfdt.h>
#include "kexec-into-auxos-genl.h"
#include "kexec-into-auxos-rtc.h"

#define SZ_4K 0x1000ULL
#define SZ_2M 0x200000ULL
#define ALIGN_UP(x, a) (((x) + (a) - 1) & ~((a) - 1))
#define ALIGN_DOWN(x, a) ((x) & ~((a) - 1))

struct blob {
	void *data;
	size_t len;
};

static int read_file(const char *path, struct blob *b, size_t extra)
{
	struct stat st;
	size_t got = 0;
	ssize_t n;
	int fd = open(path, O_RDONLY);

	if (fd < 0)
		return -errno;
	if (fstat(fd, &st) < 0 || !st.st_size) {
		/* sysfs files report no size: read until EOF */
		st.st_size = 4 << 20;
	}
	b->data = calloc(1, st.st_size + extra);
	if (!b->data) {
		close(fd);
		return -ENOMEM;
	}
	while ((n = read(fd, (char *)b->data + got, st.st_size - got)) > 0)
		got += n;
	close(fd);
	if (n < 0)
		return -errno;
	b->len = got;
	return 0;
}

struct region {
	uint64_t start, end;
};

/* Read a reg pair list under parent's cells. */
static int read_regs(const void *fdt, int node, int ac, int sc,
		     struct region *out, int max)
{
	int len, count = 0;
	const fdt32_t *p = fdt_getprop(fdt, node, "reg", &len);

	if (!p)
		return 0;
	for (int i = 0; i + ac + sc <= len / 4 && count < max; i += ac + sc) {
		uint64_t a = 0, s = 0;

		for (int k = 0; k < ac; k++)
			a = (a << 32) | fdt32_to_cpu(p[i + k]);
		for (int k = 0; k < sc; k++)
			s = (s << 32) | fdt32_to_cpu(p[i + ac + k]);
		out[count++] = (struct region){ a, a + s };
	}
	return count;
}

#define MAX_REGIONS 512
static struct region memory[MAX_REGIONS], reserved[MAX_REGIONS];
static int memory_count, reserved_count;

static void collect_regions(const void *fdt)
{
	int root_ac = fdt_address_cells(fdt, 0), root_sc = fdt_size_cells(fdt, 0);
	int node, rm;

	fdt_for_each_subnode(node, fdt, 0) {
		const char *type = fdt_getprop(fdt, node, "device_type", NULL);

		if (type && !strcmp(type, "memory"))
			memory_count += read_regs(fdt, node, root_ac, root_sc,
						  memory + memory_count,
						  MAX_REGIONS - memory_count);
	}
	for (int i = 0; i < fdt_num_mem_rsv(fdt) && reserved_count < MAX_REGIONS; i++) {
		uint64_t a, s;

		if (!fdt_get_mem_rsv(fdt, i, &a, &s))
			reserved[reserved_count++] = (struct region){ a, a + s };
	}
	rm = fdt_path_offset(fdt, "/reserved-memory");
	if (rm >= 0) {
		int ac = fdt_address_cells(fdt, rm), sc = fdt_size_cells(fdt, rm);

		fdt_for_each_subnode(node, fdt, rm) {
			const char *status = fdt_getprop(fdt, node, "status", NULL);

			if (status && strcmp(status, "okay") && strcmp(status, "ok"))
				continue;
			reserved_count += read_regs(fdt, node, ac, sc,
						    reserved + reserved_count,
						    MAX_REGIONS - reserved_count);
		}
	}
}

static const char *check_range(const char *what, uint64_t start, uint64_t end)
{
	bool in_memory = false;

	for (int i = 0; i < memory_count; i++)
		if (start >= memory[i].start && end <= memory[i].end)
			in_memory = true;
	if (!in_memory) {
		fprintf(stderr, "%s [%#" PRIx64 ", %#" PRIx64 ") is not inside one memory range\n",
			what, start, end);
		return "not in memory";
	}
	for (int i = 0; i < reserved_count; i++)
		if (start < reserved[i].end && reserved[i].start < end) {
			fprintf(stderr, "%s [%#" PRIx64 ", %#" PRIx64 ") overlaps reserved [%#" PRIx64 ", %#" PRIx64 ")\n",
				what, start, end, reserved[i].start, reserved[i].end);
			return "reserved";
		}
	return NULL;
}

static bool read_u64_file(const char *dir, const char *node, const char *leaf, uint64_t *v)
{
	char path[512], buf[64];
	ssize_t n;
	int fd;

	snprintf(path, sizeof(path), "%s/%s/%s", dir, node, leaf);
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return false;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return false;
	buf[n] = 0;
	*v = strtoull(buf, NULL, 0);
	return true;
}

/*
 * Where Android placed reserved-memory node NAME: the running kernel's own
 * record through the module when it is loaded, else the CMA debugfs entry.
 */
static bool placement(int kfd, const char *cma_dir, const char *name, uint64_t *base, uint64_t *size)
{
	struct kexec_into_auxos_reserved req = { 0 };
	uint64_t pfn, count;
	uint64_t at, len;

	snprintf(req.name, sizeof(req.name), "%s", name);
	if (kfd >= 0 && !kia_reserved(req.name, &at, &len)) {
		if (!len || (at & (SZ_4K - 1)) || at + len < at) {
			fprintf(stderr, "the module placed %s at a range that makes no sense\n", name);
			return false;
		}
		*base = at;
		*size = len;
		return true;
	}
	if (!strcmp(cma_dir, "none") ||
	    !read_u64_file(cma_dir, name, "base_pfn", &pfn) ||
	    !read_u64_file(cma_dir, name, "count", &count))
		return false;
	*base = pfn * SZ_4K;
	*size = count * SZ_4K;
	return true;
}

/*
 * A reserved-memory node with only a size is placed by whoever boots. AuxOS
 * would place it anew, so the pages Android's copy holds (some of them lent
 * to the TZ or a VM, gone from this VM's stage 2) would be ordinary RAM to
 * it. Pin each such node where Android put it.
 */
static int pin_dynamic_regions(void *fdt, int kfd, const char *cma_dir)
{
	int pinned = 0;

	for (;;) {
		int rm = fdt_path_offset(fdt, "/reserved-memory"), node, changed = 0;
		int ac, sc;

		if (rm < 0)
			return pinned;
		ac = fdt_address_cells(fdt, rm);
		sc = fdt_size_cells(fdt, rm);
		fdt_for_each_subnode(node, fdt, rm) {
			const char *name = fdt_get_name(fdt, node, NULL);
			uint64_t base, size;
			fdt32_t cells[4];
			int k = 0;

			if (!name || fdt_getprop(fdt, node, "reg", NULL))
				continue;
			if (!placement(kfd, cma_dir, name, &base, &size))
				continue;
			if (ac == 2)
				cells[k++] = cpu_to_fdt32(base >> 32);
			cells[k++] = cpu_to_fdt32((uint32_t)base);
			if (sc == 2)
				cells[k++] = cpu_to_fdt32(size >> 32);
			cells[k++] = cpu_to_fdt32((uint32_t)size);
			if (fdt_setprop(fdt, node, "reg", cells, k * sizeof(fdt32_t)))
				return -1;
			fdt_delprop(fdt, node, "alloc-ranges");
			printf("pinned    %-28s [%#" PRIx64 ", %#" PRIx64 ")\n", name, base, base + size);
			pinned++;
			changed = 1;
			break;	/* the edit moved later nodes: walk again */
		}
		if (!changed)
			return pinned;
	}
}

/*
 * A dynamic reserved-memory node left without a reg here is one AuxOS
 * would place anew. A no-map one is outside Android's System RAM, so the
 * gaps reserve_gaps() keeps cover where Android put it. Any other (a CMA
 * pool whose debugfs entry is missing, or a plain dynamic carve-out) could
 * be anywhere in RAM, lent away or in use: refuse rather than guess.
 */
static int unplaced_dynamic_regions(const void *fdt)
{
	int rm = fdt_path_offset(fdt, "/reserved-memory"), node, count = 0;

	if (rm < 0)
		return 0;
	fdt_for_each_subnode(node, fdt, rm) {
		const char *status = fdt_getprop(fdt, node, "status", NULL);

		if (status && strcmp(status, "okay") && strcmp(status, "ok"))
			continue;
		if (fdt_getprop(fdt, node, "reg", NULL) || fdt_getprop(fdt, node, "no-map", NULL))
			continue;
		fprintf(stderr, "dynamic reserved-memory node %s has no known placement\n",
			fdt_get_name(fdt, node, NULL));
		count++;
	}
	return count;
}

/* Top-level "start-end : System RAM" lines of an iomem listing. */
static int read_system_ram(const char *path, struct region *out, int max)
{
	FILE *f = fopen(path, "r");
	char line[256];
	int count = 0;

	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f) && count < max) {
		uint64_t a, b;

		if (line[0] == ' ' || !strstr(line, ": System RAM"))
			continue;
		if (sscanf(line, "%" SCNx64 "-%" SCNx64, &a, &b) == 2 && b > a)
			out[count++] = (struct region){ a, b + 1 };
	}
	fclose(f);
	return count;
}

static bool covered(uint64_t a, const struct region *set, int n, uint64_t *end)
{
	for (int i = 0; i < n; i++)
		if (a >= set[i].start && a < set[i].end) {
			*end = set[i].end;
			return true;
		}
	return false;
}

/*
 * Memory Android did not get as System RAM, and that no reserved-memory node
 * with a reg covers, was carved out at boot by a dynamic no-map node. AuxOS
 * would place that node anew and take these pages as RAM: reserve them.
 */
static int reserve_gaps(void *fdt, const char *iomem)
{
	static struct region ram[MAX_REGIONS];
	int ram_count = read_system_ram(iomem, ram, MAX_REGIONS), added = 0;

	if (ram_count <= 0)
		return ram_count;
	for (int i = 0; i < memory_count; i++) {
		uint64_t a = memory[i].start;

		while (a < memory[i].end) {
			uint64_t next, gap_end = memory[i].end;

			if (covered(a, ram, ram_count, &next) || covered(a, reserved, reserved_count, &next)) {
				a = next;
				continue;
			}
			/* the gap runs to the next RAM or reserved start */
			for (int k = 0; k < ram_count; k++)
				if (ram[k].start > a && ram[k].start < gap_end)
					gap_end = ram[k].start;
			for (int k = 0; k < reserved_count; k++)
				if (reserved[k].start > a && reserved[k].start < gap_end)
					gap_end = reserved[k].start;
			if (fdt_add_mem_rsv(fdt, a, gap_end - a))
				return -1;
			if (reserved_count < MAX_REGIONS)
				reserved[reserved_count++] = (struct region){ a, gap_end };
			printf("reserved  gap                          [%#" PRIx64 ", %#" PRIx64 ")\n", a, gap_end);
			added++;
			a = gap_end;
		}
	}
	return added;
}

/* A secure-heap buffer is memory lent away from this VM right now. */
static int secure_buffers(const char *bufinfo)
{
	FILE *f = fopen(bufinfo, "r");
	char line[512];
	int count = 0;

	if (!f)
		return 0;
	while (fgets(line, sizeof(line), f))
		if (strstr(line, "secure") && line[0] >= '0' && line[0] <= '9')
			count++;
	fclose(f);
	return count;
}

/*
 * The value the bootloader gave Android for KEY: a "KEY=value" token of
 * /proc/cmdline, or a `KEY = "value"` line of /proc/bootconfig.
 */
static bool boot_param(const char *key, char *out, size_t size)
{
	char buf[8192], *tok, *save;
	size_t klen = strlen(key);
	FILE *f;

	if ((f = fopen("/proc/cmdline", "r"))) {
		size_t n = fread(buf, 1, sizeof(buf) - 1, f);

		fclose(f);
		buf[n] = 0;
		for (tok = strtok_r(buf, " \n", &save); tok; tok = strtok_r(NULL, " \n", &save))
			if (!strncmp(tok, key, klen) && tok[klen] == '=') {
				snprintf(out, size, "%s", tok);
				return true;
			}
	}
	if ((f = fopen("/proc/bootconfig", "r"))) {
		while (fgets(buf, sizeof(buf), f)) {
			char *eq = strstr(buf, " = \""), *end;

			if (!eq || (size_t)(eq - buf) != klen || strncmp(buf, key, klen))
				continue;
			eq += 4;
			end = strchr(eq, '"');
			if (end)
				*end = 0;
			snprintf(out, size, "%s=%s", key, eq);
			fclose(f);
			return true;
		}
		fclose(f);
	}
	return false;
}

/*
 * A tree other than the running one (-t) may come from a boot that described
 * memory another way, such as an EFI boot whose /memory is a placeholder and
 * whose /chosen points at that boot's EFI memory map. Memory is what the
 * running kernel was given: take its memory nodes, and drop the EFI pointers.
 */
static int import_memory(void *fdt, const char *live_path)
{
	struct blob live = { 0 };
	int node, mem, count = 0;

	if (read_file(live_path, &live, 0) || fdt_check_header(live.data))
		return -1;
	for (node = fdt_next_node(fdt, -1, NULL); node >= 0;) {
		const char *type = fdt_getprop(fdt, node, "device_type", NULL);

		if (type && !strcmp(type, "memory")) {
			if (fdt_del_node(fdt, node))
				return -1;
			node = fdt_next_node(fdt, -1, NULL);
			continue;
		}
		node = fdt_next_node(fdt, node, NULL);
	}
	mem = fdt_add_subnode(fdt, 0, "memory");
	if (mem < 0 || fdt_setprop_string(fdt, mem, "device_type", "memory") ||
	    fdt_setprop(fdt, mem, "reg", NULL, 0))
		return -1;
	for (node = fdt_next_node(live.data, -1, NULL); node >= 0;
	     node = fdt_next_node(live.data, node, NULL)) {
		const char *type = fdt_getprop(live.data, node, "device_type", NULL);
		const void *reg;
		int len;

		if (!type || strcmp(type, "memory"))
			continue;
		reg = fdt_getprop(live.data, node, "reg", &len);
		if (!reg || len <= 0)
			continue;
		mem = fdt_path_offset(fdt, "/memory");
		if (mem < 0 || fdt_appendprop(fdt, mem, "reg", reg, len))
			return -1;
		count++;
	}
	free(live.data);
	return count ? 0 : -1;
}

/*
 * /chosen properties that describe this boot and nothing AuxOS may reuse:
 * the entropy (already consumed), EFI pointers into this boot's memory map,
 * and crash-kernel handoff ranges. The rest (stdout-path and the like) is
 * the bootloader's description of the board and stays.
 */
static void sanitize_chosen(void *fdt, int chosen)
{
	static const char *const host_only[] = {
		"kaslr-seed", "rng-seed",
		"linux,uefi-system-table", "linux,uefi-mmap-start", "linux,uefi-mmap-size",
		"linux,uefi-mmap-desc-size", "linux,uefi-mmap-desc-ver", "linux,uefi-secure-boot",
		"linux,elfcorehdr", "linux,usable-memory-range", "linux,usable-memory",
	};

	for (size_t i = 0; i < sizeof(host_only) / sizeof(host_only[0]); i++)
		fdt_delprop(fdt, chosen, host_only[i]);
}

static uint64_t le64_at(const struct blob *b, size_t off)
{
	uint64_t v = 0;

	for (int i = 7; i >= 0; i--)
		v = (v << 8) | ((const uint8_t *)b->data)[off + i];
	return v;
}

/*
 * The arm64 Image header (Documentation/arch/arm64/booting.rst), checked in
 * full: the module enters the Image at its first byte and copies image_size
 * bytes, the file then zeros, so every field it depends on must be sane.
 */
static const char *check_image(const struct blob *b, uint64_t addr, uint64_t *size)
{
	uint64_t text_offset, flags;

	if (b->len < 64 || memcmp((const char *)b->data + 56, "ARM\x64", 4))
		return "not an arm64 Image";
	text_offset = le64_at(b, 8);
	*size = le64_at(b, 16);
	flags = le64_at(b, 24);
	if (!*size)
		return "image_size is 0 (a pre-3.17 header): its real size is unknown";
	if (*size < b->len)
		return "image_size is smaller than the file";
	if (flags & 1)
		return "a big-endian Image";
	if (((flags >> 1) & 3) > 1)
		return "an Image for a page size other than 4K";
	if (flags >> 4)
		return "reserved flag bits are set";
	if (le64_at(b, 32) || le64_at(b, 40) || le64_at(b, 48))
		return "reserved header fields are not zero";
	if (addr < text_offset || ((addr - text_offset) & (SZ_2M - 1)))
		return "the Image address minus text_offset is not 2 MB aligned";
	return NULL;
}

/*
 * Print the three placements and check them: no overlap, and (unless -f)
 * each inside one memory range and clear of every reservation.
 */
static int check_plan(uint64_t image_addr, uint64_t image_size, uint64_t initrd_addr,
		      size_t initrd_len, uint64_t dtb_addr, uint32_t dtb_len, bool skip_checks)
{
	uint64_t ie = ALIGN_UP(image_addr + image_size, SZ_4K);
	uint64_t te = ALIGN_UP(dtb_addr + dtb_len, SZ_4K);
	uint64_t re = ALIGN_UP(initrd_addr + initrd_len, SZ_4K);

	printf("Image     [%#" PRIx64 ", %#" PRIx64 ")\n", image_addr, image_addr + image_size);
	printf("initramfs [%#" PRIx64 ", %#" PRIx64 ")\n", initrd_addr, initrd_addr + initrd_len);
	printf("tree      [%#" PRIx64 ", %#" PRIx64 ")\n", dtb_addr, dtb_addr + dtb_len);
	if ((image_addr < te && dtb_addr < ie) || (image_addr < re && initrd_addr < ie) ||
	    (dtb_addr < re && initrd_addr < te)) {
		fputs("the Image, the tree and the initramfs overlap\n", stderr);
		return -1;
	}
	if (skip_checks) {
		fputs("destination checks skipped (-f): the module alone decides\n", stderr);
		return 0;
	}
	if (check_range("Image", image_addr, ie) || check_range("initramfs", initrd_addr, re) ||
	    check_range("tree", dtb_addr, te))
		return -1;
	return 0;
}

static int write_tree(const char *path, const void *fdt)
{
	FILE *f = fopen(path, "wb");

	if (!f || fwrite(fdt, fdt_totalsize(fdt), 1, f) != 1 || fclose(f)) {
		perror(path);
		return -1;
	}
	return 0;
}

static int set_u64(void *fdt, int node, const char *name, uint64_t v)
{
	return fdt_setprop_u64(fdt, node, name, v);
}

/* The room a rewritten /memory may take beyond the packed tree. */
#define RAM_TREE_SLACK ALIGN_UP((AUXKEXEC_MAX_RAM + AUXKEXEC_MAX_SEGMENTS) * 16 + 256, SZ_4K)
#define FULL_TREE_SLACK ALIGN_UP(AUXKEXEC_BITMAP_BYTES + 512, SZ_4K)
/* The tree's working buffer: what the loader's edits may add to it. */
#define TREE_ROOM (64 * 1024 + AUXKEXEC_BITMAP_BYTES)
#define UNUSABLE_PROP "auxiliaryos,unusable-memory"
#define HANDOVER_PROP "auxiliaryos,kexec-handover"
/* the most runs restrict_memory() writes into /memory */
#define RESTRICT_SLOTS (AUXKEXEC_MAX_RAM + AUXKEXEC_MAX_SEGMENTS)

static int cmp_region(const void *a, const void *b)
{
	const struct region *x = a;
	const struct region *y = b;

	return x->start < y->start ? -1 : x->start > y->start;
}

/*
 * Replace every memory node with one /memory holding the merged runs in
 * set, then slots - merged empty entries (AuxOS skips a zero size). Gives
 * the reg data's offset in the packed tree.
 */
static int set_memory(void *fdt, const struct region *set, int merged, int slots, size_t *reg_off)
{
	static uint32_t cells[RESTRICT_SLOTS * 4];
	const void *reg;
	int len = 0;
	int node;
	int mem;

	if (merged > slots || slots > RESTRICT_SLOTS)
		return -1;
	memset(cells, 0, sizeof(cells));
	for (int i = 0; i < merged; i++) {
		uint64_t size = set[i].end - set[i].start;

		cells[len++] = cpu_to_fdt32(set[i].start >> 32);
		cells[len++] = cpu_to_fdt32(set[i].start);
		cells[len++] = cpu_to_fdt32(size >> 32);
		cells[len++] = cpu_to_fdt32(size);
	}
	for (node = fdt_next_node(fdt, -1, NULL); node >= 0;) {
		const char *type = fdt_getprop(fdt, node, "device_type", NULL);

		if (type && !strcmp(type, "memory")) {
			if (fdt_del_node(fdt, node))
				return -1;
			node = fdt_next_node(fdt, -1, NULL);
			continue;
		}
		node = fdt_next_node(fdt, node, NULL);
	}
	mem = fdt_add_subnode(fdt, 0, "memory");
	if (mem < 0 || fdt_setprop_string(fdt, mem, "device_type", "memory") ||
	    fdt_setprop(fdt, mem, "reg", cells, slots * 4 * sizeof(cells[0])))
		return -1;
	fdt_pack(fdt);
	mem = fdt_path_offset(fdt, "/memory");
	reg = mem < 0 ? NULL : fdt_getprop(fdt, mem, "reg", NULL);
	if (!reg)
		return -1;
	*reg_off = (const char *)reg - (const char *)fdt;
	return 0;
}

/* Sort set by start and merge what touches; gives the merged count. */
static int merge_regions(struct region *set, int n)
{
	int merged = 0;

	qsort(set, n, sizeof(set[0]), cmp_region);
	for (int i = 0; i < n; i++) {
		if (merged && set[i].start <= set[merged - 1].end) {
			if (set[i].end > set[merged - 1].end)
				set[merged - 1].end = set[i].end;
			continue;
		}
		set[merged++] = set[i];
	}
	return merged;
}

/*
 * The full-memory tree: /memory stays as it is; /chosen gets the handover
 * marker and a zeroed unusable-memory bitmap of AUXKEXEC_BITMAP_BYTES the
 * module fills in at the jump. Gives the bitmap data's offset in the packed
 * tree.
 */
/*
 * The bitmap's room: one bit per System RAM page in iomem, plus the header,
 * the range table and a page of slack; AUXKEXEC_BITMAP_BYTES (32 GiB) when
 * the listing cannot be read. AuxOS takes no tree over 2 MiB.
 */
static size_t bitmap_room(const char *iomem)
{
	static struct region ram[MAX_REGIONS];
	int n = strcmp(iomem, "none") ? read_system_ram(iomem, ram, MAX_REGIONS) : -1;
	uint64_t pages = 0;

	if (n <= 0)
		return AUXKEXEC_BITMAP_BYTES;
	for (int i = 0; i < n; i++)
		pages += (ram[i].end - ram[i].start + 4095) / 4096;
	if (AUXKEXEC_BITMAP_HEADER + (pages + 7) / 8 + 4096 > AUXKEXEC_BITMAP_BYTES)
		return AUXKEXEC_BITMAP_BYTES;
	return ALIGN_UP(AUXKEXEC_BITMAP_HEADER + (pages + 7) / 8 + 4096, 4);
}

static size_t full_room;

static int full_memory(void *fdt, size_t bufsize, size_t *bitmap_off)
{
	const void *bitmap;
	void *cells;
	int chosen;

	if (fdt_open_into(fdt, fdt, bufsize))
		return -1;
	chosen = fdt_path_offset(fdt, "/chosen");
	if (chosen < 0 || fdt_setprop_empty(fdt, chosen, HANDOVER_PROP) ||
	    fdt_setprop_placeholder(fdt, chosen, UNUSABLE_PROP, full_room, &cells))
		return -1;
	memset(cells, 0, full_room);
	fdt_pack(fdt);
	chosen = fdt_path_offset(fdt, "/chosen");
	bitmap = chosen < 0 ? NULL : fdt_getprop(fdt, chosen, UNUSABLE_PROP, NULL);
	if (!bitmap)
		return -1;
	*bitmap_off = (const char *)bitmap - (const char *)fdt;
	return 0;
}

/*
 * Give AuxOS only the RAM the module claimed for it plus the placed
 * destinations: replace every memory node with one /memory holding those
 * runs, sorted and merged. Nothing Android lent away can be in them.
 */
static int restrict_memory(void *fdt, size_t bufsize, const struct kexec_into_auxos_plan *plan)
{
	struct region set[KEXEC_INTO_AUXOS_MAX_RAM + KEXEC_INTO_AUXOS_MAX_SEGMENTS];
	int ac = fdt_address_cells(fdt, 0);
	int sc = fdt_size_cells(fdt, 0);
	size_t reg_off;
	int n = 0;
	int merged;

	if (ac != 2 || sc != 2 || fdt_open_into(fdt, fdt, bufsize))
		return -1;
	for (unsigned int i = 0; i < plan->ram_count; i++)
		set[n++] = (struct region){ plan->ram[i].start, plan->ram[i].end };
	for (unsigned int i = 0; i < plan->count; i++)
		set[n++] = (struct region){ plan->range[i].dest, plan->range[i].dest + plan->range[i].len };
	merged = merge_regions(set, n);
	if (set_memory(fdt, set, merged, merged, &reg_off))
		return -1;
	printf("memory    %d runs for AuxOS:", merged);
	for (int i = 0; i < merged; i++)
		printf(" [%#" PRIx64 ", %#" PRIx64 ")", set[i].start, set[i].end);
	putchar('\n');
	return 0;
}

int main(int argc, char **argv)
{
	const char *cmdline = NULL, *live_path = "/sys/firmware/fdt", *tree_path = NULL, *out_path = NULL;
	const char *cma_dir = "/sys/kernel/debug/cma", *bufinfo = "/sys/kernel/debug/dma_buf/bufinfo";
	const char *iomem = "/proc/iomem", *rtc_dir = "/sys/class/rtc/rtc0";
	long long rtc_clock = -1;
	const char *keys[16] = { "androidboot.serialno", "androidboot.slot_suffix",
				 "msm_drm.dsi_display0", "mem" };
	int key_count = 4;
	static char full_cmdline[4096];
	uint64_t image_addr = 0xa8200000ULL, initrd_limit = 0xb8000000ULL;
	bool dry_run = false, disarm = false, skip_checks = false, auto_place = false;
	bool show_state = false;
	uint64_t ram_mb = 0;
	bool full_mem = false;
	size_t bitmap_reg = 0;
	struct blob image, initrd, tree;
	uint64_t image_size, initrd_addr, dtb_addr;
	int opt, r, chosen, kfd;
	void *fdt;

	while ((opt = getopt(argc, argv, "c:t:l:a:e:o:m:b:i:p:k:C:r:Rnfds")) != -1) {
		switch (opt) {
		case 'c': cmdline = optarg; break;
		case 't': tree_path = optarg; break;
		case 'l': live_path = optarg; break;
		case 'a':
			if (!strcmp(optarg, "auto"))
				auto_place = true;
			else
				image_addr = strtoull(optarg, NULL, 0);
			break;
		case 'e': initrd_limit = strtoull(optarg, NULL, 0); break;
		case 'o': out_path = optarg; break;
		case 'm': cma_dir = optarg; break;
		case 'b': bufinfo = optarg; break;
		case 'i': iomem = optarg; break;
		case 'p':
			if (key_count < 16)
				keys[key_count++] = optarg;
			break;
		case 'k': rtc_dir = optarg; break;
		case 'C': rtc_clock = strtoll(optarg, NULL, 0); break;
		case 'r': ram_mb = strtoull(optarg, NULL, 0); break;
		case 'R': full_mem = true; break;
		case 'n': dry_run = true; break;
		case 'f': skip_checks = true; break;
		case 'd': disarm = true; break;
		case 's': show_state = true; break;
		default: return 2;
		}
	}
	if (disarm) {
		if (kia_open() < 0 || kia_disarm() < 0) {
			perror("disarm");
			return 1;
		}
		puts("disarmed");
		return 0;
	}
	if (show_state) {
		static const char *const names[] = { "idle", "planned", "armed" };
		uint32_t state;

		if (kia_open() < 0 || kia_state(&state) < 0) {
			perror("state");
			return 1;
		}
		puts(state < 3 ? names[state] : "unknown");
		return 0;
	}
	if (!tree_path)
		tree_path = live_path;
	if (argc - optind != 2 || !cmdline) {
		fprintf(stderr, "usage: %s -c CMDLINE [-t TREE] [-a ADDR|auto] [-r RAM_MB|-R] [-e LIMIT] [-o OUT] [-n] IMAGE INITRAMFS\n", argv[0]);
		return 2;
	}
	if ((r = read_file(argv[optind], &image, 0)) || (r = read_file(argv[optind + 1], &initrd, 0)) ||
	    (r = read_file(tree_path, &tree, 0))) {
		fprintf(stderr, "read: %s\n", strerror(-r));
		return 1;
	}

	/* the bootloader's parameters AuxOS reads, as Android got them */
	snprintf(full_cmdline, sizeof(full_cmdline), "%s", cmdline);
	for (int i = 0; i < key_count; i++) {
		char param[512];

		if (strstr(cmdline, keys[i]) || !boot_param(keys[i], param, sizeof(param)))
			continue;
		if (strlen(full_cmdline) + strlen(param) + 2 >= sizeof(full_cmdline)) {
			fputs("the command line is too long\n", stderr);
			return 1;
		}
		strcat(full_cmdline, " ");
		strcat(full_cmdline, param);
	}
	cmdline = full_cmdline;

	{
		/*
		 * Placed by the module at a 4 MB aligned base, so text_offset must
		 * be 0; the placed address is checked again once known.
		 */
		const char *why = image.len >= 16 && auto_place && le64_at(&image, 8) ?
			"-a auto needs text_offset 0" :
			check_image(&image, auto_place ? 0 : image_addr, &image_size);

		if (why) {
			fprintf(stderr, "%s: %s\n", argv[optind], why);
			return 1;
		}
	}

	/* the tree: /chosen gets this boot's command line and initramfs */
	fdt = calloc(1, tree.len + TREE_ROOM);
	if (!fdt || fdt_open_into(tree.data, fdt, tree.len + TREE_ROOM)) {
		fputs("the tree is not a valid FDT\n", stderr);
		return 1;
	}
	if (strcmp(tree_path, live_path) && import_memory(fdt, live_path)) {
		fputs("cannot take the running kernel's memory nodes\n", stderr);
		return 1;
	}
	if (strcmp(bufinfo, "none") && secure_buffers(bufinfo)) {
		fprintf(stderr, "%d secure-heap buffers are live: their memory is lent away; not arming\n",
			secure_buffers(bufinfo));
		return 1;
	}
	kfd = kia_open();
	if (pin_dynamic_regions(fdt, kfd, cma_dir) < 0) {
		fputs("cannot pin the dynamic reserved-memory nodes\n", stderr);
		return 1;
	}
	if (unplaced_dynamic_regions(fdt)) {
		fputs("not arming: AuxOS would place those nodes anew over memory Android may have lent away\n",
		      stderr);
		return 1;
	}
	collect_regions(fdt);
	full_room = bitmap_room(iomem);
	if (strcmp(iomem, "none") && reserve_gaps(fdt, iomem) < 0) {
		fputs("cannot reserve the gaps Android left\n", stderr);
		return 1;
	}
	if (auto_place) {
		/* placeholders of the final size, filled in once the module places */
		image_addr = initrd_addr = dtb_addr = 0;
	} else {
		initrd_addr = ALIGN_DOWN(initrd_limit - initrd.len, SZ_4K);
	}
	chosen = fdt_path_offset(fdt, "/chosen");
	if (chosen < 0)
		chosen = fdt_add_subnode(fdt, 0, "chosen");
	if (chosen < 0 ||
	    fdt_setprop_string(fdt, chosen, "bootargs", cmdline) ||
	    set_u64(fdt, chosen, "linux,initrd-start", initrd_addr) ||
	    set_u64(fdt, chosen, "linux,initrd-end", initrd_addr + initrd.len)) {
		fputs("cannot edit /chosen\n", stderr);
		return 1;
	}
	sanitize_chosen(fdt, chosen);
	rtc_reference(fdt, rtc_dir, rtc_clock);
	fdt_pack(fdt);
	/*
	 * The tree goes in the 2 MB block below the initramfs's own: destination
	 * pages the module has to take from the allocator are claimed one
	 * pageblock-aligned run at a time, and a second claim cannot share a
	 * pageblock with a first.
	 */
	if (fdt_totalsize(fdt) > SZ_2M) {
		fputs("the tree is larger than 2 MB\n", stderr);
		return 1;
	}
	if (!auto_place)
		dtb_addr = ALIGN_DOWN(initrd_addr, SZ_2M) - SZ_2M;
	printf("bootargs  %s\n", cmdline);
	printf("regions   %d memory, %d reserved\n", memory_count, reserved_count);
	if (auto_place && dry_run) {
		printf("Image     %#" PRIx64 " bytes, file %zu bytes\n", image_size, image.len);
		printf("initramfs %#zx bytes\n", initrd.len);
		printf("tree      %#x bytes\n", fdt_totalsize(fdt));
		puts("placement: by the module when arming");
	} else if (!auto_place && check_plan(image_addr, image_size, initrd_addr, initrd.len,
					     dtb_addr, fdt_totalsize(fdt), skip_checks)) {
		return 1;
	}
	/*
	 * A dry run at a fixed placement writes the full-memory tree the jump
	 * would fill in, so it can be checked; with -a auto the module places
	 * the destinations and only the sizes are known here.
	 */
	if (dry_run && full_mem && !auto_place) {
		if (full_memory(fdt, tree.len + TREE_ROOM, &bitmap_reg)) {
			fputs("cannot make room for the full memory map\n", stderr);
			return 1;
		}
		printf("memory    kept; unusable-memory bitmap %llu bytes at tree offset %#zx, filled in at the jump\n",
		       (unsigned long long)full_room, bitmap_reg);
	}
	if (out_path && write_tree(out_path, fdt))
		return 1;
	if (dry_run) {
		puts("plan OK (dry run)");
		return 0;
	}

	if (kia_open() < 0) {
		perror("the kexec-into-auxos module");
		return 1;
	}
	static struct kexec_into_auxos_plan plan;	/* large: not on the stack */

	plan.count = 3;
	plan.range[0].dest = auto_place ? KEXEC_INTO_AUXOS_DEST_AUTO : image_addr;
	plan.range[0].len = ALIGN_UP(image_size, SZ_4K);
	plan.range[1].dest = auto_place ? KEXEC_INTO_AUXOS_DEST_AUTO : initrd_addr;
	plan.range[1].len = ALIGN_UP(initrd.len, SZ_4K);
	plan.range[2].dest = auto_place ? KEXEC_INTO_AUXOS_DEST_AUTO : dtb_addr;
	plan.range[2].len = ALIGN_UP(fdt_totalsize(fdt), SZ_4K);
	if (ram_mb) {
		if (!auto_place) {
			fputs("-r needs -a auto\n", stderr);
			return 2;
		}
		/* room for the rewritten /memory */
		plan.range[2].len += RAM_TREE_SLACK;
		plan.ram_want = ram_mb << 20;
	}
	if (full_mem) {
		if (!auto_place || ram_mb) {
			fputs("-R needs -a auto and no -r\n", stderr);
			return 2;
		}
		/* room for the unusable-memory bitmap */
		plan.range[2].len += FULL_TREE_SLACK;
		plan.flags |= KEXEC_INTO_AUXOS_PLAN_FULL_MEM;
	}
	if (auto_place) {
		/* the module places each range clear of the new tree's reservations */
		if (reserved_count > KEXEC_INTO_AUXOS_MAX_AVOID) {
			fprintf(stderr, "%d reservations; the module takes %d to avoid\n",
				reserved_count, KEXEC_INTO_AUXOS_MAX_AVOID);
			return 1;
		}
		plan.avoid_count = reserved_count;
		for (int i = 0; i < reserved_count; i++) {
			plan.avoid[i].start = reserved[i].start;
			plan.avoid[i].end = reserved[i].end;
		}
	}
	if (kia_plan(&plan) < 0) {
		perror("plan");
		return 1;
	}
	if (auto_place) {
		const char *why;

		image_addr = plan.range[0].dest;
		initrd_addr = plan.range[1].dest;
		dtb_addr = plan.range[2].dest;
		why = check_image(&image, image_addr, &image_size);
		if (why) {
			fprintf(stderr, "the placed Image at %#" PRIx64 ": %s\n", image_addr, why);
			kia_disarm();
			return 1;
		}
		chosen = fdt_path_offset(fdt, "/chosen");
		if (chosen < 0 ||
		    fdt_setprop_inplace_u64(fdt, chosen, "linux,initrd-start", initrd_addr) ||
		    fdt_setprop_inplace_u64(fdt, chosen, "linux,initrd-end", initrd_addr + initrd.len)) {
			fputs("cannot place the initramfs in /chosen\n", stderr);
			kia_disarm();
			return 1;
		}
		if (ram_mb && (restrict_memory(fdt, tree.len + TREE_ROOM, &plan) ||
			       ALIGN_UP(fdt_totalsize(fdt), SZ_4K) > plan.range[2].len)) {
			fputs("cannot rewrite /memory to the claimed RAM\n", stderr);
			kia_disarm();
			return 1;
		}
		if (full_mem && (full_memory(fdt, tree.len + TREE_ROOM, &bitmap_reg) ||
				 ALIGN_UP(fdt_totalsize(fdt), SZ_4K) > plan.range[2].len)) {
			fputs("cannot make room for the full memory map\n", stderr);
			kia_disarm();
			return 1;
		}
		if (full_mem)
			printf("memory    kept; unusable-memory bitmap %llu bytes at tree offset %#zx, filled in at the jump\n",
			       (unsigned long long)full_room, bitmap_reg);
		if (check_plan(image_addr, image_size, initrd_addr, initrd.len,
			       dtb_addr, fdt_totalsize(fdt), skip_checks) ||
		    (out_path && write_tree(out_path, fdt))) {
			kia_disarm();
			return 1;
		}
	}
	struct kexec_into_auxos_segment segs[3] = {
		{ (uintptr_t)image.data, image.len, image_addr },
		{ (uintptr_t)initrd.data, initrd.len, initrd_addr },
		{ (uintptr_t)fdt, fdt_totalsize(fdt), dtb_addr,
		  .bitmap_reg = bitmap_reg, .bitmap_len = full_mem ? full_room : 0 },
	};
	const void *data[3] = { image.data, initrd.data, fdt };

	for (int i = 0; i < 3; i++)
		if (kia_segment(&segs[i], data[i]) < 0) {
			perror("segment");
			return 1;
		}
	if (kia_arm(image_addr, dtb_addr) < 0) {
		perror("arm");
		return 1;
	}
	puts("armed: run `setprop sys.powerctl reboot,kexec-into-auxos` to enter AuxOS");
	return 0;
}
