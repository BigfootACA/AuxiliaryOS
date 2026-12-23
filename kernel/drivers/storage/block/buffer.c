/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/fs/buffer.h>
#include<kernel/core/log.h>
#include<kernel/storage/block-registry.h>

#define SECTORS_PER_PAGE (PAGE_SIZE/BLOCK_SECTOR_SIZE)
#define BUFFER_RUN_BYTES (128U*1024U)
#define BUFFER_RETRY_MS 2000U
#define BUFFER_RETRY_MAX_MS 60000U
_Static_assert(SECTORS_PER_PAGE<=32,"sector bitmap fits in a folio");

struct bdev_mapping{
	struct address_space mapping;
	gendisk*root;
	unsigned users;
	uint64_t reclaim_cursor;
	spinlock written_lock;
	bool written_busy,written_pending;
	work_struct written_work;
	list*writebacks;
};

struct buffer_range{
	struct buffer_writeback*wb;
	sector_t first,end;
	bool discard;
	unsigned discarded;
};

static mutex workers_lock=mutex_initiator("writeback-init");
static workqueue*writeback_wq;
static workqueue*written_wq;

static void bdev_written_workfn(work_struct*work);

static gendisk*whole_disk(gendisk*d){
	while(d->parent)d=d->parent;
	return d;
}

static void update_dirty(folio*f,uint64_t bits,bool set){
	bool was_dirty=f->buffer_dirty!=0;
	if(set)f->buffer_dirty|=bits;
	else f->buffer_dirty&=~bits;
	if(was_dirty==(f->buffer_dirty!=0))return;
	if(f->buffer_dirty)xa_set_mark(&f->mapping->i_pages,f->index,XA_MARK_0);
	else xa_clear_mark(&f->mapping->i_pages,f->index,XA_MARK_0);
}

void brelse(struct mbuf*b){
	blk_disk_media_read_unlock(b->disk);
	folio_unlock(b->page);
	folio_put(b->page);
	blk_disk_exit_tree(b->disk);
}

static uint64_t buffer_bit(const struct mbuf*b){
	return 1ULL<<(b->offset/BLOCK_SECTOR_SIZE);
}

int mark_buffer_dirty(struct mbuf*b,struct buffer_writeback*wb){
	if(!(b->page->buffer_dirty&buffer_bit(b))){
		if(wb->dirtied>=wb->dirty_limit)return EAGAIN;
		wb->dirtied++;
	}
	b->page->buffer_valid|=buffer_bit(b);
	update_dirty(b->page,buffer_bit(b),true);
	wb->pending=true;
	queue_delayed_work(writeback_wq,&wb->work,dirty_expire_msecs());
	return 0;
}

int pin_buffer(struct mbuf*b){
	uint32_t bit=buffer_bit(b);
	if(b->page->buffer_pinned&bit)return EBUSY;
	b->page->buffer_pinned|=bit;
	return 0;
}

void unpin_buffer(struct mbuf*b){
	b->page->buffer_pinned&=~buffer_bit(b);
}

static int submit_buffer(struct mbuf*b,void*holder,const void*data,bool unprotected){
	bio_vec v={.data=(void*)data,.len=b->size};
	bio io={.disk=b->disk,.sector=b->sector,.op=BIO_WRITE,.vecs=&v,.vec_count=1,
		.holder=holder,.raw_write_unprotected=unprotected,.buffer_write=true};
	return submit_bio_wait(&io);
}

int sync_dirty_buffer(struct mbuf*b,void*holder){
	uint64_t bit=buffer_bit(b);
	if(!(b->page->buffer_dirty&bit))return 0;
	if(b->page->buffer_pinned&bit)return EBUSY;
	int r=submit_buffer(b,holder,(char*)page_to_virt(b->page)+b->offset,false);
	if(!r)update_dirty(b->page,bit,false);
	return r;
}

static int write_buffers(struct address_space*m,folio*f,void*context){
	struct buffer_range*range=context;
	struct buffer_writeback*wb=range->wb;
	gendisk*d=wb->disk;
	unsigned block=d->logical_block_size?:BLOCK_SECTOR_SIZE;
	sector_t base=f->index*SECTORS_PER_PAGE;
	int r=0;
	(void)m;
	if(!range->discard&&(r=blk_disk_media_read_lock(d,wb->generation)))return r;
	for(unsigned i=0;i<SECTORS_PER_PAGE;i++){
		sector_t at=base+i;
		uint64_t bit=1ULL<<i;
		if(!(f->buffer_dirty&bit)||at<range->first||at>=range->end)continue;
		if(range->discard){
			if(f->buffer_generation!=wb->diskseq)continue;
			range->discarded++;
			f->buffer_valid&=~bit;
			update_dirty(f,bit,false);
		}else{
			struct mbuf b={f,d,at-d->start_sector,i*BLOCK_SECTOR_SIZE,block};
			if(f->buffer_generation!=blk_disk_sequence(d)){r=ESTALE;break;}
			if((r=sync_dirty_buffer(&b,wb->holder)))break;
		}
	}
	if(!range->discard)blk_disk_media_read_unlock(d);
	return r;
}

static bool release_buffers(folio*f){
	return !f->buffer_dirty&&!f->buffer_pinned;
}

static const struct address_space_operations buffer_ops={.write_folio=write_buffers,.release_folio=release_buffers};

int bdev_mapping_get(gendisk*d){
	gendisk*root=whole_disk(d);
	struct bdev_mapping*fresh=NULL;
	mutex_lock_uninterruptible(&workers_lock);
	if(!written_wq)written_wq=alloc_ordered_workqueue("buffer-written",WQ_HIGHPRI);
	mutex_unlock(&workers_lock);
	if(!written_wq)return ENOMEM;
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&root->lifetime_lock);
		if(!root->buffers&&fresh)root->buffers=fresh,fresh=NULL;
		if(root->buffers){
			root->buffers->users++;
			spinlock_unlock_irqrestore(&root->lifetime_lock,flags);
			free(fresh);
			return 0;
		}
		spinlock_unlock_irqrestore(&root->lifetime_lock,flags);
		if(!(fresh=zalloc(sizeof(*fresh))))return ENOMEM;
		fresh->root=root;
		spinlock_init(&fresh->written_lock);
		INIT_WORK(&fresh->written_work,bdev_written_workfn);
		filemap_init(&fresh->mapping,&buffer_ops,UINT64_MAX);
	}
}

void bdev_mapping_put(gendisk*d){
	gendisk*root=whole_disk(d);
	struct bdev_mapping*old=NULL;
	uintn_t flags=spinlock_lock_irqsave(&root->lifetime_lock);
	if(!--root->buffers->users)old=root->buffers,root->buffers=NULL;
	spinlock_unlock_irqrestore(&root->lifetime_lock,flags);
	if(old)filemap_destroy(&old->mapping),free(old);
}

static void buffer_writeback_register(struct buffer_writeback*wb,gendisk*d){
	gendisk*root=whole_disk(d);
	uintn_t flags=spinlock_lock_irqsave(&root->lifetime_lock);
	if(root->buffers){
		(void)list_obj_insert(&root->buffers->writebacks,&wb->mapping_node);
		wb->mapping_registered=true;
	}
	spinlock_unlock_irqrestore(&root->lifetime_lock,flags);
}

static void buffer_writeback_unregister(struct buffer_writeback*wb){
	gendisk*root=whole_disk(wb->disk);
	uintn_t flags=spinlock_lock_irqsave(&root->lifetime_lock);
	if(wb->mapping_registered){
		(void)list_obj_strip(&root->buffers->writebacks,&wb->mapping_node);
		wb->mapping_registered=false;
	}
	spinlock_unlock_irqrestore(&root->lifetime_lock,flags);
}

void buffer_release_retry(gendisk*d){
	gendisk*root=whole_disk(d);
	uintn_t flags=spinlock_lock_irqsave(&root->lifetime_lock);
	struct bdev_mapping*cache=root->buffers;
	for(list*at=cache?list_first(cache->writebacks):NULL;at;at=list_next(at)){
		struct buffer_writeback*wb=container_of(at,struct buffer_writeback,mapping_node);
		if(wb->release_event)wb->release_event(wb->release_context);
	}
	spinlock_unlock_irqrestore(&root->lifetime_lock,flags);
}

unsigned buffer_dirty_count(gendisk*d){
	gendisk*root=whole_disk(d);
	unsigned count=0;
	uintn_t flags=spinlock_lock_irqsave(&root->lifetime_lock);
	struct bdev_mapping*cache=root->buffers;
	for(list*at=cache?list_first(cache->writebacks):NULL;at;at=list_next(at))
		count+=container_of(at,struct buffer_writeback,mapping_node)->dirtied;
	spinlock_unlock_irqrestore(&root->lifetime_lock,flags);
	return count;
}

void buffer_written_flush(gendisk*d){
	gendisk*root=whole_disk(d);
	struct bdev_mapping*cache;
	uintn_t flags=spinlock_lock_irqsave(&root->lifetime_lock);
	cache=root->buffers;
	if(cache)cache->users++;
	spinlock_unlock_irqrestore(&root->lifetime_lock,flags);
	if(!cache)return;
	flush_work(&cache->written_work);
	bdev_mapping_put(root);
}

bool bdev_has_buffers(gendisk*d){
	unsigned block=d->logical_block_size?:BLOCK_SECTOR_SIZE;
	unsigned root=whole_disk(d)->logical_block_size?:BLOCK_SECTOR_SIZE;
	return block==root&&block>=BLOCK_SECTOR_SIZE&&PAGE_SIZE%block==0&&d->start_sector%(block/BLOCK_SECTOR_SIZE)==0;
}

/*
 * Read b together with the blocks next to it in its folio which d covers and the cache lacks.
 * The folio is locked; *filled gets the blocks which now hold what the medium has.
 */
static int fill_buffers(struct mbuf*b,uint64_t*filled){
	gendisk*d=b->disk;
	unsigned step=b->size/BLOCK_SECTOR_SIZE;
	unsigned first=b->offset/BLOCK_SECTOR_SIZE,end=first+step;
	sector_t base=b->page->index*SECTORS_PER_PAGE;
	uint64_t held=b->page->buffer_valid|b->page->buffer_dirty|b->page->buffer_pinned;
	while(first>=step&&base+first-step>=d->start_sector&&!(held&(1ULL<<(first-step))))first-=step;
	while(end<SECTORS_PER_PAGE&&base+end+step<=d->start_sector+d->capacity&&!(held&(1ULL<<end)))end+=step;
	if(end-first>step&&!blk_read(d,base+first-d->start_sector,
		(char*)page_to_virt(b->page)+first*BLOCK_SECTOR_SIZE,(end-first)*BLOCK_SECTOR_SIZE)){
		*filled=0;
		for(unsigned i=first;i<end;i+=step)*filled|=1ULL<<i;
		return 0;
	}
	/* A bad neighbour must not fail the block which was asked for. */
	*filled=buffer_bit(b);
	return blk_read(d,b->sector,(char*)page_to_virt(b->page)+b->offset,b->size);
}

static int lookup_buffer(gendisk*d,uint64_t generation,sector_t sector,bool read,struct mbuf*b){
	unsigned block=d->logical_block_size?:BLOCK_SECTOR_SIZE;
	if(block<BLOCK_SECTOR_SIZE||PAGE_SIZE%block)return EINVAL;
	unsigned sectors=block/BLOCK_SECTOR_SIZE;
	if(sector%sectors||sector>d->capacity||sectors>d->capacity-sector)return EIO;
	if(d->start_sector%sectors||sector>UINT64_MAX-d->start_sector)return EOVERFLOW;
	sector_t at=d->start_sector+sector;
	gendisk*root=whole_disk(d);
	uint64_t seq=blk_disk_sequence(d);
	int r;
	folio*f;
	for(gendisk*at=d;at;at=at->parent)
		if(at->readonly_policy&&(r=blk_readonly_check(at->readonly_policy,BIO_READ)))return r;
	struct bdev_mapping*cache=root->buffers;
	if(__atomic_load_n(&cache->mapping.nrpages,__ATOMIC_RELAXED)>=2048)
		filemap_trim_clean(&cache->mapping,&cache->reclaim_cursor,16);
	if((r=filemap_grab_folio(&cache->mapping,at/SECTORS_PER_PAGE,&f)))return r;
	*b=(struct mbuf){f,d,sector,(at%SECTORS_PER_PAGE)*BLOCK_SECTOR_SIZE,block};
	if(seq!=f->buffer_generation){
		/* Only the old mount can account for loss of its dirty blocks. */
		if(f->buffer_dirty){r=ESTALE;goto fail;}
		f->buffer_valid=0;
		f->buffer_pinned=0;
		f->buffer_invalidate=f->buffer_invalidate_keep_dirty=0;
		update_dirty(f,UINT64_MAX,false);
		f->buffer_generation=seq;
		xa_clear_mark(&cache->mapping.i_pages,f->index,XA_MARK_1);
	}
	uint64_t filled=0;
	if(read&&!(f->buffer_valid&buffer_bit(b))&&(r=fill_buffers(b,&filled)))goto fail;
	if((r=blk_disk_media_read_lock(d,generation)))goto fail;
	if(seq!=blk_disk_sequence(d)){
		blk_disk_media_read_unlock(d);
		r=ESTALE;
		goto fail;
	}
	f->buffer_valid|=filled;
	folio_mark_accessed(f);
	return 0;
fail:
	folio_unlock(f);
	folio_put(f);
	return r;
}

static int get_buffer(gendisk*d,uint64_t generation,sector_t sector,bool read,struct mbuf*b){
	int r=blk_disk_enter_tree(d);
	if(r)return r;
	if((r=lookup_buffer(d,generation,sector,read,b)))blk_disk_exit_tree(d);
	return r;
}

int sb_bread(gendisk*d,uint64_t generation,sector_t sector,struct mbuf*b){
	return get_buffer(d,generation,sector,true,b);
}

int sb_getblk(gendisk*d,uint64_t generation,sector_t sector,struct mbuf*b){
	return get_buffer(d,generation,sector,false,b);
}

static int write_mapping_buffers(struct buffer_writeback*wb);

/* Bytes from sector on, in whole folios and at most len, of which the cache holds no folio. */
static size_t uncached_bytes(gendisk*d,sector_t sector,size_t len){
	sector_t at=d->start_sector+sector;
	uint64_t first=at/SECTORS_PER_PAGE,index=first;
	size_t pages=MIN(len,(size_t)BUFFER_RUN_BYTES)/PAGE_SIZE;
	if(at%SECTORS_PER_PAGE||!pages)return 0;
	if(xa_find(&whole_disk(d)->buffers->mapping.i_pages,&index,first+pages-1,XA_PRESENT))
		pages=index-first;
	return pages*PAGE_SIZE;
}

/*
 * Move a range the cache holds no folio of in one request. A dirty block keeps its folio until
 * it is written back, so the medium has the newest data. Nothing is cached and no folio is
 * locked: reclaim waits for a folio with invalidate_lock held, which adding the next one takes.
 */
static int uncached_io(gendisk*d,uint64_t generation,sector_t sector,void*data,size_t len,
	void*holder,bool write,bool unprotected){
	int r=blk_disk_enter_tree(d);
	if(r)return r;
	uint64_t seq=blk_disk_sequence(d);
	if(!write)r=blk_read(d,sector,data,len);
	if(!r&&!(r=blk_disk_media_read_lock(d,generation))){
		if(seq!=blk_disk_sequence(d))r=ESTALE;
		else if(write)r=blk_write_owner_unprotected(
			d,sector,data,len,holder,unprotected);
		blk_disk_media_read_unlock(d);
	}
	/* A reader may have cached the old data meanwhile; let its folio go before returning. */
	if(write)buffer_written_flush(d);
	blk_disk_exit_tree(d);
	return r;
}

static int buffer_io(gendisk*d,uint64_t generation,uint64_t pos,void*data,size_t len,
	void*holder,bool write,bool unprotected,struct buffer_writeback*wb,size_t*done){
	unsigned block=d->logical_block_size?:BLOCK_SECTOR_SIZE;
	size_t total=0;
	int r=0;
	struct buffer_writeback*owner=wb;
	if(wb&&wb->synchronous)wb=NULL;
	if(done)*done=0;
	if(d->capacity>UINT64_MAX/BLOCK_SECTOR_SIZE)return EOVERFLOW;
	uint64_t bytes=d->capacity*BLOCK_SECTOR_SIZE;
	if(pos>bytes||len>bytes-pos)return EIO;
	uint8_t*bounce=NULL;
	if(write){
		for(gendisk*at=d;at;at=at->parent)
			if(at->readonly_policy&&(r=blk_readonly_check(at->readonly_policy,BIO_WRITE)))return r;
		if(blk_disk_read_only(d))return EROFS;
		if(!wb&&(pos%block||len%block)&&!(bounce=malloc(block)))return ENOMEM;
	}
	bool whole=!owner;
	while(total<len){
		struct mbuf b;
		unsigned inside=pos%block;
		size_t chunk=MIN(len-total,block-inside);
		sector_t sector=(pos-inside)/BLOCK_SECTOR_SIZE;
		size_t run=whole&&!inside?uncached_bytes(d,sector,len-total):0;
		/* A single folio is read through the cache, which fills it with one request too. */
		if(run>(write?block:PAGE_SIZE)){
			if(!uncached_io(d,generation,sector,(char*)data+total,run,holder,write,
				unprotected)){
				total+=run,pos+=run;
				continue;
			}
			/* Go block by block, to stop at the one which fails. */
			whole=false;
		}
		if(write&&!unprotected&&blk_write_protected_range_owner(
			d,sector,block/BLOCK_SECTOR_SIZE,holder)){r=EBUSY;break;}
		/* Drain under the mount mutex, before allocating or locking a folio. */
		if(wb&&wb->dirtied>=wb->dirty_limit){
			r=write_mapping_buffers(wb);
			if(r){errseq_set(&wb->error,-r);break;}
		}
		r=write&&chunk==block?sb_getblk(d,generation,sector,&b):sb_bread(d,generation,sector,&b);
		if(r)break;
		if(owner&&owner->diskseq!=blk_disk_sequence(d)){
			brelse(&b);
			r=ESTALE;
			break;
		}
		char*p=(char*)page_to_virt(b.page)+b.offset;
		if(write){
			const void*src=(char*)data+total;
			if(!wb&&(b.page->buffer_pinned&buffer_bit(&b)))r=EBUSY;
			else if(!wb){
				if(chunk!=block){
					memcpy(bounce,p,block);
					memcpy(bounce+inside,src,chunk);
					r=submit_buffer(&b,holder,bounce,unprotected);
				}else r=submit_buffer(&b,holder,src,unprotected);
			}
			if(!r&&wb)r=mark_buffer_dirty(&b,wb);
			if(!r){
				memcpy(p+inside,src,chunk);
				b.page->buffer_valid|=buffer_bit(&b);
				if(!wb)update_dirty(b.page,buffer_bit(&b),false);
			}
		}else memcpy((char*)data+total,p+inside,chunk);
		brelse(&b);
		if(r)break;
		total+=chunk,pos+=chunk;
	}
	free(bounce);
	if(done)*done=total;
	return r;
}

int mbuf_read(gendisk*d,uint64_t generation,uint64_t pos,void*data,size_t len,size_t*done){
	return buffer_io(d,generation,pos,data,len,NULL,false,false,NULL,done);
}

int mbuf_write(gendisk*d,uint64_t generation,uint64_t pos,const void*data,size_t len,
	void*holder,struct buffer_writeback*wb,bool unprotected,size_t*done){
	return buffer_io(d,generation,pos,(void*)data,len,holder,true,unprotected,wb,done);
}

static bool bdev_written_invalidate(
	gendisk*root,struct bdev_mapping*cache,sector_t first,sector_t end,
	int status,bool can_sleep
){
	uint64_t index=first/SECTORS_PER_PAGE,last=(end-1)/SECTORS_PER_PAGE;
	while(xa_find(&cache->mapping.i_pages,&index,last,XA_PRESENT)){
		folio*f;
		if(!filemap_get_folio(&cache->mapping,index,&f)){
			if(can_sleep){
				while(folio_lock(f))task_yield();
			}else if(!folio_trylock(f)){
				folio_put(f);
				return false;
			}
			uint64_t mask=0;
			for(unsigned i=0;i<SECTORS_PER_PAGE;i++){
				sector_t at=index*SECTORS_PER_PAGE+i;
				unsigned sectors=(root->logical_block_size?:BLOCK_SECTOR_SIZE)/BLOCK_SECTOR_SIZE;
				if(at<end&&(at>=first||first-at<sectors))mask|=1ULL<<i;
			}
			if(f->mapping==&cache->mapping){
				if(status||f->buffer_generation!=blk_disk_sequence(root))mask&=~f->buffer_dirty;
				f->buffer_valid&=~mask;
				update_dirty(f,mask,false);
			}
			folio_unlock(f);
			folio_put(f);
		}
		if(index++==last)break;
	}
	return true;
}

static void bdev_written_defer(
	gendisk*root,struct bdev_mapping*cache,sector_t first,sector_t end,int status
){
	uint64_t index=first/SECTORS_PER_PAGE,last=(end-1)/SECTORS_PER_PAGE;
	unsigned sectors=(root->logical_block_size?:BLOCK_SECTOR_SIZE)/BLOCK_SECTOR_SIZE;
	/* A discard can span the whole device; visit cached folios only. */
	while(xa_find(&cache->mapping.i_pages,&index,last,XA_PRESENT)){
		folio*f;
		if(!filemap_get_folio(&cache->mapping,index,&f)){
			uint32_t bits=0;
			for(unsigned i=0;i<SECTORS_PER_PAGE;i++){
				sector_t at=index*SECTORS_PER_PAGE+i;
				if(at<end&&(at>=first||first-at<sectors))bits|=1U<<i;
			}
			if(f->mapping==&cache->mapping&&bits){
				__atomic_fetch_or(&f->buffer_invalidate,bits,__ATOMIC_ACQ_REL);
				if(status)__atomic_fetch_or(&f->buffer_invalidate_keep_dirty,bits,__ATOMIC_ACQ_REL);
				xa_set_mark(&cache->mapping.i_pages,index,XA_MARK_1);
			}
			folio_put(f);
		}
		if(index++==last)break;
	}
}

static void bdev_written_invalidate_pending(gendisk*root,struct bdev_mapping*cache){
	uint64_t index=0;
	while(xa_find(&cache->mapping.i_pages,&index,UINT64_MAX,XA_MARK_1)){
		folio*f;
		if(!filemap_get_folio(&cache->mapping,index,&f)){
			while(folio_lock(f))task_yield();
			if(f->mapping==&cache->mapping){
				uint32_t bits=__atomic_exchange_n(&f->buffer_invalidate,0,__ATOMIC_ACQ_REL);
				uint32_t keep=__atomic_exchange_n(&f->buffer_invalidate_keep_dirty,0,__ATOMIC_ACQ_REL);
				if(f->buffer_generation!=blk_disk_sequence(root))keep|=f->buffer_dirty;
				bits&=~keep;
				f->buffer_valid&=~bits;
				update_dirty(f,bits,false);
				if(!__atomic_load_n(&f->buffer_invalidate,__ATOMIC_ACQUIRE))
					xa_clear_mark(&cache->mapping.i_pages,index,XA_MARK_1);
			}else xa_clear_mark(&cache->mapping.i_pages,index,XA_MARK_1);
			folio_unlock(f);
			folio_put(f);
		}
		if(index!=UINT64_MAX)index++;
	}
}

static void bdev_written_workfn(work_struct*work){
	struct bdev_mapping*cache=container_of(work,struct bdev_mapping,written_work);
	gendisk*root=cache->root;
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&cache->written_lock);
		if(!cache->written_pending){
			cache->written_busy=false;
			spinlock_unlock_irqrestore(&cache->written_lock,flags);
			bdev_mapping_put(root);
			return;
		}
		cache->written_pending=false;
		spinlock_unlock_irqrestore(&cache->written_lock,flags);
		bdev_written_invalidate_pending(root,cache);
	}
}

/* A device or filesystem data write may alias cached metadata on a partition. */
void bdev_written(bio*b){
	gendisk*root=whole_disk(b->disk);
	struct bdev_mapping*cache;
	sector_t first,end;
	uintn_t lifetime_flags=spinlock_lock_irqsave(&root->lifetime_lock);
	if((cache=root->buffers))cache->users++;
	spinlock_unlock_irqrestore(&root->lifetime_lock,lifetime_flags);
	if(!cache)return;
	first=b->disk->start_sector+b->sector;
	end=first+b->bytes/BLOCK_SECTOR_SIZE;
	if(end>first){
		if(!bdev_written_invalidate(root,cache,first,end,b->status,false)){
			bool queue=false;
			bdev_written_defer(root,cache,first,end,b->status);
			uintn_t flags=spinlock_lock_irqsave(&cache->written_lock);
			if(!cache->written_pending){
				cache->written_pending=true;
			}
			if(!cache->written_busy)cache->written_busy=true,queue=true;
			spinlock_unlock_irqrestore(&cache->written_lock,flags);
			if(queue)queue_work(written_wq,&cache->written_work);
			else bdev_mapping_put(root);
			return;
		}
	}
	bdev_mapping_put(root);
}

static int sync_range(struct buffer_writeback*wb,sector_t start,sector_t end,unsigned*discarded){
	gendisk*d=wb->disk;
	if(start==end)return 0;
	struct buffer_range range={wb,start+d->start_sector,end+d->start_sector,discarded!=NULL,0};
	int r=filemap_writepages(&whole_disk(d)->buffers->mapping,range.first/SECTORS_PER_PAGE,
		(range.end-1)/SECTORS_PER_PAGE,&range);
	if(discarded)*discarded+=range.discarded;
	return r;
}

static int write_mapping_buffers(struct buffer_writeback*wb){
	/* Reject stale mounts before the no-work path can flush a new medium. */
	if(wb->diskseq!=blk_disk_sequence(wb->disk))return ESTALE;
	if(!wb->pending)return 0;
	if(wb->read_only&&*wb->read_only)return EROFS;
	bool barrier=whole_disk(wb->disk)->write_caching;
	int r=barrier?blk_flush(wb->disk):0;
	if(r)return r;
	r=sync_range(wb,0,wb->split,NULL);
	if(!r&&barrier&&wb->split)r=blk_flush(wb->disk);
	if(!r)r=sync_range(wb,wb->split,wb->capacity,NULL);
	/* Alias writes and partial drains may have freed credits early. */
	if(!r)wb->pending=false,wb->dirtied=0;
	return r;
}

int sync_mapping_buffers(struct buffer_writeback*wb){
	int r=write_mapping_buffers(wb);
	int previous=-errseq_check_and_advance(&wb->error,&wb->since);
	return r?:previous;
}

int buffer_discard_dirty(struct buffer_writeback*wb){
	unsigned discarded=0;
	int r;
	if(!wb||!wb->disk)RET(EINVAL);
	if(!wb->read_only||!*wb->read_only)RET(EPERM);
	if(wb->diskseq!=blk_disk_sequence(wb->disk))RET(ESTALE);
	if(!wb->pending)return 0;
	r=sync_range(wb,0,wb->capacity,&discarded);
	if(!r){
		wb->pending=false;
		wb->dirtied=0;
		wb->retry_ms=0;
		log_debug("%s: discarded %u dirty metadata blocks during read-only teardown",
			wb->disk->name,discarded);
	}
	return r;
}

int buffer_invalidate_buffers(struct buffer_writeback*wb){
	gendisk*root;
	if(!wb||!wb->disk)return EINVAL;
	root=whole_disk(wb->disk);
	if(!root->buffers)return 0;
	return filemap_invalidate(&root->buffers->mapping);
}

int buffer_discard_disk(gendisk*d){
	gendisk*root=whole_disk(d);
	if(!root)return EINVAL;
	return root->buffers?filemap_invalidate(&root->buffers->mapping):0;
}

static void writeback_work(work_struct*work){
	struct buffer_writeback*wb=container_of(to_delayed_work(work),struct buffer_writeback,work);
	mutex_lock_uninterruptible(wb->lock);
	int r=write_mapping_buffers(wb);
	if(r){
		bool read_only=wb->read_only&&*wb->read_only;
		if(!(r==EROFS&&read_only))errseq_set(&wb->error,-r);
		/* Keep dirty buffers for the next explicit sync or dirtying event.
		 * Failed writeback must not create an idle periodic wakeup. */
		wb->retry_ms=0;
	}else wb->retry_ms=0;
	mutex_unlock(wb->lock);
	if(wb->release_event)wb->release_event(wb->release_context);
}

int buffer_parse_mount_options(const char*options,char*out,size_t capacity,
	unsigned*dirty_limit){
	static const char prefix[]="mbuf_dirty_limit=";
	unsigned limit=0;
	size_t used=0;
	bool have=false,found=false;
	if(!out||!capacity)return EINVAL;
	out[0]=0;
	if(dirty_limit)*dirty_limit=0;
	if(!options||!options[0])return 0;
	for(const char*at=options;;){
		const char*end=strchr(at,',');
		size_t length=end?(size_t)(end-at):strlen(at);
		if(!length)return EINVAL;
		if(length>=sizeof(prefix)-1&&!strncmp(at,prefix,sizeof(prefix)-1)){
			const char*p=at+sizeof(prefix)-1,*stop=at+length;
			if(found||p==stop)return EINVAL;
			found=true;
			for(;p<stop;p++){
				if(*p<'0'||*p>'9'||limit>(65536U-(*p-'0'))/10)return EINVAL;
				limit=limit*10+(*p-'0');
			}
			if(!limit)return EINVAL;
		}else{
			size_t needed=used+(have?1U:0U)+length+1U;
			if(needed>capacity)return EINVAL;
			if(have)out[used++]=',';
			memcpy(out+used,at,length);
			used+=length;
			have=true;
		}
		if(!end)break;
		at=end+1;
	}
	out[used]=0;
	if(dirty_limit)*dirty_limit=limit;
	return 0;
}

int buffer_writeback_init_limit(struct buffer_writeback*wb,gendisk*d,mutex*lock,
	void*holder,uint64_t generation,unsigned limit){
	if(!limit)limit=1024;
	mutex_lock_uninterruptible(&workers_lock);
	if(!writeback_wq)writeback_wq=alloc_workqueue("writeback",0,2);
	mutex_unlock(&workers_lock);
	if(!writeback_wq)return ENOMEM;
	int r=bdev_mapping_get(d);
	if(r)return r;
	*wb=(struct buffer_writeback){.disk=d,.lock=lock,.holder=holder,.generation=generation,
		.diskseq=blk_disk_sequence(d),.capacity=d->capacity,.dirty_limit=limit};
	INIT_DELAYED_WORK(&wb->work,writeback_work);
	buffer_writeback_register(wb,d);
	return 0;
}

int buffer_writeback_init(struct buffer_writeback*wb,gendisk*d,mutex*lock,
	void*holder,uint64_t generation,const char*options){
	char rest[64];
	unsigned limit=0;
	int r=buffer_parse_mount_options(options,rest,sizeof(rest),&limit);
	if(r)return r;
	if(rest[0])return EINVAL;
	return buffer_writeback_init_limit(wb,d,lock,holder,generation,limit);
}

/* Called under the mount mutex. Only a lost medium authorizes discard. */
int buffer_shutdown_result(struct buffer_writeback*wb,int error,bool*finished){
	gendisk*d=wb->disk;
	unsigned discarded=0;
	bool lost=!blk_disk_media_present(d)||wb->diskseq!=blk_disk_sequence(d)||
		wb->generation!=blk_disk_media_generation(d);
	if(lost){
		error=blk_disk_media_present(d)?ESTALE:ENOMEDIUM;
		int r=sync_range(wb,0,wb->capacity,&discarded);
		/* A gone device was reported once for all of its volumes. */
		if(blk_disk_is_gone(d))log_debug("%s: medium lost: discarded %u dirty metadata blocks (error %d)",
			d->name,discarded,error);
		else log_error("%s: medium lost: discarded %u dirty metadata blocks (error %d)",
			d->name,discarded,error);
		if(r){*finished=false;return r;}
		wb->pending=false,wb->dirtied=0;
	}else if(error&&!wb->failure_logged){
		/* A pending release tries again; only its first failure is news. */
		wb->failure_logged=true;
		log_error("%s: final writeback failed (%d); discarded 0 dirty metadata blocks",
			d->name,error);
	}
	*finished=wb->shutdown=lost||!error;
	return error;
}

void buffer_writeback_destroy(struct buffer_writeback*wb){
	if(!wb->disk)return;
	cancel_delayed_work_sync(&wb->work);
	WARN_ON(wb->pending);
	buffer_writeback_unregister(wb);
	bdev_mapping_put(wb->disk);
	wb->disk=NULL;
}
