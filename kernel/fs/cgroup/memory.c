/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The small memory controller used by cgroup2.  Charges are attached to
 * physical order-zero pages, so a shared page is counted once and remains in
 * the group that first populated it.  Anonymous and file-backed pages share
 * the same hard limit and have separate counters for memory.stat.
 */
#include"cgroup-private.h"
#include<kernel/mm/page.h>
#include<kernel/mm/swap.h>
#include<kernel/mm/vma.h>
#include<kernel/task/task-api.h>

static bool limit_hit_locked(cgroup*cg,size_t bytes){
	for(;cg;cg=cg->parent)
		if(cg->memory_max!=SIZE_MAX&&
			(bytes>cg->memory_max||cg->memory_current>cg->memory_max-bytes))
			return true;
	return false;
}

static cgroup*memory_target_locked(cgroup*cg){
	while(cg!=&cgroup_root&&cg->parent&&!cg->parent->memory_subtree)
		cg=cg->parent;
	return cg;
}

static cgroup*memory_target(cgroup*cg){
	cgroup*target;
	if(!cg)return NULL;
	spinlock_lock(&cgroup_lock);
	target=memory_target_locked(cg);
	if(target!=cg)cgroup_get_locked(target);
	spinlock_unlock(&cgroup_lock);
	if(target!=cg)cgroup_put(cg);
	return target;
}

static void event_max_locked(cgroup*cg,bool oom){
	for(;cg;cg=cg->parent){
		cg->memory_events_max++;
		if(oom)cg->memory_events_oom++;
	}
}

static void add_locked(cgroup*cg,size_t bytes,enum cgroup_memory_kind kind){
	for(;cg;cg=cg->parent){
		cg->memory_current+=bytes;
		if(kind==CGROUP_MEMORY_FILE)cg->memory_file+=bytes;
		else cg->memory_anon+=bytes;
		if(cg->memory_current>cg->memory_peak)
			cg->memory_peak=cg->memory_current;
	}
}

static void sub_locked(cgroup*cg,size_t bytes,uint8_t kind){
	for(;cg;cg=cg->parent){
		cg->memory_current-=MIN(cg->memory_current,bytes);
		if(kind==CGROUP_MEMORY_FILE)
			cg->memory_file-=MIN(cg->memory_file,bytes);
		else cg->memory_anon-=MIN(cg->memory_anon,bytes);
	}
}

static int reclaim_group(cgroup*cg,size_t bytes){
	task*tasks[128];
	size_t n,reclaimed=0;
	size_t target=round_up(bytes,PAGE_SIZE)/PAGE_SIZE;
	if(!cg||!bytes)return 0;
	/* The caller may be the only task holding reclaimable file pages. */
	task*current=task_current();
	if(current&&current->mm&&!spinlock_locked(&current->mm->lock))
		reclaimed+=mm_reclaim_address_space_cgroup(
			current->mm,target,MM_RECLAIM_FILE|MM_RECLAIM_SWAP,cg
		);
	if(reclaimed>=target)return reclaimed*PAGE_SIZE;
	n=task_snapshot_get(tasks,ARRAYLEN(tasks));
	for(unsigned pass=0;pass<2&&reclaimed<target;pass++){
		uint32_t mode=pass?MM_RECLAIM_SWAP:MM_RECLAIM_FILE;
		for(size_t i=0;i<n&&reclaimed<target;i++){
			mm_struct*mm=task_mm_reclaim_begin(tasks[i]);
			if(!mm)continue;
			reclaimed+=mm_reclaim_address_space_cgroup(
				mm,target-reclaimed,mode,cg
			);
			task_mm_reclaim_end(mm);
		}
	}
	for(size_t i=0;i<n;i++)task_put(tasks[i]);
	return reclaimed*PAGE_SIZE;
}

size_t cgroup_memory_reclaim(cgroup*cg,size_t bytes){
	return reclaim_group(cg,bytes);
}

int cgroup_memory_prepare(size_t bytes){
	cgroup*cg=memory_target(cgroup_current());
	bool hit;
	if(!cg)return 0;
	spinlock_lock(&cgroup_lock);
	hit=limit_hit_locked(cg,bytes);
	spinlock_unlock(&cgroup_lock);
	if(hit)reclaim_group(cg,bytes);
	spinlock_lock(&cgroup_lock);
	hit=limit_hit_locked(cg,bytes);
	if(hit)event_max_locked(cg,true);
	spinlock_unlock(&cgroup_lock);
	cgroup_put(cg);
	return hit?ENOMEM:0;
}

int cgroup_memory_charge_page(page*page,enum cgroup_memory_kind kind){
	cgroup*cg;
	bool hit;
	if(!page||kind>CGROUP_MEMORY_FILE)return EINVAL;
	spinlock_lock(&cgroup_lock);
	if(page->memory_cgroup){
		spinlock_unlock(&cgroup_lock);
		return EALREADY;
	}
	spinlock_unlock(&cgroup_lock);
	cg=memory_target(cgroup_current());
	if(!cg)return 0;
	spinlock_lock(&cgroup_lock);
	hit=limit_hit_locked(cg,PAGE_SIZE);
	spinlock_unlock(&cgroup_lock);
	if(hit)reclaim_group(cg,PAGE_SIZE);
	spinlock_lock(&cgroup_lock);
	if(page->memory_cgroup){
		spinlock_unlock(&cgroup_lock);
		cgroup_put(cg);
		return EALREADY;
	}
	if(limit_hit_locked(cg,PAGE_SIZE)){
		event_max_locked(cg,true);
		spinlock_unlock(&cgroup_lock);
		cgroup_put(cg);
		return ENOMEM;
	}
	page->memory_cgroup=cg;
	page->memory_kind=(uint8_t)kind+1U;
	add_locked(cg,PAGE_SIZE,kind);
	spinlock_unlock(&cgroup_lock);
	/* The page now owns the reference taken by cgroup_current(). */
	return 0;
}

void cgroup_memory_uncharge_page(page*page){
	cgroup*cg;
	uint8_t kind;
	if(!page)return;
	spinlock_lock(&cgroup_lock);
	cg=page->memory_cgroup;
	kind=page->memory_kind;
	if(cg){
		page->memory_cgroup=NULL;
		page->memory_kind=0;
		page->memory_reclaim=NULL;
		page->memory_reclaim_data=NULL;
		sub_locked(cg,PAGE_SIZE,kind==2?CGROUP_MEMORY_FILE:CGROUP_MEMORY_ANON);
	}
	spinlock_unlock(&cgroup_lock);
	if(cg)cgroup_put(cg);
}

void cgroup_memory_transfer_page(page*from,page*to){
	if(!from||!to)return;
	spinlock_lock(&cgroup_lock);
	if(!to->memory_cgroup&&from->memory_cgroup){
		to->memory_cgroup=from->memory_cgroup;
		to->memory_kind=from->memory_kind;
		to->memory_reclaim=from->memory_reclaim;
		to->memory_reclaim_data=from->memory_reclaim_data;
		from->memory_cgroup=NULL;
		from->memory_kind=0;
		from->memory_reclaim=NULL;
		from->memory_reclaim_data=NULL;
	}
	spinlock_unlock(&cgroup_lock);
}

void cgroup_memory_set_file_reclaim(
	page*page,page_memory_reclaim_fn reclaim,void*data
){
	if(!page)return;
	spinlock_lock(&cgroup_lock);
	if(page->memory_kind==2){
		page->memory_reclaim=reclaim;
		page->memory_reclaim_data=data;
	}
	spinlock_unlock(&cgroup_lock);
}

bool cgroup_memory_drop_file_cache(page*page){
	page_memory_reclaim_fn reclaim;
	if(!page)return false;
	spinlock_lock(&cgroup_lock);
	if(page->memory_kind!=2){
		spinlock_unlock(&cgroup_lock);
		return false;
	}
	reclaim=page->memory_reclaim;
	spinlock_unlock(&cgroup_lock);
	return reclaim?reclaim(page):false;
}

bool cgroup_memory_page_in(page*page,cgroup*root){
	bool found=false;
	if(!page||!root)return false;
	spinlock_lock(&cgroup_lock);
	for(cgroup*cg=page->memory_cgroup;cg;cg=cg->parent)
		if(cg==root){found=true;break;}
	spinlock_unlock(&cgroup_lock);
	return found;
}

static int parse_limit(const char*buffer,size_t size,size_t*out){
	char text[64],*end;
	unsigned long long value,multiplier=1;
	if(!buffer||!out||!size||size>=sizeof(text))return EINVAL;
	memcpy(text,buffer,size);
	text[size]=0;
	while(size&&(text[size-1]==' '||text[size-1]=='\t'||text[size-1]=='\n'))text[--size]=0;
	if(!strcmp(text,"max")){*out=SIZE_MAX;return 0;}
	value=strtoull(text,&end,10);
	if(end==text)return EINVAL;
	if(*end){
		switch(*end++){
			case 'k':case 'K':multiplier=1024ULL;break;
			case 'm':case 'M':multiplier=1024ULL*1024ULL;break;
			case 'g':case 'G':multiplier=1024ULL*1024ULL*1024ULL;break;
			default:return EINVAL;
		}
		if(*end=='b'||*end=='B')end++;
		if(*end)return EINVAL;
	}
	if(value>SIZE_MAX/multiplier)return EOVERFLOW;
	*out=(size_t)(value*multiplier);
	return 0;
}

int cgroup_memory_set_max(cgroup*cg,const char*buffer,size_t size){
	size_t max;
	int r=EINVAL;
	if(!cg)return r;
	if((r=parse_limit(buffer,size,&max)))return r;
	spinlock_lock(&cgroup_lock);
	if(cg->removed)r=ENOENT;
	else if(cg!=&cgroup_root&&(!cg->parent||!cg->parent->memory_subtree))r=ENODEV;
	else cg->memory_max=max;
	spinlock_unlock(&cgroup_lock);
	if(r)return r;
	/* A lower limit takes effect by reclaiming what can be reclaimed now. */
	spinlock_lock(&cgroup_lock);
	size_t current=cg->memory_current;
	spinlock_unlock(&cgroup_lock);
	if(max!=SIZE_MAX&&current>max)reclaim_group(cg,current-max);
	return 0;
}

int cgroup_memory_reclaim_write(cgroup*cg,const char*buffer,size_t size){
	size_t bytes;
	int r=parse_limit(buffer,size,&bytes);
	if(r||!bytes||bytes==SIZE_MAX)return r?r:EINVAL;
	spinlock_lock(&cgroup_lock);
	if(cg&&cg!=&cgroup_root&&(!cg->parent||!cg->parent->memory_subtree))
		r=ENODEV;
	spinlock_unlock(&cgroup_lock);
	if(r)return r;
	return reclaim_group(cg,bytes)>=bytes?0:ENOMEM;
}

int cgroup_memory_subtree_set(cgroup*cg,bool enable,bool disable){
	if(!cg||enable==disable)return enable||disable?EINVAL:0;
	spinlock_lock(&cgroup_lock);
	if(cg->removed){
		spinlock_unlock(&cgroup_lock);
		return ENOENT;
	}
	if(enable&&cg!=&cgroup_root&&
		(!cg->parent||!cg->parent->memory_subtree)){
		spinlock_unlock(&cgroup_lock);
		return ENODEV;
	}
	if(disable)for(list*l=cg->children.head;l;l=list_next(l)){
		cgroup*child=container_of(l,cgroup,sibling);
		if(child->memory_subtree||child->memory_max!=SIZE_MAX){
			spinlock_unlock(&cgroup_lock);
			return EBUSY;
		}
	}
	cg->memory_subtree=enable;
	spinlock_unlock(&cgroup_lock);
	return 0;
}

int cgroup_memory_text(cgroup*cg,enum cgroup_memory_file kind,char*buffer,size_t size){
	int n;
	size_t current,max,anon,file,peak;
	uint64_t events_max,events_oom,events_kill;
	if(!cg||!buffer||!size)return EINVAL;
	spinlock_lock(&cgroup_lock);
	current=cg->memory_current;
	max=cg->memory_max;
	anon=cg->memory_anon;
	file=cg->memory_file;
	peak=cg->memory_peak;
	events_max=cg->memory_events_max;
	events_oom=cg->memory_events_oom;
	events_kill=cg->memory_events_oom_kill;
	spinlock_unlock(&cgroup_lock);
	switch(kind){
		case CGROUP_MEMORY_CURRENT:n=snprintf(buffer,size,"%"FMT_S"\n",current);break;
		case CGROUP_MEMORY_MAX:
			n=max==SIZE_MAX?snprintf(buffer,size,"max\n"):snprintf(buffer,size,"%"FMT_S"\n",max);
			break;
		case CGROUP_MEMORY_PEAK:n=snprintf(buffer,size,"%"FMT_S"\n",peak);break;
		case CGROUP_MEMORY_STAT:
			n=snprintf(buffer,size,"anon %"FMT_S"\nfile %"FMT_S"\n",anon,file);
			break;
		case CGROUP_MEMORY_EVENTS:
			n=snprintf(buffer,size,"low 0\nhigh 0\nmax %"FMT_U64"\noom %"FMT_U64"\noom_kill %"FMT_U64"\n",events_max,events_oom,events_kill);
			break;
		default:return EINVAL;
	}
	return n<0||((size_t)n>=size)?ENAMETOOLONG:0;
}
