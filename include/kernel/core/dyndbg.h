/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_CORE_DYNDBG_H
#define _KERNEL_CORE_DYNDBG_H

#include <stdbool.h>
#include <defines.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef __typeof__(sizeof(0)) dyndbg_size_t;
typedef unsigned long long dyndbg_generation_t;

enum dyndbg_site_flags {
	DYNDBG_PRINT = 1U << 0,
	DYNDBG_EXPLICIT = 1U << 1,
	DYNDBG_SHOW_FUNCTION = 1U << 2,
	DYNDBG_SHOW_LINE = 1U << 3,
	DYNDBG_SHOW_MODULE = 1U << 4,
};

typedef struct dyndbg_site {
	const char *module;
	const char *file;
	const char *function;
	unsigned line;
	const char *format;
	unsigned flags;
} dyndbg_site;

struct device;

extern bool dyndbg_site_enabled(dyndbg_site *site);
extern void dyndbg_log_printf(dyndbg_site *site,const char *format,...)
	cdecl_attr_printf(2,3);
extern void dyndbg_dev_printf(dyndbg_site *site,const struct device *dev,
	const char *format,...) cdecl_attr_printf(3,4);
extern void dyndbg_cmdline_apply(void);
extern int dyndbg_apply(const char *queries, dyndbg_size_t length,
	dyndbg_size_t *changed);
extern int dyndbg_write_page(void *writer, dyndbg_size_t offset,
	dyndbg_size_t limit, dyndbg_size_t *total, dyndbg_size_t *written,
	dyndbg_generation_t expected_generation, dyndbg_generation_t *generation);
extern int dyndbg_register_module(const char *module, dyndbg_site *start,
	 dyndbg_size_t count);
extern void dyndbg_unregister_module(dyndbg_site *start, dyndbg_size_t count);

/* The section is writable: runtime updates change only the flags word. */
#define DYNDBG_SITE(_name, _module, _file, _function, _line, _format) \
	static dyndbg_site _name cdecl_attr(section(".dyndbg"), used, \
		aligned(sizeof(void *))) = { \
		.module = (_module), .file = (_file), .function = (_function), \
		.line = (_line), .format = (_format), .flags = 0, \
	}

#ifdef __cplusplus
}
#endif

#endif
