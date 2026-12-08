/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"filemap-private.h"

#define RA_INITIAL_PAGES 4U

static void submit(struct address_space*m,folio**batch,unsigned nr){
	unsigned complete=m->a_ops->readahead?m->a_ops->readahead(m,batch,nr):0;
	for(unsigned i=0;i<nr;i++){
		folio*f=batch[i];
		if(m->a_ops->readahead?i<complete:!m->a_ops->read_folio(m,f))folio_mark_uptodate(f);
		else filemap_detach_folio(m,f);
		folio_unlock(f);
		folio_put(f);
	}
}

void filemap_readahead(struct address_space*m,struct file_ra_state*ra,uint64_t index,unsigned requested){
	uint64_t start=index,last=(m->size-1)>>PAGE_SIZE_BITS;
	unsigned count=0;
	uintn_t flags=spinlock_lock_irqsave(&ra->lock);
	unsigned limit=MIN(ra->ra_pages,FILE_RA_MAX_PAGES);
	bool sequential=ra->size&&(index==ra->previous||index==ra->previous+1);
	if(!sequential){
		count=MIN(index?requested:MAX(requested,RA_INITIAL_PAGES),limit);
	}else if(index!=ra->previous&&index>=ra->start+ra->size-1){
		start=MAX(index,ra->start+ra->size);
		count=MIN(MAX(ra->size*2,requested),limit);
	}
	ra->previous=index;
	if(count&&start<=last){
		count=MIN((uint64_t)count,last-start+1);
		ra->start=start;
		ra->size=count;
	}else count=0;
	spinlock_unlock_irqrestore(&ra->lock,flags);

	/* Never wait for an existing folio while holding a batch of new ones. */
	folio*batch[FILE_RA_MAX_PAGES];
	unsigned nr=0;
	for(unsigned i=0;i<count;i++){
		int r=EEXIST;
		if(!xa_load(&m->i_pages,start+i))
			r=filemap_add_folio(m,start+i,&batch[nr],NULL);
		if(!r){
			memset(page_to_virt(batch[nr++]),0,PAGE_SIZE);
			continue;
		}
		if(nr)submit(m,batch,nr);
		nr=0;
		if(r!=EEXIST)break;
	}
	if(nr)submit(m,batch,nr);
}
