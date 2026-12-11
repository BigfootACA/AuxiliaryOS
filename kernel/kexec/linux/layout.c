/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"linux-private.h"
#include<kernel/mm/inventory.h>
#include<kernel/mm/unusable.h>

static bool ram(const memory_map*range){
	return range->type==MEM_HEAP||range->type==MEM_KERNEL||range->type==MEM_AVAILABLE;
}

static bool fit_run(uint64_t base,uint64_t end,const arm64_image_header*header,size_t initrd,size_t dtb,kexec_linux_layout*out);

/* Fit inside one run of usable pages: a kexec handover's unusable ones are the old system's. */
static bool fit(uint64_t base,uint64_t end,const arm64_image_header*header,size_t initrd,size_t dtb,kexec_linux_layout*out){
	uintn_t at=(uintn_t)base;
	size_t run;
	if(!mm_unusable_active())return fit_run(base,end,header,initrd,dtb,out);
	for(;(run=mm_usable_next(&at,(uintn_t)end));at+=run)
		if(fit_run(at,at+run,header,initrd,dtb,out))return true;
	return false;
}

static bool fit_run(uint64_t base,uint64_t end,const arm64_image_header*header,size_t initrd,size_t dtb,kexec_linux_layout*out){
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

static bool overlaps(uint64_t base,size_t size,uint64_t reserved,uint64_t reserved_size){
	return base<reserved+reserved_size&&reserved<base+size;
}

static bool layout_conflict(const kexec_linux_layout*layout,const kexec_reserved_range*reserved,size_t count,uint64_t*blocked){
	bool conflict=false;
	for(size_t index=0;index<count;index++){
		const kexec_reserved_range*range=reserved+index;
		bool hit=(layout->kernel_size&&overlaps(layout->kernel,layout->kernel_size,range->base,range->size))||
			(layout->initrd_size&&overlaps(layout->initrd,layout->initrd_size,range->base,range->size))||
			(layout->dtb_size&&overlaps(layout->dtb,layout->dtb_size,range->base,range->size));
		if(hit){
			conflict=true;
			*blocked=MAX(*blocked,range->base+range->size);
		}
	}
	return conflict;
}

static bool fit_range(uint64_t base,uint64_t end,const arm64_image_header*header,size_t initrd,size_t dtb,
	const kexec_reserved_range*reserved,size_t count,kexec_linux_layout*out){
	uint64_t blocked=0;
	for(size_t attempt=0;attempt<=count&&base<=end;attempt++){
		if(!fit(base,end,header,initrd,dtb,out))return false;
		blocked=0;
		if(!layout_conflict(out,reserved,count,&blocked))return true;
		if(blocked>UINT64_MAX-(ARM64_IMAGE_PLACEMENT-1))return false;
		uint64_t next=round_up(blocked,ARM64_IMAGE_PLACEMENT);
		if(next<=base)return false;
		base=next;
	}
	return false;
}

int kexec_linux_find_layout(const arm64_image_header*header,size_t initrd,size_t dtb,kexec_linux_layout*out){
	if(!header||!out||!dtb||!header->image_size)return EINVAL;
	kexec_reserved_range reserved[KEXEC_RESERVED_MAX];
	size_t reserved_count=0;
	int error=kexec_reserved_snapshot(reserved,KEXEC_RESERVED_MAX,&reserved_count,NULL);
	if(error)return error;
	memory_map*maps=calloc(MEM_MAP_MAX,sizeof(*maps));
	if(!maps)return ENOMEM;
	size_t count=0;
	error=mm_inventory_copy_map(maps,MEM_MAP_MAX,&count);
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
				if(have&&fit_range(first,end,header,initrd,dtb,reserved,reserved_count,out)){
					found=true;
					break;
				}
				first=range->base;
				end=range->base+range->size;
				have=true;
			}
		}else if(have){
			if(fit_range(first,end,header,initrd,dtb,reserved,reserved_count,out)){
				found=true;
				break;
			}
			have=false;
		}
	}
	if(!found&&have)found=fit_range(first,end,header,initrd,dtb,reserved,reserved_count,out);
	if(!found)error=EADDRNOTAVAIL;
done:
	free(maps);
	return error;
}
