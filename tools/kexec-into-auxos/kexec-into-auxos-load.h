/* SPDX-License-Identifier: GPL-2.0 */
/*
 * kexec-into-auxos-load: what the loader's files share.
 *   load.c          the options and the steps from the files to arming
 *   load-regions.c  the tree's memory and reservations, and where Android's
 *                   reality differs: dynamic placements, gaps, lent buffers
 *   load-tree.c     the tree AuxOS gets: /chosen, /memory, the bitmap room
 *   load-payload.c  the payload files, the Image header and the placements
 */
#ifndef KEXEC_INTO_AUXOS_LOAD_H
#define KEXEC_INTO_AUXOS_LOAD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "kexec-into-auxos-genl.h"

#define SZ_4K 0x1000ULL
#define SZ_2M 0x200000ULL
#define ALIGN_UP(x, a) (((x) + (a) - 1) & ~((a) - 1))
#define ALIGN_DOWN(x, a) ((x) & ~((a) - 1))

struct blob {
	void *data;
	size_t len;
};

struct region {
	uint64_t start, end;
};

/* kexec-into-auxos-load-regions.c */
#define MAX_REGIONS 512
extern struct region memory[MAX_REGIONS], reserved[MAX_REGIONS];
extern int memory_count, reserved_count;

extern int collect_regions(const void *fdt);
extern const char *check_range(const char *what, uint64_t start, uint64_t end);
extern int pin_dynamic_regions(void *fdt, int kfd, const char *cma_dir);
extern int unplaced_dynamic_regions(const void *fdt);
extern int read_system_ram(const char *path, struct region *out, int max);
extern int reserve_gaps(void *fdt, const char *iomem);
extern int secure_buffers(const char *bufinfo);

/* kexec-into-auxos-load-tree.c */
/* The room a rewritten /memory may take beyond the packed tree. */
#define RAM_TREE_SLACK ALIGN_UP((KEXEC_INTO_AUXOS_MAX_RAM + KEXEC_INTO_AUXOS_MAX_SEGMENTS) * 16 + 256, SZ_4K)
#define FULL_TREE_SLACK ALIGN_UP(KEXEC_INTO_AUXOS_BITMAP_BYTES + KEXEC_INTO_AUXOS_SHARED_BYTES + 512, SZ_4K)
/* The tree's working buffer: what the loader's edits may add to it. */
#define TREE_ROOM (64 * 1024 + KEXEC_INTO_AUXOS_BITMAP_BYTES + KEXEC_INTO_AUXOS_SHARED_BYTES)

extern size_t full_room;

extern bool boot_param(const char *key, char *out, size_t size);
extern const char *live_tree_path(void);
extern void sanitize_chosen(void *fdt, int chosen);
extern int write_tree(const char *path, const void *fdt);
extern int set_u64(void *fdt, int node, const char *name, uint64_t v);
extern size_t bitmap_room(const char *iomem);
extern int full_memory(void *fdt, size_t bufsize, size_t *bitmap_off, size_t *shared_off);
extern int restrict_memory(void *fdt, size_t bufsize, const struct kexec_into_auxos_plan *plan);

/* kexec-into-auxos-load-payload.c */
extern int open_regular(const char *path, int flags);
extern int read_file(const char *path, struct blob *b, size_t extra);
extern uint64_t le64_at(const struct blob *b, size_t off);
extern const char *check_image(const struct blob *b, uint64_t addr, uint64_t *size);
extern int check_plan(uint64_t image_addr, uint64_t image_size, uint64_t initrd_addr,
		      size_t initrd_len, uint64_t dtb_addr, uint32_t dtb_len, bool skip_checks);

#endif
