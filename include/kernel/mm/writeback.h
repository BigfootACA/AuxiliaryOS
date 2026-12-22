/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_MM_WRITEBACK_H
#define _KERNEL_MM_WRITEBACK_H
#include<stdbool.h>
#include<stdint.h>
#include<list.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef int(*writeback_fn)(void*private);
typedef void(*writeback_release_fn)(void*private);

/* A dirty page-cache object owned by the caller. */
typedef struct writeback_entry{
	list node;
	writeback_fn write;
	void*private;
	void*scope;
	uint64_t generation;
	uint64_t dirtied_at;
	uint64_t retry_at;
	unsigned pages;
	unsigned attempts;
	int last_error;
	writeback_release_fn release;
	/* Pages captured by the callback currently in flight. */
	unsigned writing_pages;
	bool queued,writing,redirtied,terminal;
}writeback_entry;

/* One address space or backing device's delayed writeback domain. */
typedef struct writeback_domain{
	list registry;
	mutex lock;
	list_queue dirty;
	unsigned dirty_pages;
	workqueue*queue;
	delayed_work work;
	mutex sync_lock;
	uint64_t error_seq;
	uint64_t generation;
	uint64_t armed_generation;
	int last_error;
	bool syncing;
	bool registered;
}writeback_domain;

#define WRITEBACK_DEFAULT_EXPIRE_MSECS 2000U
#define WRITEBACK_DEFAULT_INTERVAL_MSECS 2000U
#define WRITEBACK_DEFAULT_LIMIT_PAGES 1024U
#define WRITEBACK_MAX_RETRIES 8U
#define WRITEBACK_MAX_BACKOFF_MSECS 60000U

extern unsigned dirty_expire_msecs(void);
extern unsigned dirty_writeback_msecs(void);
extern unsigned dirty_limit_pages(void);

extern int writeback_init(writeback_domain*wb);
extern int writeback_destroy(writeback_domain*wb);
/* Admission is bounded: EAGAIN means the dirty-page limit was reached. */
extern int writeback_mark_dirty(writeback_domain*wb,writeback_entry*entry,
	unsigned pages,writeback_fn write,void*private);
extern int writeback_clean(writeback_domain*wb,writeback_entry*entry);
/* Synchronously write every dirty entry, regardless of its age. */
extern int writeback_sync(writeback_domain*wb);
extern unsigned writeback_dirty_pages(writeback_domain*wb);
extern bool writeback_has_dirty(writeback_domain*wb);
/* The sequence advances for every callback error, including terminal ones. */
extern uint64_t writeback_error_sequence(writeback_domain*wb);
extern int writeback_last_error(writeback_domain*wb);
/* Retry an entry after its caller has repaired the backing store. */
extern int writeback_retry(writeback_domain*wb,writeback_entry*entry);

/* The VFS uses one domain for dirty file handles without a page-cache inode. */
extern int writeback_global_mark_dirty(writeback_entry*entry,unsigned pages,
	writeback_fn write,void*private);
/* A scope lets VFS barriers drain one filesystem without unrelated errors. */
extern int writeback_global_mark_dirty_scope(writeback_entry*entry,
	unsigned pages,writeback_fn write,void*private,void*scope);
extern unsigned writeback_global_dirty_pages(void);
extern int writeback_global_sync(void);
extern int writeback_global_sync_scope(void*scope);
extern int writeback_global_clean(writeback_entry*entry);
extern int writeback_global_retry(writeback_entry*entry);

#ifdef __cplusplus
}
#endif
#endif
