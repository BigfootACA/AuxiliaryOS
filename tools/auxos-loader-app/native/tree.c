// SPDX-License-Identifier: GPL-2.0
/*
 * libauxkexec-load: the tree AuxOS gets. It is the running kernel's, with
 * /chosen given this boot's command line and the bootloader's parameters,
 * stripped of what described this boot only, and /memory either cut down to
 * the RAM the module claimed or kept whole with room for the
 * unusable-memory bitmap the module fills in at the jump.
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <libfdt.h>
#include "akl-internal.h"

/* the most runs restrict_memory() writes into /memory */
#define RESTRICT_SLOTS (KEXEC_INTO_AUXOS_MAX_RAM + KEXEC_INTO_AUXOS_MAX_SEGMENTS)
#define UNUSABLE_PROP "auxiliaryos,unusable-memory"
#define SHARED_PROP "auxiliaryos,shared-memory"
#define HANDOVER_PROP "auxiliaryos,kexec-handover"

static int open_param_stream(const char *path, FILE **out)
{
	int fd = akl_open_system_regular(path, O_RDONLY);
	FILE *f;

	if (fd == -ENOENT) {
		*out = NULL;
		return 0;
	}
	if (fd < 0)
		return fd;
	f = fdopen(fd, "r");
	if (!f) {
		int r = -errno;

		close(fd);
		return r;
	}
	*out = f;
	return 0;
}

/*
 * The value the bootloader gave Android for KEY: a "KEY=value" token of
 * /proc/cmdline, or a `KEY = "value"` line of /proc/bootconfig.
 * Returns 1 when found, 0 when absent, or -errno on an unsafe/unreadable file.
 */
static int boot_param(const struct akl_options *o, const char *key, char *out, size_t size)
{
	char buf[8192], *tok, *save;
	size_t klen = strlen(key);
	FILE *f = NULL;
	int r;

	if (strcmp(o->proc_cmdline, "none")) {
		r = open_param_stream(o->proc_cmdline, &f);
		if (r < 0)
			return r;
		if (f) {
			size_t n = fread(buf, 1, sizeof(buf) - 1, f);

			fclose(f);
			buf[n] = 0;
			for (tok = strtok_r(buf, " \n", &save); tok; tok = strtok_r(NULL, " \n", &save))
				if (!strncmp(tok, key, klen) && tok[klen] == '=') {
					snprintf(out, size, "%s", tok);
					return 1;
				}
		}
	}
	if (strcmp(o->proc_bootconfig, "none")) {
		r = open_param_stream(o->proc_bootconfig, &f);
		if (r < 0)
			return r;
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
				return 1;
			}
			fclose(f);
		}
	}
	return 0;
}

/* The bootloader's parameters AuxOS reads, as Android got them. */
int build_cmdline(struct akl *a, char *out, size_t size)
{
	const struct akl_options *o = a->o;

	snprintf(out, size, "%s", o->cmdline);
	for (int i = 0; i < o->key_count && i < AKL_MAX_KEYS; i++) {
		char param[512];
		int r;

		if (!o->keys[i] || strstr(o->cmdline, o->keys[i]))
			continue;
		r = boot_param(o, o->keys[i], param, sizeof(param));
		if (r < 0) {
			err(a, "cannot read bootloader parameters: %s", strerror(-r));
			return -1;
		}
		if (!r)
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

/*
 * AuxOS boots from the tree the running kernel was given, and only that one.
 * A host test build (AKL_HOST_TEST) reads its fixture from AKL_TEST_LIVE_FDT.
 */
const char *live_tree_path(void)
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

int set_initrd(void *fdt, int chosen, uint64_t start, size_t len)
{
	if (!len) {
		/* no initramfs: drop the range the bootloader gave Android */
		fdt_delprop(fdt, chosen, "linux,initrd-start");
		fdt_delprop(fdt, chosen, "linux,initrd-end");
		return 0;
	}
	if (len > UINT64_MAX - start)
		return -1;
	return fdt_setprop_u64(fdt, chosen, "linux,initrd-start", start) ||
	       fdt_setprop_u64(fdt, chosen, "linux,initrd-end", start + len);
}

int write_tree(struct akl *a, const char *path, const void *fdt)
{
	int r = akl_write_file_atomic(path, fdt, fdt_totalsize(fdt), a->file_owner);
	if (r) err(a, "%s: %s", path, strerror(-r));
	return r;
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
size_t bitmap_room(const char *iomem)
{
	struct region *ram;
	uint64_t pages = 0;
	uint64_t room;
	int n = -1;

	ram = calloc(MAX_REGIONS, sizeof(*ram));
	if (ram && strcmp(iomem, "none"))
		n = read_system_ram(iomem, ram, MAX_REGIONS);
	for (int i = 0; i < n; i++) {
		uint64_t span, rpages;

		if (ram[i].end <= ram[i].start)
			continue;
		span = ram[i].end - ram[i].start;
		rpages = span / 4096 + ((span % 4096) ? 1 : 0);
		if (rpages > UINT64_MAX - pages) {
			free(ram);
			return KEXEC_INTO_AUXOS_BITMAP_BYTES;
		}
		pages += rpages;
	}
	free(ram);
	if (n <= 0)
		return KEXEC_INTO_AUXOS_BITMAP_BYTES;
	if (pages > UINT64_MAX - 7)
		return KEXEC_INTO_AUXOS_BITMAP_BYTES;
	room = (pages + 7) / 8;
	if (room > KEXEC_INTO_AUXOS_BITMAP_BYTES - KEXEC_INTO_AUXOS_BITMAP_HEADER - 4096)
		return KEXEC_INTO_AUXOS_BITMAP_BYTES;
	room += KEXEC_INTO_AUXOS_BITMAP_HEADER + 4096;
	return ALIGN_UP(room, 4);
}

/*
 * The full-memory tree: /memory stays as it is; /chosen gets the handover
 * marker and a zeroed unusable-memory bitmap of room bytes the module fills
 * in at the jump. Gives the bitmap data's offset in the packed tree.
 */
int full_memory(void *fdt, size_t bufsize, size_t room, size_t *bitmap_off, size_t *shared_off)
{
	const void *bitmap, *shared;
	void *cells, *list;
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
	/* and the room of the list of shared memory, filled in then too */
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
int restrict_memory(struct akl *a, void *fdt, size_t bufsize, const struct kexec_into_auxos_plan *plan)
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
