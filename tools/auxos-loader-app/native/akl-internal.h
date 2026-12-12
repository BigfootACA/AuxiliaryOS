/* SPDX-License-Identifier: GPL-2.0 */
/* Shared between the parts of libauxkexec-load; not exported. */
#ifndef AKL_INTERNAL_H
#define AKL_INTERNAL_H
#include <stdarg.h>
#include <stddef.h>
#include "auxkexec-load.h"

#ifndef AKL_VERSION
#define AKL_VERSION "0.1.0"
#endif

void akl_vlog(akl_log_fn log, void *ctx, enum akl_level level, const char *fmt, va_list ap);
void akl_logf(akl_log_fn log, void *ctx, enum akl_level level, const char *fmt, ...)
	__attribute__((format(printf, 4, 5)));

/* The whole file (sysfs ones too); 0 or -errno. *data is NUL-terminated. */
int akl_read_file(const char *path, void **data, size_t *len);

#endif
