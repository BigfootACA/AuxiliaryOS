/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_CORE_BOOT_TRACE_H
#define KERNEL_CORE_BOOT_TRACE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__aarch64__)
extern void boot_trace_init(void *tree);
extern void boot_trace_dump_log(void);
extern bool boot_trace_get_range(uintptr_t *base, size_t *size);
extern bool boot_trace_pl011_putc(uintptr_t base, unsigned char character);
extern bool boot_trace_geni_putc(uintptr_t base, unsigned char character);
#else
static inline void boot_trace_init(void *tree)
{
	(void)tree;
}
static inline void boot_trace_dump_log(void)
{
}
static inline bool boot_trace_get_range(uintptr_t *base, size_t *size)
{
	(void)base;
	(void)size;
	return false;
}
#endif
#endif
