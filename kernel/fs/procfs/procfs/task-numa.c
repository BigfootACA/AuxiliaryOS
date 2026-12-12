/* SPDX-License-Identifier: GPL-2.0-only */

#include"procfs-private.h"
#include<kernel/mm/mempolicy.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/vma.h>
#include<kernel/task/task.h>

typedef struct proc_numa_area{
	uintn_t start;
	uintn_t end;
	uint32_t flags;
	off_t offset;
	mempolicy_t*policy;
	file*backing;
	uintn_t brk_start,brk_end,start_stack;
}proc_numa_area;

static void numa_policy_text(char*buffer,size_t size,mempolicy_t*policy){
	const char*mode="default";
	unsigned flags=0;
	if(policy){
		switch(policy->mode){
			case MPOL_PREFERRED:mode="prefer";break;
			case MPOL_BIND:mode="bind";break;
			case MPOL_INTERLEAVE:mode="interleave";break;
			case MPOL_PREFERRED_MANY:mode="prefer (many)";break;
			case MPOL_LOCAL:mode="local";break;
			default:break;
		}
		flags=policy->flags&MPOL_USER_NODEMASK_FLAGS;
	}
	size_t used=(size_t)snprintf(buffer,size,"%s",mode);
	if(used>=size)return;
	if(flags&MPOL_F_STATIC_NODES)
		used+=(size_t)snprintf(buffer+used,size-used,"=static");
	else if(flags&MPOL_F_RELATIVE_NODES)
		used+=(size_t)snprintf(buffer+used,size-used,"=relative");
	if(policy&&!nodemask_empty(&policy->effective)&&used<size){
		buffer[used++]=':';
		(void)nodemask_format_list(&policy->effective,buffer+used,size-used);
	}
}

static int snapshot_mm(const proc_node*n,mm_struct**out,proc_numa_area**areas,size_t*count){
	mm_struct*mm=n->mm?mm_ref(n->mm):NULL;
	if(!mm)return 0;
	size_t capacity=0,used=0;
	proc_numa_area*items=NULL;
	for(;;){
		size_t wanted=0;
		spinlock_lock(&mm->lock);
		for(list*l=list_first(mm->areas);l;l=list_next(l))wanted++;
		if(wanted<=capacity){
			for(list*l=list_first(mm->areas);l&&used<capacity;l=list_next(l)){
				container_val(area,l,vm_area,node);
				items[used++]=(proc_numa_area){
					.start=area->start,.end=area->end,.flags=area->flags,
					.offset=area->offset,
					.brk_start=mm->brk_start,.brk_end=mm->brk_end,
					.start_stack=mm->start_stack,
					.policy=mempolicy_ref(area->mempolicy),
					.backing=area->backing?file_ref(area->backing):NULL,
				};
			}
			spinlock_unlock(&mm->lock);
			break;
		}
		spinlock_unlock(&mm->lock);
		free(items);
		capacity=wanted+8U;
		items=malloc(capacity*sizeof(*items));
		if(!items){
			mm_unref(mm);
			RET(ENOMEM);
		}
	}
	*out=mm;
	*areas=items;
	*count=used;
	return 0;
}

int build_task_numa_maps(text_buffer*b,const proc_node*n){
	mm_struct*mm=NULL;
	proc_numa_area*areas=NULL;
	size_t count=0;
	int r=snapshot_mm(n,&mm,&areas,&count);
	if(r)return r;
	task*t=n->task;
	mempolicy_t*task_policy=t?mempolicy_task_ref(t):NULL;
	for(size_t i=0;i<count&&!r;i++){
		proc_numa_area*area=&areas[i];
		mempolicy_t*policy=area->policy?:task_policy;
		char text[128],path[FILE_PATH_MAX]="";
		unsigned pages=0,anon=0;
		unsigned dirty=0,mapmax=0,active=0;
		size_t counts[NUMA_MAX_NODES]={0};
		uintn_t cursor=area->start;
		while(cursor<area->end){
			uintn_t address;
			int nid;
			if(mm_next_mapped_page(mm,cursor,&address,&nid))break;
			if(address>=area->end)break;
			cursor=address+PAGE_SIZE;
			if(address<area->start)continue;
			pages++;
			if(area->flags&VM_ANON)anon++;
			if(nid>=0&&(unsigned)nid<NUMA_MAX_NODES)counts[nid]++;
			{
				uint32_t page_flags=0,mapcount=0;
				if(!mm_mapped_page_stats(mm,address,&page_flags,&mapcount)){
					if(page_flags&PAGE_FLAG_PRIVATE_FILE_DIRTY)dirty++;
					if(mapcount>mapmax)mapmax=mapcount;
					/* AuxiliaryOS has no inactive page list; a resident mapping
					 * is therefore active until reclaim removes it. */
					active++;
				}
			}
		}
		numa_policy_text(text,sizeof(text),policy);
		r=text_printf(b,"%08llx %s",(unsigned long long)area->start,text);
		if(!r&&area->backing&&!file_get_path(area->backing,path,sizeof(path)))
			r=text_printf(b," file=%s",path);
		if(!r&&area->start<area->brk_end&&area->end>area->brk_start&&
			area->brk_end>area->brk_start)
			r=text_puts(b," heap");
		if(!r&&area->start<=area->start_stack&&area->end>=area->start_stack)
			r=text_puts(b," stack");
		if(!r&&pages){
			if(anon)r=text_printf(b," anon=%u",anon);
			if(!r&&dirty)r=text_printf(b," dirty=%u",dirty);
			if(!r&&pages!=anon&&pages!=dirty)r=text_printf(b," mapped=%u",pages);
			if(!r&&mapmax>1)r=text_printf(b," mapmax=%u",mapmax);
			if(!r&&active<pages)r=text_printf(b," active=%u",active);
			for(unsigned nid=0;!r&&nid<NUMA_MAX_NODES;nid++)
				if(counts[nid])r=text_printf(b," N%u=%zu",nid,counts[nid]);
			if(!r)r=text_printf(b," kernelpagesize_kB=%zu",PAGE_SIZE/1024U);
		}
		if(!r)r=text_puts(b,"\n");
	}
	mempolicy_put(task_policy);
	for(size_t i=0;i<count;i++){
		mempolicy_put(areas[i].policy);
		if(areas[i].backing)file_unref(areas[i].backing);
	}
	free(areas);
	mm_unref(mm);
	return r;
}
