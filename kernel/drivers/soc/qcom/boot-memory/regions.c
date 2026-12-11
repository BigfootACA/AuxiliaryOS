/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"boot-memory-private.h"
#include<stdlib.h>
#include<limits.h>
#include<ctype.h>
#include<efi/efi_spec.h>
#include<libfdt.h>
#include<kernel/mm/unusable.h>

bool qcom_boot_native_handoff(const void*tree){
	if(!tree||fdt_check_header(tree))return false;
	int chosen=fdt_path_offset(tree,"/chosen");
	/* after a kexec handover the firmware's boot tables describe a past boot */
	if(chosen>=0&&fdt_getprop(tree,chosen,MM_KEXEC_HANDOVER_PROP,NULL))return false;
	return chosen<0||(!fdt_getprop(tree,chosen,"linux,uefi-system-table",NULL)&&
		!fdt_getprop(tree,chosen,"linux,uefi-mmap-start",NULL));
}

bool qcom_boot_region_ram(const qcom_boot_region*region){
	uint32_t type=qcom_boot_le32(region->type);
	if(qcom_boot_le32(region->hob)||qcom_boot_le32(region->resource))return false;
	if((qcom_boot_le32(region->attributes)&QCOM_BOOT_READY_MEMORY)!=QCOM_BOOT_READY_MEMORY)return false;
	return (type>=efi_loader_code&&type<=efi_bs_data)||type==efi_conventional_memory;
}

int qcom_boot_regions_validate(const qcom_boot_region*regions,size_t size,size_t count){
	bool ram=false;
	if(!regions||!count||count>QCOM_BOOT_MAX_REGIONS||size<count*sizeof(*regions))return EINVAL;
	for(size_t i=0;i<count;i++){
		const qcom_boot_region*region=&regions[i];
		uint64_t base=qcom_boot_le64(region->base),length=qcom_boot_le64(region->size);
		size_t name=strnlen(region->name,sizeof(region->name));
		if(name==sizeof(region->name)||base>PHY_ADDR_MAX||length>PHY_ADDR_MAX-base)return ERANGE;
		for(size_t n=0;n<name;n++)if((unsigned char)region->name[n]<32||(unsigned char)region->name[n]>126)return EINVAL;
		if(!length||!qcom_boot_region_ram(region))continue;
		if(base%PAGE_SIZE||length%PAGE_SIZE)return EINVAL;
		ram=true;
		for(size_t j=0;j<count;j++){
			if(i==j)continue;
			uint64_t other=qcom_boot_le64(regions[j].base),span=qcom_boot_le64(regions[j].size);
			if(other>PHY_ADDR_MAX||span>PHY_ADDR_MAX-other)return ERANGE;
			if(span&&base<other+span&&other<base+length)return EINVAL;
		}
	}
	return ram?0:ENODATA;
}

bool qcom_boot_loader_range(const qcom_boot_region*regions,size_t count,uint64_t base,uint64_t size){
	if(!size||size>UINT64_MAX-base)return false;
	for(size_t i=0;i<count;i++){
		const qcom_boot_region*region=&regions[i];
		uint64_t low=qcom_boot_le64(region->base),length=qcom_boot_le64(region->size);
		if(strcmp(region->name,"Kernel")||qcom_boot_le32(region->hob)||qcom_boot_le32(region->resource)||
		   qcom_boot_le32(region->type)!=efi_reserved_memory_type)continue;
		if((qcom_boot_le32(region->attributes)&QCOM_BOOT_READY_MEMORY)!=QCOM_BOOT_READY_MEMORY)continue;
		if(base>=low&&base-low<length&&size<=length-(base-low))return true;
	}
	return false;
}

int qcom_boot_image_validate(const qcom_boot_region*regions,size_t count,uint64_t base,uint64_t size){
	return qcom_boot_loader_range(regions,count,base,size)?0:ENODATA;
}

static int config_number(char**cursor,uint64_t*number){
	char*next;
	while(isspace((unsigned char)**cursor))(*cursor)++;
	if(!isxdigit((unsigned char)**cursor))return EINVAL;
	errno=0;
	*number=strtoull(*cursor,&next,0);
	if(next==*cursor||errno)return ERANGE;
	while(isspace((unsigned char)*next))next++;
	if(*next!=',')return EINVAL;
	*cursor=next+1;
	return 0;
}

int qcom_boot_config_info(const void*payload,size_t size,uint64_t*base,uint64_t*length){
	const char*text=payload;
	bool memory=false,found=false;
	if(!text||!base||!length)return EINVAL;
	for(size_t start=0;start<size;){
		size_t end=start;
		char line[256],*cursor;
		while(end<size&&text[end]!='\n')end++;
		size_t count=end-start;
		if(count>=sizeof(line)){start=end+1;continue;}
		memcpy(line,text+start,count);line[count]=0;start=end+1;
		cursor=line;
		while(isspace((unsigned char)*cursor))cursor++;
		if(*cursor=='['){memory=!strncmp(cursor,"[MemoryMap]",11);continue;}
		if(!memory||!*cursor||*cursor=='#')continue;
		uint64_t address,span;
		if(config_number(&cursor,&address)||config_number(&cursor,&span))continue;
		while(isspace((unsigned char)*cursor))cursor++;
		if(strncmp(cursor,"\"Info Blk\"",10))continue;
		cursor+=10;
		while(isspace((unsigned char)*cursor))cursor++;
		if(found||*cursor!=','||!address||span<0x58||span>UINT64_MAX-address)return EINVAL;
		*base=address,*length=span,found=true;
	}
	return found?0:ENOENT;
}
