/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_MM_FILEMAP_H
#define _KERNEL_MM_FILEMAP_H
#include<kernel/mm/page.h>
#include<kernel/core/xarray.h>
#include<kernel/mm/readahead.h>
#include<kernel/task/rwsem.h>
#include<kernel/task/sync.h>
#include<kernel/fs/uio.h>
#include<kernel/core/spinlock.h>

#ifdef __cplusplus
extern "C"{
#endif
typedef struct page folio;
struct address_space;
struct file;
struct vm_area;
struct cgroup;

/* Synchronous fills return zero or a positive errno. Buffers start zeroed;
 * fill only bytes before EOF. The core owns the locks and references. */
struct address_space_operations{
	int(*read_folio)(struct address_space*m,folio*f);
	/* Return the number of complete leading folios, including a short EOF page. */
	unsigned(*readahead)(struct address_space*m,folio**batch,unsigned count);
	int(*write_folio)(struct address_space*m,folio*f,void*context);
	/* Release private folio state before the folio leaves the page cache. */
	bool(*release_folio)(folio*f);
};

struct address_space{
	/* Only filemap publishes and removes entries; each owns a page reference. */
	struct xarray i_pages;
	struct rw_semaphore invalidate_lock;
	mutex size_lock;
	/* VMA reverse mappings, protected by i_mmap_lock. */
	spinlock i_mmap_lock;
	list*i_mmap;
	list*i_mmap_next;
	struct vm_area*i_mmap_current;
	bool i_mmap_walking;
	void*private;
	/* Both hooks are required before a cache folio is reclaimable. */
	void(*owner_get)(void*data);
	void(*owner_put)(void*data);
	/* Filesystem owner used by the generic page-cache fill callback. */
	struct file*host;
	const struct address_space_operations*a_ops;
	uint64_t size;
	size_t nrpages;
#ifdef CONFIG_FULL_SELFTEST
	bool test_fail_folio;
	uint8_t test_folio_fill;
	int test_folio_lock_error;
#endif
};

extern void filemap_init(struct address_space*m,const struct address_space_operations*ops,uint64_t size);
/* Final owner only: no mapping operations may remain. Read pins may outlive it. */
extern void filemap_destroy(struct address_space*m);
/* The owner serializes its backing size changes. Do not hold a fill callback's
 * filesystem lock while waiting for invalidate_lock. */
extern int filemap_truncate(struct address_space*m,uint64_t size);
/* Hold invalidate_lock exclusively while the owner updates its backing store. */
extern int filemap_truncate_lock(struct address_space*m);
extern int filemap_truncate_locked(struct address_space*m,uint64_t size);
extern void filemap_truncate_unlock(struct address_space*m);
/* Publish a size changed by a successful write without discarding pages. */
extern void filemap_write_end(struct address_space*m,uint64_t size);
/* Direct-mapped files hold invalidation across their backing write. */
extern int filemap_write_lock(struct address_space*m);
extern void filemap_write_end_locked(struct address_space*m,uint64_t start,
	uint64_t end);
extern void filemap_write_unlock(struct address_space*m);
#ifdef CONFIG_MM_SELFTEST
extern void filemap_test_set_write_hooks(completion*entered,completion*release);
#endif
/* Publish a write and retire cache/PTE state covering [start,end). */
extern void filemap_write_end_range(struct address_space*m,uint64_t start,
	uint64_t end);
/* Drop cached data without changing the backing file's size. */
extern int filemap_invalidate(struct address_space*m);
/* Drop cached data and mappings covering [start,end) without changing size. */
extern int filemap_invalidate_range(struct address_space*m,uint64_t start,
	uint64_t end);
/* Nonblocking cache lookup. A hit is pinned but may still be under I/O. */
extern int filemap_get_folio(struct address_space*m,uint64_t index,folio**out);
/* Create or pin without reading, returning the folio locked. */
extern int filemap_grab_folio(struct address_space*m,uint64_t index,folio**out);
extern int filemap_writepages(struct address_space*m,uint64_t first,uint64_t last,void*context);
extern void filemap_trim_clean(struct address_space*m,uint64_t*cursor,unsigned scan);
extern unsigned dirty_expire_msecs(void);
/* Returns a locked, referenced order-0 folio. No mm spinlock may be held.
 * A VM caller must revalidate its VMA before installing a PTE. */
extern int filemap_fault(struct address_space*m,uint64_t index,folio**out);
/* Caller holds invalidate_lock shared; returns a locked, referenced folio. */
extern int filemap_fault_locked(struct address_space*m,uint64_t index,folio**out,
	struct cgroup**limit);
/* Remove PTEs covering inclusive file-page indices. */
extern void unmap_mapping_range(struct address_space*m,uint64_t first,
	uint64_t last,bool even_cows);
/* Pin the next readable folio without locking it across delivery. NULL at EOF. */
extern int filemap_read_folio(struct address_space*m,struct file_ra_state*ra,uint64_t pos,
	size_t length,folio**out,size_t*bytes);
extern int filemap_read(struct address_space*m,struct file_ra_state*ra,uint64_t pos,
	struct iov_iter*iter,size_t*done);
extern void folio_put(folio*f);
extern bool folio_try_get(folio*f);
/* Record a cache hit so reclaim keeps folios that are read again. */
extern void folio_mark_accessed(folio*f);
extern bool folio_test_uptodate(folio*f);
extern bool folio_trylock(folio*f);
extern int folio_lock(folio*f);
extern void folio_unlock(folio*f);

#ifdef __cplusplus
}
#endif
#endif
