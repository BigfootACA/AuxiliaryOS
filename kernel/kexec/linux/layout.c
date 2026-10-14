/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"linux-private.h"
#include<kernel/mm/inventory.h>

static bool ram(const memory_map*range){
	return range->type==MEM_HEAP||range->type==MEM_KERNEL||range->type==MEM_AVAILABLE;
}

static bool fit(uint64_t base,uint64_t end,const arm64_image_header*header,size_t initrd,size_t dtb,kexec_linux_layout*out){
	if(base>UINT64_MAX-(ARM64_IMAGE_PLACEMENT-1))return false;
	uint64_t first=round_up(base,ARM64_IMAGE_PLACEMENT);
	if(first>end||header->text_offset>end-first)return false;
	uint64_t entry=first+header->text_offset;
	if((entry%PAGE_SIZE)||header->image_size>end-entry||header->image_size>SIZE_MAX-(PAGE_SIZE-1))return false;
	size_t kernel_size=round_up((size_t)header->image_size,PAGE_SIZE);
	if(kernel_size>end-entry)return false;
	uint64_t initrd_address=entry+kernel_size;
	if(initrd>SIZE_MAX-(PAGE_SIZE-1))return false;
	size_t initrd_size=round_up(initrd,PAGE_SIZE);
	if(initrd_size>end-initrd_address)return false;
	uint64_t after_initrd=initrd_address+initrd_size;
	if(initrd&&after_initrd-round_down(entry,UINT64_C(1)<<30)>(UINT64_C(32)<<30))return false;
	if(after_initrd>UINT64_MAX-(ARM64_IMAGE_PLACEMENT-1))return false;
	uint64_t dtb_address=round_up(after_initrd,ARM64_IMAGE_PLACEMENT);
	if(dtb>SIZE_MAX-(PAGE_SIZE-1))return false;
	size_t dtb_size=round_up(dtb,PAGE_SIZE);
	if(dtb_address>end||dtb_size>end-dtb_address)return false;
	*out=(kexec_linux_layout){
		.kernel=entry,
		.initrd=initrd?initrd_address:0,
		.dtb=dtb_address,
		.kernel_size=kernel_size,
		.initrd_size=initrd_size,
		.dtb_size=dtb_size,
	};
	return true;
}

int kexec_linux_find_layout(const arm64_image_header*header,size_t initrd,size_t dtb,kexec_linux_layout*out){
	if(!header||!out||!dtb||!header->image_size)return EINVAL;
	memory_map*maps=calloc(MEM_MAP_MAX,sizeof(*maps));
	if(!maps)return ENOMEM;
	size_t count=0;
	int error=mm_inventory_copy_map(maps,MEM_MAP_MAX,&count);
	if(error)goto done;
	uint64_t first=0,end=0;
	bool have=false,found=false;
	for(size_t index=0;index<count;index++){
		memory_map*range=maps+index;
		if(!range->size)continue;
		if(range->base>UINT64_MAX-range->size){
			error=EINVAL;
			goto done;
		}
		if(ram(range)){
			if(have&&range->base==end)end=range->base+range->size;
			else{
				if(have&&fit(first,end,header,initrd,dtb,out)){
					found=true;
					break;
				}
				first=range->base;
				end=range->base+range->size;
				have=true;
			}
		}else if(have){
			if(fit(first,end,header,initrd,dtb,out)){
				found=true;
				break;
			}
			have=false;
		}
	}
	if(!found&&have)found=fit(first,end,header,initrd,dtb,out);
	if(!found)error=EADDRNOTAVAIL;
done:
	free(maps);
	return error;
}
