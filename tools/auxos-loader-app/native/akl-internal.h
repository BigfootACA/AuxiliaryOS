/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Shared between the parts of libauxkexec-load; not exported.
 *   auxkexec-load.c  the log, the options and akl_load()'s steps
 *   adb-keys.c       Android's adb_keys appended to the initramfs
 *   regions.c        the tree's memory and reservations, and where Android's
 *                    reality differs: dynamic placements, gaps, lent buffers
 *   tree.c           the tree AuxOS gets: command line, /chosen, /memory and
 *                    the bitmap room
 *   payload.c        the payload files, the Image header and the placements
 *   insmod.c         the kallsyms insmod
 */
#ifndef AKL_INTERNAL_H
#define AKL_INTERNAL_H
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <unistd.h>
#include "kexec-into-auxos-genl.h"
#include "auxkexec-load.h"
#include "digest.h"

#ifndef AKL_VERSION
#define AKL_VERSION "0.1.0"
#endif

#define SZ_4K 0x1000ULL
#define SZ_2M 0x200000ULL
#define ALIGN_UP(x, a) (((x) + (a) - 1) & ~((a) - 1))
#define ALIGN_DOWN(x, a) ((x) & ~((a) - 1))
#define MAX_REGIONS 512

struct region {
	uint64_t start, end;
};

/* One akl_load() call's state. */
struct akl {
	akl_log_fn log;
	void *ctx;
	struct region memory[MAX_REGIONS], reserved[MAX_REGIONS];
	int memory_count, reserved_count;
	const struct akl_options *o;
	uid_t file_owner;
};

struct blob {
	void *data;
	size_t len;
};

static inline uid_t akl_system_owner(void)
{
#ifdef AKL_HOST_TEST
	return geteuid();
#else
	return 0;
#endif
}

extern void akl_vlog(akl_log_fn log, void *ctx, enum akl_level level, const char *fmt, va_list ap);
extern void akl_logf(akl_log_fn log, void *ctx, enum akl_level level, const char *fmt, ...)
	__attribute__((format(printf, 4, 5)));

#define info(a, ...) akl_logf((a)->log, (a)->ctx, AKL_INFO, __VA_ARGS__)
#define err(a, ...) akl_logf((a)->log, (a)->ctx, AKL_ERROR, __VA_ARGS__)

/* adb-keys.c */
extern int append_adb_keys(struct akl *a, struct blob *initrd, const char *path);

/* regions.c */
extern int collect_regions(struct akl *a, const void *fdt);
extern const char *check_range(struct akl *a, const char *what, uint64_t start, uint64_t end);
extern int pin_dynamic_regions(struct akl *a, void *fdt, int kfd);
extern int unplaced_dynamic_regions(struct akl *a, const void *fdt);
extern int read_system_ram(const char *path, struct region *out, int max);
extern int reserve_gaps(struct akl *a, void *fdt);
extern int secure_buffers(const char *bufinfo);

/* tree.c */
/* The room a rewritten /memory may take beyond the packed tree. */
#define RAM_TREE_SLACK ALIGN_UP((KEXEC_INTO_AUXOS_MAX_RAM + KEXEC_INTO_AUXOS_MAX_SEGMENTS) * 16 + 256, SZ_4K)

extern int build_cmdline(struct akl *a, char *out, size_t size);
extern const char *live_tree_path(void);
extern void sanitize_chosen(void *fdt, int chosen);
extern int set_initrd(void *fdt, int chosen, uint64_t start, size_t len);
extern int write_tree(struct akl *a, const char *path, const void *fdt);
extern size_t bitmap_room(const char *iomem);
extern int full_memory(void *fdt, size_t bufsize, size_t room, size_t *bitmap_off, size_t *shared_off);
extern int restrict_memory(struct akl *a, void *fdt, size_t bufsize,
			  const struct kexec_into_auxos_plan *plan);

/* payload.c */
/* The whole file (sysfs ones too); 0 or -errno. *data is NUL-terminated. */
extern int akl_read_file(const char *path, void **data, size_t *len, uid_t owner);
extern int read_blob(const char *path, struct blob *b, uid_t owner);
extern int akl_open_regular(const char *path, int flags, uid_t owner);
extern int akl_open_system_regular(const char *path, int flags);
extern int akl_write_file_atomic(const char *path, const void *data, size_t len, uid_t owner);
extern uint64_t le64_at(const struct blob *b, size_t off);
extern const char *check_image(const struct blob *b, uint64_t addr, uint64_t *size);
extern int check_plan(struct akl *a, uint64_t image_addr, uint64_t image_size, uint64_t initrd_addr,
		     size_t initrd_len, uint64_t dtb_addr, uint32_t dtb_len);

#endif
