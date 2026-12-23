/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kexec-private.h"

#if defined(__aarch64__)
#include<libfdt.h>
#include<boot-fdt.h>
#include<reference/arm64-image.h>

extern const uint8_t kexec_purgatory_start[],kexec_purgatory_end[],kexec_purgatory_fdt[],kexec_purgatory_kernel[];

#define KEXEC_RAW_ATTEMPTS 64U

typedef struct physical_range{
	uint64_t start,end;
}physical_range;

typedef struct range_list{
	physical_range*ranges;
	size_t count,capacity;
}range_list;

typedef struct raw_layout{
	uint64_t kernel,initrd,dtb,bridge,end;
	size_t kernel_size,initrd_size,dtb_size;
}raw_layout;

static int add_range(range_list*list,uint64_t start,uint64_t length){
	if(!length)return 0;
	if(start>UINT64_MAX-length)return EINVAL;
	if(list->count==list->capacity){
		size_t next=list->capacity?list->capacity*2:16;
		if(next<list->capacity||next>SIZE_MAX/sizeof(*list->ranges))return EOVERFLOW;
		void*data=realloc(list->ranges,next*sizeof(*list->ranges));
		if(!data)return ENOMEM;
		list->ranges=data;
		list->capacity=next;
	}
	list->ranges[list->count++]=(physical_range){start,start+length};
	return 0;
}

static uint64_t cells(const fdt32_t*data,unsigned count){
	uint64_t result=0;
	while(count--)result=(result<<32)|fdt32_to_cpu(*data++);
	return result;
}

static bool enabled(const void*tree,int node){
	int length;
	const char*status=fdt_getprop(tree,node,"status",&length);
	return !status||(length==5&&!memcmp(status,"okay",5))||(length==3&&!memcmp(status,"ok",3));
}

static int node_ranges(const void*tree,int node,int parent,range_list*list){
	int addresses=fdt_address_cells(tree,parent),sizes=fdt_size_cells(tree,parent),length;
	if(addresses<1||addresses>2||sizes<1||sizes>2)return EINVAL;
	const fdt32_t*data=fdt_getprop(tree,node,"reg",&length);
	if(!data)return 0;
	size_t words=(size_t)addresses+sizes;
	if(length<0||length%(words*sizeof(*data)))return EINVAL;
	for(size_t offset=0;offset<(size_t)length/sizeof(*data);offset+=words){
		int error=add_range(list,cells(data+offset,addresses),cells(data+offset+addresses,sizes));
		if(error)return error;
	}
	return 0;
}

static int memory_ranges(const void*tree,size_t length,range_list*ram,range_list*reserved){
	if(length<sizeof(struct fdt_header)||fdt_check_full(tree,length))return EINVAL;
	int node=-1;
	while((node=fdt_node_offset_by_prop_value(tree,node,"device_type","memory",7))>=0){
		if(!enabled(tree,node))continue;
		int error=node_ranges(tree,node,fdt_parent_offset(tree,node),ram);
		if(error)return error;
	}
	int count=fdt_num_mem_rsv(tree);
	if(count<0)return EINVAL;
	for(int index=0;index<count;index++){
		uint64_t start,size;
		if(fdt_get_mem_rsv(tree,index,&start,&size))return EINVAL;
		int error=add_range(reserved,start,size);
		if(error)return error;
	}
	int parent=fdt_path_offset(tree,"/reserved-memory");
	if(parent>=0){
		int ranges_length;
		if(fdt_getprop(tree,parent,"ranges",&ranges_length)&&ranges_length)return EINVAL;
		fdt_for_each_subnode(node,tree,parent){
			if(!enabled(tree,node))continue;
			int error=node_ranges(tree,node,parent,reserved);
			if(error)return error;
		}
	}
	return ram->count?0:ENOENT;
}

static bool align_address(uint64_t value,uint64_t alignment,uint64_t*out){
	if(value>UINT64_MAX-(alignment-1))return false;
	*out=(value+alignment-1)&~(alignment-1);
	return true;
}

static bool make_layout(uint64_t frame,const arm64_image_header*header,size_t initrd,size_t tree,raw_layout*out){
	const uint64_t page=PAGE_SIZE;
	uint64_t kernel,ksize,isize,tsize,ia,ta,bridge,end;
	if(header->text_offset>UINT64_MAX-frame)return false;
	kernel=frame+header->text_offset;
	if(kernel%page||!align_address(header->image_size,page,&ksize)||!align_address(initrd,page,&isize))return false;
	if(ksize>UINT64_MAX-kernel)return false;
	ia=kernel+ksize;
	if(isize>UINT64_MAX-ia)return false;
	if(initrd&&ia+isize-(kernel&~((UINT64_C(1)<<30)-1))>(UINT64_C(32)<<30))return false;
	if(!align_address(ia+isize,ARM64_IMAGE_PLACEMENT,&ta)||!align_address(tree,page,&tsize))return false;
	if(tsize>UINT64_MAX-ta)return false;
	bridge=ta+tsize;
	if(page>UINT64_MAX-bridge)return false;
	end=bridge+page;
	if(ksize>SIZE_MAX||isize>SIZE_MAX||tsize>SIZE_MAX)return false;
	*out=(raw_layout){kernel,initrd?ia:0,ta,bridge,end,(size_t)ksize,(size_t)isize,(size_t)tsize};
	return true;
}

static bool overlap(uint64_t start,uint64_t size,const physical_range*range){
	return size&&start<range->end&&range->start<start+size;
}

static int place(
	const kexec_options*options,const arm64_image_header*header,size_t initrd,size_t tree,
	const range_list*ram,const range_list*reserved,raw_layout*out
){
	for(size_t index=0;index<ram->count;index++){
		uint64_t first=MAX(ram->ranges[index].start,options->minimum),end=ram->ranges[index].end;
		if(options->maximum!=UINT64_MAX)end=MIN(end,options->maximum+1);
		if(first>=end)continue;
		uint64_t base=first>header->text_offset?first-header->text_offset:0;
		if(!align_address(base,ARM64_IMAGE_PLACEMENT,&base))continue;
		uint64_t initial;
		if(!align_address(ram->ranges[index].start,ARM64_IMAGE_PLACEMENT,&initial))continue;
		base=MAX(base,initial);
		for(;;){
			raw_layout layout;
			if(!make_layout(base,header,initrd,tree,&layout)||layout.kernel<first||layout.end>end)break;
			uint64_t next=base;
			for(size_t reserved_index=0;reserved_index<reserved->count;reserved_index++){
				const physical_range*range=reserved->ranges+reserved_index;
				if(
					overlap(layout.kernel,layout.kernel_size,range)||overlap(layout.initrd,layout.initrd_size,range)||
					overlap(layout.dtb,layout.dtb_size,range)||overlap(layout.bridge,PAGE_SIZE,range)
				)next=MAX(next,range->end);
			}
			if(next==base){
				*out=layout;
				return 0;
			}
			if(!align_address(next,ARM64_IMAGE_PLACEMENT,&base)||base>=end)break;
		}
	}
	return EADDRNOTAVAIL;
}

static int read_firmware_fdt(void**bytes,size_t*length){
	unsigned char*data;
	size_t used=0;
	int descriptor,error;
	*bytes=NULL;
	*length=0;
	descriptor=open("/sys/firmware/fdt",O_RDONLY|O_NONBLOCK|O_CLOEXEC);
	if(descriptor<0)return errno;
	data=malloc(BOOT_FDT_MAX_SIZE+1U);
	if(!data){
		close(descriptor);
		return ENOMEM;
	}
	for(;;){
		ssize_t count=read(descriptor,data+used,BOOT_FDT_MAX_SIZE+1U-used);
		if(count<0){
			if(errno==EINTR)continue;
			error=errno;
			goto fail;
		}
		if(!count)break;
		used+=(size_t)count;
		if(used>BOOT_FDT_MAX_SIZE){
			error=E2BIG;
			goto fail;
		}
	}
	close(descriptor);
	if(used<sizeof(struct fdt_header)||fdt_check_full(data,used)||fdt_totalsize(data)!=used){
		free(data);
		return EINVAL;
	}
	*bytes=data;
	*length=used;
	return 0;
fail:
	close(descriptor);
	free(data);
	return error;
}

int ktool_kexec_raw_load(const kexec_options*options){
	void*kernel=NULL,*initrd=NULL,*owned_dtb=NULL,*tree=NULL,*bridge=NULL;
	const void*original=NULL;
	size_t kernel_length=0,initrd_length=0,original_length=0,tree_length=0;
	range_list ram={0},reserved={0};
	int error=0,result=-1;
	if(ktool_kexec_read(options->kernel,&kernel,&kernel_length)){
		error=errno;
		goto done;
	}
	arm64_image_header header;
	if(kernel_length<sizeof(header)){
		error=ENOEXEC;
		goto done;
	}
	memcpy(&header,kernel,sizeof(header));
	if(header.magic!=ARM64_IMAGE_MAGIC||!header.image_size||header.image_size<kernel_length){
		error=ENOEXEC;
		goto done;
	}
	if(header.flags&ARM64_IMAGE_BIG_ENDIAN){
		error=ENOTSUP;
		goto done;
	}
	if(header.flags&~(uint64_t)(ARM64_IMAGE_BIG_ENDIAN|ARM64_IMAGE_PAGE_SIZE|ARM64_IMAGE_ANY_PHYSICAL_BASE)){
		error=ENOEXEC;
		goto done;
	}
	for(size_t index=0;index<ARRAY_SIZE(header.reserved);index++)if(header.reserved[index]){
		error=ENOEXEC;
		goto done;
	}
	if(options->initrd&&ktool_kexec_read(options->initrd,&initrd,&initrd_length)){
		error=errno;
		goto done;
	}
	if(options->initrd&&!initrd_length){
		error=EINVAL;
		goto done;
	}
	if(options->dtb_bytes&&options->dtb_length){
		original=options->dtb_bytes;
		original_length=options->dtb_length;
	}else if(options->dtb){
		if((error=boot_fdt_load_file(options->dtb,&owned_dtb,&original_length)))goto done;
		original=owned_dtb;
	}else{
		if((error=read_firmware_fdt(&owned_dtb,&original_length)))goto done;
		original=owned_dtb;
	}
	if((error=memory_ranges(original,original_length,&ram,&reserved)))goto done;
	error=boot_fdt_native_copy(
		original,original_length,UINT64_MAX,initrd_length?BOOT_FDT_INITRD_PLACEHOLDER:0,
		initrd_length,options->commandline,&tree,&tree_length
	);
	if(error)goto done;
	bridge=calloc(1,PAGE_SIZE);
	if(!bridge){
		error=ENOMEM;
		goto done;
	}
	size_t bytes=(uintptr_t)kexec_purgatory_end-(uintptr_t)kexec_purgatory_start;
	size_t fdt_offset=(uintptr_t)kexec_purgatory_fdt-(uintptr_t)kexec_purgatory_start;
	size_t kernel_offset=(uintptr_t)kexec_purgatory_kernel-(uintptr_t)kexec_purgatory_start;
	if(bytes>PAGE_SIZE||bytes<8||fdt_offset>bytes-8||kernel_offset>bytes-8){
		error=ENOEXEC;
		goto done;
	}
	memcpy(bridge,kexec_purgatory_start,bytes);
	/* The kernel keeps pages for the next system that nothing here lists, so move up past them. */
	kexec_options next=*options;
	for(unsigned attempt=1;;attempt++){
		raw_layout layout;
		if((error=place(&next,&header,initrd_length,tree_length,&ram,&reserved,&layout)))goto done;
		if(initrd_length&&(error=boot_fdt_native_initrd(tree,layout.initrd,initrd_length)))goto done;
		memcpy((uint8_t*)bridge+fdt_offset,&layout.dtb,8);
		memcpy((uint8_t*)bridge+kernel_offset,&layout.kernel,8);
		struct kexec_segment segments[4];
		size_t count=0;
		segments[count++]=(struct kexec_segment){kernel,kernel_length,(const void*)(uintptr_t)layout.kernel,layout.kernel_size};
		if(initrd_length)segments[count++]=(struct kexec_segment){initrd,initrd_length,(const void*)(uintptr_t)layout.initrd,layout.initrd_size};
		segments[count++]=(struct kexec_segment){tree,tree_length,(const void*)(uintptr_t)layout.dtb,layout.dtb_size};
		segments[count++]=(struct kexec_segment){bridge,bytes,(const void*)(uintptr_t)layout.bridge,PAGE_SIZE};
		if(options->debug)fprintf(
			stderr,"kexec: Image=0x%llx initrd=0x%llx DTB=0x%llx entry=0x%llx\n",
			(unsigned long long)layout.kernel,(unsigned long long)layout.initrd,(unsigned long long)layout.dtb,(unsigned long long)layout.bridge
		);
		result=kexec_load((unsigned long)layout.bridge,count,segments,KEXEC_ARCH_AARCH64|(options->crash?KEXEC_ON_CRASH:0));
		if(result>=0)break;
		error=errno;
		if(error!=EADDRNOTAVAIL||attempt>=KEXEC_RAW_ATTEMPTS)goto done;
		next.minimum=layout.kernel+1;
	}
	error=0;
done:
	free(bridge);
	free(tree);
	free(owned_dtb);
	free(initrd);
	free(kernel);
	free(ram.ranges);
	free(reserved.ranges);
	if(error)errno=error;
	return result;
}

#else

int ktool_kexec_raw_load(const kexec_options*options){
	(void)options;
	errno=ENOSYS;
	return -1;
}

#endif
