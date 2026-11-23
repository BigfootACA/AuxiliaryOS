/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"filemap-private.h"

void filemap_init(struct address_space*m,const struct address_space_operations*ops,uint64_t size){
	*m=(struct address_space){.size=size,.a_ops=ops};
	init_rwsem(&m->invalidate_lock);
}

/* Caller excludes erase with invalidate_lock or xa_lock until the pin is taken. */
static folio*lookup(struct address_space*m,uint64_t index){
	folio*f=xa_load(&m->i_pages,index);
	return f&&folio_try_get(f)?f:NULL;
}

int filemap_get_folio(struct address_space*m,uint64_t index,folio**out){
	if(!out)return EINVAL;
	*out=NULL;
	if(!m)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&m->i_pages.xa_lock);
	*out=lookup(m,index);
	spinlock_unlock_irqrestore(&m->i_pages.xa_lock,flags);
	return *out?0:ENOENT;
}

int filemap_add_folio(struct address_space*m,uint64_t index,folio**out){
	/* Reclaim can recurse into the filesystem under invalidate_lock. */
	folio*f=alloc_pages_flags(0,0);
	if(!f)return ENOMEM;
	f->flags|=PAGE_FLAG_FILECACHE;
	f->mapping=m;
	f->index=index;
	f->folio_flags=1UL<<FOLIO_LOCKED;
	int error=xa_insert(&m->i_pages,index,f);
	if(error){
		folio_put(f);
		return error;
	}
	__atomic_add_fetch(&m->nrpages,1,__ATOMIC_RELAXED);
	page_ref_inc(f);
	*out=f;
	return 0;
}

static int read_folio(struct address_space*m,uint64_t index,bool locked,folio**out){
	folio*f;
	int error;
	for(;;){
		f=lookup(m,index);
		if(f){
			if(!locked&&folio_test_uptodate(f)){
				*out=f;
				return 0;
			}
			error=folio_lock(f);
			if(!error)break;
			folio_put(f);
			return error;
		}
		error=filemap_add_folio(m,index,&f);
		if(!error)break;
		if(error!=EEXIST)return error;
	}
	if(!folio_test_uptodate(f)){
		memset(page_to_virt(f),0,PAGE_SIZE);
		error=m->a_ops->read_folio(m,f);
		if(error){
			folio_unlock(f);
			folio_put(f);
			return error;
		}
		folio_mark_uptodate(f);
	}
	if(!locked)folio_unlock(f);
	*out=f;
	return 0;
}

int filemap_fault(struct address_space*m,uint64_t index,folio**out){
	if(!out)return EINVAL;
	*out=NULL;
	if(!m||!m->a_ops||!m->a_ops->read_folio)return EINVAL;
	int error=down_read(&m->invalidate_lock);
	if(error)return error;
	if(!m->size||index>(m->size-1)>>PAGE_SIZE_BITS)error=ENXIO;
	else error=read_folio(m,index,true,out);
	up_read(&m->invalidate_lock);
	return error;
}

int filemap_read(struct address_space*m,struct file_ra_state*ra,uint64_t pos,
	struct iov_iter*iter,size_t*done){
	if(!done)return EINVAL;
	*done=0;
	if(!m||!m->a_ops||!m->a_ops->read_folio||!iter||iter->data_source)return EINVAL;
	while(iter->count){
		int error=down_read(&m->invalidate_lock);
		if(error)return *done?0:error;
		if(pos>=m->size){
			up_read(&m->invalidate_lock);
			break;
		}
		uint64_t index=pos>>PAGE_SIZE_BITS;
		size_t inside=pos&(PAGE_SIZE-1);
		size_t bytes=MIN(iter->count,(size_t)(PAGE_SIZE-inside));
		bytes=MIN((uint64_t)bytes,m->size-pos);
		if(ra){
			size_t span=MIN(iter->count,FILE_RA_MAX_PAGES*PAGE_SIZE);
			unsigned requested=1+((inside+span-1)>>PAGE_SIZE_BITS);
			filemap_readahead(m,ra,index,requested);
		}
		folio*f;
		error=read_folio(m,index,false,&f);
		up_read(&m->invalidate_lock);
		if(error)return *done?0:error;
		/* Published folios are immutable. A pin survives truncate, and a
		 * user copy may fault back into this mapping with no cache lock. */
		size_t copied=copy_to_iter((char*)page_to_virt(f)+inside,bytes,iter);
		folio_put(f);
		*done+=copied;
		if(copied<bytes)return *done?0:EFAULT;
		pos+=copied;
	}
	return 0;
}

static void detach(struct address_space*m,folio*f){
	xa_erase(&m->i_pages,f->index);
	m->nrpages--;
	f->mapping=NULL;
}

void filemap_destroy(struct address_space*m){
	/* Final fput may run under the VMA lock. The owner is already quiescent. */
	uint64_t index=0;
	folio*f;
	while((f=xa_find(&m->i_pages,&index,UINT64_MAX,XA_PRESENT))){
		detach(m,f);
		folio_put(f);
	}
	m->size=0;
}

int filemap_truncate(struct address_space*m,uint64_t size){
	if(!m)return EINVAL;
	int error=down_write(&m->invalidate_lock);
	if(error)return error;
	/* Refill the partial boundary on either shrink or extension. This
	 * keeps an outstanding read pin immutable and never revives old tail data. */
	uint64_t index=MIN(size,m->size)>>PAGE_SIZE_BITS;
	folio*f;
	while(size!=m->size&&(f=xa_find(&m->i_pages,&index,UINT64_MAX,XA_PRESENT))){
		error=folio_lock(f);
		if(error)break;
		detach(m,f);
		folio_unlock(f);
		folio_put(f);
	}
	if(!error)m->size=size;
	up_write(&m->invalidate_lock);
	return error;
}
