#include"iommu-core.h"
#include<kernel/mm/page.h>
#include<kernel/mm/memory.h>

#ifdef CONFIG_SELFTEST
static iommu_ownership_test_hook ownership_test_hook;
static void*ownership_test_data;
void iommu_ownership_test_set_hook(iommu_ownership_test_hook hook,void*data){
	ownership_test_hook=hook;
	ownership_test_data=data;
}
static void ownership_test_notify(iommu_ownership_test_event event){
	if(ownership_test_hook)ownership_test_hook(event,ownership_test_data);
}
#endif

/* A table of 1 MiB: 512 MiB of mappings with four pages in a bucket. */
#define OWNED_TABLE_MAX (128U*1024U)

static iommu_direct_page**owned_table(iommu_group*group,size_t*size){
	*size=group->table?group->table_size:ARRAY_SIZE(group->pages);
	return group->table?:group->pages;
}

static iommu_direct_page**owned_page(iommu_group*group,uint64_t iova){
	size_t size;
	iommu_direct_page**table=owned_table(group,&size),**at=&table[(iova/PAGE_SIZE)%size];
	while(*at&&(*at)->iova!=iova)at=&(*at)->next;
	return at;
}

/*
 * Make room for more pages before they are looked up and added, ownership_lock
 * held: a screen's buffer is thousands of them. Without memory for a larger
 * table the old one stays, and is only slower.
 */
static void owned_grow(iommu_group*group,size_t added){
	size_t size,grown;
	iommu_direct_page**from=owned_table(group,&size),**table;
	if(size>=OWNED_TABLE_MAX||group->page_count+added<=size*2U)return;
	for(grown=size;grown<OWNED_TABLE_MAX&&grown<group->page_count+added;grown*=2U);
	if(grown==size||!(table=kvzalloc(grown*sizeof(*table))))return;
	for(size_t bucket=0;bucket<size;bucket++)while(from[bucket]){
		iommu_direct_page*page=from[bucket],**at=&table[(page->iova/PAGE_SIZE)%grown];
		from[bucket]=page->next,page->next=*at,*at=page;
	}
	kvfree(group->table);
	group->table=table,group->table_size=grown;
}

static void owned_add(iommu_group*group,iommu_direct_page*page){
	iommu_direct_page**at=owned_page(group,page->iova);
	page->next=*at,*at=page,group->page_count++;
}

#ifdef CONFIG_SELFTEST
size_t iommu_owned_test_longest(iommu_group*group){
	size_t size,longest=0;
	iommu_direct_page**table=owned_table(group,&size);
	for(size_t bucket=0;bucket<size;bucket++){
		size_t length=0;
		for(iommu_direct_page*page=table[bucket];page;page=page->next)length++;
		longest=MAX(longest,length);
	}
	return longest;
}
#endif

static iommu_map_owner**owned_ref(iommu_direct_page*page,iommu_attachment*attachment){
	iommu_map_owner**at=&page->owners;
	while(*at&&(*at)->attachment!=attachment)at=&(*at)->next;
	return at;
}

static size_t owned_drop_locked(iommu_attachment*attachment,uint64_t iova,size_t size,bool direct,bool foreign){
	iommu_group*group=attachment->group;
	iommu_provider*provider=attachment->provider;
	size_t offset=0;
	bool fenced=group->retiring_size!=0;
	if(fenced){
		/* Only the origin attachment, using the ref kind that armed the
		 * fence, may complete the retained transaction. Another attachment
		 * (or ref kind) must wait for the origin rather than retire a ledger
		 * it does not own. */
		if(attachment!=group->retiring_attachment||direct!=group->retiring_direct)return 0;
		/* The fence keeps the caller's outstanding request, not the internal
		 * coalesced run. Accept the original request or a caller-visible suffix
		 * that still covers the retained transaction, and resume past the part
		 * that was already retired. */
		uint64_t resume=group->retiring_iova+group->retiring_done;
		if(iova<group->retiring_iova||iova>resume||
			iova+size<group->retiring_iova+group->retiring_size)return 0;
		offset=resume-iova;
	}
	while(offset<size){
		iommu_direct_page**at=owned_page(group,iova+offset),*page=*at;
		iommu_map_owner**ref, *owner;
		size_t run,done;
		bool untracked=!page;
		if(fenced){
			/* Resume the retained transaction with its exact run; ownership
			 * was validated when the fence was set. */
			run=group->retiring_run;
			fenced=false;
		}else{
			run=PAGE_SIZE;
			if(untracked){
				if(!foreign||direct)break;
			}else if(!(owner=*(ref=owned_ref(page,attachment)))||
				(direct?!owner->direct:owner->refs==owner->direct))break;
			if(!untracked&&page->refs>1){
				page->refs--;
				if(direct)owner->direct--;
				if(!--owner->refs){*ref=owner->next;free(owner);}
				offset+=PAGE_SIZE;
				continue;
			}
			while(run<size-offset){
				iommu_direct_page*next=*owned_page(group,iova+offset+run);
				if(untracked){if(next)break;}
				else if(!next||next->refs!=1||!next->owners||next->owners->next||
					next->owners->attachment!=attachment||
					(direct?!next->owners->direct:next->owners->direct))break;
				run+=PAGE_SIZE;
			}
		}
		/* Recover first: a pending-remap block must not look like a partial
		 * retirement, or it would fence off unrelated mappings. */
		if(provider->ops->recover&&provider->ops->recover(group->domain))break;
		done=provider->ops->unmap(group->domain,iova+offset,run);
		if(done>run||done%PAGE_SIZE)break;
		if(!done){
			/* Only a retained TLB transaction fences the group; a true no-op
			 * (no PTE) must stay retryable and never latch. */
			if(provider->ops->unmap_retained&&provider->ops->unmap_retained(group->domain)){
				group->retiring_iova=iova;
				group->retiring_size=size;
				group->retiring_done=offset;
				group->retiring_run=run;
				group->retiring_attachment=attachment;
				group->retiring_direct=direct;
			}
			break;
		}
		group->retiring_size=0;
		fenced=false;
		for(size_t count=0;count<done;count+=PAGE_SIZE){
			at=owned_page(group,iova+offset+count);
			page=*at;
			if(!page)continue;
			ref=owned_ref(page,attachment);
			owner=*ref;
			if(!owner)continue;
			*ref=owner->next;
			free(owner);
			if(!--page->refs){*at=page->next,group->page_count--;free(page);}
		}
		offset+=done;
		if(done!=run)break;
	}
	return offset;
}

int iommu_owned_map(iommu_attachment*attachment,uint64_t iova,uint64_t physical,
	size_t size,unsigned prot){
	iommu_group*group=attachment->group;
	iommu_provider*provider=attachment->provider;
	iommu_direct_page*staged=NULL;
	bool rollback_flush=false;
	int r;
	if(!size||(iova|physical|size)%PAGE_SIZE||iova>UINT64_MAX-(size-1)||
		physical>UINT64_MAX-(size-1))return EINVAL;
	if((r=mutex_lock_uninterruptible(&group->ownership_lock)))return r;
	if(group->retiring_size){r=EBUSY;goto unlock;}
	owned_grow(group,size/PAGE_SIZE);
	for(size_t offset=0;offset<size;offset+=PAGE_SIZE){
		iommu_direct_page*page;
		iommu_map_owner*owner;
		if(*owned_page(group,iova+offset)){r=EEXIST;goto unlock;}
		if(!(page=zalloc(sizeof(*page)))){r=ENOMEM;goto unlock;}
		if(!(owner=zalloc(sizeof(*owner)))){free(page);r=ENOMEM;goto unlock;}
		owner->attachment=attachment,owner->refs=1;
		page->iova=iova+offset,page->physical=physical+offset,page->refs=1;
		page->owners=owner,page->next=staged,staged=page;
	}
	mutex_unlock(&group->ownership_lock);
	/* The provider map runs outside the ownership lock so unrelated ranges
	 * can map concurrently; the caller's claim keeps this range reserved.
	 * Re-validate under the lock before publishing the ledger. */
	r=provider->ops->map(group->domain,iova,physical,size,prot|IOMMU_PAGE_ONLY);
	if(r)goto out;
#ifdef CONFIG_SELFTEST
	ownership_test_notify(IOMMU_OWNERSHIP_TEST_MAP_MAPPED);
#endif
	if((r=mutex_lock_uninterruptible(&group->ownership_lock))){
		if(provider->ops->unmap(group->domain,iova,size)==size)rollback_flush=true;
		goto out;
	}
	if(group->retiring_size)r=EBUSY;
	else for(iommu_direct_page*page=staged;page;page=page->next)
		if(*owned_page(group,page->iova)){r=EEXIST;break;}
	if(r){
		/* A retire fenced the range while the provider map was live. Roll
		 * the PTE back and verify it; if the provider cannot retire it now,
		 * keep the ledger tracked and report success so the caller never
		 * frees a page the device can still translate. */
		if(provider->ops->unmap(group->domain,iova,size)==size){
			rollback_flush=true;
		}else{
			while(staged){
				iommu_direct_page*page=staged;
				staged=page->next,owned_add(group,page);
			}
			r=0;
		}
		goto unlock;
	}
	while(staged){
		iommu_direct_page*page=staged;
		staged=page->next,owned_add(group,page);
	}
unlock:
	mutex_unlock(&group->ownership_lock);
out:
	if(rollback_flush&&provider->ops->flush_all)provider->ops->flush_all(group->domain);
	while(staged){
		iommu_direct_page*page=staged;
		staged=page->next;
		free(page->owners);
		free(page);
	}
	return r;
}

size_t iommu_owned_unmap(iommu_attachment*attachment,uint64_t iova,size_t size,bool foreign){
	iommu_group*group=attachment->group;
	size_t done;
	if(!size||(iova|size)%PAGE_SIZE||iova>UINT64_MAX-(size-1))return 0;
	if(mutex_lock_uninterruptible(&group->ownership_lock))return 0;
	done=owned_drop_locked(attachment,iova,size,false,foreign);
	mutex_unlock(&group->ownership_lock);
	return done;
}

int iommu_owned_get(iommu_attachment*attachment,uint64_t iova,uint64_t physical){
	iommu_group*group=attachment->group;
	iommu_direct_page*page;
	iommu_map_owner**owner_at,*owner;
	int r;
	if(iova%PAGE_SIZE)return EINVAL;
	if((r=mutex_lock_uninterruptible(&group->ownership_lock)))return r;
	if(group->retiring_size){r=EBUSY;goto unlock;}
	page=*owned_page(group,iova);
	if(!page||page->physical!=physical){r=EBUSY;goto unlock;}
	owner_at=owned_ref(page,attachment);
	owner=*owner_at;
	if(page->refs==UINT_MAX||(owner&&owner->refs==UINT_MAX)){r=EOVERFLOW;goto unlock;}
	if(!owner){
		if(!(owner=zalloc(sizeof(*owner)))){r=ENOMEM;goto unlock;}
		owner->attachment=attachment,owner->next=*owner_at,*owner_at=owner;
	}
	owner->refs++,page->refs++;
	r=0;
unlock:
	mutex_unlock(&group->ownership_lock);
	return r;
}

int iommu_owned_release_all(iommu_attachment*attachment){
	iommu_group*group=attachment->group;
	bool dropped=false;
	int r=0;
	if((r=iommu_mapping_guard_lock_attachment(attachment)))return r;
	if((r=mutex_lock_uninterruptible(&group->ownership_lock))){
		iommu_mapping_guard_unlock_attachment(attachment);
		return r;
	}
	if(group->retiring_size){
		if(group->retiring_attachment!=attachment){
			/* The retained transaction belongs to another attachment; it must
			 * complete its own recovery before this one can release. */
			r=EBUSY;
			goto unlock;
		}
		if(!group->retiring_direct){
			uint64_t iova=group->retiring_iova;
			size_t size=group->retiring_size,done;
			done=owned_drop_locked(attachment,iova,size,false,true);
			if(done)dropped=true;
			if(done!=size)r=EIO;
		}
	}
	size_t size;
	iommu_direct_page**table=owned_table(group,&size);
	for(size_t bucket=0;bucket<size&&!r;bucket++){
		iommu_direct_page*page=table[bucket];
		while(page){
			iommu_direct_page*next=page->next;
			if(*owned_ref(page,attachment)){
				size_t done=owned_drop_locked(attachment,page->iova,PAGE_SIZE,false,false);
				if(done)dropped=true;
				if(done!=PAGE_SIZE){r=EIO;break;}
			}
			page=next;
		}
	}
unlock:
	mutex_unlock(&group->ownership_lock);
	iommu_mapping_guard_unlock_attachment(attachment);
	if(dropped&&attachment->provider->ops->flush_all)attachment->provider->ops->flush_all(group->domain);
	return r;
}

bool iommu_owned_empty(iommu_group*group){
	return !group->page_count;
}

/* The caller holds the mapping guard and invalidates when published is set. */
static int owned_direct_get_guarded(iommu_attachment*attachment,uint64_t iova,uint64_t physical,
	bool*published){
	iommu_group*group=attachment->group;
	iommu_provider*provider=attachment->provider;
	iommu_direct_page**at,*page,*allocated=NULL;
	iommu_map_owner**owner_at,*owner,*allocated_owner=NULL;
	iommu_direct_ref*ref;
	iommu_iova_claim claim;
	int r;
	if(!(ref=zalloc(sizeof(*ref))))return ENOMEM;
	if(!(allocated=zalloc(sizeof(*allocated)))){free(ref);return ENOMEM;}
	if(!(allocated_owner=zalloc(sizeof(*allocated_owner)))){free(allocated);free(ref);return ENOMEM;}
	if((r=mutex_lock_uninterruptible(&group->ownership_lock)))goto out;
	if(group->retiring_size){r=EBUSY;goto unlock;}
	owned_grow(group,1U);
	at=owned_page(group,iova);
	page=*at;
	if(page){
		if(page->physical!=physical||!provider->ops->mapping_matches||
			provider->ops->mapping_matches(group->domain,iova,physical,PAGE_SIZE,
				IOMMU_READ|IOMMU_WRITE)!=0){
			r=EBUSY;
			goto unlock;
		}
	}else{
		page=allocated;
		page->iova=iova,page->physical=physical;
		r=iommu_mapping_claim(group->domain,attachment->consumer,iova,PAGE_SIZE,false,&claim);
		if(r)goto unlock;
		r=provider->ops->map(group->domain,iova,physical,PAGE_SIZE,
			IOMMU_READ|IOMMU_WRITE|IOMMU_PAGE_ONLY);
		iommu_mapping_release(&claim);
		if(r){if(r==EEXIST)r=EBUSY;goto unlock;}
		page->next=*at,*at=page,group->page_count++,allocated=NULL;
		*published=true;
	}
	owner_at=owned_ref(page,attachment);
	owner=*owner_at;
	if(page->refs==UINT_MAX||(owner&&owner->refs==UINT_MAX)){r=EOVERFLOW;goto unlock;}
	if(!owner){
		owner=allocated_owner,allocated_owner=NULL;
		owner->attachment=attachment,owner->next=*owner_at,*owner_at=owner;
	}
	owner->refs++,owner->direct++,page->refs++;
	ref->page=page,ref->iova=iova,ref->next=attachment->direct,attachment->direct=ref;
	ref=NULL;
	r=0;
unlock:
	mutex_unlock(&group->ownership_lock);
out:
	free(ref);
	free(allocated);
	free(allocated_owner);
	return r;
}

/*
 * One guard and one invalidation cover the region. DMA mappers borrow a direct
 * page only under that guard, so none is handed to a device before the flush.
 * Only invalid entries are filled: the provider refuses an occupied one.
 */
int iommu_owned_direct_get_range(iommu_attachment*attachment,uint64_t iova,uint64_t physical,
	size_t size){
	iommu_provider*provider=attachment->provider;
	bool published=false;
	int r;
	if((r=iommu_mapping_guard_lock_attachment(attachment)))return r;
	for(size_t offset=0;offset<size&&!r;offset+=PAGE_SIZE)
		r=owned_direct_get_guarded(attachment,iova+offset,physical+offset,&published);
	/* Pages written before a failure are invalidated too. */
	if(published&&provider->ops->flush_all)provider->ops->flush_all(attachment->group->domain);
	iommu_mapping_guard_unlock_attachment(attachment);
	return r;
}

int iommu_owned_direct_get(iommu_attachment*attachment,uint64_t iova,uint64_t physical){
	return iommu_owned_direct_get_range(attachment,iova,physical,PAGE_SIZE);
}

int iommu_owned_direct_put(iommu_attachment*attachment){
	iommu_group*group=attachment->group;
	iommu_direct_ref*saved=NULL;
	bool dropped=false;
	int r=0;
	if((r=iommu_mapping_guard_lock_attachment(attachment)))return r;
	if((r=mutex_lock_uninterruptible(&group->ownership_lock))){
		iommu_mapping_guard_unlock_attachment(attachment);
		return r;
	}
	if(group->retiring_size){
		if(group->retiring_attachment!=attachment){
			/* Another attachment owns the retained transaction; wait for it
			 * to finish rather than recover (and mis-drop) its ledger. */
			r=EBUSY;
			goto unlock;
		}
		if(group->retiring_direct){
			uint64_t iova=group->retiring_iova;
			size_t size=group->retiring_size,done;
			/* Detach the fence range's direct refs before recovery can free
			 * their pages; ref->iova stays valid even once the page is gone. */
			iommu_direct_ref**at=&attachment->direct;
			while(*at){
				iommu_direct_ref*ref=*at;
				if(ref->iova>=iova&&ref->iova<iova+size){
					*at=ref->next;
					ref->next=saved;
					saved=ref;
				}else at=&ref->next;
			}
			done=owned_drop_locked(attachment,iova,size,true,true);
			if(done)dropped=true;
			if(done!=size)r=EIO;
			/* Pages below iova+done were freed: drop their saved refs without
			 * touching the page. The rest are still live: reattach them. */
			while(saved){
				iommu_direct_ref*ref=saved;
				saved=ref->next;
				if(ref->iova<iova+done)free(ref);
				else{ref->next=attachment->direct;attachment->direct=ref;}
			}
		}else{
			uint64_t iova=group->retiring_iova;
			size_t size=group->retiring_size,done;
			done=owned_drop_locked(attachment,iova,size,false,true);
			if(done)dropped=true;
			if(done!=size)r=EIO;
		}
	}
	while(!r&&attachment->direct){
		iommu_direct_ref*ref=attachment->direct;
		size_t done=owned_drop_locked(attachment,ref->page->iova,PAGE_SIZE,true,false);
		if(done)dropped=true;
		if(done!=PAGE_SIZE){r=EIO;break;}
		attachment->direct=ref->next;
		free(ref);
	}
unlock:
	mutex_unlock(&group->ownership_lock);
	iommu_mapping_guard_unlock_attachment(attachment);
	if(dropped&&attachment->provider->ops->flush_all)attachment->provider->ops->flush_all(group->domain);
	return r;
}
