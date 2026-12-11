/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kexec-private.h"
#include<kernel/mm/pinned-range.h>
#include<kernel/mm/unusable.h>

static bool permissions_valid(uint32_t permissions){
	uint32_t supported=KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE|KEXEC_MEMORY_EXECUTE;
	return (permissions&KEXEC_MEMORY_READ)&&!(permissions&~supported);
}

size_t kexec_plan_staging_limit(void){
	return round_down(mm_get_heap_size()/2,PAGE_SIZE);
}

bool kexec_physical_ram(uint64_t address,size_t size){
	if(!kexec_range_valid(address,size))return false;
	if(kexec_physical_reserved_range(address,size))return false;
	/* what a kexec handover marked as the old system's is never ours to load into */
	if(mm_range_has_unusable((uintn_t)address,size))return false;
	if(mm_physical_managed(address,size))return true;
	uint64_t end=address+size;
	for(uint64_t at=address;at<end;){
		memory_map range;
		if(!mm_lookup_phy_map_item(&range,at)||range.base>at||range.base>UINT64_MAX-range.size)return false;
		if(range.type!=MEM_HEAP&&range.type!=MEM_KERNEL&&range.type!=MEM_AVAILABLE)return false;
		uint64_t next=MIN(end,range.base+range.size);
		if(next<=at)return false;
		at=next;
	}
	return true;
}

static int reserve_resource(kexec_plan*plan){
	if(plan->resource_count<plan->resource_capacity)return 0;
	size_t maximum=SIZE_MAX/sizeof(*plan->resources);
	if(plan->resource_count>=maximum)return E2BIG;
	size_t capacity=KEXEC_RESOURCE_INITIAL_CAPACITY;
	if(plan->resource_capacity)capacity=plan->resource_capacity>maximum/2?maximum:plan->resource_capacity*2;
	capacity=MIN(capacity,maximum);
	kexec_resource*resources=realloc(plan->resources,capacity*sizeof(*resources));
	if(!resources)return ENOMEM;
	plan->resources=resources;
	plan->resource_capacity=capacity;
	return 0;
}

bool kexec_plan_covered(const kexec_plan*plan,uint64_t start,size_t size,uint32_t permissions){
	if(!kexec_range_valid(start,size))return false;
	uint64_t end=start+size;
	for(uint64_t at=start;at<end;){
		uint64_t next=at;
		for(size_t i=0;i<plan->resource_count;i++){
			const kexec_resource*r=plan->resources+i;
			uint64_t first=mm_pinned_phys(r->memory)+r->offset;
			if(first<=at&&at<first+r->size&&(r->permissions&permissions)==permissions)next=MAX(next,MIN(end,first+r->size));
		}
		for(size_t i=0;i<plan->segment_count;i++){
			const kexec_staged_segment*s=plan->segments+i;
			if(s->target<=at&&at<s->target+s->size&&(s->permissions&permissions)==permissions)next=MAX(next,MIN(end,s->target+s->size));
		}
		if(next==at)return false;
		at=next;
	}
	return true;
}

const void*kexec_plan_source(const kexec_plan*plan,uint64_t start,size_t size,uint32_t permissions){
	if(!plan||!kexec_range_valid(start,size)||(permissions&KEXEC_MEMORY_READ)==0)return NULL;
	/* Inspect the bytes that will actually exist after relocation, not the
	 * current contents of a destination still owned by the former kernel. */
	for(size_t i=0;i<plan->resource_count;i++){
		const kexec_resource*r=plan->resources+i;
		uint64_t first=mm_pinned_phys(r->memory)+r->offset;
		if(start<first||start-first>=r->size||size>r->size-(start-first))continue;
		if((r->permissions&permissions)!=permissions)return NULL;
		return mm_pinned_data(r->memory)+r->offset+(size_t)(start-first);
	}
	for(size_t i=0;i<plan->segment_count;i++){
		const kexec_staged_segment*s=plan->segments+i;
		if(start<s->target||start-s->target>=s->size||size>s->size-(start-s->target))continue;
		if((s->permissions&permissions)!=permissions)return NULL;
		return mm_pinned_data(s->memory)+(size_t)(start-s->target);
	}
	return NULL;
}

int kexec_target_validate(const kexec_plan*plan){
	const kexec_target*target=&plan->target;
	if(target->translated&&target->kind!=KEXEC_ENTRY_ARM64_CONTINUATION)return EINVAL;
	uint64_t pc=target->translated?target->physical_pc:target->pc;
	uint64_t sp=target->translated?target->physical_sp:target->sp;
	if((target->pc|pc)&3||!kexec_plan_covered(plan,pc,4,KEXEC_MEMORY_READ|KEXEC_MEMORY_EXECUTE))return EFAULT;
	if(target->kind==KEXEC_ENTRY_ARM64_CONTINUATION){
		if(!target->sp||target->sp%16||target->condition&~UINT64_C(0xf0000000))return EINVAL;
		if(!sp||sp%16||!kexec_plan_covered(plan,sp-1,1,KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE))return EFAULT;
	}else if(target->kind==KEXEC_ENTRY_ARM64_RAW){
		if(target->sp||target->condition||target->registers[0]||target->registers[1]||target->registers[2]||target->registers[3])return EINVAL;
	}else{
		if(!target->registers[0]||target->registers[0]%8||target->registers[1]||target->registers[2]||target->registers[3])return EINVAL;
		if(!kexec_plan_covered(plan,target->registers[0],40,KEXEC_MEMORY_READ))return EFAULT;
	}
	return 0;
}

int kexec_plan_preserve(kexec_plan*plan,mm_pinned_region*memory,size_t offset,size_t size,uint32_t permissions){
	if(!plan||!memory||!permissions_valid(permissions)||!size||(offset|size)%PAGE_SIZE)return EINVAL;
	if(offset>mm_pinned_size(memory)||size>mm_pinned_size(memory)-offset)return EINVAL;
	uint64_t start=mm_pinned_phys(memory)+offset;
	if(!kexec_physical_ram(start,size))return EFAULT;
	mutex_lock_uninterruptible(&plan->lock);
	int error=0;
	if(plan->operating||plan->state!=KEXEC_PLAN_BUILDING)error=EBUSY;
	else if(size>SIZE_MAX-plan->preserved_bytes)error=E2BIG;
	if(!error)for(size_t i=0;i<plan->segment_count;i++){
		kexec_staged_segment*s=plan->segments+i;
		if(kexec_ranges_overlap(start,size,s->target,s->size))error=EEXIST;
	}
	if(!error)for(size_t i=0;i<plan->resource_count;i++){
		kexec_resource*r=plan->resources+i;
		if(kexec_ranges_overlap(start,size,mm_pinned_phys(r->memory)+r->offset,r->size))error=EEXIST;
	}
	/* Grow only a mutable plan, after validation but before taking its new
	 * pin. Allocation failure leaves every old range and reference intact. */
	if(!error)error=reserve_resource(plan);
	if(!error){
		plan->resources[plan->resource_count++]=(kexec_resource){mm_pinned_ref(memory),offset,size,permissions};
		plan->preserved_bytes+=size;
	}
	mutex_unlock(&plan->lock);
	return error;
}

static unsigned memory_order(size_t size){
	unsigned order=0;
	while(order<MAX_ORDER-1&&((size_t)PAGE_SIZE<<(order+1))<=size)order++;
	return order;
}

int kexec_plan_stage_read(
	kexec_plan*plan,uint64_t destination,kexec_source_reader reader,void*context,
	size_t size,size_t memory_size,uint32_t permissions
){
	if(!plan||(!reader&&size)||size>memory_size||!permissions_valid(permissions)||destination%PAGE_SIZE||!memory_size||memory_size%PAGE_SIZE)return EINVAL;
	if(!kexec_physical_ram(destination,memory_size))return EFAULT;
	mutex_lock_uninterruptible(&plan->lock);
	int error=0;
	size_t limit=kexec_plan_staging_limit();
	if(plan->operating||plan->state!=KEXEC_PLAN_BUILDING)error=EBUSY;
	else if(plan->staged_bytes>limit||memory_size>limit-plan->staged_bytes)error=E2BIG;
	for(size_t i=0;!error&&i<plan->resource_count;i++){
		kexec_resource*r=plan->resources+i;
		if(kexec_ranges_overlap(destination,memory_size,mm_pinned_phys(r->memory)+r->offset,r->size))error=EEXIST;
	}
	for(size_t i=0;!error&&i<plan->segment_count;i++){
		kexec_staged_segment*s=plan->segments+i;
		if(kexec_ranges_overlap(destination,memory_size,s->target,s->size))error=EEXIST;
	}
	size_t first=plan->segment_count;
	for(size_t at=0;!error&&at<memory_size;){
		if(plan->segment_count==KEXEC_SEGMENT_LIMIT){
			error=E2BIG;
			break;
		}
		unsigned order=memory_order(memory_size-at);
		mm_pinned_region*memory=NULL;
		/* Try large contiguous sources without invoking OOM for fragmentation.
		 * A final single-page allocation may use ordinary reclaim. */
		for(;;){
			mm_page_range_request request={
				.pages=(size_t)1<<order,
				.maximum=UINTN_MAX,
				.alignment_pages=1,
				.policy=MM_PAGE_RANGE_FIRST,
			};
			memory=mm_pinned_alloc_range(&request);
			if(memory||!order)break;
			order--;
		}
		if(!memory)memory=mm_pinned_alloc(0);
		size_t count=(size_t)PAGE_SIZE<<order;
		if(!memory){
			error=ENOMEM;
			break;
		}
		size_t copied=at<size?MIN(count,size-at):0;
		if(copied&&(error=reader(context,at,mm_pinned_data(memory),copied))){
			mm_pinned_unref(memory);
			break;
		}
		plan->segments[plan->segment_count++]=(kexec_staged_segment){memory,destination+at,count,permissions};
		at+=count;
	}
	if(error){
		while(plan->segment_count>first)mm_pinned_unref(plan->segments[--plan->segment_count].memory);
	}else plan->staged_bytes+=memory_size;
	mutex_unlock(&plan->lock);
	return error;
}

static int memory_read(void*context,size_t offset,void*buffer,size_t length){
	const uint8_t*source=context;
	memcpy(buffer,source+offset,length);
	return 0;
}

int kexec_plan_stage(kexec_plan*plan,uint64_t destination,const void*data,size_t size,size_t memory_size,uint32_t permissions){
	if(!data&&size)return EINVAL;
	return kexec_plan_stage_read(plan,destination,memory_read,(void*)data,size,memory_size,permissions);
}

void kexec_plan_discard_resources(kexec_plan*plan){
	for(size_t i=0;i<plan->resource_count;i++)mm_pinned_unref(plan->resources[i].memory);
	for(size_t i=0;i<plan->segment_count;i++)mm_pinned_unref(plan->segments[i].memory);
	free(plan->resources);
	plan->resources=NULL;
	plan->resource_capacity=0;
	plan->resource_count=plan->segment_count=plan->move_count=0;
	plan->preserved_bytes=plan->staged_bytes=0;
}
