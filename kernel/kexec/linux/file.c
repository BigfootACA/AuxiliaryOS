/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"linux-private.h"
#include<kernel/core/sections.h>
#include<kernel/mm/memory.h>
#include<libfdt.h>
#include<boot-fdt.h>
#include<kernel/core/kexec-arm64.h>

#define KEXEC_DTB_RESERVED_MAX (MEM_MAP_MAX+KEXEC_RESERVED_MAX)

static int append_reserved(boot_fdt_range*out,size_t capacity,size_t*count,uint64_t base,uint64_t size){
	if(!size)return 0;
	if(base>UINT64_MAX-size)return EOVERFLOW;
	uint64_t last=base+size;
	if(last>UINT64_MAX-(PAGE_SIZE-1))return EOVERFLOW;
	uint64_t start=round_down(base,PAGE_SIZE),end=round_up(last,PAGE_SIZE);
	bool merged;
	do{
		merged=false;
		for(size_t other=0;other<*count;other++){
			uint64_t other_end=out[other].base+out[other].size;
			if(start<other_end&&out[other].base<end){
				start=MIN(start,out[other].base);
				end=MAX(end,other_end);
				out[other]=out[--*count];
				merged=true;
				break;
			}
		}
	}while(merged);
	if(*count==capacity)return E2BIG;
	out[(*count)++]=(boot_fdt_range){.base=start,.size=end-start};
	return 0;
}

static int reserved_ranges(
	boot_fdt_range*out,size_t capacity,size_t*out_count,
	uint64_t*generation,uint64_t*physical_reservation_generation
){
	kexec_reserved_range snapshot[KEXEC_RESERVED_MAX];
	memory_map*maps=NULL;
	size_t count=0,used=0;
	int error=kexec_reserved_snapshot(snapshot,KEXEC_RESERVED_MAX,&count,generation);
	if(error)return error;
	maps=malloc(MEM_MAP_MAX*sizeof(*maps));
	if(!maps)return ENOMEM;
	size_t map_count=0;
	error=mm_phy_reservation_snapshot(
		maps,MEM_MAP_MAX,&map_count,physical_reservation_generation);
	if(error)goto done;
	for(size_t index=0;index<map_count;index++){
		const memory_map*map=maps+index;
		if(map->type!=MEM_RESERVED&&map->type!=MEM_FIRMWARE)continue;
		if((error=append_reserved(out,capacity,&used,map->base,map->size)))goto done;
	}
	for(size_t index=0;index<count;index++){
		if((error=append_reserved(out,capacity,&used,snapshot[index].base,snapshot[index].size)))goto done;
	}
	*out_count=used;
done:
	free(maps);
	return error;
}

int kexec_linux_build_file(
	mm_struct*mm,int kernel_fd,int initrd_fd,size_t commandline_length,uintn_t commandline_address,uintn_t flags,kexec_linux_image**out
){
	kexec_linux_input kernel={0},initrd={0};
	void*tree=NULL;
	char*commandline=NULL;
	boot_fdt_range*ranges=NULL;
	size_t kernel_length=0,initrd_length=0,tree_length=0;
	kexec_linux_image*image=NULL;
	*out=NULL;
	int error=kexec_linux_input_open(kernel_fd,READING_KEXEC_IMAGE,&kernel);
	if(error)goto done;
	kernel_length=kernel.size;
	if(kernel_length<sizeof(arm64_image_header)){
		error=ENOEXEC;
		goto done;
	}
	arm64_image_header header;
	if((error=kexec_linux_input_read(&kernel,0,&header,sizeof(header))))goto done;
	if(header.magic!=ARM64_IMAGE_MAGIC){
		error=ENOEXEC;
		goto done;
	}
	if(!(flags&KEXEC_FILE_NO_INITRAMFS)&&(error=kexec_linux_input_open(initrd_fd,READING_KEXEC_INITRAMFS,&initrd)))goto done;
	initrd_length=initrd.size;
	if(commandline_length){
		if(commandline_length>kexec_plan_staging_limit()){
			error=ENOMEM;
			goto done;
		}
		commandline=malloc(commandline_length);
		if(!commandline){
			error=ENOMEM;
			goto done;
		}
		if(!mm||mm_copy_from_user(mm,commandline,commandline_address,commandline_length)){
			error=EFAULT;
			goto done;
		}
		if(commandline[commandline_length-1]){
			error=EINVAL;
			goto done;
		}
	}
	if(!header.image_size||header.image_size<kernel_length||header.image_size>kexec_plan_staging_limit()){
		error=EINVAL;
		goto done;
	}
	const void*source=fdt_virt_address;
	if(!source||fdt_check_header(source)){
		error=ENOTSUP;
		goto done;
	}
	uintn_t old_physical=mm_virt_to_phys((uintn_t)source);
	error=boot_fdt_native_copy(
		source,fdt_totalsize(source),old_physical==UINTN_MAX?UINT64_MAX:old_physical,
		initrd_length?BOOT_FDT_INITRD_PLACEHOLDER:0,initrd_length,commandline_length?commandline:NULL,&tree,&tree_length
	);
	if(error)goto done;
	ranges=malloc(KEXEC_DTB_RESERVED_MAX*sizeof(*ranges));
	if(!ranges){
		error=ENOMEM;
		goto done;
	}
	size_t reserved_count=0;
	uint64_t generation=0,physical_reservation_generation=0;
	if((error=reserved_ranges(
		ranges,KEXEC_DTB_RESERVED_MAX,&reserved_count,
		&generation,&physical_reservation_generation)))goto done;
	if(reserved_count&&(error=boot_fdt_native_reserve(&tree,&tree_length,ranges,reserved_count)))goto done;
	kexec_linux_layout layout;
	if((error=kexec_linux_find_layout(&header,initrd_length,tree_length,&layout)))goto done;
	size_t limit=kexec_plan_staging_limit();
	if(layout.kernel_size>limit||layout.initrd_size>limit-layout.kernel_size||layout.dtb_size>limit-layout.kernel_size-layout.initrd_size){
		error=EINVAL;
		goto done;
	}
	if(initrd_length&&(error=boot_fdt_native_initrd(tree,layout.initrd,initrd_length)))goto done;
	kexec_target target;
	size_t image_size;
	error=kexec_arm64_image_target(&header,kernel_length,layout.kernel,layout.dtb,&target,&image_size);
	if(error)goto done;
	if((error=kexec_arm64_preferred_level(&target.level)))goto done;
	image=zalloc(sizeof(*image));
	if(!image){
		error=ENOMEM;
		goto done;
	}
	image->plan=kexec_plan_create(&target);
	if(!image->plan){
		error=errno?:ENOMEM;
		goto done;
	}
	kexec_plan_track_reserved_generation(image->plan,generation);
	kexec_plan_track_physical_reservation_generation(image->plan,physical_reservation_generation);
	image->reservation_generation=generation;
	image->physical_reservation_generation=physical_reservation_generation;
	image->reservation_tracked=true;
	image->physical_reservation_tracked=true;
	error=kexec_plan_stage_read(
		image->plan,layout.kernel,kexec_linux_input_read,&kernel,kernel_length,layout.kernel_size,
		KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE|KEXEC_MEMORY_EXECUTE
	);
	if(!error&&initrd_length)error=kexec_plan_stage_read(
		image->plan,layout.initrd,kexec_linux_input_read,&initrd,initrd_length,layout.initrd_size,KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE
	);
	if(!error)error=kexec_plan_stage(image->plan,layout.dtb,tree,tree_length,layout.dtb_size,KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE);
	if(!error){
		*out=image;
		image=NULL;
	}
	if(error==E2BIG)error=ENOMEM;
done:
	kexec_linux_image_destroy(image);
	free(tree);
	free(ranges);
	free(commandline);
	kexec_linux_input_close(&initrd);
	kexec_linux_input_close(&kernel);
	return error;
}
