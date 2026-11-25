/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"linux-private.h"
#include<kernel/core/sections.h>
#include<libfdt.h>
#include<boot-fdt.h>
#include<kernel/core/kexec-arm64.h>

static int reserved_ranges(kexec_reserved_range*out,size_t*out_count,uint64_t*generation){
	kexec_reserved_range snapshot[KEXEC_RESERVED_MAX];
	size_t count=0,used=0;
	int error=kexec_reserved_snapshot(snapshot,KEXEC_RESERVED_MAX,&count,generation);
	if(error)return error;
	for(size_t index=0;index<count;index++){
		uint64_t base=snapshot[index].base,size=snapshot[index].size;
		if(!size||base>UINT64_MAX-size)return EOVERFLOW;
		uint64_t last=base+size;
		if(last>UINT64_MAX-(PAGE_SIZE-1))return EOVERFLOW;
		uint64_t start=round_down(base,PAGE_SIZE),end=round_up(last,PAGE_SIZE);
		bool merged;
		do{
			merged=false;
			for(size_t other=0;other<used;other++){
				uint64_t other_end=out[other].base+out[other].size;
				if(start<other_end&&out[other].base<end){
					start=MIN(start,out[other].base);
					end=MAX(end,other_end);
					out[other]=out[--used];
					merged=true;
					break;
				}
			}
		}while(merged);
		out[used++]=(kexec_reserved_range){.base=start,.size=end-start};
	}
	*out_count=used;
	return 0;
}

int kexec_linux_build_file(
	mm_struct*mm,int kernel_fd,int initrd_fd,size_t commandline_length,uintn_t commandline_address,uintn_t flags,kexec_linux_image**out
){
	kexec_linux_input kernel={0},initrd={0};
	void*tree=NULL;
	char*commandline=NULL;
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
	kexec_reserved_range reserved[KEXEC_RESERVED_MAX];
	boot_fdt_range ranges[KEXEC_RESERVED_MAX];
	size_t reserved_count=0;
	uint64_t generation=0;
	if((error=reserved_ranges(reserved,&reserved_count,&generation)))goto done;
	for(size_t index=0;index<reserved_count;index++)
		ranges[index]=(boot_fdt_range){.base=reserved[index].base,.size=reserved[index].size};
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
	image->reservation_generation=generation;
	image->reservation_tracked=true;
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
	free(commandline);
	kexec_linux_input_close(&initrd);
	kexec_linux_input_close(&kernel);
	return error;
}
