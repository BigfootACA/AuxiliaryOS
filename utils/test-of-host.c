/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * Host-side OF implementation.  Keep this translation unit shared by every
 * utility that compiles kernel sources against a libfdt blob; it deliberately
 * carries no device or userspace ABI.
 */
#define device host_memory_device
#define log_trace_errno host_of_log_trace_errno
#include "uefi-memory-test-stubs.h"
#undef device
void *fdt_phy_address __attribute__((weak));
void *fdt_virt_address __attribute__((weak));
void *image_phy_start __attribute__((weak));
int32_t fdt_get_address_cells(fdt tree,int off) __attribute__((weak));
int32_t fdt_get_address_cells(fdt tree,int off){return fdt_address_cells(tree,off);}
int32_t fdt_get_size_cells(fdt tree,int off) __attribute__((weak));
int32_t fdt_get_size_cells(fdt tree,int off){return fdt_size_cells(tree,off);}
#include <kernel/core/of.h>
typedef struct device {
	of_node of;
	struct device *of_hash_next;
} device;
#define INCLUDE_KERNEL_TIME_TIMER_H
extern uint64_t timer_read_tick(void);
#define INITDATA(name, type, value) static const void *name __attribute__((used)) = (value)
struct host_cmdline {
	const char *key;
	int type;
	union { void *ptr; } target;
	size_t val_len;
};
#define REGISTER_EARLY_CMDLINE(name) \
	static struct host_cmdline host_cmdline_##name __attribute__((used)) =
#define _KERNEL_CMDLINE_H
#define cmd_cb_str 0
extern struct list_ext *list_last_ext(struct list_ext *list);
extern struct list_ext *list_prev_ext(struct list_ext *list);
#include "../kernel/drivers/base/of/tree.c"
#undef TAG
#include "../kernel/drivers/base/of/blob.c"
#include "../kernel/drivers/base/of/core.c"
#include "../kernel/drivers/base/of/irq.c"
#include "../kernel/drivers/base/acpi/irq-spec.c"
#ifdef TEST_OF_HOST_FDT
#define fdt_getprop_u32 host_fdt_getprop_u32
#define fdt_getprop_u64 host_fdt_getprop_u64
#undef TAG
#include "../kernel/drivers/base/fdt.c"
#endif
