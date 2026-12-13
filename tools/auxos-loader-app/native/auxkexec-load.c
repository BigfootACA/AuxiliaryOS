// SPDX-License-Identifier: GPL-2.0
/*
 * libauxkexec-load: stage AuxOS for the kexec-into-auxos module, from a rooted
 * Android, over its kexec-auxos generic netlink family.
 *
 * It edits the tree's /chosen (bootargs, initrd range; this boot's seeds,
 * EFI and crash-kernel pointers dropped), places the payloads the way the
 * bootloader does, checks every destination against the tree's memory and
 * reserved regions, then declares, streams and arms. A dynamic
 * reserved-memory node it cannot place is refused, not guessed. The jump
 * itself is a framework reboot: `svc power reboot kexec-into-auxos`.
 *
 * Split out of utils/android-kexec/auxkexec-load.c: the logic is unchanged,
 * its state lives in one struct per call, and its output goes to a callback.
 * The initramfs is optional: without one, /chosen gets no initrd range.
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <libfdt.h>
#include "kexec-into-auxos-genl.h"
#include "auxkexec-load.h"
#include "akl-internal.h"

#define SZ_4K 0x1000ULL
#define SZ_2M 0x200000ULL
#define ALIGN_UP(x, a) (((x) + (a) - 1) & ~((a) - 1))
#define ALIGN_DOWN(x, a) ((x) & ~((a) - 1))
#define MAX_REGIONS 512

struct region {
	uint64_t start, end;
};

struct akl {
	akl_log_fn log;
	void *ctx;
	struct region memory[MAX_REGIONS], reserved[MAX_REGIONS];
	int memory_count, reserved_count;
	const struct akl_options *o;
};

void akl_vlog(akl_log_fn log, void *ctx, enum akl_level level, const char *fmt, va_list ap)
{
	char msg[2048];

	vsnprintf(msg, sizeof(msg), fmt, ap);
	if (log)
		log(ctx, level, msg);
}

void akl_logf(akl_log_fn log, void *ctx, enum akl_level level, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	akl_vlog(log, ctx, level, fmt, ap);
	va_end(ap);
}

#define info(a, ...) akl_logf((a)->log, (a)->ctx, AKL_INFO, __VA_ARGS__)
#define err(a, ...) akl_logf((a)->log, (a)->ctx, AKL_ERROR, __VA_ARGS__)

const char *akl_version(void)
{
	return AKL_VERSION;
}

void akl_options_init(struct akl_options *o)
{
	memset(o, 0, sizeof(*o));
	o->device = NULL;	/* unused: the module is reached over netlink */
	o->cma_dir = "/sys/kernel/debug/cma";
	o->bufinfo = "/sys/kernel/debug/dma_buf/bufinfo";
	o->iomem = "/proc/iomem";
	o->proc_cmdline = "/proc/cmdline";
	o->proc_bootconfig = "/proc/bootconfig";
	o->adb_keys = "/data/misc/adb/adb_keys";
	o->keys[0] = "androidboot.serialno";
	o->keys[1] = "androidboot.slot_suffix";
	o->keys[2] = "msm_drm.dsi_display0";
	o->keys[3] = "mem";
	o->key_count = 4;
	o->image_addr = 0xa8200000ULL;
	o->initramfs_limit = 0xb8000000ULL;
}

struct blob {
	void *data;
	size_t len;
};

int akl_read_file(const char *path, void **data, size_t *len)
{
	struct stat st;
	size_t got = 0, size;
	ssize_t n = 0;
	char *buf;
	int fd = open(path, O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return -errno;
	if (fstat(fd, &st) < 0 || !st.st_size)
		size = 4 << 20;	/* sysfs files report no size: read until EOF */
	else
		size = st.st_size;
	buf = calloc(1, size + 1);
	if (!buf) {
		close(fd);
		return -ENOMEM;
	}
	while (got < size && (n = read(fd, buf + got, size - got)) > 0)
		got += n;
	if (n < 0) {
		n = -errno;
		close(fd);
		free(buf);
		return n;
	}
	close(fd);
	*data = buf;
	*len = got;
	return 0;
}

static int read_blob(const char *path, struct blob *b)
{
	return akl_read_file(path, &b->data, &b->len);
}

/*
 * One newc entry (header, name and data, each padded to 4 bytes) at out, or
 * only its size when out is NULL.
 */
static size_t cpio_entry(char *out, uint32_t ino, const char *name, uint32_t mode,
			 const void *data, size_t len)
{
	size_t namesize = strlen(name) + 1;
	size_t head = ALIGN_UP(110 + namesize, 4);
	size_t size = head + ALIGN_UP(len, 4);

	if (!out)
		return size;
	memset(out, 0, size);
	/* every newc field is 8 hex digits: callers keep len below 4 GiB */
	snprintf(out, 111, "070701%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x",
		 ino, mode, 0, 0, 1, 0, (uint32_t)len, 0, 0, 0, 0, (uint32_t)namesize, 0);
	memcpy(out + 110, name, namesize);
	if (len)
		memcpy(out + head, data, len);
	return size;
}

/*
 * Append a cpio holding etc/adb/adb_keys, Android's list of the hosts it
 * lets in, to the initramfs: AuxOS's adbd then trusts the same hosts, and
 * no key has to be built into AuxOS. A missing or empty file adds nothing.
 */
/*
 * Read the keys file without following a link, only when it is a regular
 * file no larger than AuxOS's adbd reads (kernel/drivers/usb/gadget/adb/auth.c):
 * a longer file would boot with every host refused.
 */
static int read_adb_keys(const char *path, struct blob *b)
{
	struct stat st;
	size_t got = 0;
	ssize_t n = 0;
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);

	if (fd < 0)
		return -errno;
	if (fstat(fd, &st) < 0) {
		n = -errno;
		close(fd);
		return n;
	}
	if (!S_ISREG(st.st_mode)) {
		close(fd);
		return -EINVAL;
	}
	if (st.st_size > AKL_ADB_KEYS_MAX) {
		close(fd);
		return -EFBIG;
	}
	b->data = calloc(1, (size_t)st.st_size + 1);
	if (!b->data) {
		close(fd);
		return -ENOMEM;
	}
	while (got < (size_t)st.st_size &&
	       (n = read(fd, (char *)b->data + got, (size_t)st.st_size - got)) > 0)
		got += n;
	if (n < 0)
		n = -errno;
	close(fd);
	if (n < 0) {
		free(b->data);
		b->data = NULL;
		return n;
	}
	b->len = got;
	return 0;
}

static int append_adb_keys(struct akl *a, struct blob *initrd, const char *path)
{
	struct blob keys = { 0 };
	size_t at, size;
	char *buf;
	int r = read_adb_keys(path, &keys);

	/* only a missing file means no keys; anything else stops the load */
	if (r == -ENOENT || (!r && !keys.len)) {
		info(a, "adb keys: none at %s", path);
		free(keys.data);
		return 0;
	}
	if (r == -EFBIG)
		err(a, "%s: larger than the %d bytes AuxOS's adbd reads", path, AKL_ADB_KEYS_MAX);
	else if (r == -EINVAL)
		err(a, "%s: not a regular file", path);
	else if (r)
		err(a, "%s: %s", path, strerror(-r));
	if (r) {
		free(keys.data);
		return r;
	}
	/* modes as initramfs/Makefile installs them */
	at = ALIGN_UP(initrd->len, 4);
	size = at + cpio_entry(NULL, 1, "etc", 040755, NULL, 0) +
	       cpio_entry(NULL, 2, "etc/adb", 040700, NULL, 0) +
	       cpio_entry(NULL, 3, "etc/adb/adb_keys", 0100600, NULL, keys.len) +
	       cpio_entry(NULL, 0, "TRAILER!!!", 0, NULL, 0);
	buf = realloc(initrd->data, size);
	if (!buf) {
		free(keys.data);
		return -ENOMEM;
	}
	memset(buf + initrd->len, 0, at - initrd->len);
	at += cpio_entry(buf + at, 1, "etc", 040755, NULL, 0);
	at += cpio_entry(buf + at, 2, "etc/adb", 040700, NULL, 0);
	at += cpio_entry(buf + at, 3, "etc/adb/adb_keys", 0100600, keys.data, keys.len);
	at += cpio_entry(buf + at, 0, "TRAILER!!!", 0, NULL, 0);
	info(a, "adb keys: %zu bytes from %s", keys.len, path);
	initrd->data = buf;
	initrd->len = at;
	free(keys.data);
	return 0;
}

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

static void collect_regions(struct akl *a, const void *fdt)
{
	int root_ac = fdt_address_cells(fdt, 0), root_sc = fdt_size_cells(fdt, 0);
	int node, rm;

	fdt_for_each_subnode(node, fdt, 0) {
		const char *type = fdt_getprop(fdt, node, "device_type", NULL);

		if (type && !strcmp(type, "memory"))
			a->memory_count += read_regs(fdt, node, root_ac, root_sc,
						     a->memory + a->memory_count,
						     MAX_REGIONS - a->memory_count);
	}
	for (int i = 0; i < fdt_num_mem_rsv(fdt) && a->reserved_count < MAX_REGIONS; i++) {
		uint64_t s, z;

		if (!fdt_get_mem_rsv(fdt, i, &s, &z))
			a->reserved[a->reserved_count++] = (struct region){ s, s + z };
	}
	rm = fdt_path_offset(fdt, "/reserved-memory");
	if (rm >= 0) {
		int ac = fdt_address_cells(fdt, rm), sc = fdt_size_cells(fdt, rm);

		fdt_for_each_subnode(node, fdt, rm) {
			const char *status = fdt_getprop(fdt, node, "status", NULL);

			if (status && strcmp(status, "okay") && strcmp(status, "ok"))
				continue;
			a->reserved_count += read_regs(fdt, node, ac, sc,
						       a->reserved + a->reserved_count,
						       MAX_REGIONS - a->reserved_count);
		}
	}
}

static const char *check_range(struct akl *a, const char *what, uint64_t start, uint64_t end)
{
	bool in_memory = false;

	for (int i = 0; i < a->memory_count; i++)
		if (start >= a->memory[i].start && end <= a->memory[i].end)
			in_memory = true;
	if (!in_memory) {
		err(a, "%s [%#" PRIx64 ", %#" PRIx64 ") is not inside one memory range",
		    what, start, end);
		return "not in memory";
	}
	for (int i = 0; i < a->reserved_count; i++)
		if (start < a->reserved[i].end && a->reserved[i].start < end) {
			err(a, "%s [%#" PRIx64 ", %#" PRIx64 ") overlaps reserved [%#" PRIx64 ", %#" PRIx64 ")",
			    what, start, end, a->reserved[i].start, a->reserved[i].end);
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
	fd = open(path, O_RDONLY | O_CLOEXEC);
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
static bool placement(struct akl *a, int kfd, const char *name, uint64_t *base, uint64_t *size)
{
	const char *cma_dir = a->o->cma_dir;
	struct kexec_into_auxos_reserved req = { 0 };
	uint64_t pfn, count;
	uint64_t at, len;

	snprintf(req.name, sizeof(req.name), "%s", name);
	if (kfd >= 0 && !kia_reserved(req.name, &at, &len)) {
		if (!len || (at & (SZ_4K - 1)) || at + len < at) {
			err(a, "the module placed %s at a range that makes no sense", name);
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
static int pin_dynamic_regions(struct akl *a, void *fdt, int kfd)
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
			if (!placement(a, kfd, name, &base, &size))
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
			info(a, "pinned    %-28s [%#" PRIx64 ", %#" PRIx64 ")", name, base, base + size);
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
static int unplaced_dynamic_regions(struct akl *a, const void *fdt)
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
		err(a, "dynamic reserved-memory node %s has no known placement",
		    fdt_get_name(fdt, node, NULL));
		count++;
	}
	return count;
}

/* Top-level "start-end : System RAM" lines of an iomem listing. */
static int read_system_ram(const char *path, struct region *out, int max)
{
	FILE *f = fopen(path, "re");
	char line[256];
	int count = 0;

	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f) && count < max) {
		uint64_t s, e;

		if (line[0] == ' ' || !strstr(line, ": System RAM"))
			continue;
		if (sscanf(line, "%" SCNx64 "-%" SCNx64, &s, &e) == 2 && e > s)
			out[count++] = (struct region){ s, e + 1 };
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
static int reserve_gaps(struct akl *a, void *fdt)
{
	struct region *ram = calloc(MAX_REGIONS, sizeof(*ram));
	int ram_count, added = 0;

	if (!ram)
		return -1;
	ram_count = read_system_ram(a->o->iomem, ram, MAX_REGIONS);
	if (ram_count <= 0) {
		free(ram);
		return ram_count;
	}
	for (int i = 0; i < a->memory_count; i++) {
		uint64_t p = a->memory[i].start;

		while (p < a->memory[i].end) {
			uint64_t next, gap_end = a->memory[i].end;

			if (covered(p, ram, ram_count, &next) ||
			    covered(p, a->reserved, a->reserved_count, &next)) {
				p = next;
				continue;
			}
			/* the gap runs to the next RAM or reserved start */
			for (int k = 0; k < ram_count; k++)
				if (ram[k].start > p && ram[k].start < gap_end)
					gap_end = ram[k].start;
			for (int k = 0; k < a->reserved_count; k++)
				if (a->reserved[k].start > p && a->reserved[k].start < gap_end)
					gap_end = a->reserved[k].start;
			if (fdt_add_mem_rsv(fdt, p, gap_end - p)) {
				free(ram);
				return -1;
			}
			if (a->reserved_count < MAX_REGIONS)
				a->reserved[a->reserved_count++] = (struct region){ p, gap_end };
			info(a, "reserved  gap                          [%#" PRIx64 ", %#" PRIx64 ")", p, gap_end);
			added++;
			p = gap_end;
		}
	}
	free(ram);
	return added;
}

/* A secure-heap buffer is memory lent away from this VM right now. */
static int secure_buffers(const char *bufinfo)
{
	FILE *f = fopen(bufinfo, "re");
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
static bool boot_param(const struct akl_options *o, const char *key, char *out, size_t size)
{
	char buf[8192], *tok, *save;
	size_t klen = strlen(key);
	FILE *f;

	if (strcmp(o->proc_cmdline, "none") && (f = fopen(o->proc_cmdline, "re"))) {
		size_t n = fread(buf, 1, sizeof(buf) - 1, f);

		fclose(f);
		buf[n] = 0;
		for (tok = strtok_r(buf, " \n", &save); tok; tok = strtok_r(NULL, " \n", &save))
			if (!strncmp(tok, key, klen) && tok[klen] == '=') {
				snprintf(out, size, "%s", tok);
				return true;
			}
	}
	if (strcmp(o->proc_bootconfig, "none") && (f = fopen(o->proc_bootconfig, "re"))) {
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
 * AuxOS boots from the tree the running kernel was given, and only that one.
 * A host test build (AKL_HOST_TEST) reads its fixture from AKL_TEST_LIVE_FDT.
 */
static const char *live_tree_path(void)
{
#ifdef AKL_HOST_TEST
	const char *fixture = getenv("AKL_TEST_LIVE_FDT");

	if (fixture && *fixture)
		return fixture;
#endif
	return "/sys/firmware/fdt";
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

static bool overlap(uint64_t a, uint64_t ae, uint64_t b, uint64_t be)
{
	return a < ae && b < be && a < be && b < ae;
}

/*
 * Print the placements and check them: no overlap, and (unless -f) each
 * inside one memory range and clear of every reservation. initrd_len 0 is
 * no initramfs.
 */
static int check_plan(struct akl *a, uint64_t image_addr, uint64_t image_size, uint64_t initrd_addr,
		      size_t initrd_len, uint64_t dtb_addr, uint32_t dtb_len)
{
	uint64_t ie = ALIGN_UP(image_addr + image_size, SZ_4K);
	uint64_t te = ALIGN_UP(dtb_addr + dtb_len, SZ_4K);
	uint64_t re = initrd_len ? ALIGN_UP(initrd_addr + initrd_len, SZ_4K) : initrd_addr;

	info(a, "Image     [%#" PRIx64 ", %#" PRIx64 ")", image_addr, image_addr + image_size);
	if (initrd_len)
		info(a, "initramfs [%#" PRIx64 ", %#" PRIx64 ")", initrd_addr, initrd_addr + initrd_len);
	else
		info(a, "initramfs none");
	info(a, "tree      [%#" PRIx64 ", %#" PRIx64 ")", dtb_addr, dtb_addr + dtb_len);
	if (overlap(image_addr, ie, dtb_addr, te) || overlap(image_addr, ie, initrd_addr, re) ||
	    overlap(dtb_addr, te, initrd_addr, re)) {
		err(a, initrd_len ? "the Image, the tree and the initramfs overlap" :
				    "the Image and the tree overlap");
		return -1;
	}
	if (a->o->skip_checks) {
		err(a, "destination checks skipped (-f): the module alone decides");
		return 0;
	}
	if (check_range(a, "Image", image_addr, ie) ||
	    (initrd_len && check_range(a, "initramfs", initrd_addr, re)) ||
	    check_range(a, "tree", dtb_addr, te))
		return -1;
	return 0;
}

static int write_tree(struct akl *a, const char *path, const void *fdt)
{
	FILE *f = fopen(path, "wbe");

	if (!f || fwrite(fdt, fdt_totalsize(fdt), 1, f) != 1 || fclose(f)) {
		err(a, "%s: %s", path, strerror(errno));
		return -1;
	}
	return 0;
}

/* The room a rewritten /memory may take beyond the packed tree. */
#define RAM_TREE_SLACK ALIGN_UP((KEXEC_INTO_AUXOS_MAX_RAM + KEXEC_INTO_AUXOS_MAX_SEGMENTS) * 16 + 256, SZ_4K)
/* the most runs restrict_memory() writes into /memory */
#define RESTRICT_SLOTS (KEXEC_INTO_AUXOS_MAX_RAM + KEXEC_INTO_AUXOS_MAX_SEGMENTS)
#define UNUSABLE_PROP "auxiliaryos,unusable-memory"
#define HANDOVER_PROP "auxiliaryos,kexec-handover"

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
	uint32_t *cells;
	const void *reg;
	int len = 0;
	int node;
	int mem;

	if (merged > slots || slots > RESTRICT_SLOTS)
		return -1;
	cells = calloc(RESTRICT_SLOTS * 4, sizeof(*cells));
	if (!cells)
		return -1;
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
				goto fail;
			node = fdt_next_node(fdt, -1, NULL);
			continue;
		}
		node = fdt_next_node(fdt, node, NULL);
	}
	mem = fdt_add_subnode(fdt, 0, "memory");
	if (mem < 0 || fdt_setprop_string(fdt, mem, "device_type", "memory") ||
	    fdt_setprop(fdt, mem, "reg", cells, slots * 4 * sizeof(cells[0])))
		goto fail;
	free(cells);
	fdt_pack(fdt);
	mem = fdt_path_offset(fdt, "/memory");
	reg = mem < 0 ? NULL : fdt_getprop(fdt, mem, "reg", NULL);
	if (!reg)
		return -1;
	*reg_off = (const char *)reg - (const char *)fdt;
	return 0;
fail:
	free(cells);
	return -1;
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
 * The bitmap's room: one bit per System RAM page in iomem, plus the header,
 * the range table and a page of slack; KEXEC_INTO_AUXOS_BITMAP_BYTES (32 GiB)
 * when the listing cannot be read. AuxOS takes no tree over 2 MiB.
 */
static size_t bitmap_room(const char *iomem)
{
	struct region *ram;
	uint64_t pages = 0;
	uint64_t room;
	int n = -1;

	ram = calloc(MAX_REGIONS, sizeof(*ram));
	if (ram && strcmp(iomem, "none"))
		n = read_system_ram(iomem, ram, MAX_REGIONS);
	for (int i = 0; i < n; i++)
		pages += (ram[i].end - ram[i].start + 4095) / 4096;
	free(ram);
	if (n <= 0)
		return KEXEC_INTO_AUXOS_BITMAP_BYTES;
	room = KEXEC_INTO_AUXOS_BITMAP_HEADER + (pages + 7) / 8 + 4096;
	if (room > KEXEC_INTO_AUXOS_BITMAP_BYTES)
		return KEXEC_INTO_AUXOS_BITMAP_BYTES;
	return ALIGN_UP(room, 4);
}

/*
 * The full-memory tree: /memory stays as it is; /chosen gets the handover
 * marker and a zeroed unusable-memory bitmap of room bytes the module fills
 * in at the jump. Gives the bitmap data's offset in the packed tree.
 */
static int full_memory(void *fdt, size_t bufsize, size_t room, size_t *bitmap_off)
{
	const void *bitmap;
	void *cells;
	int chosen;

	if (fdt_open_into(fdt, fdt, bufsize))
		return -1;
	chosen = fdt_path_offset(fdt, "/chosen");
	if (chosen < 0)
		return -1;
	if (fdt_setprop_empty(fdt, chosen, HANDOVER_PROP))
		return -1;
	if (fdt_setprop_placeholder(fdt, chosen, UNUSABLE_PROP, room, &cells))
		return -1;
	memset(cells, 0, room);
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
static int restrict_memory(struct akl *a, void *fdt, size_t bufsize, const struct kexec_into_auxos_plan *plan)
{
	struct region set[KEXEC_INTO_AUXOS_MAX_RAM + KEXEC_INTO_AUXOS_MAX_SEGMENTS];
	int ac = fdt_address_cells(fdt, 0);
	int sc = fdt_size_cells(fdt, 0);
	char line[2048];
	size_t used;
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
	used = snprintf(line, sizeof(line), "memory    %d runs for AuxOS:", merged);
	for (int i = 0; i < merged && used < sizeof(line); i++)
		used += snprintf(line + used, sizeof(line) - used, " [%#" PRIx64 ", %#" PRIx64 ")",
				 set[i].start, set[i].end);
	info(a, "%s", line);
	return 0;
}

int akl_disarm(const char *device, akl_log_fn log, void *ctx)
{
	if (kia_open() < 0 || kia_disarm() < 0) {
		akl_logf(log, ctx, AKL_ERROR, "disarm: %s", strerror(errno));
		return AKL_FAIL;
	}
	akl_logf(log, ctx, AKL_INFO, "disarmed");
	return AKL_OK;
}

/* The bootloader's parameters AuxOS reads, as Android got them. */
static int build_cmdline(struct akl *a, char *out, size_t size)
{
	const struct akl_options *o = a->o;

	snprintf(out, size, "%s", o->cmdline);
	for (int i = 0; i < o->key_count && i < AKL_MAX_KEYS; i++) {
		char param[512];

		if (!o->keys[i] || strstr(o->cmdline, o->keys[i]) ||
		    !boot_param(o, o->keys[i], param, sizeof(param)))
			continue;
		if (strlen(out) + strlen(param) + 2 >= size) {
			err(a, "the command line is too long");
			return -1;
		}
		strcat(out, " ");
		strcat(out, param);
	}
	return 0;
}

static int set_initrd(void *fdt, int chosen, uint64_t start, size_t len)
{
	if (!len) {
		/* no initramfs: drop the range the bootloader gave Android */
		fdt_delprop(fdt, chosen, "linux,initrd-start");
		fdt_delprop(fdt, chosen, "linux,initrd-end");
		return 0;
	}
	return fdt_setprop_u64(fdt, chosen, "linux,initrd-start", start) ||
	       fdt_setprop_u64(fdt, chosen, "linux,initrd-end", start + len);
}

int akl_load(const struct akl_options *o, akl_log_fn log, void *ctx)
{
	static const struct blob no_initrd = { NULL, 0 };
	struct blob image = { 0 }, initrd = no_initrd, tree = { 0 };
	struct kexec_into_auxos_plan *plan = NULL;
	const char *tree_path = live_tree_path();
	uint64_t image_addr = o->image_addr, image_size = 0, initrd_addr = 0, dtb_addr = 0;
	bool auto_place = o->auto_place, armed = false;
	size_t bitmap_reg = 0;
	size_t full_room = 0;
	size_t bufsize;
	int r, chosen, fd = -1, kfd = -1, ret = AKL_FAIL;
	char *cmdline = NULL;
	void *fdt = NULL;
	struct akl *a;

	a = calloc(1, sizeof(*a));
	if (!a) {
		akl_logf(log, ctx, AKL_ERROR, "out of memory");
		return AKL_FAIL;
	}
	a->log = log;
	a->ctx = ctx;
	a->o = o;
	if (!o->cmdline || !o->image) {
		err(a, "the command line and the Image are required");
		ret = AKL_USAGE;
		goto out;
	}
	if (o->ram_mb && !auto_place) {
		err(a, "-r needs -a auto");
		ret = AKL_USAGE;
		goto out;
	}
	if (o->full_mem && (!auto_place || o->ram_mb)) {
		err(a, "-R needs -a auto and no -r");
		ret = AKL_USAGE;
		goto out;
	}
	if ((r = read_blob(o->image, &image)) ||
	    (o->initramfs && (r = read_blob(o->initramfs, &initrd))) ||
	    (r = read_blob(tree_path, &tree))) {
		err(a, "read: %s", strerror(-r));
		goto out;
	}
	if (o->initramfs && !initrd.len) {
		err(a, "%s: the initramfs is empty", o->initramfs);
		goto out;
	}
	if (o->adb_keys && strcmp(o->adb_keys, "none") &&
	    append_adb_keys(a, &initrd, o->adb_keys))
		goto out;

	cmdline = calloc(1, 4096);
	if (!cmdline || build_cmdline(a, cmdline, 4096))
		goto out;

	{
		/*
		 * Placed by the module at a 4 MB aligned base, so text_offset must
		 * be 0; the placed address is checked again once known.
		 */
		const char *why = image.len >= 16 && auto_place && le64_at(&image, 8) ?
			"-a auto needs text_offset 0" :
			check_image(&image, auto_place ? 0 : image_addr, &image_size);

		if (why) {
			err(a, "%s: %s", o->image, why);
			goto out;
		}
	}

	/* the tree: /chosen gets this boot's command line and initramfs */
	if (o->full_mem)
		full_room = bitmap_room(o->iomem);
	bufsize = tree.len + 64 * 1024 + full_room;
	fdt = calloc(1, bufsize);
	if (!fdt || tree.len < sizeof(struct fdt_header) || fdt_check_header(tree.data) ||
	    fdt_totalsize(tree.data) > tree.len || fdt_open_into(tree.data, fdt, bufsize)) {
		err(a, "the tree is not a valid FDT");
		goto out;
	}
	if (strcmp(o->bufinfo, "none") && (r = secure_buffers(o->bufinfo))) {
		err(a, "%d secure-heap buffers are live: their memory is lent away; not arming", r);
		goto out;
	}
	kfd = kia_open();
	if (pin_dynamic_regions(a, fdt, kfd) < 0) {
		err(a, "cannot pin the dynamic reserved-memory nodes");
		goto out;
	}
	if (unplaced_dynamic_regions(a, fdt)) {
		err(a, "not arming: AuxOS would place those nodes anew over memory Android may have lent away");
		goto out;
	}
	collect_regions(a, fdt);
	if (strcmp(o->iomem, "none") && reserve_gaps(a, fdt) < 0) {
		err(a, "cannot reserve the gaps Android left");
		goto out;
	}
	if (auto_place)
		/* placeholders of the final size, filled in once the module places */
		image_addr = initrd_addr = dtb_addr = 0;
	else
		initrd_addr = initrd.len ? ALIGN_DOWN(o->initramfs_limit - initrd.len, SZ_4K) :
					   o->initramfs_limit;
	chosen = fdt_path_offset(fdt, "/chosen");
	if (chosen < 0)
		chosen = fdt_add_subnode(fdt, 0, "chosen");
	if (chosen < 0 ||
	    fdt_setprop_string(fdt, chosen, "bootargs", cmdline) ||
	    set_initrd(fdt, chosen, initrd_addr, initrd.len)) {
		err(a, "cannot edit /chosen");
		goto out;
	}
	sanitize_chosen(fdt, chosen);
	fdt_pack(fdt);
	/*
	 * The tree goes in the 2 MB block below the initramfs's own: destination
	 * pages the module has to take from the allocator are claimed one
	 * pageblock-aligned run at a time, and a second claim cannot share a
	 * pageblock with a first.
	 */
	if (fdt_totalsize(fdt) > SZ_2M) {
		err(a, "the tree is larger than 2 MB");
		goto out;
	}
	if (!auto_place)
		dtb_addr = ALIGN_DOWN(initrd_addr, SZ_2M) - SZ_2M;
	info(a, "bootargs  %s", cmdline);
	info(a, "regions   %d memory, %d reserved", a->memory_count, a->reserved_count);
	if (auto_place && o->dry_run) {
		info(a, "Image     %#" PRIx64 " bytes, file %zu bytes", image_size, image.len);
		if (initrd.len)
			info(a, "initramfs %#zx bytes", initrd.len);
		else
			info(a, "initramfs none");
		info(a, "tree      %#x bytes", fdt_totalsize(fdt));
		info(a, "placement: by the module when arming");
	} else if (!auto_place && check_plan(a, image_addr, image_size, initrd_addr, initrd.len,
					     dtb_addr, fdt_totalsize(fdt))) {
		goto out;
	}
	if (o->out_tree && write_tree(a, o->out_tree, fdt))
		goto out;
	if (o->dry_run) {
		info(a, "plan OK (dry run)");
		ret = AKL_OK;
		goto out;
	}

	if (kia_open() < 0) {
		err(a, "the kexec-into-auxos module: %s", strerror(errno));
		goto out;
	}
	fd = 0;
	plan = calloc(1, sizeof(*plan));	/* large: not on the stack */
	if (!plan)
		goto out;

	/* range 0 the Image, then the initramfs when there is one, last the tree */
	{
		unsigned int n = 0;

		plan->range[n].dest = auto_place ? KEXEC_INTO_AUXOS_DEST_AUTO : image_addr;
		plan->range[n++].len = ALIGN_UP(image_size, SZ_4K);
		if (initrd.len) {
			plan->range[n].dest = auto_place ? KEXEC_INTO_AUXOS_DEST_AUTO : initrd_addr;
			plan->range[n++].len = ALIGN_UP(initrd.len, SZ_4K);
		}
		plan->range[n].dest = auto_place ? KEXEC_INTO_AUXOS_DEST_AUTO : dtb_addr;
		plan->range[n++].len = ALIGN_UP(fdt_totalsize(fdt), SZ_4K);
		plan->count = n;
	}
#define TREE_RANGE (plan->count - 1)
	if (o->ram_mb) {
		/* room for the rewritten /memory */
		plan->range[TREE_RANGE].len += RAM_TREE_SLACK;
		plan->ram_want = o->ram_mb << 20;
	}
	if (o->full_mem) {
		/* room for the handover marker and the unusable-memory bitmap */
		plan->range[TREE_RANGE].len += ALIGN_UP(full_room + 512, SZ_4K);
		plan->flags |= KEXEC_INTO_AUXOS_PLAN_FULL_MEM;
		/* a long-running Android has no run left for the Image: place at the jump */
		if (auto_place)
			plan->flags |= KEXEC_INTO_AUXOS_PLAN_LATE;
	}
	if (auto_place) {
		/* the module places each range clear of the new tree's reservations */
		if (a->reserved_count > KEXEC_INTO_AUXOS_MAX_AVOID) {
			err(a, "%d reservations; the module takes %d to avoid",
			    a->reserved_count, KEXEC_INTO_AUXOS_MAX_AVOID);
			goto out;
		}
		plan->avoid_count = a->reserved_count;
		for (int i = 0; i < a->reserved_count; i++) {
			plan->avoid[i].start = a->reserved[i].start;
			plan->avoid[i].end = a->reserved[i].end;
		}
	}
	if (kia_plan(plan) < 0) {
		err(a, "plan: %s", strerror(errno));
		goto out;
	}
	armed = true;	/* the module holds a plan: disarm on any failure */
	if (auto_place) {
		const char *why;

		image_addr = plan->range[0].dest;
		if (initrd.len)
			initrd_addr = plan->range[1].dest;
		dtb_addr = plan->range[TREE_RANGE].dest;
		/* stand-ins until the jump, which places the Image 2 MB aligned */
		why = check_image(&image, plan->flags & KEXEC_INTO_AUXOS_PLAN_LATE ? 0 : image_addr,
				  &image_size);
		if (why) {
			err(a, "the placed Image at %#" PRIx64 ": %s", image_addr, why);
			goto out;
		}
		chosen = fdt_path_offset(fdt, "/chosen");
		if (chosen < 0 ||
		    (initrd.len &&
		     (fdt_setprop_inplace_u64(fdt, chosen, "linux,initrd-start", initrd_addr) ||
		      fdt_setprop_inplace_u64(fdt, chosen, "linux,initrd-end", initrd_addr + initrd.len)))) {
			err(a, "cannot place the initramfs in /chosen");
			goto out;
		}
		if (o->ram_mb && (restrict_memory(a, fdt, bufsize, plan) ||
				  ALIGN_UP(fdt_totalsize(fdt), SZ_4K) > plan->range[TREE_RANGE].len)) {
			err(a, "cannot rewrite /memory to the claimed RAM");
			goto out;
		}
		if (o->full_mem && (full_memory(fdt, bufsize, full_room, &bitmap_reg) ||
				    ALIGN_UP(fdt_totalsize(fdt), SZ_4K) > plan->range[TREE_RANGE].len)) {
			err(a, "cannot make room for the full memory map");
			goto out;
		}
		if (o->full_mem)
			info(a, "memory    kept; unusable-memory bitmap %zu bytes at tree offset %#zx, filled in at the jump",
			     full_room, bitmap_reg);
		/* stand-in addresses name no memory: the module checks at the jump */
		if ((!(plan->flags & KEXEC_INTO_AUXOS_PLAN_LATE) &&
		     check_plan(a, image_addr, image_size, initrd_addr, initrd.len,
				dtb_addr, fdt_totalsize(fdt))) ||
		    (o->out_tree && write_tree(a, o->out_tree, fdt)))
			goto out;
		if (plan->flags & KEXEC_INTO_AUXOS_PLAN_LATE)
			info(a, "placement at the jump: Image, initramfs and tree");
	}
	{
		struct kexec_into_auxos_segment segs[KEXEC_INTO_AUXOS_MAX_SEGMENTS];
		const void *data[KEXEC_INTO_AUXOS_MAX_SEGMENTS];
		unsigned int n = 0;

		memset(segs, 0, sizeof(segs));
		data[n] = image.data;
		segs[n++] = (struct kexec_into_auxos_segment){ .len = image.len, .dest = image_addr };
		if (initrd.len) {
			data[n] = initrd.data;
			segs[n++] = (struct kexec_into_auxos_segment){ .len = initrd.len, .dest = initrd_addr };
		}
		data[n] = fdt;
		segs[n++] = (struct kexec_into_auxos_segment){ .len = fdt_totalsize(fdt),
						       .dest = dtb_addr, .bitmap_reg = bitmap_reg,
						       .bitmap_len = o->full_mem ? full_room : 0 };
		if (plan->flags & KEXEC_INTO_AUXOS_PLAN_LATE && initrd.len) {
			/* the jump rewrites these two values in the staged tree */
			int ch = fdt_path_offset(fdt, "/chosen");
			int slen = 0, elen = 0;
			const char *s = ch < 0 ? NULL : fdt_getprop(fdt, ch, "linux,initrd-start", &slen);
			const char *e = ch < 0 ? NULL : fdt_getprop(fdt, ch, "linux,initrd-end", &elen);

			if (!s || !e || slen != 8 || elen != 8) {
				err(a, "no initramfs properties in /chosen to place at the jump");
				goto out;
			}
			segs[n - 1].initrd_start = s - (const char *)fdt;
			segs[n - 1].initrd_end = e - (const char *)fdt;
		}
		for (unsigned int i = 0; i < n; i++)
			if (kia_segment(&segs[i], data[i]) < 0) {
				err(a, "segment: %s", strerror(errno));
				goto out;
			}
		if (kia_arm(image_addr, dtb_addr) < 0) {
			err(a, "arm: %s", strerror(errno));
			goto out;
		}
	}
#undef TREE_RANGE
	info(a, "armed: run `svc power reboot kexec-into-auxos` to enter AuxOS");
	armed = false;
	ret = AKL_OK;
out:
	if (armed && fd >= 0)
		kia_disarm();
	free(plan);
	free(fdt);
	free(cmdline);
	free(image.data);
	free(initrd.data);
	free(tree.data);
	free(a);
	return ret;
}
