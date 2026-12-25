/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Shared memory objects behind memfd and System V segments. The object is a
 * sparse page array owned by one anonymous file: duplicated descriptors,
 * forked children, SCM_RIGHTS transfers and attached segments all share that
 * file, so the object lives exactly as long as the file. Pages are created on
 * first write or first writable fault and read as zeroes until then.
 */

#define TAG "shmem"
#include<errno.h>
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/page.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/mempolicy.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/swap.h>
#include<kernel/storage/block.h>
#include<kernel/task/cgroup.h>
#include<kernel/task/task-api.h>
#include<kernel/core/cmdline.h>

#ifdef CONFIG_SELFTEST
static bool shmem_owner_race_pause;
REGISTER_CMDLINE(shmem_owner_race_pause){
	.key="shmem_owner_race_pause",
	.type=cmd_cb_bool,
	.target.boolean=&shmem_owner_race_pause,
	.val_len=sizeof(shmem_owner_race_pause),
};
#endif

#ifdef CONFIG_SELFTEST
static bool shmem_kmap_fail_after_first;
REGISTER_CMDLINE(shmem_kmap_fail_after_first){
	.key="shmem_kmap_fail_after_first",
	.type=cmd_cb_bool,
	.target.boolean=&shmem_kmap_fail_after_first,
	.val_len=sizeof(shmem_kmap_fail_after_first),
};
#endif

typedef struct shmem_object{
	/* Taken inside a VMA lock on the fault path, so nothing below may sleep. */
	spinlock lock;
	spinlock refs_lock;
	size_t size;
	page**pages;
	size_t page_slots;
	void*uncached;
	unsigned refs;
	unsigned cache_refs;
	unsigned charge_refs;
	unsigned active_refs;
	bool cache_releasing;
	bool charge_releasing;
	// SHMEM_SEAL_*, under lock, only ever added to
	unsigned seals;
	mempolicy_t*mempolicy;
	struct address_space mapping;
}shmem_object;

static const file_operations shmem_file_ops;
static const file_operations shmem_uncached_ops;
static int shmem_read_folio(struct address_space*m,folio*f);
static const struct address_space_operations shmem_filemap_aops={
	.read_folio=shmem_read_folio,
};
static bool shmem_drop_page(page*p,bool from_cache);
static void shmem_object_release_owned_pages(shmem_object*object);

static void shmem_object_destroy(shmem_object*object);
static void shmem_object_unref(shmem_object*object);

static void shmem_object_cache_ref(void*data){
	shmem_object*object=data;
	if(!object)return;
	spinlock_lock(&object->refs_lock);
	object->refs++;
	object->cache_refs++;
	spinlock_unlock(&object->refs_lock);
}

static void shmem_object_cache_unref(void*data){
	shmem_object*object=data;
	if(!object)return;
	spinlock_lock(&object->refs_lock);
	if(object->cache_refs)object->cache_refs--;
	spinlock_unlock(&object->refs_lock);
	shmem_object_unref(object);
}

static void shmem_object_unref(shmem_object*object){
	bool release=false,free_object=false;
	if(!object)return;
	spinlock_lock(&object->refs_lock);
	/* Charged pages keep the object alive until their charge is released. */
	if(!object->charge_releasing&&!object->active_refs&&
		(object->charge_refs||object->cache_refs)&&
		object->refs==object->charge_refs+object->cache_refs+1){
		object->charge_releasing=true;
		object->refs++;
		release=true;
	}
	if(--object->refs==0)free_object=true;
	spinlock_unlock(&object->refs_lock);
	if(release){
		shmem_object_release_owned_pages(object);
		spinlock_lock(&object->refs_lock);
		object->charge_releasing=false;
		if(--object->refs==0)free_object=true;
		spinlock_unlock(&object->refs_lock);
	}
	if(free_object)shmem_object_destroy(object);
}

static void shmem_object_reclaim_put(void*data){
	shmem_object*object=data;
	if(object){
		spinlock_lock(&object->refs_lock);
		if(object->charge_refs)object->charge_refs--;
		spinlock_unlock(&object->refs_lock);
	}
	shmem_object_unref(object);
}

static void shmem_object_reclaim_get(void*data){
	shmem_object*object=data;
	if(!object)return;
	spinlock_lock(&object->refs_lock);
	object->refs++;
	object->active_refs++;
	spinlock_unlock(&object->refs_lock);
}

static void shmem_object_reclaim_active_put(void*data){
	shmem_object*object=data;
	if(object){
		spinlock_lock(&object->refs_lock);
		if(object->active_refs)object->active_refs--;
		spinlock_unlock(&object->refs_lock);
	}
	shmem_object_unref(object);
}

static void shmem_object_release_owned_pages(shmem_object*object){
	if(!object)return;
	for(size_t i=0;i<object->page_slots;i++){
		page*p;
		spinlock_lock(&object->lock);
		p=object->pages[i];
		object->pages[i]=NULL;
		spinlock_unlock(&object->lock);
		if(p){
			cgroup_memory_clear_file_reclaim(p);
			if(page_ref_dec(p)==0)free_page(p);
		}
	}
	mm_file_cache_discard_owner(object);
}

#ifdef CONFIG_MM_SELFTEST
static bool shmem_test_fail_page;

void shmem_test_fail_next_page(void){
	__atomic_store_n(&shmem_test_fail_page,true,__ATOMIC_RELEASE);
}
#endif

static int shmem_offset_to_size(uint64_t offset,size_t*size){
	size_t narrowed;
	if(offset>=SHMEM_SIZE_MAX)return EFBIG;
	narrowed=(size_t)offset;
	if((uint64_t)narrowed!=offset)return EFBIG;
	*size=narrowed;
	return 0;
}

static int shmem_file_offset_to_size(file*fo,off_t*pos,size_t*size){
	off_t offset=file_io_offset(fo,pos);
	if(offset<0)return EINVAL;
	return shmem_offset_to_size((uint64_t)offset,size);
}

static shmem_object*shmem_file_object(const file*fo){
	if(unlikely(!fo||(fo->ops!=&shmem_file_ops&&fo->ops!=&shmem_uncached_ops)))return NULL;
	return fo->private;
}

bool shmem_file_is(const file*fo){
	return shmem_file_object(fo)!=NULL;
}

int shmem_file_set_mempolicy(file*fo,mempolicy_t*policy){
	shmem_object*object=shmem_file_object(fo);
	mempolicy_t*old;
	if(!object)RET(EINVAL);
	policy=mempolicy_ref(policy);
	spinlock_lock(&object->lock);
	old=object->mempolicy;
	object->mempolicy=policy;
	spinlock_unlock(&object->lock);
	mempolicy_put(old);
	return 0;
}

mempolicy_t*shmem_file_get_mempolicy(file*fo){
	shmem_object*object=shmem_file_object(fo);
	mempolicy_t*policy;
	if(!object)return NULL;
	spinlock_lock(&object->lock);
	policy=mempolicy_ref(object->mempolicy);
	spinlock_unlock(&object->lock);
	return policy;
}

int shmem_file_page_count(file*fo,page*p){
	shmem_object*object=shmem_file_object(fo);
	int count=0;
	if(!object||!p)RET(EINVAL);
	spinlock_lock(&object->lock);
	for(size_t i=0;i<object->page_slots;i++)count+=object->pages[i]==p;
	spinlock_unlock(&object->lock);
	return count;
}

int shmem_file_exchange_page(file*fo,page*old,page*new){
	shmem_object*object=shmem_file_object(fo);
	int replaced=0;
	if(!object||!old||!new)RET(EINVAL);
	spinlock_lock(&object->lock);
	for(size_t i=0;i<object->page_slots;i++)if(object->pages[i]==old){
		object->pages[i]=new;
		replaced=1;
		break;
	}
	spinlock_unlock(&object->lock);
	return replaced;
}

bool shmem_file_uncached(file*fo){
	shmem_object*object=shmem_file_object(fo);
	return object&&object->uncached;
}

/* Grow the page array so index is addressable. The object lock is held. */
static int shmem_ensure_slots(shmem_object*object,size_t index){
	size_t want;
	page**pages;
	if(index<object->page_slots)return 0;
	want=object->page_slots?object->page_slots*2U:8U;
	while(want<=index){
		if(want>SIZE_MAX/2U/sizeof(page*))RET(ENOMEM);
		want*=2U;
	}
	if(unlikely(!(pages=mm_slab_alloc_flags(want*sizeof(page*),0))))RET(ENOMEM);
	memzero(pages,want*sizeof(page*));
	if(object->pages){
		memcpy(pages,object->pages,object->page_slots*sizeof(page*));
		free(object->pages);
	}
	object->pages=pages;
	object->page_slots=want;
	return 0;
}

/* Whether reclaim has put away the page holding byte offset. */
static bool shmem_page_away(shmem_object*object,size_t offset){
	return mm_file_cache_peek(object,offset/PAGE_SIZE,NULL);
}

/*
 * The page holding byte offset, created when asked, or when it was put away: without
 * memory that is NULL too, and shmem_page_away() true. The object lock is held.
 */
static page*shmem_page(shmem_object*object,size_t offset,bool create){
	size_t index=offset/PAGE_SIZE;
	page*p;
	cgroup*origin=NULL;
	if(index<object->page_slots&&object->pages[index])return object->pages[index];
	if(!create&&!shmem_page_away(object,offset))return NULL;
	if(unlikely(shmem_ensure_slots(object,index)!=0))return NULL;
	if(unlikely(!(p=mempolicy_alloc_page(
		object->mempolicy,index,true,0
	))))return NULL;
	if(mm_file_cache_peek(object,index,&origin)){
		if(unlikely(cgroup_memory_charge_page_to(p,CGROUP_MEMORY_FILE,origin))){
			cgroup_put(origin);
			free_page(p);
			return NULL;
		}
		cgroup_put(origin);
		if(!mm_file_cache_take(object,index,page_to_virt(p)))
			memzero(page_to_virt(p),PAGE_SIZE);
	}else if(unlikely(cgroup_memory_charge_page(p,CGROUP_MEMORY_FILE))){
		free_page(p);
		return NULL;
	}else memzero(page_to_virt(p),PAGE_SIZE);
	spinlock_lock(&object->refs_lock);
	object->refs++;
	object->charge_refs++;
	spinlock_unlock(&object->refs_lock);
	cgroup_memory_set_file_reclaim_ref_active(
		p,shmem_drop_page,object,shmem_object_reclaim_get,
		shmem_object_reclaim_put,shmem_object_reclaim_active_put
	);
	object->pages[index]=p;
	return p;
}

static bool shmem_drop_page(page*p,bool from_cache){
	shmem_object*object;
	bool found=false,drop_cache_ref=false;
	cgroup*origin;
	if(!p||!(object=cgroup_memory_file_data(p)))return false;
	origin=cgroup_memory_page_group(p);
	spinlock_lock(&object->lock);
#ifdef CONFIG_SELFTEST
	if(__atomic_load_n(&shmem_owner_race_pause,__ATOMIC_ACQUIRE))
		task_msleep(100);
#endif
	for(size_t i=0;i<object->page_slots;i++){
		if(object->pages[i]!=p)continue;
		if(page_ref_read(p)!=(from_cache?2:1))break;
		shmem_object_cache_ref(object);
		if(!mm_file_cache_store(
			object,i,page_to_virt(p),origin,shmem_object_cache_unref
		)){
			object->pages[i]=NULL;
			found=true;
		}else drop_cache_ref=true;
		break;
	}
	spinlock_unlock(&object->lock);
	if(drop_cache_ref)shmem_object_cache_unref(object);
	cgroup_put(origin);
	return found;
}

static void*shmem_address(shmem_object*object,page*p,size_t offset){
	return object->uncached?(uint8_t*)object->uncached+round_down(offset,PAGE_SIZE):page_to_virt(p);
}

/* Drop the object's reference to every page past size. The object lock is held. */
static void shmem_drop_tail(shmem_object*object,size_t size){
	size_t first=round_up(size,PAGE_SIZE)/PAGE_SIZE;
	for(size_t index=first;index<object->page_slots;index++){
		page*p=object->pages[index];
		if(!p){
			mm_file_cache_discard(object,index);
			continue;
		}
		object->pages[index]=NULL;
		if(page_ref_dec(p)==0)free_page(p);
	}
	/* A regrown object must read zeroes where the old tail was. */
	if(size%PAGE_SIZE&&size/PAGE_SIZE<object->page_slots){
		page*p=object->pages[size/PAGE_SIZE];
		if(p)memzero((uint8_t*)shmem_address(object,p,size)+size%PAGE_SIZE,PAGE_SIZE-size%PAGE_SIZE);
		else mm_file_cache_zero_tail(object,size/PAGE_SIZE,size%PAGE_SIZE);
	}
}

static void shmem_object_destroy(shmem_object*object){
	if(!object)return;
	filemap_destroy(&object->mapping);
	if(object->uncached){
		for(size_t i=0;i<object->page_slots;i++)if(object->pages[i])
			cache_inv_data(page_to_virt(object->pages[i]),PAGE_SIZE);
		vfree(object->uncached);
	}
	spinlock_lock(&object->lock);
	shmem_drop_tail(object,0);
	spinlock_unlock(&object->lock);
	mempolicy_put(object->mempolicy);
	free(object->pages);
	free(object);
}

static int shmem_read_folio(struct address_space*m,folio*f){
	shmem_object*object=m?m->private:NULL;
	page*p;
	if(!object||!f)return EINVAL;
	spinlock_lock(&object->lock);
	if(f->index*PAGE_SIZE>=object->size){
		spinlock_unlock(&object->lock);
		return ENXIO;
	}
	p=shmem_page(object,f->index*PAGE_SIZE,false);
	if(!p&&shmem_page_away(object,f->index*PAGE_SIZE)){
		spinlock_unlock(&object->lock);
		return ENOMEM;
	}
	if(p)memcpy(page_to_virt(f),shmem_address(object,p,f->index*PAGE_SIZE),PAGE_SIZE);
	else memzero(page_to_virt(f),PAGE_SIZE);
	spinlock_unlock(&object->lock);
	return 0;
}

static int shmem_close(file*fo){
	shmem_object*object=shmem_file_object(fo);
	if(!object)return 0;
	fo->private=NULL;
	shmem_object_unref(object);
	return 0;
}

static int shmem_read(
	file*fo,void*buffer,size_t to_read,size_t*reads,off_t*pos
){
	shmem_object*object=shmem_file_object(fo);
	size_t offset,left,done=0;
	int r;
	if(unlikely(!object||!buffer||!reads))RET(EINVAL);
	if(unlikely((r=shmem_file_offset_to_size(fo,pos,&offset))!=0))RET(r);
	spinlock_lock(&object->lock);
	left=offset<object->size?MIN(to_read,object->size-offset):0;
	while(left>0){
		size_t chunk=MIN(left,PAGE_SIZE-(offset%PAGE_SIZE));
		page*p=shmem_page(object,offset,false);
		if(!p&&shmem_page_away(object,offset)){
			spinlock_unlock(&object->lock);
			RET(ENOMEM);
		}
		if(p)memcpy((uint8_t*)buffer+done,(uint8_t*)shmem_address(object,p,offset)+offset%PAGE_SIZE,chunk);
		else memzero((uint8_t*)buffer+done,chunk);
		offset+=chunk,done+=chunk,left-=chunk;
	}
	spinlock_unlock(&object->lock);
	file_io_advance(fo,pos,done);
	*reads=done;
	return 0;
}

static int shmem_write(
	file*fo,const void*buffer,size_t to_write,size_t*writes,off_t*pos
){
	shmem_object*object=shmem_file_object(fo);
	size_t offset,left,done=0,start;
	off_t current;
	int r;
	if(unlikely(!object||!buffer||!writes))RET(EINVAL);
	current=file_io_offset(fo,pos);
	if(unlikely(current<0))RET(EINVAL);
	if(unlikely((r=shmem_offset_to_size((uint64_t)current,&offset))!=0))RET(r);
	if(unlikely((uint64_t)to_write>SHMEM_SIZE_MAX-(uint64_t)current||
		to_write>SIZE_MAX-offset))RET(EFBIG);
	start=offset;
	if((r=filemap_write_lock(&object->mapping)))return r;
	spinlock_lock(&object->lock);
	left=to_write;
	// sealed against growing: a write past the end does not happen at all
	if((object->seals&SHMEM_SEAL_GROW)&&to_write&&offset+to_write>object->size){
		spinlock_unlock(&object->lock);
		filemap_write_unlock(&object->mapping);
		RET(EPERM);
	}
	while(left>0){
		size_t chunk=MIN(left,PAGE_SIZE-(offset%PAGE_SIZE));
		page*p=shmem_page(object,offset,true);
		if(unlikely(!p)){
			if(done)break;
			spinlock_unlock(&object->lock);
			filemap_write_unlock(&object->mapping);
			RET(ENOSPC);
		}
		memcpy((uint8_t*)shmem_address(object,p,offset)+offset%PAGE_SIZE,(const uint8_t*)buffer+done,chunk);
		offset+=chunk,done+=chunk,left-=chunk;
	}
	if(offset>object->size)object->size=offset;
	spinlock_unlock(&object->lock);
	file_io_advance(fo,pos,done);
	*writes=done;
	if(done){
		filemap_write_end_locked(&object->mapping,start,offset);
	}
	filemap_write_unlock(&object->mapping);
	return r;
}

static int shmem_read_direct(
	file*fo,void*buffer,size_t length,size_t*done,off_t*pos
){
	return shmem_read(fo,buffer,length,done,pos);
}

static int shmem_write_direct(
	file*fo,const void*buffer,size_t length,size_t*done,off_t*pos
){
	return shmem_write(fo,buffer,length,done,pos);
}

static size_t shmem_direct_alignment(file*fo){
	(void)fo;
	return BLOCK_SECTOR_SIZE;
}

static int shmem_sync(file*fo){
	return fo?0:EINVAL;
}

static int shmem_truncate(file*fo,uint64_t size){
	shmem_object*object=shmem_file_object(fo);
	size_t old;
	if(unlikely(!object))RET(EBADF);
	if(unlikely(size>SIZE_MAX))RET(EFBIG);
#if WORD_SIZE==8
	if(unlikely(size>SHMEM_SIZE_MAX))RET(EFBIG);
#endif
	int r=filemap_truncate_lock(&object->mapping);
	if(r)return r;
	spinlock_lock(&object->lock);
	old=object->size;
	// what it was sealed against: whoever maps it relies on that size
	if((size<old&&(object->seals&SHMEM_SEAL_SHRINK))||(size>old&&(object->seals&SHMEM_SEAL_GROW))){
		spinlock_unlock(&object->lock);
		filemap_truncate_unlock(&object->mapping);
		RET(EPERM);
	}
	shmem_drop_tail(object,size);
	object->size=size;
	spinlock_unlock(&object->lock);
	/*
	 * Direct mappings of this object are invalidated by filemap_truncate_locked().
	 * Views onto it are sealed against shrinking (ipcbus windows) or map the
	 * backing file itself (audio, media), so no view walk is needed here.
	 */
	r=filemap_truncate_locked(&object->mapping,size);
	filemap_truncate_unlock(&object->mapping);
	fo->mapping_truncate_done=true;
	return r;
}

/* One page at a time, like tmpfs: the fault path maps a single page per call. */
static int shmem_map_common(
	file*fo,uintptr_t*address,off_t offset,size_t length,file_flag flag,page**held
){
	shmem_object*object=shmem_file_object(fo);
	page*p;
	size_t map_offset;
	int r;
	if(unlikely(!object||!address))RET(EINVAL);
	if(unlikely(offset<0||length==0))RET(EINVAL);
	if(unlikely((r=shmem_offset_to_size((uint64_t)offset,&map_offset))!=0))RET(r);
	if(unlikely((uint64_t)length>SHMEM_SIZE_MAX-(uint64_t)offset||
		length>SIZE_MAX-map_offset))RET(EFBIG);
	if(unlikely((map_offset%PAGE_SIZE)+length>PAGE_SIZE))RET(ENOTSUP);
	spinlock_lock(&object->lock);
	if(unlikely(map_offset>=object->size||length>object->size-map_offset)){
		spinlock_unlock(&object->lock);
		RET(EINVAL);
	}
	/* A read fault creates the page too, so later writers share it. */
	p=shmem_page(object,map_offset,true);
	if(p&&held){
		if(unlikely(page_ref_inc(p)<=1)){
			spinlock_unlock(&object->lock);
			RET(EFAULT);
		}
		*held=p;
	}
	spinlock_unlock(&object->lock);
	(void)flag;
	if(unlikely(!p))RET(ENOMEM);
	*address=(uintptr_t)shmem_address(object,p,map_offset)+map_offset%PAGE_SIZE;
	return 0;
}

static int shmem_map(file*fo,uintptr_t*address,off_t offset,size_t length,file_flag flag){
	return shmem_map_common(fo,address,offset,length,flag,NULL);
}

static int shmem_map_ref(
	file*fo,uintptr_t*address,off_t offset,size_t length,file_flag flag,page**held
){
	if(unlikely(!held))RET(EINVAL);
	*held=NULL;
	return shmem_map_common(fo,address,offset,length,flag,held);
}

static int shmem_get_size(file*fo,size_t*size){
	shmem_object*object=shmem_file_object(fo);
	if(unlikely(!object||!size))RET(EINVAL);
	spinlock_lock(&object->lock);
	*size=object->size;
	spinlock_unlock(&object->lock);
	return 0;
}

static int shmem_set_pos(file*fo,off_t pos){
	if(unlikely(!fo||pos<0))RET(EINVAL);
	fo->pos=pos;
	return 0;
}

static int shmem_get_pos(file*fo,off_t*pos){
	if(unlikely(!fo||!pos))RET(EINVAL);
	*pos=fo->pos;
	return 0;
}

static const file_operations shmem_file_ops={
	.close=shmem_close,
	.read=shmem_read,
	.write=shmem_write,
	.read_direct=shmem_read_direct,
	.write_direct=shmem_write_direct,
	.direct_alignment=shmem_direct_alignment,
	.sync=shmem_sync,
	.positional_io=true,
	.map=shmem_map,
	.map_ref=shmem_map_ref,
	.truncate=shmem_truncate,
	.set_pos=shmem_set_pos,
	.get_pos=shmem_get_pos,
	.get_size=shmem_get_size,
};

static const file_operations shmem_uncached_ops={
	.close=shmem_close,
	.read=shmem_read,
	.write=shmem_write,
	.read_direct=shmem_read_direct,
	.write_direct=shmem_write_direct,
	.direct_alignment=shmem_direct_alignment,
	.sync=shmem_sync,
	.positional_io=true,
	.map=shmem_map,
	.map_ref=shmem_map_ref,
	.truncate=shmem_truncate,
	.set_pos=shmem_set_pos,
	.get_pos=shmem_get_pos,
	.get_size=shmem_get_size,
	.map_uncached=true,
};

int shmem_get_seals(file*fo,unsigned*seals){
	shmem_object*object=shmem_file_object(fo);
	if(unlikely(!object||!seals))RET(EINVAL);
	spinlock_lock(&object->lock);
	*seals=object->seals;
	spinlock_unlock(&object->lock);
	return 0;
}

int shmem_add_seals(file*fo,unsigned seals){
	shmem_object*object=shmem_file_object(fo);
	int r=0;
	if(unlikely(!object))RET(EINVAL);
	// WRITE needs every writable mapping known, which nothing here keeps
	if(seals&~(SHMEM_SEAL_SEAL|SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW))RET(EINVAL);
	// as on Linux: only a descriptor that may write may seal
	if(!has_bit(fo->flags,FILE_WRITE))RET(EPERM);
	spinlock_lock(&object->lock);
	if(object->seals&SHMEM_SEAL_SEAL)r=EPERM;
	else object->seals|=seals;
	spinlock_unlock(&object->lock);
	if(r)RET(r);
	return 0;
}

void shmem_allow_sealing(file*fo){
	shmem_object*object=shmem_file_object(fo);
	if(!object)return;
	spinlock_lock(&object->lock);
	object->seals&=~SHMEM_SEAL_SEAL;
	spinlock_unlock(&object->lock);
}

struct shmem_kmapping{
	void*base;
	file*backing;
	size_t npages;
	// one reference each, the mapping's own
	page*pages[];
};

static void shmem_kmapping_drop(shmem_kmapping*m,size_t held){
	for(size_t i=0;i<held;i++)
		if(page_ref_dec(m->pages[i])==0)free_page(m->pages[i]);
	file_unref(m->backing);
	free(m);
}

/* Pre-populate fresh large shmem objects with contiguous blocks for IOMMU L2 mappings. */
static void shmem_populate_contig(shmem_object*object,size_t count){
	if(!object||object->uncached||object->mempolicy||count<16U)return;
#ifdef CONFIG_MM_SELFTEST
	if(__atomic_load_n(&shmem_test_fail_page,__ATOMIC_ACQUIRE))return;
#endif
	spinlock_lock(&object->lock);
	if(object->page_slots||count*PAGE_SIZE>round_up(object->size,PAGE_SIZE)){
		spinlock_unlock(&object->lock);
		return;
	}
	if(shmem_ensure_slots(object,count-1U)!=0){
		spinlock_unlock(&object->lock);
		return;
	}
	spinlock_unlock(&object->lock);
	for(size_t i=0;i<count;){
		size_t rem=count-i,block,charged=0;
		unsigned max_order=MIN(9U,(unsigned)(MAX_ORDER-1U));
		unsigned order=0;
		page*p=NULL;
		bool can_install=false;
		while(order<max_order&&(UL(1)<<(order+1U))<=rem)order++;
		while(order>0){
			p=alloc_pages_flags(order,0);
			if(p)break;
			order--;
		}
		if(!p)break;
		block=UL(1)<<order;
		page_split(p,order);
		memzero(page_to_virt(p),block*PAGE_SIZE);
		for(;charged<block;charged++)
			if(unlikely(cgroup_memory_charge_page(&p[charged],CGROUP_MEMORY_FILE)))break;
		if(unlikely(charged<block)){
			for(size_t k=0;k<block;k++)free_page(&p[k]);
			break;
		}
		spinlock_lock(&object->lock);
		if(i+block<=object->page_slots&&
			(i+block)*PAGE_SIZE<=round_up(object->size,PAGE_SIZE)){
			can_install=true;
			for(size_t k=0;k<block;k++)
				if(object->pages[i+k]||mm_file_cache_peek(object,i+k,NULL)){
					can_install=false;
					break;
				}
		}
		if(can_install){
			spinlock_lock(&object->refs_lock);
			object->refs+=block;
			object->charge_refs+=block;
			spinlock_unlock(&object->refs_lock);
			for(size_t k=0;k<block;k++){
				cgroup_memory_set_file_reclaim_ref_active(
					&p[k],shmem_drop_page,object,shmem_object_reclaim_get,
					shmem_object_reclaim_put,shmem_object_reclaim_active_put
				);
				object->pages[i+k]=&p[k];
			}
		}
		spinlock_unlock(&object->lock);
		if(!can_install){
			for(size_t k=0;k<block;k++)free_page(&p[k]);
			break;
		}
		i+=block;
	}
}

int shmem_kmap(file*fo,uint64_t offset,size_t size,bool writable,shmem_kmapping**out,void**addr){
	shmem_object*object=shmem_file_object(fo);
	memory_map_flags flags={.num=writable?MEM_FLAG_RW:MEM_FLAG_RO};
	shmem_kmapping*m;
	size_t map_offset,first,n,i;
	int r=0;
	if(unlikely(!object||!out||!addr||!size))RET(EINVAL);
	if(object->uncached)flags.num|=MEM_FLAG_UNCACHED;
	*out=NULL;
	*addr=NULL;
	if(unlikely((r=shmem_offset_to_size(offset,&map_offset))!=0))RET(r);
	if(unlikely((uint64_t)size>SHMEM_SIZE_MAX-offset||size>SIZE_MAX-map_offset))RET(EINVAL);
	first=map_offset/PAGE_SIZE;
	n=((map_offset%PAGE_SIZE+size-1U)/PAGE_SIZE)+1U;
	if(!first)shmem_populate_contig(object,n);
	if(unlikely(!(m=malloc(sizeof(*m)+n*sizeof(page*)))))RET(ENOMEM);
	m->npages=n;
	file_ref(fo);
	m->backing=fo;
	// a page at a time, so a large buffer does not keep the lock from faults for long
	size_t held=0;
	for(i=0;i<n&&!r;i++){
		page*p=NULL;
#ifdef CONFIG_MM_SELFTEST
		if(unlikely(__atomic_exchange_n(&shmem_test_fail_page,false,__ATOMIC_ACQ_REL)))r=ENOMEM;
		else{
#endif
#ifdef CONFIG_SELFTEST
		bool test_range=false;
#endif
		spinlock_lock(&object->lock);
#ifdef CONFIG_SELFTEST
		test_range=offset==PAGE_SIZE&&size==2*PAGE_SIZE+1;
#endif
		if((size_t)((first+i)*PAGE_SIZE)>=object->size||
			(i+1==n&&offset+size>object->size))r=EINVAL;
#ifdef CONFIG_SELFTEST
		else if(i&&test_range&&__atomic_exchange_n(&shmem_kmap_fail_after_first,
			false,__ATOMIC_ACQ_REL))r=EINVAL;
#endif
		else if(!(p=shmem_page(object,(first+i)*PAGE_SIZE,true)))r=ENOMEM;
		else if(page_ref_inc(p)<=0)r=EFAULT;
		spinlock_unlock(&object->lock);
#ifdef CONFIG_MM_SELFTEST
		}
#endif
		if(!r)m->pages[held++]=p;
	}
	if(r){
		shmem_kmapping_drop(m,held);
		RET(r);
	}
	if(unlikely(!(m->base=vmap_pages(m->pages,n,flags)))){
		r=errno?:ENOMEM;
		shmem_kmapping_drop(m,n);
		RET(r);
	}
	*out=m;
	*addr=(uint8_t*)m->base+offset%PAGE_SIZE;
	return 0;
}

void shmem_kunmap(shmem_kmapping*m){
	if(!m)return;
	vfree(m->base);
	shmem_kmapping_drop(m,m->npages);
}

int shmem_file_create(const char*name,size_t size,file_flag flags,file**out){
	shmem_object*object;
	file*fo;
	if(unlikely(!out))RET(EINVAL);
#if WORD_SIZE==8
	if(unlikely(size>SHMEM_SIZE_MAX))RET(EINVAL);
#endif
	if(unlikely(!(object=zalloc(sizeof(*object)))))RET(ENOMEM);
	spinlock_init(&object->lock);
	spinlock_init(&object->refs_lock);
	object->refs=1;
	object->size=size;
	filemap_init(&object->mapping,&shmem_filemap_aops,size);
	object->mapping.private=object;
	object->mapping.owner_get=shmem_object_cache_ref;
	object->mapping.owner_put=shmem_object_cache_unref;
	// a System V segment, or a memfd not asked to be, takes no seals
	object->seals=SHMEM_SEAL_SEAL;
	if(unlikely(!(fo=file_new()))){
		free(object);
		RET(ENOMEM);
	}
	fo->ops=&shmem_file_ops;
	fo->f_mapping=&object->mapping;
	fo->private=object;
	fo->type=FILE_NORMAL;
	fo->positional_io=true;
	fo->mode=S_IRUSR|S_IWUSR;
	fo->flags=flags;
	strlcpy(fo->name,name?name:"shmem",sizeof(fo->name));
	*out=fo;
	return 0;
}

int shmem_file_create_uncached(const char*name,size_t size,file_flag flags,file**out){
	file*fo=NULL;
	cache_range*ranges=NULL;
	shmem_object*object;
	size_t count;
	int error;
	if(!out||!size||size>SIZE_MAX-(PAGE_SIZE-1U))return EINVAL;
#if WORD_SIZE==8
	if(size>SHMEM_SIZE_MAX)return EINVAL;
#endif
	*out=NULL;
#ifdef __riscv
	return ENOTSUP;
#endif
	if((error=shmem_file_create(name,size,flags,&fo)))return error;
	object=fo->private;
	count=round_up(size,PAGE_SIZE)/PAGE_SIZE;
	if(!(object->pages=calloc(count,sizeof(*object->pages)))||
		!(ranges=calloc(count,sizeof(*ranges)))){error=ENOMEM;goto fail;}
	object->page_slots=count;
	size_t range_count=0;
	for(size_t i=0;i<count;){
		size_t rem=count-i,block;
		unsigned max_order=MIN(9U,(unsigned)(MAX_ORDER-1U));
		unsigned order=0;
		page*p=NULL;
		/* Prefer contiguous blocks up to 2 MiB for IOMMU L2 mappings. */
		while(order<max_order&&(UL(1)<<(order+1U))<=rem)order++;
		for(;;){
			p=alloc_pages_flags(order,0);
			if(p||!order)break;
			order--;
		}
		if(!p){error=ENOMEM;goto fail;}
		block=UL(1)<<order;
		if(order)page_split(p,order);
		for(size_t k=0;k<block;k++)object->pages[i+k]=&p[k];
		ranges[range_count]=(cache_range){.addr=page_to_virt(p),.len=block*PAGE_SIZE};
		memzero(ranges[range_count].addr,ranges[range_count].len);
		range_count++;
		i+=block;
	}
	/* Retire the allocator's cached alias before exposing uncached aliases. */
	cache_wb_inv_ranges(ranges,range_count);
	for(size_t i=0;i<count;i++)object->pages[i]->flags|=PAGE_FLAG_UNCACHED;
	memory_map_flags mapping={.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED};
	if(!(object->uncached=vmap_pages(object->pages,count,mapping))){error=errno?:ENOMEM;goto fail;}
	object->seals=SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW;
	fo->ops=&shmem_uncached_ops;
	free(ranges);
	*out=fo;
	return 0;
fail:
	free(ranges);
	file_unref(fo);
	return error;
}
