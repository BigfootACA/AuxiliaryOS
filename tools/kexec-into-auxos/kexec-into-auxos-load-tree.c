// SPDX-License-Identifier: GPL-2.0
/*
 * kexec-into-auxos-load: the tree AuxOS gets. It is the running kernel's,
 * with /chosen given this boot's command line and the bootloader's
 * parameters, stripped of what described this boot only, and /memory either
 * cut down to the RAM the module claimed or kept whole with room for the
 * unusable-memory bitmap the module fills in at the jump.
 */
#include <inttypes.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <libfdt.h>
#include "kexec-into-auxos-load.h"

#define UNUSABLE_PROP "auxiliaryos,unusable-memory"
#define SHARED_PROP "auxiliaryos,shared-memory"
#define HANDOVER_PROP "auxiliaryos,kexec-handover"
/* the most runs restrict_memory() writes into /memory */
#define RESTRICT_SLOTS (KEXEC_INTO_AUXOS_MAX_RAM + KEXEC_INTO_AUXOS_MAX_SEGMENTS)

/*
 * The value the bootloader gave Android for KEY: a "KEY=value" token of
 * /proc/cmdline, or a `KEY = "value"` line of /proc/bootconfig.
 */
bool boot_param(const char *key, char *out, size_t size)
{
	char buf[8192], *tok, *save;
	size_t klen = strlen(key);
	FILE *f;

	{
		int fd = open_regular("/proc/cmdline", O_RDONLY);

		f = fd < 0 ? NULL : fdopen(fd, "r");
		if (fd >= 0 && !f)
			close(fd);
	}
	if (f) {
		size_t n = fread(buf, 1, sizeof(buf) - 1, f);

		fclose(f);
		buf[n] = 0;
		for (tok = strtok_r(buf, " \n", &save); tok; tok = strtok_r(NULL, " \n", &save))
			if (!strncmp(tok, key, klen) && tok[klen] == '=') {
				snprintf(out, size, "%s", tok);
				return true;
			}
	}
	{
		int fd = open_regular("/proc/bootconfig", O_RDONLY);

		f = fd < 0 ? NULL : fdopen(fd, "r");
		if (fd >= 0 && !f)
			close(fd);
	}
	if (f) {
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
 * A host test build (KIA_HOST_TEST) reads its fixture from KIA_TEST_LIVE_FDT.
 */
const char *live_tree_path(void)
{
#ifdef KIA_HOST_TEST
	const char *fixture = getenv("KIA_TEST_LIVE_FDT");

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
void sanitize_chosen(void *fdt, int chosen)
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

int write_tree(const char *path, const void *fdt)
{
	struct stat st;
	size_t path_len = strlen(path), len = fdt_totalsize(fdt), written = 0;
	char *tmp = malloc(path_len + sizeof(".tmp.XXXXXX"));
	int fd = -1, ret = -1;

	if (!tmp)
		return -1;
	snprintf(tmp, path_len + sizeof(".tmp.XXXXXX"), "%s.tmp.XXXXXX", path);
	fd = mkstemp(tmp);
	if (fd < 0)
		goto out;
	if (fchmod(fd, 0600) < 0)
		goto out;
	while (written < len) {
		ssize_t n = write(fd, (const char *)fdt + written, len - written);

		if (n > 0) {
			written += n;
			continue;
		}
		if (n < 0 && errno == EINTR)
			continue;
		if (!n)
			errno = EIO;
		goto out;
	}
	if (fsync(fd) < 0)
		goto out;
	if (close(fd) < 0) {
		fd = -1;
		goto out;
	}
	fd = -1;
	if (!lstat(path, &st)) {
		if (!S_ISREG(st.st_mode)) {
			errno = EINVAL;
			goto out;
		}
	} else if (errno != ENOENT) {
		goto out;
	}
	if (rename(tmp, path) < 0)
		goto out;
	ret = 0;
out:
	if (fd >= 0)
		close(fd);
	if (ret) {
		int error = errno;

		unlink(tmp);
		errno = error;
		perror(path);
	}
	free(tmp);
	return ret;
}

int set_u64(void *fdt, int node, const char *name, uint64_t v)
{
	return fdt_setprop_u64(fdt, node, name, v);
}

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
 * marker and a zeroed unusable-memory bitmap of KEXEC_INTO_AUXOS_BITMAP_BYTES
 * the module fills in at the jump. Gives the bitmap data's offset in the
 * packed tree.
 */
/*
 * The bitmap's room: one bit per System RAM page in iomem, plus the header,
 * the range table and a page of slack; KEXEC_INTO_AUXOS_BITMAP_BYTES (32 GiB)
 * when the listing cannot be read. AuxOS takes no tree over 2 MiB.
 */
size_t bitmap_room(const char *iomem)
{
	static struct region ram[MAX_REGIONS];
	int n = strcmp(iomem, "none") ? read_system_ram(iomem, ram, MAX_REGIONS) : -1;
	uint64_t pages = 0;

	if (n <= 0)
		return KEXEC_INTO_AUXOS_BITMAP_BYTES;
	for (int i = 0; i < n; i++) {
		uint64_t span, rpages;

		if (ram[i].end <= ram[i].start)
			continue;
		span = ram[i].end - ram[i].start;
		rpages = span / 4096 + ((span % 4096) ? 1 : 0);
		if (rpages > UINT64_MAX - pages)
			return KEXEC_INTO_AUXOS_BITMAP_BYTES;
		pages += rpages;
	}
	if (pages > UINT64_MAX - 7)
		return KEXEC_INTO_AUXOS_BITMAP_BYTES;
	{
		uint64_t room = (pages + 7) / 8;

		if (room > KEXEC_INTO_AUXOS_BITMAP_BYTES - KEXEC_INTO_AUXOS_BITMAP_HEADER - 4096)
			return KEXEC_INTO_AUXOS_BITMAP_BYTES;
		return ALIGN_UP(KEXEC_INTO_AUXOS_BITMAP_HEADER + room + 4096, 4);
	}
}

size_t full_room;

/* Both rooms are zeroed; the offsets are those of their data in the packed tree. */
int full_memory(void *fdt, size_t bufsize, size_t *bitmap_off, size_t *shared_off)
{
	const void *bitmap, *shared;
	void *cells, *list;
	int chosen;

	if (fdt_open_into(fdt, fdt, bufsize))
		return -1;
	chosen = fdt_path_offset(fdt, "/chosen");
	if (chosen < 0 || fdt_setprop_empty(fdt, chosen, HANDOVER_PROP) ||
	    fdt_setprop_placeholder(fdt, chosen, UNUSABLE_PROP, full_room, &cells))
		return -1;
	memset(cells, 0, full_room);
	if (fdt_setprop_placeholder(fdt, chosen, SHARED_PROP, KEXEC_INTO_AUXOS_SHARED_BYTES, &list))
		return -1;
	memset(list, 0, KEXEC_INTO_AUXOS_SHARED_BYTES);
	fdt_pack(fdt);
	chosen = fdt_path_offset(fdt, "/chosen");
	bitmap = chosen < 0 ? NULL : fdt_getprop(fdt, chosen, UNUSABLE_PROP, NULL);
	shared = chosen < 0 ? NULL : fdt_getprop(fdt, chosen, SHARED_PROP, NULL);
	if (!bitmap || !shared)
		return -1;
	*bitmap_off = (const char *)bitmap - (const char *)fdt;
	*shared_off = (const char *)shared - (const char *)fdt;
	return 0;
}

/*
 * Give AuxOS only the RAM the module claimed for it plus the placed
 * destinations: replace every memory node with one /memory holding those
 * runs, sorted and merged. Nothing Android lent away can be in them.
 */
int restrict_memory(void *fdt, size_t bufsize, const struct kexec_into_auxos_plan *plan)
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
