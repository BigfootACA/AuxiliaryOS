/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _FILEMAP_PRIVATE_H
#define _FILEMAP_PRIVATE_H
#include<kernel/mm/filemap.h>

enum{FOLIO_LOCKED,FOLIO_UPTODATE,FOLIO_DIRTY,FOLIO_WRITEBACK,FOLIO_REFERENCED};

struct filemap_owner_release{
	void(*put)(void*data);
	void*data;
};

static inline void filemap_owner_release(struct filemap_owner_release*r){
	if(r&&r->put)r->put(r->data);
}

static inline void folio_mark_uptodate(folio*f){
	__atomic_fetch_or(&f->folio_flags,1UL<<FOLIO_UPTODATE,__ATOMIC_RELEASE);
}

/* Caller holds invalidate_lock shared. A successful insert returns a locked folio. */
extern int filemap_add_folio(struct address_space*m,uint64_t index,folio**out,
	struct cgroup**limit);
/* Caller owns the folio lock and a pin, or has exclusive mapping ownership. */
extern bool filemap_detach_folio(struct address_space*m,folio*f);
/* Caller holds xa_lock and runs the captured owner put after all locks. */
extern bool filemap_remove_folio_locked(struct address_space*m,folio*f,
	struct filemap_owner_release*release);
extern bool filemap_drop_folio(page*p,bool from_cache);
extern void folio_add_lru(folio*f);
extern void folio_add_lru_locked(folio*f);
extern bool folio_del_lru(folio*f);
extern bool folio_del_lru_locked(folio*f);
extern void folio_mark_accessed(folio*f);
extern void filemap_folio_mark_dirty(folio*f);
extern void filemap_folio_clear_dirty(folio*f);
extern void filemap_folio_start_writeback(folio*f);
extern void filemap_folio_finish_writeback(folio*f,bool success);
extern bool filemap_folio_dirty(folio*f);
extern bool filemap_folio_writeback(folio*f);
extern bool filemap_folio_reclaimable(folio*f);
extern bool filemap_folio_clean(folio*f);
extern void filemap_readahead(struct address_space*m,struct file_ra_state*ra,uint64_t index,unsigned requested);
#endif
