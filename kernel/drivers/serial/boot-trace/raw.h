/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_SERIAL_BOOT_TRACE_RAW_H
#define KERNEL_SERIAL_BOOT_TRACE_RAW_H
#include <defines.h>
#include <stdbool.h>
#include <stdint.h>

#define BOOT_TRACE_POLL_RETRIES 100000U

static inline uint32_t trace_read(uintptr_t base, unsigned int offset)
{
	uint32_t value;

	asm volatile("ldr %w0, [%1]" : "=r"(value) : "r"(base + offset) : "memory");
	return value;
}

static inline void trace_write(uintptr_t base, unsigned int offset, uint32_t value)
{
	asm volatile("str %w0, [%1]\n\tdsb sy" :: "r"(value), "r"(base + offset) : "memory");
}

static inline bool trace_poll(uintptr_t base, unsigned int offset, uint32_t mask, bool set)
{
	for (unsigned int retry = 0; retry < BOOT_TRACE_POLL_RETRIES; retry++)
		if (!!(trace_read(base, offset) & mask) == set)
			return true;
	return false;
}
#endif
