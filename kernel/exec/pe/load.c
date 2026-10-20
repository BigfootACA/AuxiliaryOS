/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/task/pe-load.h>
#include<te.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static bool section_range(const pe_image*image,uint64_t address,uint64_t size,bool file_backed){
	for(size_t i=0;i<image->section_count;i++){
		const pe_section_header*s=&image->sections[i];
		uint64_t extent=file_backed?s->raw_data_size:MAX(s->misc.virtual_size,s->raw_data_size);
		if(address<s->virtual_address||address-s->virtual_address>extent)continue;
		if(size<=extent-(address-s->virtual_address))return true;
	}
	return false;
}

static int walk_relocations(const pe_image*image,const uint8_t*table,void*backing,uint64_t delta){
	size_t at=0;
	while(at<image->relocations.size){
		pe_relocation_base block;
		if(image->relocations.size-at<sizeof(block))return ENOEXEC;
		memcpy(&block,table+at,sizeof(block));
		if(block.block_size<sizeof(block)||block.block_size%4||block.block_size>image->relocations.size-at)return ENOEXEC;
		if(block.virtual_address%4096)return ENOEXEC;
		for(size_t off=sizeof(block);off<block.block_size;off+=sizeof(uint16_t)){
			uint16_t relocation;
			uint64_t target,value;
			memcpy(&relocation,table+at+off,sizeof(relocation));
			if((relocation>>12)==PE_REL_ABSOLUTE)continue;
			if((relocation>>12)!=PE_REL_DIR64)return ENOEXEC;
			target=(uint64_t)block.virtual_address+(relocation&0xFFF);
			if(target<image->rva_bias)return ENOEXEC;
			target-=image->rva_bias;
			if(!section_range(image,target,sizeof(value),false))return ENOEXEC;
			if(backing){
				memcpy(&value,(uint8_t*)backing+target,sizeof(value));
				value+=delta;
				memcpy((uint8_t*)backing+target,&value,sizeof(value));
			}
		}
		at+=block.block_size;
	}
	return 0;
}

int pe_image_load(const pe_reader*reader,const pe_image*image,void*backing,size_t capacity,uint64_t address){
	int r;
	uint8_t*table=NULL;
	uint64_t delta;
	if(!reader||!reader->read||!image||!image->sections||!backing)return EINVAL;
	if(capacity<image->size)return E2BIG;
	if(!image->alignment||address>UINT64_MAX-image->size)return EINVAL;
	uint64_t offset=image->format==PE_IMAGE_TE?image->preferred_base%image->alignment:0;
	if(address%image->alignment!=offset)return EINVAL;
	if(image->format==PE_IMAGE_TE&&address<image->rva_bias)return EINVAL;
	delta=address-image->preferred_base;
	/* A relocation-free image may be position independent; stripped is distinct. */
	if(delta&&image->relocations_stripped)return ENOEXEC;
	if(image->relocations.size){
		if(!section_range(image,image->relocations.virt_addr,image->relocations.size,true))return ENOEXEC;
		/* Snapshot before patching, including relocations targeting this table. */
		table=malloc(image->relocations.size);
		if(!table)return ENOMEM;
	}
	memset(backing,0,image->size);
	if((r=reader->read(reader->context,0,backing,image->headers_size)))goto done;
	for(size_t i=0;i<image->section_count;i++){
		const pe_section_header*s=&image->sections[i];
		if(!s->raw_data_size)continue;
		r=reader->read(reader->context,s->raw_data_ptr,(uint8_t*)backing+s->virtual_address,s->raw_data_size);
		if(r)goto done;
	}
	if(table){
		memcpy(table,(uint8_t*)backing+image->relocations.virt_addr,image->relocations.size);
		/* Validate every record before applying any address fixup. */
		if((r=walk_relocations(image,table,NULL,delta)))goto done;
		r=walk_relocations(image,table,backing,delta);
	}
	if(!r&&image->format==PE_IMAGE_TE){
		uint64_t base=address-image->rva_bias;
		memcpy((uint8_t*)backing+offsetof(te_image_header,image_base),&base,sizeof(base));
	}
done:
	free(table);
	return r;
}
