/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _CORO_H
#define _CORO_H

#include<stdint.h>
#include<stddef.h>

typedef uint64_t coro_deadline;
typedef int(*coro_fn)(void*);
typedef struct coro_scope coro_scope;
typedef struct coro_task coro_task;
typedef struct coro_fd coro_fd;

#define CORO_NEVER UINT64_MAX
#define CORO_STACK_DEFAULT (64U*1024U)
#define CORO_STACK_MIN (32U*1024U)
#define CORO_STACK_MAX (1024U*1024U)

typedef struct coro_config{
	size_t max_tasks;
	size_t max_stack_bytes;
	size_t stack_size;
}coro_config;

typedef struct coro_options{
	const char*name;
	size_t stack_size;
}coro_options;

/* Base C calling conventions only; no yielding from signals or SIMD variants. */
extern int coro_supported(void);

#endif
