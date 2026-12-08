/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _FILEMAP_PRIVATE_H
#define _FILEMAP_PRIVATE_H
#include<kernel/mm/filemap.h>

enum{FOLIO_LOCKED,FOLIO_UPTODATE};

static inline void folio_mark_uptodate(folio*f){
	__atomic_fetch_or(&f->folio_flags,1UL<<FOLIO_UPTODATE,__ATOMIC_RELEASE);
}

/* Caller holds invalidate_lock shared. A successful insert returns a locked folio. */
extern int filemap_add_folio(struct address_space*m,uint64_t index,folio**out,
	struct cgroup**limit);
/* Caller owns the folio lock and a pin, or has exclusive mapping ownership. */
extern void filemap_detach_folio(struct address_space*m,folio*f);
extern void filemap_readahead(struct address_space*m,struct file_ra_state*ra,uint64_t index,unsigned requested);
#endif
