/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"vma-private.h"

void vma_file_link(mm_struct*mm,vm_area*a){
	struct address_space*m=vma_file_mapping(a);
	if(!m)return;
	a->file_mm=mm;
	spinlock_lock(&m->i_mmap_lock);
	list_obj_insert(&m->i_mmap,&a->file_node);
	spinlock_unlock(&m->i_mmap_lock);
}

void vma_file_unlink(vm_area*a){
	struct address_space*m=vma_file_mapping(a);
	if(!m)return;
	spinlock_lock(&m->i_mmap_lock);
	if(m->i_mmap_current==a)m->i_mmap_current=NULL;
	if(m->i_mmap_next==&a->file_node)
		m->i_mmap_next=list_next(&a->file_node);
	list_obj_strip(&m->i_mmap,&a->file_node);
	a->file_mm=NULL;
	spinlock_unlock(&m->i_mmap_lock);
}

void unmap_mapping_range(struct address_space*m,uint64_t first,
	uint64_t last,bool even_cows){
	if(!m)return;
	spinlock_lock(&m->i_mmap_lock);
	m->i_mmap_walking=true;
	m->i_mmap_next=m->i_mmap;
	while(m->i_mmap_next){
		vm_area*listed=container_of(m->i_mmap_next,vm_area,file_node);
		mm_struct*mm=listed->file_mm;
		uintn_t area_start=listed->start,area_end=listed->end;
		off_t area_offset=listed->offset;
		if(!mm_object_get(mm)){
			m->i_mmap_next=list_next(&listed->file_node);
			continue;
		}
		m->i_mmap_current=listed;
		m->i_mmap_next=list_next(&listed->file_node);
		spinlock_unlock(&m->i_mmap_lock);

		spinlock_lock(&mm->lock);
		vm_area*a=find_area_locked(mm,area_start);
		bool valid=a&&a->file_mm==mm&&a->start==area_start&&
			a->end==area_end&&a->offset==area_offset&&
			vma_file_mapping(a)==m;
		if(valid){
			uint64_t index=(uint64_t)area_offset>>PAGE_SIZE_BITS;
			uint64_t pages=(area_end-area_start)/PAGE_SIZE;
			uint64_t end=index+pages-1;
			if(first<=end&&last>=index){
				uintn_t start=area_start+
					(MAX(first,index)-index)*PAGE_SIZE;
				uintn_t stop=area_start+
					(MIN(last,end)-index+1)*PAGE_SIZE;
				mm_invalidation range={0};
				int error=mm_notify_begin_locked(
					mm,&range,start,stop,MM_INVALIDATE_FILE
				);
				if(!error)
					unmap_file_area_locked(mm,a,start,stop,even_cows);
				mm_notify_end_locked(&range);
			}
		}
		spinlock_unlock(&mm->lock);
		mm_object_put(mm);
		spinlock_lock(&m->i_mmap_lock);
	}
	m->i_mmap_current=NULL;
	m->i_mmap_next=NULL;
	m->i_mmap_walking=false;
	spinlock_unlock(&m->i_mmap_lock);
}
