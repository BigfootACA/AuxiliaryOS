/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _CORO_POOL_H
#define _CORO_POOL_H
#include<coro.h>

typedef struct coro_pool coro_pool;
typedef void(*coro_work_done)(void*arg,int status);
/* Create/close outside a running loop; submitted arguments transfer on success. */
extern coro_pool*coro_pool_create(const coro_config*config,unsigned threads,
	size_t max_jobs,size_t max_bytes);
extern int coro_pool_submit(coro_pool*pool,coro_fn fn,void*arg,size_t bytes,coro_work_done done);
extern void coro_pool_cancel(coro_pool*pool);
extern int coro_pool_close(coro_pool*pool);
/* After close, join all submitters before destroying the retained handle. */
extern int coro_pool_destroy(coro_pool*pool);
#endif
