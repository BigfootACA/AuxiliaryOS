/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/task/pe-resource.h>
#include<errno.h>
#include<string.h>

#define PE_RESOURCE_LEVELS 3U
#define PE_RESOURCE_VISIT_LIMIT 65536U

typedef struct resource_search{
	const pe_image*image;
	const uint8_t*table;
	size_t size;
	uint32_t ancestors[PE_RESOURCE_LEVELS];
	unsigned visits;
	pe_resource_data first;
	bool found;
}resource_search;

static bool initialized(const pe_image*image,uint32_t address,uint32_t size){
	uint64_t at=address,end=at+size;
	if(!size||end>image->size)return false;
	while(at<end){
		uint64_t next=at;
		if(at<image->headers_size)next=MIN(end,image->headers_size);
		for(size_t i=0;i<image->section_count;i++){
			const pe_section_header*section=&image->sections[i];
			uint64_t start=section->virtual_address,limit=start+section->raw_data_size;
			if(at>=start&&at<limit)next=MAX(next,MIN(end,limit));
		}
		if(next==at)return false;
		at=next;
	}
	return true;
}

static bool copy_table(resource_search*search,uint32_t offset,void*output,size_t size){
	if(offset>search->size||size>search->size-offset)return false;
	memcpy(output,search->table+offset,size);
	return true;
}

static int directory(resource_search*search,uint32_t offset,pe_resource_directory*header){
	if(offset%4||!copy_table(search,offset,header,sizeof(*header)))return ENOEXEC;
	size_t count=(size_t)header->named_count+header->id_count;
	uint64_t first=(uint64_t)offset+sizeof(*header);
	if(first>search->size||count>(search->size-first)/sizeof(pe_resource_entry))return ENOEXEC;
	return 0;
}

static int entry(resource_search*search,uint32_t offset,const pe_resource_directory*header,size_t index,pe_resource_entry*out){
	uint32_t at=offset+sizeof(*header)+index*sizeof(*out);
	if(++search->visits>PE_RESOURCE_VISIT_LIMIT||!copy_table(search,at,out,sizeof(*out)))return ENOEXEC;
	bool named=!!(out->name&PE_RESOURCE_NAME_STRING);
	if(named!=(index<header->named_count))return ENOEXEC;
	if(named){
		uint32_t name=out->name&PE_RESOURCE_OFFSET_MASK;
		uint16_t units=0;
		if(name%2||!copy_table(search,name,&units,sizeof(units)))return ENOEXEC;
		uint64_t end=(uint64_t)name+sizeof(units)+(uint64_t)units*sizeof(uint16_t);
		if(end>search->size)return ENOEXEC;
	}
	return 0;
}

static bool name_matches(resource_search*search,const pe_resource_entry*item,const uint16_t*name,size_t units){
	if(!(item->name&PE_RESOURCE_NAME_STRING))return false;
	uint32_t offset=item->name&PE_RESOURCE_OFFSET_MASK;
	uint16_t length;
	memcpy(&length,search->table+offset,sizeof(length));
	if(length!=units)return false;
	for(size_t i=0;i<units;i++){
		uint16_t unit;
		memcpy(&unit,search->table+offset+sizeof(length)+i*sizeof(unit),sizeof(unit));
		if(unit!=name[i])return false;
	}
	return true;
}

static int payload(resource_search*search,uint32_t offset){
	pe_resource_data data;
	if(offset%4||!copy_table(search,offset,&data,sizeof(data))||data.reserved)return ENOEXEC;
	if(!initialized(search->image,data.virtual_address,data.size))return ENOEXEC;
	if(!search->found)search->first=data,search->found=true;
	return 0;
}

static int descend(resource_search*search,uint32_t offset,unsigned depth){
	if(depth>=PE_RESOURCE_LEVELS)return ENOEXEC;
	for(unsigned i=0;i<depth;i++)if(search->ancestors[i]==offset)return ENOEXEC;
	search->ancestors[depth]=offset;
	pe_resource_directory header;
	int r=directory(search,offset,&header);
	if(r)return r;
	size_t count=(size_t)header.named_count+header.id_count;
	if(!count)return ENOEXEC;
	for(size_t i=0;i<count;i++){
		pe_resource_entry item;
		if((r=entry(search,offset,&header,i,&item)))return r;
		uint32_t target=item.offset&PE_RESOURCE_OFFSET_MASK;
		if(item.offset&PE_RESOURCE_DATA_DIRECTORY)r=descend(search,target,depth+1);
		else r=payload(search,target);
		if(r)return r;
	}
	return 0;
}

int pe_image_resource_find(
	const pe_image*image,const void*backing,size_t capacity,const uint16_t*type,size_t units,pe_resource_data*out
){
	if(!image||!image->sections||!backing||!type||!units||units>UINT16_MAX||!out)return EINVAL;
	if(capacity<image->size)return E2BIG;
	if(!image->resources.size)return ENOENT;
	if(!initialized(image,image->resources.virt_addr,image->resources.size))return ENOEXEC;
	resource_search search={
		.image=image,
		.table=(const uint8_t*)backing+image->resources.virt_addr,
		.size=image->resources.size,
	};
	pe_resource_directory root;
	int r=directory(&search,0,&root);
	if(r)return r;
	pe_resource_entry selected={0};
	bool found=false;
	for(size_t i=0;i<(size_t)root.named_count+root.id_count;i++){
		pe_resource_entry item;
		if((r=entry(&search,0,&root,i,&item)))return r;
		if(!name_matches(&search,&item,type,units))continue;
		if(found)return ENOEXEC;
		selected=item;
		found=true;
	}
	if(!found)return ENOENT;
	search.ancestors[0]=0;
	if(selected.offset&PE_RESOURCE_DATA_DIRECTORY)r=descend(&search,selected.offset&PE_RESOURCE_OFFSET_MASK,1);
	else r=payload(&search,selected.offset);
	if(r)return r;
	if(!search.found)return ENOEXEC;
	*out=search.first;
	return 0;
}
