/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"domain-private.h"
#include<efi/efi_spec.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/firmware/efi-rt.h>

static mutex snapshot_lock=mutex_initiator("efi-physical-map");
static memory_map physical_map[MEM_MAP_MAX];

typedef struct map_builder{
	efi_domain*viewer;
	efi_memory_map_emit emit;
	void*data;
	efi_memory_descriptor pending;
	size_t count;
	int error;
}map_builder;

static void append(map_builder*builder,const efi_memory_descriptor*descriptor){
	efi_memory_descriptor*pending=&builder->pending;
	if(builder->error)return;
	if(pending->pages&&pending->type==descriptor->type&&pending->attribute==descriptor->attribute&&
		pending->physical_start.uintn+pending->pages*PAGE_SIZE==descriptor->physical_start.uintn){
		pending->pages+=descriptor->pages;
		return;
	}
	if(pending->pages){
		if(builder->emit)builder->error=builder->emit(pending,builder->count,builder->data);
		builder->count++;
	}
	*pending=*descriptor;
}

static uint64_t firmware_description(uint64_t address,uint64_t end,efi_memory_descriptor*descriptor){
	efi_memory_descriptor*entry;
	if(!efi_rt.map.map||efi_rt.map.desc_size<sizeof(*entry))return end;
	FOREACH_MAP(entry,&efi_rt.map){
		uint64_t start=entry->physical_start.uintn,length;
		if(!entry->pages||entry->pages>UINT64_MAX/PAGE_SIZE)continue;
		length=entry->pages*PAGE_SIZE;
		if(start>UINT64_MAX-length)continue;
		if(start>address){
			end=MIN(end,start);
			continue;
		}
		if(address-start>=length)continue;
		switch(entry->type){
			case efi_rs_code:case efi_rs_data:
			case efi_acpi_reclaim_memory:case efi_acpi_memory_nvs:
			case efi_unusable_memory:case efi_pal_code:case efi_persistent_memory:
				descriptor->type=entry->type;
				descriptor->attribute=entry->attribute;
				break;
			default:break;
		}
		return MIN(end,start+length);
	}
	return end;
}

static void scan_range(map_builder*builder,const memory_map*range){
	uint64_t end=range->base+range->size;
	if(range->type!=MEM_HEAP&&range->type!=MEM_KERNEL){
		for(uint64_t address=range->base;address<end;){
			efi_memory_descriptor descriptor={0};
			descriptor.physical_start.uintn=address;
			descriptor.type=range->type==MEM_MMIO?efi_mmio:efi_reserved_memory_type;
			descriptor.attribute=range->type==MEM_MMIO?EFI_MEMORY_UC|EFI_MEMORY_XP:EFI_MEMORY_WB;
			uint64_t next=end;
			if(range->type==MEM_FIRMWARE)next=firmware_description(address,end,&descriptor);
			if(next<=address||next%PAGE_SIZE){
				builder->error=EINVAL;
				return;
			}
			descriptor.pages=(next-address)/PAGE_SIZE;
			append(builder,&descriptor);
			address=next;
		}
		return;
	}
	for(uintn_t address=range->base;address<end;){
		mm_physical_use uses[128];
		size_t count=MIN(ARRAY_SIZE(uses),(end-address)/PAGE_SIZE);
		if(range->type==MEM_HEAP)mm_inventory_page_uses(address,uses,count);
		for(size_t i=0;i<count;i++){
			efi_memory_descriptor descriptor={0};
			uintn_t physical=address+i*PAGE_SIZE;
			descriptor.physical_start.uintn=physical;
			descriptor.pages=1;
			descriptor.attribute=EFI_MEMORY_WB;
			if(!efi_inventory_description(builder->viewer,physical,&descriptor)){
				if(range->type==MEM_HEAP&&(uses[i]==MM_PHYSICAL_FREE||uses[i]==MM_PHYSICAL_UNMANAGED)){
					/* Only the viewer's reserved pool is available to AllocatePages. */
					descriptor.type=efi_reserved_memory_type;
				}else if(range->type==MEM_HEAP&&uses[i]==MM_PHYSICAL_USER_CODE){
					descriptor.type=efi_loader_code;
				}else if(range->type==MEM_HEAP&&(uses[i]==MM_PHYSICAL_USER_DATA||uses[i]==MM_PHYSICAL_USER_DATA_KERNEL_CODE)){
					descriptor.type=efi_loader_data;
					if(uses[i]==MM_PHYSICAL_USER_DATA)descriptor.attribute|=EFI_MEMORY_XP;
				}else{
					bool executable=range->type==MEM_HEAP&&uses[i]==MM_PHYSICAL_KERNEL_CODE;
					if(!executable)executable=mm_inventory_kernel_executable(physical);
					descriptor.type=executable?efi_bs_code:efi_bs_data;
					if(!executable)descriptor.attribute|=EFI_MEMORY_XP;
				}
			}
			append(builder,&descriptor);
			if(builder->error)return;
		}
		address+=count*PAGE_SIZE;
	}
}

efi_status efi_domain_walk_memory_map(efi_domain*domain,efi_memory_map_emit emit,void*data,size_t*count,uintn_t*key){
	efi_status status=EFI_OUT_OF_RESOURCES;
	if(!domain||!count||!key)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&snapshot_lock);
	for(unsigned attempt=0;attempt<16;attempt++){
		uint64_t version;
		size_t ranges=0;
		map_builder builder={.viewer=domain,.emit=emit,.data=data};
		mutex_lock_uninterruptible(&domain->lock);
		bool live=domain->state==EFI_DOMAIN_LIVE;
		mutex_unlock(&domain->lock);
		if(!live){
			status=EFI_ABORTED;
			break;
		}
		if(!mm_inventory_read_begin(&version)){
			task_yield();
			continue;
		}
		if(mm_inventory_copy_map(physical_map,ARRAY_SIZE(physical_map),&ranges))break;
		for(size_t i=0;i<ranges&&!builder.error;i++)scan_range(&builder,&physical_map[i]);
		if(!builder.error&&builder.pending.pages){
			if(emit)builder.error=emit(&builder.pending,builder.count,data);
			builder.count++;
		}
		if(builder.error){
			status=EFI_INVALID_PARAMETER;
			break;
		}
		if(mm_inventory_snapshot_valid(version)){
			*count=builder.count;
			*key=version;
			status=EFI_SUCCESS;
			break;
		}
		task_yield();
	}
	mutex_unlock(&snapshot_lock);
	return status;
}

typedef struct kernel_map_output{
	efi_memory_descriptor*map;
	size_t capacity;
}kernel_map_output;

static int kernel_emit(const efi_memory_descriptor*descriptor,size_t index,void*data){
	kernel_map_output*output=data;
	if(output->map&&index<output->capacity)output->map[index]=*descriptor;
	return 0;
}

efi_status efi_domain_get_memory_map(efi_domain*domain,efi_memory_descriptor*map,size_t*count,uintn_t*key){
	if(!count)return EFI_INVALID_PARAMETER;
	kernel_map_output output={.map=map,.capacity=*count};
	efi_status status=efi_domain_walk_memory_map(domain,kernel_emit,&output,count,key);
	if(status==EFI_SUCCESS&&(!map||*count>output.capacity))return EFI_BUFFER_TOO_SMALL;
	return status;
}
