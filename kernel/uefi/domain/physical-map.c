/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"domain-private.h"
#include"physical-map-private.h"
#include<efi/efi_spec.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/core/kexec.h>
#include<kernel/firmware/efi-rt.h>

typedef struct map_builder{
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

static void scan_range(map_builder*builder,const memory_map*range,efi_map_capture_cursor*cursor){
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
	bool image_range=efi_kernel_image_intersects(range->base,range->size);
	for(uintn_t address=range->base;address<end;){
		size_t count=0;
		const efi_map_page_snapshot*pages=efi_map_capture_next(cursor,(end-address)/PAGE_SIZE,&count);
		if(!pages){
			builder->error=EINVAL;
			return;
		}
		for(size_t i=0;i<count;i++){
			efi_memory_descriptor descriptor={0};
			uintn_t physical=address+i*PAGE_SIZE;
			const efi_map_page_snapshot*page=&pages[i];
			if(!image_range&&range->type==MEM_HEAP&&page->use==MM_PHYSICAL_FREE&&!page->overlaid){
				size_t run=1;
				while(i+run<count&&pages[i+run].use==MM_PHYSICAL_FREE&&!pages[i+run].overlaid)run++;
				descriptor.physical_start.uintn=physical;
				descriptor.pages=run;
				descriptor.type=efi_conventional_memory;
				descriptor.attribute=EFI_MEMORY_WB;
				append(builder,&descriptor);
				if(builder->error)return;
				i+=run-1;
				continue;
			}
			descriptor.physical_start.uintn=physical;
			descriptor.pages=1;
			descriptor.attribute=EFI_MEMORY_WB;
			uint32_t prot=page->prot;
			efi_memory_type type=page->type;
			bool image=image_range&&efi_kernel_image_page(physical,&type,&prot);
			if(image||page->overlaid){
				descriptor.type=type;
				if(!(prot&VM_EXEC))descriptor.attribute|=EFI_MEMORY_XP;
				if(!(prot&VM_WRITE))descriptor.attribute|=EFI_MEMORY_RO;
				if(!(prot&VM_READ))descriptor.attribute|=EFI_MEMORY_RP;
				if(descriptor.type==efi_rs_code||descriptor.type==efi_rs_data)descriptor.attribute|=EFI_MEMORY_RUNTIME;
			}else if(kexec_physical_reserved(physical)){
				descriptor.type=efi_reserved_memory_type;
			}else{
				if(range->type==MEM_HEAP&&page->use==MM_PHYSICAL_FREE){
					descriptor.type=efi_conventional_memory;
				}else if(range->type==MEM_HEAP&&page->use==MM_PHYSICAL_UNMANAGED){
					descriptor.type=efi_reserved_memory_type;
				}else if(range->type==MEM_HEAP&&page->use==MM_PHYSICAL_USER_CODE){
					descriptor.type=efi_loader_code;
				}else if(range->type==MEM_HEAP&&(page->use==MM_PHYSICAL_USER_DATA||page->use==MM_PHYSICAL_USER_DATA_KERNEL_CODE)){
					descriptor.type=efi_loader_data;
					if(page->use==MM_PHYSICAL_USER_DATA)descriptor.attribute|=EFI_MEMORY_XP;
				}else{
					bool executable=page->use==MM_PHYSICAL_KERNEL_CODE||page->kernel_executable;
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
	mutex_lock_uninterruptible(&efi_map_snapshot_lock);
	for(;;){
		mm_inventory_capture_guard guard;
		size_t ranges=0;
		mutex_lock_uninterruptible(&domain->lock);
		bool live=domain->state==EFI_DOMAIN_LIVE;
		mutex_unlock(&domain->lock);
		if(!live){
			status=EFI_ABORTED;
			break;
		}
		if(!mm_inventory_capture_begin(&guard)){
			task_yield();
			continue;
		}
		int captured=efi_map_capture(domain,&ranges);
		uint64_t version=guard.version;
		mm_inventory_capture_end(&guard);
		if(captured){
			status=captured==EINVAL?EFI_INVALID_PARAMETER:EFI_OUT_OF_RESOURCES;
			break;
		}
		/* Formatting and output may change memory. This map and key describe the locked capture. */
		map_builder builder={.emit=emit,.data=data};
		efi_map_capture_cursor cursor={.chunk=efi_map_snapshot_chunks};
		for(size_t i=0;i<ranges&&!builder.error;i++)scan_range(&builder,&efi_map_snapshot_ranges[i],&cursor);
		if(!builder.error&&builder.pending.pages){
			if(emit)builder.error=emit(&builder.pending,builder.count,data);
			builder.count++;
		}
		if(builder.error){
			status=EFI_INVALID_PARAMETER;
			break;
		}
		*count=builder.count;
		*key=version;
		status=EFI_SUCCESS;
		break;
	}
	mutex_unlock(&efi_map_snapshot_lock);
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
