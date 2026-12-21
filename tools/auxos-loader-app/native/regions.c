// SPDX-License-Identifier: GPL-2.0
/*
 * libauxkexec-load: the tree's memory and reservations, and the places
 * where the running Android differs from what the tree says: dynamic
 * reserved-memory nodes it placed, memory it carved out without a node, and
 * buffers it lent away.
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

static bool valid_cells(int ac, int sc)
{
	return ac >= 1 && ac <= 2 && sc >= 1 && sc <= 2;
}

/* 1: present and one NUL-terminated string; 0: absent; -1: malformed. */
static int prop_string(const void *fdt, int node, const char *name, const char **out)
{
	int len;
	const char *p = fdt_getprop(fdt, node, name, &len);

	*out = NULL;
	if (!p)
		return len == -FDT_ERR_NOTFOUND ? 0 : -1;
	if (len <= 0 || p[len - 1] || memchr(p, 0, len - 1))
		return -1;
	*out = p;
	return 1;
}

/* Read a reg pair list under parent's cells. */
static int read_regs(const void *fdt, int node, int ac, int sc,
		     struct region *out, int max)
{
	int len, cells, count;
	const fdt32_t *p;

	if (!valid_cells(ac, sc))
		return -1;
	p = fdt_getprop(fdt, node, "reg", &len);
	if (!p)
		return len == -FDT_ERR_NOTFOUND ? 0 : -1;
	cells = ac + sc;
	if (len <= 0 || len % (4 * cells))
		return -1;
	count = len / (4 * cells);
	if (count > max)
		return -1;
	for (int i = 0; i < count; i++) {
		const fdt32_t *q = p + i * cells;
		uint64_t a = 0, s = 0;

		for (int k = 0; k < ac; k++)
			a = (a << 32) | fdt32_to_cpu(q[k]);
		for (int k = 0; k < sc; k++)
			s = (s << 32) | fdt32_to_cpu(q[ac + k]);
		if (s && a > UINT64_MAX - s)
			return -1;
		out[i] = (struct region){ a, a + s };
	}
	return count;
}

int collect_regions(struct akl *a, const void *fdt)
{
	int root_ac = fdt_address_cells(fdt, 0), root_sc = fdt_size_cells(fdt, 0);
	int node, rm, n;

	if (!valid_cells(root_ac, root_sc))
		return -1;
	fdt_for_each_subnode(node, fdt, 0) {
		const char *type;
		int present = prop_string(fdt, node, "device_type", &type);

		if (present < 0)
			return -1;
		if (present && !strcmp(type, "memory")) {
			n = read_regs(fdt, node, root_ac, root_sc,
				      a->memory + a->memory_count,
				      MAX_REGIONS - a->memory_count);
			if (n < 0)
				return -1;
			a->memory_count += n;
		}
	}
	n = fdt_num_mem_rsv(fdt);
	if (n < 0)
		return -1;
	for (int i = 0; i < n; i++) {
		uint64_t s, z;

		if (a->reserved_count == MAX_REGIONS || fdt_get_mem_rsv(fdt, i, &s, &z))
			return -1;
		if (z && s > UINT64_MAX - z)
			return -1;
		a->reserved[a->reserved_count++] = (struct region){ s, s + z };
	}
	rm = fdt_path_offset(fdt, "/reserved-memory");
	if (rm == -FDT_ERR_NOTFOUND)
		return 0;
	if (rm < 0)
		return -1;
	{
		int ac = fdt_address_cells(fdt, rm), sc = fdt_size_cells(fdt, rm);

		if (!valid_cells(ac, sc))
			return -1;
		fdt_for_each_subnode(node, fdt, rm) {
			const char *status;
			int present = prop_string(fdt, node, "status", &status);

			if (present < 0)
				return -1;
			if (present && strcmp(status, "okay") && strcmp(status, "ok"))
				continue;
			n = read_regs(fdt, node, ac, sc,
				      a->reserved + a->reserved_count,
				      MAX_REGIONS - a->reserved_count);
			if (n < 0)
				return -1;
			a->reserved_count += n;
		}
	}
	return 0;
}

const char *check_range(struct akl *a, const char *what, uint64_t start, uint64_t end)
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

static bool valid_path_component(const char *part)
{
	return part && *part && strcmp(part, ".") && strcmp(part, "..") && !strchr(part, '/');
}

static bool read_u64_file(const char *dir, const char *node, const char *leaf, uint64_t *v)
{
	char path[512], buf[64];
	ssize_t n;
	int fd, len;

	if (!dir || !*dir || !valid_path_component(node) || !valid_path_component(leaf))
		return false;
	len = snprintf(path, sizeof(path), "%s/%s/%s", dir, node, leaf);
	if (len < 0 || (size_t)len >= sizeof(path))
		return false;
	fd = akl_open_system_regular(path, O_RDONLY);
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
int pin_dynamic_regions(struct akl *a, void *fdt, int kfd)
{
	int pinned = 0;

	for (;;) {
		int rm = fdt_path_offset(fdt, "/reserved-memory"), node, changed = 0;
		int ac, sc;

		if (rm == -FDT_ERR_NOTFOUND)
			return pinned;
		if (rm < 0)
			return -1;
		ac = fdt_address_cells(fdt, rm);
		sc = fdt_size_cells(fdt, rm);
		if (!valid_cells(ac, sc))
			return -1;
		fdt_for_each_subnode(node, fdt, rm) {
			int reglen, namelen;
			const char *name = fdt_get_name(fdt, node, &namelen);
			const void *reg = fdt_getprop(fdt, node, "reg", &reglen);
			uint64_t base, size;
			fdt32_t cells[4];
			int k = 0;

			if (!name || namelen < 0)
				return -1;
			if (reg) {
				if (reglen <= 0 || reglen % (4 * (ac + sc)))
					return -1;
				continue;
			}
			if (reglen != -FDT_ERR_NOTFOUND)
				return -1;
			if (!placement(a, kfd, name, &base, &size))
				continue;
			if ((ac == 1 && base > UINT32_MAX) || (sc == 1 && size > UINT32_MAX) ||
			    (size && base > UINT64_MAX - size))
				return -1;
			for (int i = ac - 1; i >= 0; i--)
				cells[k++] = cpu_to_fdt32(base >> (32 * i));
			for (int i = sc - 1; i >= 0; i--)
				cells[k++] = cpu_to_fdt32(size >> (32 * i));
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
int unplaced_dynamic_regions(struct akl *a, const void *fdt)
{
	int rm = fdt_path_offset(fdt, "/reserved-memory"), node, count = 0;

	if (rm == -FDT_ERR_NOTFOUND)
		return 0;
	if (rm < 0)
		return -1;
	{
		int ac = fdt_address_cells(fdt, rm), sc = fdt_size_cells(fdt, rm);

		if (!valid_cells(ac, sc))
			return -1;
		fdt_for_each_subnode(node, fdt, rm) {
			int reglen, namelen, present;
			const char *status, *name;
			const void *reg;

			present = prop_string(fdt, node, "status", &status);
			if (present < 0)
				return -1;
			if (present && strcmp(status, "okay") && strcmp(status, "ok"))
				continue;
			name = fdt_get_name(fdt, node, &namelen);
			if (!name || namelen < 0)
				return -1;
			reg = fdt_getprop(fdt, node, "reg", &reglen);
			if (reg) {
				if (reglen <= 0 || reglen % (4 * (ac + sc)))
					return -1;
				continue;
			}
			if (reglen != -FDT_ERR_NOTFOUND)
				return -1;
			reg = fdt_getprop(fdt, node, "no-map", &reglen);
			if (reg)
				continue;
			if (reglen != -FDT_ERR_NOTFOUND)
				return -1;
			err(a, "dynamic reserved-memory node %s has no known placement", name);
			count++;
		}
	}
	return count;
}

/* Top-level "start-end : System RAM" lines of an iomem listing. */
int read_system_ram(const char *path, struct region *out, int max)
{
	int fd = akl_open_system_regular(path, O_RDONLY);
	FILE *f;
	char line[256];
	int count = 0;

	if (fd < 0)
		return -1;
	f = fdopen(fd, "r");
	if (!f) {
		close(fd);
		return -1;
	}
	while (fgets(line, sizeof(line), f)) {
		uint64_t s, e;

		if (line[0] == ' ' || !strstr(line, ": System RAM"))
			continue;
		if (sscanf(line, "%" SCNx64 "-%" SCNx64, &s, &e) == 2 && e > s) {
			if (e == UINT64_MAX || count == max) {
				fclose(f);
				return -1;
			}
			out[count++] = (struct region){ s, e + 1 };
		}
	}
	fclose(f);
	return count ? count : -1;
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
int reserve_gaps(struct akl *a, void *fdt)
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
			if (a->reserved_count == MAX_REGIONS) {
				free(ram);
				return -1;
			}
			if (fdt_add_mem_rsv(fdt, p, gap_end - p)) {
				free(ram);
				return -1;
			}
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
int secure_buffers(const char *bufinfo)
{
	int fd = akl_open_system_regular(bufinfo, O_RDONLY);
	FILE *f;
	char line[512];
	int count = 0;

	if (fd == -ENOENT)
		return 0;
	if (fd < 0)
		return fd;
	f = fdopen(fd, "r");
	if (!f) {
		int r = -errno;

		close(fd);
		return r;
	}
	while (fgets(line, sizeof(line), f))
		if (strstr(line, "secure") && line[0] >= '0' && line[0] <= '9')
			count++;
	fclose(f);
	return count;
}
