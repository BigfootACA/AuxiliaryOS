/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"filemap-private.h"
#include<kernel/mm/mempolicy.h>
#include<kernel/task/cgroup.h>
#include"page_alloc/page-allocator-private.h"

#define FILEMAP_ALLOC (MM_ALLOC_RECLAIM|MM_ALLOC_NOFS|MM_ALLOC_NORETRY)

static bool folio_flag_test(folio*f,unsigned bit){
	return f&&(__atomic_load_n(&f->folio_flags,__ATOMIC_ACQUIRE)&(1UL<<bit));
}

void filemap_folio_mark_dirty(folio*f){
	if(f)__atomic_fetch_or(&f->folio_flags,1UL<<FOLIO_DIRTY,__ATOMIC_RELEASE);
}

void filemap_folio_clear_dirty(folio*f){
	if(f)__atomic_fetch_and(&f->folio_flags,~(1UL<<FOLIO_DIRTY),__ATOMIC_RELEASE);
}

void filemap_folio_start_writeback(folio*f){
	if(f)__atomic_fetch_or(&f->folio_flags,1UL<<FOLIO_WRITEBACK,__ATOMIC_RELEASE);
}

void filemap_folio_finish_writeback(folio*f,bool success){
	if(!f)return;
	__atomic_fetch_and(&f->folio_flags,~(1UL<<FOLIO_WRITEBACK),__ATOMIC_RELEASE);
	if(!success)filemap_folio_mark_dirty(f);
}

bool filemap_folio_dirty(folio*f){
	return folio_flag_test(f,FOLIO_DIRTY);
}

bool filemap_folio_writeback(folio*f){
	return folio_flag_test(f,FOLIO_WRITEBACK);
}

bool filemap_folio_reclaimable(folio*f){
	struct address_space*m=f?f->mapping:NULL;
	return filemap_folio_clean(f)&&
		(!m||!m->a_ops||!m->a_ops->release_folio||
		 m->a_ops->release_folio(f));
}

bool filemap_folio_clean(folio*f){
	return !filemap_folio_dirty(f)&&!filemap_folio_writeback(f);
}

#ifdef CONFIG_MM_SELFTEST
static completion*filemap_write_entered;
static completion*filemap_write_release;

void filemap_test_set_write_hooks(completion*entered,completion*release){
	filemap_write_entered=entered;
	filemap_write_release=release;
}

static void filemap_write_test_pause(void){
	if(filemap_write_entered){
		complete(filemap_write_entered);
		if(filemap_write_release)
			(void)wait_for_completion_uninterruptible(filemap_write_release);
	}
}
#else
static void filemap_write_test_pause(void){ }
#endif

static void filemap_owner_put(void*data){
	struct address_space*m=data;
	if(m&&m->owner_put)m->owner_put(m->private);
}

static void filemap_owner_get(void*data){
	struct address_space*m=data;
	if(m&&m->owner_get)m->owner_get(m->private);
}

static bool filemap_owner_ready(struct address_space*m){
	return m&&m->owner_get&&m->owner_put;
}

static __attribute__((noinline)) void filemap_nrpages_add(size_t*nrpages){
	__atomic_fetch_add(nrpages,1,__ATOMIC_RELAXED);
}

bool filemap_drop_folio(page*p,bool from_cache){
	struct address_space*m;
	mm_zone*zone;
	uintn_t lru_flags,xa_flags;
	struct filemap_owner_release release={};
	bool removed=false;
	if(!p||(m=p->mapping)==NULL||!filemap_owner_ready(m))return false;
	if(!folio_trylock(p))return false;
	if(!filemap_folio_reclaimable(p))goto out_folio;
	zone=&mm_zones[p->nid];
	lru_flags=spinlock_lock_irqsave(&zone->file_lru.lock);
	if(!folio_del_lru_locked(p))goto out_lru;
	xa_flags=spinlock_lock_irqsave(&m->i_pages.xa_lock);
	if(page_ref_read(p)==(from_cache?2:1)&&
		filemap_folio_clean(p)&&
		filemap_remove_folio_locked(m,p,&release))removed=true;
	spinlock_unlock_irqrestore(&m->i_pages.xa_lock,xa_flags);
	if(!removed)folio_add_lru_locked(p);
out_lru:
	spinlock_unlock_irqrestore(&zone->file_lru.lock,lru_flags);
	folio_unlock(p);
	filemap_owner_release(&release);
	return removed;
out_folio:
	folio_unlock(p);
	return false;
}

void filemap_init(struct address_space*m,const struct address_space_operations*ops,uint64_t size){
	*m=(struct address_space){.size=size,.a_ops=ops};
	init_rwsem(&m->invalidate_lock);
	mutex_init(&m->size_lock,"filemap-size");
	m->i_mmap_lock=(spinlock)spinlock_initiator;
}

int filemap_get_folio(struct address_space*m,uint64_t index,folio**out){
	if(!out)return EINVAL;
	*out=NULL;
	if(!m)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&m->i_pages.xa_lock);
	folio*f=xa_load(&m->i_pages,index);
	if(f&&folio_try_get(f))*out=f;
	spinlock_unlock_irqrestore(&m->i_pages.xa_lock,flags);
	return *out?0:ENOENT;
}

int filemap_add_folio(struct address_space*m,uint64_t index,folio**out,
	struct cgroup**limit){
#ifdef CONFIG_FULL_SELFTEST
	if(m->test_fail_folio)return ENOMEM;
#endif
	/* Reclaim must not recurse into the filesystem under invalidate_lock. */
	folio*f=mempolicy_alloc_page(NULL,0,false,FILEMAP_ALLOC);
	if(!f)return ENOMEM;
	int error=cgroup_memory_charge_page_with_limit(
		f,CGROUP_MEMORY_FILE,limit
	);
	if(error){
		folio_put(f);
		return error;
	}
	if(filemap_owner_ready(m))filemap_owner_get(m);
#ifdef CONFIG_FULL_SELFTEST
	if(m->test_folio_fill)memset(page_to_virt(f),m->test_folio_fill,PAGE_SIZE);
#endif
	memzero(page_to_virt(f),PAGE_SIZE);
	f->flags|=PAGE_FLAG_FILECACHE;
	f->mapping=m;
	f->index=index;
	f->folio_flags=1UL<<FOLIO_LOCKED;
	f->lru_list=0;
	f->buffer_valid=f->buffer_dirty=f->buffer_pinned=0;
	f->buffer_invalidate=f->buffer_invalidate_keep_dirty=0;
	f->buffer_generation=0;
	error=xa_insert_flags(&m->i_pages,index,f,FILEMAP_ALLOC);
	if(error){
		if(filemap_owner_ready(m))filemap_owner_put(m);
		folio_put(f);
		return error;
	}
	filemap_nrpages_add(&m->nrpages);
	page_ref_inc(f);
	if(filemap_owner_ready(m))
		cgroup_memory_set_file_reclaim_ref_active(
			f,filemap_drop_folio,m,filemap_owner_get,
			filemap_owner_put,filemap_owner_put
		);
	folio_add_lru(f);
	*out=f;
	return 0;
}

static int grab_folio(struct address_space*m,uint64_t index,folio**out,
	struct cgroup**limit){
	folio*f;
	int error;
	for(;;){
		if(!filemap_get_folio(m,index,&f)){
			error=folio_lock(f);
			if(!error){
				if(f->mapping==m)break;
				folio_unlock(f);
				folio_put(f);
				continue;
			}
			folio_put(f);
			return error;
		}
		error=filemap_add_folio(m,index,&f,limit);
		if(!error)break;
		if(error!=EEXIST)return error;
	}
	*out=f;
	return 0;
}

int filemap_grab_folio(struct address_space*m,uint64_t index,folio**out){
	if(!m||!out)return EINVAL;
	*out=NULL;
	int error=down_read(&m->invalidate_lock);
	if(error)return error;
	error=grab_folio(m,index,out,NULL);
	up_read(&m->invalidate_lock);
	return error;
}

static int read_folio(struct address_space*m,uint64_t index,bool locked,folio**out,
	struct cgroup**limit){
	folio*f;
	if(!locked&&!filemap_get_folio(m,index,&f)){
		if(folio_test_uptodate(f)){
			folio_mark_accessed(f);
			*out=f;
			return 0;
		}
		folio_put(f);
	}
	int error=grab_folio(m,index,&f,limit);
	if(error)return error;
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
	folio_mark_accessed(f);
	if(!locked)folio_unlock(f);
	*out=f;
	return 0;
}

int filemap_fault_locked(struct address_space*m,uint64_t index,folio**out,
	struct cgroup**limit){
	if(!out)return EINVAL;
	*out=NULL;
	if(!m||!m->a_ops||!m->a_ops->read_folio)return EINVAL;
	if(!m->size||index>(m->size-1)>>PAGE_SIZE_BITS)return ENXIO;
	return read_folio(m,index,true,out,limit);
}

int filemap_writepages(struct address_space*m,uint64_t first,uint64_t last,void*context){
	if(!m||!m->a_ops||!m->a_ops->write_folio)return EINVAL;
	int error=down_read(&m->invalidate_lock);
	if(error)return error;
	while(first<=last){
		folio*f;
		if(!xa_find(&m->i_pages,&first,last,XA_MARK_0))break;
		if(!filemap_get_folio(m,first,&f)){
			if(!(error=folio_lock(f))){
				if(f->mapping==m)error=m->a_ops->write_folio(m,f,context);
				folio_unlock(f);
			}
			folio_put(f);
		}
		if(error||first==last)break;
		first++;
	}
	up_read(&m->invalidate_lock);
	return error;
}


int filemap_fault(struct address_space*m,uint64_t index,folio**out){
	if(!m||!out)return EINVAL;
	int error=down_read(&m->invalidate_lock);
	if(error)return error;
	error=filemap_fault_locked(m,index,out,NULL);
	up_read(&m->invalidate_lock);
	return error;
}

int filemap_read_folio(struct address_space*m,struct file_ra_state*ra,uint64_t pos,
	size_t length,folio**out,size_t*bytes){
	if(!out||!bytes||!m||!m->a_ops||!m->a_ops->read_folio)return EINVAL;
	*out=NULL;
	*bytes=0;
	int error=down_read(&m->invalidate_lock);
	if(error)return error;
	if(pos<m->size&&length){
		uint64_t index=pos>>PAGE_SIZE_BITS;
		size_t inside=pos&(PAGE_SIZE-1);
		size_t span=MIN((uint64_t)length,m->size-pos);
		if(ra){
			unsigned requested=1+((inside+MIN(span,FILE_RA_MAX_PAGES*PAGE_SIZE)-1)>>PAGE_SIZE_BITS);
			filemap_readahead(m,ra,index,requested);
		}
		error=read_folio(m,index,false,out,NULL);
		if(!error)*bytes=MIN(span,PAGE_SIZE-inside);
	}
	up_read(&m->invalidate_lock);
	return error;
}

int filemap_read(struct address_space*m,struct file_ra_state*ra,uint64_t pos,
	struct iov_iter*iter,size_t*done){
	if(!done)return EINVAL;
	*done=0;
	if(!m||!m->a_ops||!m->a_ops->read_folio||!iter||iter->data_source)return EINVAL;
	while(iter->count){
		size_t inside=pos&(PAGE_SIZE-1);
		size_t bytes;
		folio*f;
		int error=filemap_read_folio(m,ra,pos,iter->count,&f,&bytes);
		if(error)return *done?0:error;
		if(!f)break;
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

bool filemap_remove_folio_locked(struct address_space*m,folio*f,
	struct filemap_owner_release*release){
	if(!m||!f||!release||f->mapping!=m||
		xa_load_locked(&m->i_pages,f->index)!=f)
		return false;
	xa_erase_locked(&m->i_pages,f->index);
	__atomic_sub_fetch(&m->nrpages,1,__ATOMIC_RELAXED);
	f->mapping=NULL;
	cgroup_memory_clear_file_reclaim_deferred(
		f,&release->put,&release->data);
	return true;
}

bool filemap_detach_folio(struct address_space*m,folio*f){
	uintn_t flags;
	bool removed;
	struct filemap_owner_release release={};
	if(!m||!f)return false;
	(void)folio_del_lru(f);
	flags=spinlock_lock_irqsave(&m->i_pages.xa_lock);
	removed=filemap_remove_folio_locked(m,f,&release);
	spinlock_unlock_irqrestore(&m->i_pages.xa_lock,flags);
	filemap_owner_release(&release);
	if(removed)folio_put(f);
	return removed;
}

static folio*find_get_folio(
	struct address_space*m,uint64_t*index,uint64_t max
){
	uintn_t flags=spinlock_lock_irqsave(&m->i_pages.xa_lock);
	folio*f=xa_find_locked(&m->i_pages,index,max,XA_PRESENT);
	if(f&&!folio_try_get(f))f=NULL;
	spinlock_unlock_irqrestore(&m->i_pages.xa_lock,flags);
	return f;
}

void filemap_destroy(struct address_space*m){
	/* Final fput may run under the VMA lock. The owner is already quiescent. */
	uint64_t index=0;
	folio*f;
	while((f=find_get_folio(m,&index,UINT64_MAX))){
		filemap_detach_folio(m,f);
		folio_put(f);
	}
	m->size=0;
}

void filemap_trim_clean(struct address_space*m,uint64_t*cursor,unsigned scan){
	uint64_t index;
	if(!m||!cursor||!scan||down_write_trylock(&m->invalidate_lock))return;
	index=*cursor;
	while(scan--){
		folio*f=find_get_folio(m,&index,UINT64_MAX);
		if(!f){index=0;break;}
		if(!folio_lock(f)){
			if(page_ref_read(f)==2&&filemap_folio_reclaimable(f))
				filemap_detach_folio(m,f);
			folio_unlock(f);
		}
		folio_put(f);
		if(index==UINT64_MAX)break;
		index++;
	}
	*cursor=index;
	up_write(&m->invalidate_lock);
}

static int discard_range(struct address_space*m,uint64_t index,uint64_t last){
	folio*f;
	while(index<=last&&(f=find_get_folio(m,&index,last))){
		uint64_t found=index;
		int error;
#ifdef CONFIG_FULL_SELFTEST
		if(m->test_folio_lock_error){
			error=m->test_folio_lock_error;
			m->test_folio_lock_error=0;
		}else
#endif
			error=folio_lock(f);
		if(error){
			folio_put(f);
			return error;
		}
		if(!filemap_folio_reclaimable(f)){
			folio_unlock(f);
			folio_put(f);
			return EBUSY;
		}
		filemap_detach_folio(m,f);
		folio_unlock(f);
		folio_put(f);
		if(found==UINT64_MAX)break;
		index=found+1;
	}
	return 0;
}

static int discard_from(struct address_space*m,uint64_t index){
	return discard_range(m,index,UINT64_MAX);
}

int filemap_invalidate(struct address_space*m){
	if(!m)return EINVAL;
	int error=down_write(&m->invalidate_lock);
	if(error)return error;
	unmap_mapping_range(m,0,UINT64_MAX,false);
	error=discard_from(m,0);
	up_write(&m->invalidate_lock);
	filemap_write_test_pause();
	return error;
}

int filemap_invalidate_range(struct address_space*m,uint64_t start,uint64_t end){
	if(!m)return EINVAL;
	if(end<=start)return 0;
	uint64_t first=start>>PAGE_SIZE_BITS,last=(end-1)>>PAGE_SIZE_BITS;
	int error=down_write(&m->invalidate_lock);
	if(error)return error;
	unmap_mapping_range(m,first,last,false);
	error=discard_range(m,first,last);
	up_write(&m->invalidate_lock);
	filemap_write_test_pause();
	return error;
}

int filemap_truncate_lock(struct address_space*m){
	return m?down_write(&m->invalidate_lock):EINVAL;
}

int filemap_truncate_locked(struct address_space*m,uint64_t size){
	if(!m)return EINVAL;
	int error=0;
	/* Refill a partial boundary on shrink or extension. */
	if(size!=m->size){
		uint64_t old_size=m->size;
		if(size<old_size){
			unmap_mapping_range(m,size>>PAGE_SIZE_BITS,UINT64_MAX,false);
			unmap_mapping_range(m,
				(size+PAGE_SIZE-1)>>PAGE_SIZE_BITS,UINT64_MAX,true);
			error=discard_from(m,size>>PAGE_SIZE_BITS);
			if(!error)m->size=size;
		}else{
			unmap_mapping_range(m,old_size>>PAGE_SIZE_BITS,
				UINT64_MAX,false);
			error=discard_from(m,old_size>>PAGE_SIZE_BITS);
			if(!error){
				m->size=size;
			}
		}
	}
	return error;
}

void filemap_truncate_unlock(struct address_space*m){
	if(m)up_write(&m->invalidate_lock);
}

int filemap_truncate(struct address_space*m,uint64_t size){
	int error=filemap_truncate_lock(m);
	if(error)return error;
	error=filemap_truncate_locked(m,size);
	filemap_truncate_unlock(m);
	return error;
}

void filemap_write_end(struct address_space*m,uint64_t size){
	if(!m)return;
	if(down_write(&m->invalidate_lock))return;
	if(size>m->size)m->size=size;
	up_write(&m->invalidate_lock);
}

int filemap_write_lock(struct address_space*m){
	return m?down_write(&m->invalidate_lock):EINVAL;
}

void filemap_write_end_locked(struct address_space*m,uint64_t start,uint64_t end){
	if(!m||end<=start)return;
	filemap_write_test_pause();
	if(end>m->size)m->size=end;
	uint64_t first=start>>PAGE_SIZE_BITS;
	uint64_t last=(end-1)>>PAGE_SIZE_BITS;
	unmap_mapping_range(m,first,last,false);
	(void)discard_range(m,first,last);
}

void filemap_write_unlock(struct address_space*m){
	if(m)up_write(&m->invalidate_lock);
}

void filemap_write_end_range(struct address_space*m,uint64_t start,uint64_t end){
	if(!m||end<=start)return;
	int error=filemap_write_lock(m);
	if(error)return;
	filemap_write_end_locked(m,start,end);
	filemap_write_unlock(m);
}
